/*
 * mac_associate.c -- MLME association and disassociation.
 *
 * Association (IEEE 802.15.4-2006, 7.5.3.1) from both ends. As a joining
 * device: send the association request command to the chosen coordinator,
 * wait macResponseWaitTime, poll the coordinator with a data request for
 * the response it holds, and give up with NO_DATA if none comes. As a
 * coordinator or router: build the association response and park it on the
 * pending-data queue until the joining device polls for it.
 *
 * Disassociation (7.5.3.2): validate an MLME-DISASSOCIATE.request against
 * the coordinator this device is associated with and send the
 * disassociation notification command, confirm it, and report a received
 * notification to NWK as an MLME-DISASSOCIATE.indication.
 *
 * Interface: mac_associate.h; the handlers named in the dispatch tables are
 * declared in mac_dispatch.h.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements)
 * Copyright (C) 2026 The libzb authors.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "fw.h"
#include "sdk_zb_common.h"
#include "sdk_ev_timer.h"
#include "sdk_mac_phy.h"
#include "sdk_string.h"
#include "mac_dispatch.h"
#include "mac_primitives.h"
#include "zb_buffer_model.h"
#include "zb_mac_ctx.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "mac_tx.h"
#include "sdk_mac_pib.h"
#include "zb_info.h"
#include "nwk_ctx.h"
#include "mac_associate.h"
#include "mac_common.h"
#include "mac_indirect_data.h"
#include "mac_mlme.h"
#include "mac_trx.h"
#include "zb_task_queue.h"
#include "mac_state_data.h"
#include "zb_storage.h"
#include "mac_indirect.h"   /* zb_mlme_data_req_cmd_t, mac_pendingTx_t, mac_pendAddr_t */

/*
 * MLME primitive ids (tl_zb_mac.h) that sdk_zb_mac.h does not define.
 */
#define MAC_MLME_DISASSOCIATE_CNF       0x4a
#define MAC_MLME_DISASSOCIATE_IND       0x4b

/*
 * The MLME-ASSOCIATE.request as NWK hands it down, and the
 * MLME-ASSOCIATE.confirm sent back up; the confirm is cleared whole and then
 * given a status.
 */
#define MLME_ASSOCIATE_REQ_SIZE         25
#define MLME_ASSOCIATE_CNF_SIZE         22

/* MAC command payload lengths, command id included (IEEE 802.15.4, 7.3). */
#define MAC_ASSOC_REQ_PAYLOAD_LEN       2
#define MAC_ASSOC_RESP_PAYLOAD_LEN      4
#define MAC_DISASSOC_NOTIFY_PAYLOAD_LEN 2

/* Disassociation reasons (IEEE 802.15.4-2006, 7.3.3.2). */
#define MAC_DISASSOC_REASON_COORD_FORCED  1
#define MAC_DISASSOC_REASON_DEVICE_LEAVE  2

/*
 * The buffer the outstanding association request arrived in, zero when none
 * is outstanding. It is both the interlock against a second request and the
 * buffer the confirm is finally reported in.
 */
void *associationReqOrigBuffer;

/*
 * The transmit path has finished with a disassociation notification. The
 * status is written into the buffer that carried the request, and the same
 * buffer is posted to NWK as the MLME-DISASSOCIATE.confirm: one allocation
 * serves the request and its answer, so nothing is freed here.
 */
void tl_zbMacDisassociateNotifyCmdConfirm(void *pBuf, u8 status)
{
	((zb_mlme_disassociate_conf_t *)pBuf)->status = status;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_DISASSOCIATE_CNF, pBuf);
}

/*
 * The association response has arrived: cancel the indirect-data timer that
 * was waiting for it and return the MAC to its normal state. The argument
 * is not read; the one caller (mac_mlme.c) passes zero.
 */
void tl_zbMacAssociateRespReceived(u8 unusedZero)
{
	tl_zbMacIndirectDataTimerCancel();

	g_zbMacCtx.status = ZB_MAC_STATE_NORMAL;
}

/*
 * A disassociation notification command has been received (the MAC command
 * table, mac.c): report it to NWK as an MLME-DISASSOCIATE.indication
 * carrying the sender's extended address and the reason byte from the
 * payload.
 *
 * The incoming receive indication and the outgoing MLME indication share
 * the buffer. pMhr is the parsed header, not the frame. The payload pointer
 * is taken before the address copy overwrites it, and the reason is read
 * after the copy, which is correct even when the payload lies in the same
 * buffer.
 */
void tl_zbMlmeCmdDisassociateNotifyRecvd(void *pBuf, tl_zb_mac_mhr_t *pMhr, u8 headerLength)
{
	tl_zb_mac_data_ind_t *pRx = pBuf;
	zb_mlme_disassociate_ind_t *pInd = pBuf;
	u8 *pRxFrame = pRx->msdu;

	memcpy(pInd->devAddress, pMhr->srcAddr.extAddr, 8);

	pInd->disassociateReason = pRxFrame[1];

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_DISASSOCIATE_IND, pBuf);
}

/*
 * The wait for an association response has run out (the indirect-data
 * timer armed by tl_zbReadyToPullParentForAssoRsp). arg is the saved request
 * buffer: report MLME-ASSOCIATE.confirm with NO_DATA in it, forget the
 * request, return the MAC to normal, switch the receiver off and clear the
 * timer handle. Returns -1 so that the timer does not repeat.
 *
 * A null argument returns zero, which keeps the timer running: with no
 * buffer to build the confirm in, nothing has been reported, and stopping
 * the timer would lose the association attempt silently.
 */
s32 tl_zbWaitForAssociationRespTimeout(void *arg)
{
	if (!arg) {
		return 0;
	}

	memset(arg, 0, MLME_ASSOCIATE_CNF_SIZE);

	((mac_associateCnf_t *)arg)->status = MAC_STA_NO_DATA;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_ASSOCIATE_CNF, arg);

	associationReqOrigBuffer = 0;

	g_zbMacCtx.status = ZB_MAC_STATE_NORMAL;

	tl_zbSwitchOffRx();

	g_zbMacCtx.indirectData.timer = 0;

	return -1;
}

/*
 * The association request command has been transmitted (or not); pBuf is the
 * raw transmit buffer and status the transmit status.
 *
 * A request that went out, or is pending, starts the clock: the coordinator
 * has macResponseWaitTime to prepare a response, and a timer is armed to go
 * and collect it then (tl_zbReadyToPullParentForAssoRsp). Anything else is
 * a failure to transmit at all, and the MLME-ASSOCIATE.confirm goes straight
 * up with the transmit status.
 *
 * The confirm is built in the saved request buffer, which every path in this
 * file reports through, and the saved pointer is then cleared; that is what
 * stops a later timeout reporting the same failure again.
 */
void tl_zbMacAssociateRequestStatusCheck(void *pBuf, u8 status)
{
	mac_associateCnf_t *pCnf;

	if (status == MAC_SUCCESS || status == MAC_STA_FRAME_PENDING) {
		/* macResponseWaitTime is in superframes, not milliseconds. */
		ev_timer_taskPost(tl_zbReadyToPullParentForAssoRsp, 0,
		                  g_zbInfo.macPib.respWaitTime
		                  	* ZB_MAC_BASE_SUPERFRAME_DURATION_US
		                  	/ US_PER_MS);
	} else {
		pCnf = associationReqOrigBuffer;

		memset(pCnf, 0, MLME_ASSOCIATE_CNF_SIZE);

		pCnf->status = status;

		tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_ASSOCIATE_CNF,
		                   associationReqOrigBuffer);

		associationReqOrigBuffer = 0;
	}
}

/*
 * MLME-DISASSOCIATE.request from NWK: leave the PAN by notifying the
 * coordinator.
 *
 * Every check asks the same question: is this request about the coordinator
 * this device is associated with? The PAN id has to match, and so does
 * whichever form of the coordinator's address the caller gave. A request
 * aimed at anyone else, or with an address mode that is neither short nor
 * extended, is refused with INVALID_PARAMETER rather than sent; otherwise a
 * caller working from stale state would have this device announce its
 * departure to a coordinator that is not listening.
 *
 * The confirm is written back over the request, and only sent here on
 * failure: a notification that went out is confirmed by the transmit path
 * (tl_zbMacDisassociateNotifyCmdConfirm).
 */
void tl_zbMacDisassociateRequestHandler(void *arg)
{
	zb_mlme_disassociate_req_t *pReq = arg;
	u8 status;

	status = MAC_STA_INVALID_PARAMETER;

	if (g_zbInfo.macPib.panId != pReq->devPanId) {
		goto REFUSED;
	}

	if (pReq->devAddr.addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		if (pReq->devAddr.addr.shortAddr
		   != g_zbInfo.macPib.coordShortAddress) {
			goto REFUSED;
		}
	} else if (pReq->devAddr.addrMode == ZB_ADDR_64BIT_DEV) {
		if (memcmp(pReq->devAddr.addr.extAddr,
		          g_zbInfo.macPib.coordExtAddress, EXT_ADDR_LEN)) {
			goto REFUSED;
		}
	} else {
		goto REFUSED;
	}

	status = tl_macMlmeDisassociateNotifyCmdSend(pReq, 0);

	if (!status) {
		return;
	}

REFUSED:
	((zb_mlme_disassociate_conf_t *)pReq)->status = status;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_DISASSOCIATE_CNF, pReq);
}

/*
 * macResponseWaitTime has elapsed: go and collect the association response.
 *
 * The coordinator does not push an association response; it holds it until
 * the joining device asks with a data request command (IEEE 802.15.4-2006,
 * 7.5.3.1). The data request is addressed to the coordinator, and its source
 * is this device's extended address, because it has no short address yet.
 *
 * The poll goes out in a copy of the saved request. The original has to
 * survive: it is the buffer the confirm will be built in, and the timer
 * armed at the end, tl_zbWaitForAssociationRespTimeout, is handed it for
 * that reason.
 *
 * With no buffer to copy into, the association fails at once with
 * RET_NO_FREE_BUFFER (sdk_zb_common.h) -- a stack status in a field that
 * otherwise carries 802.15.4 statuses -- and the saved buffer is cleared.
 *
 * Returns -1 in every case: this timer is one-shot. What follows is driven
 * by the indirect-data timer armed here.
 */
s32 tl_zbReadyToPullParentForAssoRsp(void *arg)
{
	mac_associateReq_t *pReq;
	mac_associateCnf_t *pCnf;
	zb_mlme_data_req_cmd_t addrInfo;

	if (!associationReqOrigBuffer) {
		return -1;
	}

	pReq = zb_buf_allocate();

	if (!pReq) {
		pCnf = associationReqOrigBuffer;

		memset(pCnf, 0, MLME_ASSOCIATE_CNF_SIZE);

		pCnf->status = RET_NO_FREE_BUFFER;

		tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_ASSOCIATE_CNF,
		                   associationReqOrigBuffer);

		associationReqOrigBuffer = 0;

		return -1;
	}

	memcpy(pReq, associationReqOrigBuffer, MLME_ASSOCIATE_REQ_SIZE);

	addrInfo.srcAddrMode = ZB_ADDR_64BIT_DEV;

	memcpy(addrInfo.srcAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

	addrInfo.dstAddrMode = pReq->coordAddrMode;

	memcpy(addrInfo.dstAddr, pReq->coordAddress, EXT_ADDR_LEN);

	addrInfo.cbType = 0;

	tl_zbMacMlmeDataRequestCmdSend(&addrInfo, pReq,
	                               MAC_TX_HANDLE_DATA_REQ_POLL);

	tl_zbMacIndirectDataTimerStart(tl_zbWaitForAssociationRespTimeout,
	                               associationReqOrigBuffer);

	return -1;
}

/*
 * Send a disassociation notification command for the request in arg.
 * Returns 0 if the frame was queued, CHANNEL_ACCESS_FAILURE if not.
 *
 * Who is told depends on who is leaving. A coordinator forcing a device out
 * addresses the notification to that device, whose extended address is in
 * the request. A device leaving of its own accord addresses its
 * coordinator, whose address comes from the PIB -- short or extended as the
 * request's address mode says.
 *
 * Both PAN ids are this device's own, and the frame control compresses
 * them. The source address is always extended: a device on its way out may
 * no longer have a valid short address. The payload is the command id and
 * the reason, which is read from the request, so the same byte decides the
 * addressing and goes on the air.
 *
 * `indirect' is not read; the one caller passes zero.
 */
u8 tl_macMlmeDisassociateNotifyCmdSend(void *arg, u8 indirect)
{
	zb_mlme_disassociate_req_t *pReq = arg;
	tl_zb_mac_mhr_t mhr;
	u8 *pFrame;
	u8 *pPayload;
	u8  len;
	u8  status;

	mhr.dstPanId = g_zbInfo.macPib.panId;
	mhr.srcPanId = g_zbInfo.macPib.panId;

	if (pReq->disassociateReason == MAC_DISASSOC_REASON_COORD_FORCED) {
		memcpy(mhr.dstAddr.extAddr, pReq->devAddr.addr.extAddr,
		       EXT_ADDR_LEN);
	} else if (pReq->disassociateReason == MAC_DISASSOC_REASON_DEVICE_LEAVE) {
		if (pReq->devAddr.addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
			mhr.dstAddr.shortAddr = g_zbInfo.macPib.coordShortAddress;
		} else {
			memcpy(mhr.dstAddr.extAddr, g_zbInfo.macPib.coordExtAddress,
			       EXT_ADDR_LEN);
		}
	}

	memcpy(mhr.srcAddr.extAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

	/*
	 * A MAC command frame, acknowledged, with the PAN id compressed because
	 * both addresses are in the same PAN, and an extended source address -- a
	 * device disassociating may no longer have a valid short one. The
	 * destination mode is the caller's.
	 */
	mhr.frameCtrl = (pReq->devAddr.addrMode << MAC_FCF_DST_ADDR_MODE_SHIFT)
	                | (ZB_ADDR_64BIT_DEV << MAC_FCF_SRC_ADDR_MODE_SHIFT)
	                | MAC_FCF_INTRA_PAN_BIT
	                | MAC_FCF_ACK_REQ_BIT
	                | MAC_FRAME_COMMAND;

	len = tl_zbMacHdrSize(mhr.frameCtrl) + MAC_DISASSOC_NOTIFY_PAYLOAD_LEN;

	pFrame = tl_bufInitalloc(pReq, len);

	/* The builder returns where the header ends: the command goes there. */
	pPayload = tl_zbMacHdrBuilder(pFrame, &mhr);

	((zb_buf_t *)pReq)->hdr.handle = MAC_TX_HANDLE_DISASSOCIATE;

	pPayload[0] = MAC_CMD_DISASSOCIATION_NOTIFICATION;
	pPayload[1] = pReq->disassociateReason;

	/* The transmit result becomes the return value: 0 on success. */
	status = tl_zbMacTx(pReq, pFrame, len, 1, 0);

	if (status) {
		status = MAC_STA_CHANNEL_ACCESS_FAILURE;
	}

	return status;
}

/*
 * tl_zb_mac.h's MLME-ASSOCIATE.response. Once the response frame is built,
 * the pending-transmission descriptor (mac_pendingTx_t, mac_indirect.h) is
 * written over its first five bytes.
 */
typedef struct {
	u16 shortAddress;           /* +0  */
	u8  deviceAddress[8];       /* +2  */
	u8  status;                 /* +10 */
} mac_associateResp_t;

/*
 * MLME-ASSOCIATE.response from NWK: answer a device that asked to
 * associate.
 *
 * The response is not transmitted here. A joining device is not listening
 * when the answer is ready -- it sent its request and polls later -- so the
 * frame is built and parked on the pending-data queue (indirect
 * transmission), which holds it until the device polls. That is why the
 * buffer ends up carrying a pointer and a length over its own first five
 * bytes: from here on it is a queued transmission.
 *
 * Both addresses are extended. The joining device has no short address
 * until this frame gives it one, and has nothing to resolve a short
 * coordinator address against yet. The payload is the command id, the
 * short address allocated and the association status (IEEE 802.15.4-2006,
 * 7.3.2).
 *
 * If g_zbNwkCtx.joined_pro is set the response is not sent at all and the
 * buffer is freed. nwk_join.c's tl_zbNwkParentChoose sets that flag when
 * this device joined a network of the plain Zigbee stack profile rather
 * than Zigbee PRO, and so associated as an end device: despite its name, it
 * means "not PRO", and here it stops the device answering association
 * requests.
 *
 * An MLME-COMM-STATUS.indication is sent only when parking fails. A frame
 * that was parked reports through the transmit path when the device
 * collects it (transmit handle MAC_TX_HANDLE_COMM_STATUS).
 */
void tl_zbMacAssociateResponseHandler(void *arg)
{
	mac_associateResp_t *pResp = arg;
	mac_pendingTx_t *pTx = arg;
	tl_zb_mac_mhr_t mhr;
	mac_pendAddr_t addr;
	u8 *pFrame;
	u8 *pPayload;
	u8  len;
	u8  status;

	if (g_zbNwkCtx.joined_pro) {
		zb_buf_free(pResp);

		return;
	}

	mhr.dstPanId = g_zbInfo.macPib.panId;
	mhr.srcPanId = g_zbInfo.macPib.panId;

	memcpy(mhr.dstAddr.extAddr, pResp->deviceAddress, EXT_ADDR_LEN);
	memcpy(mhr.srcAddr.extAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

	mhr.frameCtrl = (ZB_ADDR_64BIT_DEV << MAC_FCF_DST_ADDR_MODE_SHIFT)
	                | (ZB_ADDR_64BIT_DEV << MAC_FCF_SRC_ADDR_MODE_SHIFT)
	                | MAC_FCF_INTRA_PAN_BIT
	                | MAC_FCF_ACK_REQ_BIT
	                | MAC_FRAME_COMMAND;

	len = tl_zbMacHdrSize((ZB_ADDR_64BIT_DEV << MAC_FCF_DST_ADDR_MODE_SHIFT)
	                      | (ZB_ADDR_64BIT_DEV
	                         << MAC_FCF_SRC_ADDR_MODE_SHIFT)
	                      | MAC_FCF_INTRA_PAN_BIT
	                      | MAC_FCF_ACK_REQ_BIT
	                      | MAC_FRAME_COMMAND)
	      + MAC_ASSOC_RESP_PAYLOAD_LEN;

	pFrame = tl_bufInitalloc(pResp, len);

	pPayload = tl_zbMacHdrBuilder(pFrame, &mhr);

	*pPayload++ = MAC_CMD_ASSOCIATION_RESPONSE;

	memcpy(pPayload, pResp, sizeof(u16));

	pPayload[2] = pResp->status;

	addr.addrMode = ZB_ADDR_64BIT_DEV;

	memcpy(addr.extAddr, pResp->deviceAddress, EXT_ADDR_LEN);

	pTx->pData = pFrame;
	pTx->len = len;

	((zb_buf_t *)pResp)->hdr.handle = MAC_TX_HANDLE_COMM_STATUS;

	status = macDataPending(pResp, addr);

	if (status) {
		tl_zbMacCommStatusSend(pResp, status);
	}
}

/*
 * MLME-ASSOCIATE.request from NWK: ask a coordinator to let this device in.
 *
 * Two things must be free before the attempt is made, and both are refused
 * the same way, with TX_ACTIVE: the MAC's single raw transmit buffer must
 * not already be carrying something, and no other association may be
 * outstanding. The saved request buffer is the interlock for the second; it
 * is set here and cleared on every path that gives up.
 *
 * The radio is retuned first. The coordinator was found by scanning and may
 * be on another channel, so the request's channel is applied before
 * anything is built.
 *
 * The source PAN id is 0xffff, not this device's: the sender has no PAN yet
 * (IEEE 802.15.4-2006, 7.3.1). That is also why the frame control does not
 * compress the PAN ids as the other commands do -- the two ids differ, so
 * both go on the air.
 *
 * The frame is built in the MAC's raw transmit buffer, not in the request.
 * The request is kept whole because it is the buffer the confirm will be
 * reported in, here on failure or later from the response.
 */
void tl_zbMacAssociateRequestHandler(void *arg)
{
	mac_associateReq_t *pReq = arg;
	mac_associateCnf_t *pCnf = arg;
	tl_zb_mac_mhr_t mhr;
	zb_buf_t *pTxBuf;
	u8 *pFrame;
	u8 *pPayload;
	u8  len;

	pTxBuf = (zb_buf_t *)g_zbMacCtx.txRawDataBuf;

	if (!pTxBuf->hdr.active && !associationReqOrigBuffer) {
		pTxBuf->hdr.active = 1;

		associationReqOrigBuffer = pReq;

		g_zbMacCtx.curChannel = pReq->logicalChannel;

		rf_setChannel(pReq->logicalChannel);

		mhr.dstPanId = pReq->coordPanId;
		mhr.srcPanId = MAC_PAN_ID_BROADCAST;

		memcpy(mhr.dstAddr.extAddr, pReq->coordAddress, EXT_ADDR_LEN);
		memcpy(mhr.srcAddr.extAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

		mhr.frameCtrl =
			(pReq->coordAddrMode << MAC_FCF_DST_ADDR_MODE_SHIFT)
			| (ZB_ADDR_64BIT_DEV << MAC_FCF_SRC_ADDR_MODE_SHIFT)
			| MAC_FCF_ACK_REQ_BIT
			| MAC_FRAME_COMMAND;

		len = tl_zbMacHdrSize(mhr.frameCtrl) + MAC_ASSOC_REQ_PAYLOAD_LEN;

		pFrame = tl_bufInitalloc(pTxBuf, len);

		pTxBuf->hdr.handle = MAC_TX_HANDLE_ASSOCIATE_REQ;

		pPayload = tl_zbMacHdrBuilder(pFrame, &mhr);

		pPayload[0] = MAC_CMD_ASSOCIATION_REQUEST;
		pPayload[1] = pReq->capability;

		if (!tl_zbMacTx(pTxBuf, pFrame, len, 1, 0)) {
			return;
		}
	}

	memset(pCnf, 0, MLME_ASSOCIATE_CNF_SIZE);

	pCnf->status = MAC_STA_TX_ACTIVE;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_ASSOCIATE_CNF, pCnf);

	associationReqOrigBuffer = 0;
}
