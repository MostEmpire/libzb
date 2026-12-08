/*
 * mac_cr_coordinator.c -- the coordinator and router side of the MAC.
 *
 * What a device that runs a PAN, or routes in one, sends on its own
 * account (IEEE 802.15.4-2006, 7.5.2 and 7.5.2.1.4):
 *
 *   * beacons, in answer to a beacon request. The beacon is built in the
 *     MAC's raw transmit buffer and sent after a random delay of 1 to
 *     128 ms, and a failed send is retried while tries remain;
 *   * coordinator realignment commands, either broadcast to the whole PAN
 *     (from an MLME-START.request that changes the PAN's parameters) or sent
 *     to one orphaned device in answer to its orphan notification (from an
 *     MLME-ORPHAN.response), and the comm-status report of the latter.
 *
 * Interface: mac_cr_coordinator.h.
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
#include "sdk_drv_hw.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "mac_primitives.h"
#include "zb_buffer_model.h"
#include "mac_data_primitives.h"
#include "mac_dispatch.h"
#include "zb_mac_ctx.h"
#include "nwk_formation.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "mac_tx.h"
#include "zb_info.h"
#include "zb_storage.h"
#include "mac_indirect.h"
#include "mac_common.h"
#include "mac_cr_coordinator.h"
#include "mac_trx.h"
#include "zb_task_queue.h"

/*
 * The coordinator realignment frame (IEEE 802.15.4-2006, 7.3.8). Sent to one
 * orphan: a command frame, both addresses extended and acknowledged; the
 * orphan has no short address to be reached by -- that is what it is being
 * told -- and the two PAN ids differ, so they are not compressed. Broadcast
 * to the whole PAN: destination short (0xffff) and not acknowledged, since
 * nothing can acknowledge a broadcast.
 */
#define MAC_COORD_REALIGN_PAYLOAD_LEN   9
#define MAC_FCF_REALIGN_TO_ORPHAN       0xcc23
#define MAC_FCF_REALIGN_BROADCAST       0xc803

/*
 * The beacon frame (IEEE 802.15.4-2006, 7.2.2.1): frame type zero, so
 * nothing is ORed into the low bits. The source address mode goes to the top
 * and the caller's flags four bits up, where frame pending, acknowledgement
 * request and PAN id compression live.
 */
#define MAC_FCF_FLAGS_SHIFT             4

/*
 * The superframe specification's second byte: the final CAP slot is 15 --
 * this coordinator runs no GTS, so the whole contention period is available
 * -- with battery life extension at bit 4 and the association permit at
 * bit 7. After the two bytes of superframe specification come one byte of
 * GTS specification and one of pending-address specification, both zero.
 */
#define MAC_SUPERFRAME_FINAL_CAP_SLOT   15
#define MAC_SUPERFRAME_BLE_SHIFT        4
#define MAC_SUPERFRAME_ASSOC_PERMIT_SHIFT 7
#define MAC_SUPERFRAME_SPEC_LEN         2
#define MAC_BEACON_GTS_PENDING_LEN      2

/*
 * The beacon is delayed by 1 to 128 ms so that coordinators answering the
 * same beacon request do not all transmit together.
 */
#define MAC_BEACON_JITTER_MASK          127

/*
 * A beacon has been transmitted (mac.c's transmit-confirm routing). Note
 * which way round the test is: nothing happens when the beacon succeeded. A
 * non-zero status means the send failed, and only then, and only while
 * beaconTriesNum says tries remain, is the beacon built and sent again.
 */
void tl_zbMacMlmeBeaconSendConfirm(void *pBuf, u8 status)
{
	if (status) {
		if (g_zbMacCtx.beaconTriesNum) {
			tl_zbMacBeaconRequestCb(0);
		}
	}
}

/*
 * Send the frame tl_zbMacMlmeBeaconCmdSend parked in the raw transmit buffer:
 * the timer callback behind the beacon's random delay. The first five bytes
 * of the buffer are the mac_pendingTx_t (mac_indirect.h) that says where the
 * frame is and how long. Returns -1 if the frame was queued, so that the
 * timer does not repeat, and 0 if the transmit queue refused it, so that the
 * timer tries again after the same delay.
 */
s32 tl_zbMacPacketDelaySend(void)
{
	zb_buf_t *pBuf = (zb_buf_t *)g_zbMacCtx.txRawDataBuf;
	mac_pendingTx_t *pTx = (mac_pendingTx_t *)pBuf->buf;

	pBuf->hdr.handle = MAC_TX_HANDLE_BEACON;

	if (tl_zbMacTx(pBuf, pTx->pData, pTx->len, 0, 0) == 0) {
		return -1;
	}
	return 0;
}

/*
 * The coordinator realignment answering an orphan has been transmitted (or
 * refused): tell NWK how it went with an MLME-COMM-STATUS.indication.
 *
 * The buffer arrives holding the MLME-ORPHAN.response and leaves holding the
 * indication, and the two overlap -- the orphan's IEEE address is at +0 going
 * in and at +2 coming out -- so the eleven bytes are copied to the stack
 * before anything is written.
 *
 * A failed transmission is not reported, only freed: the orphan will time
 * out and scan again, which is the recovery the protocol already provides.
 *
 * The orphan is named by its extended address, all it gave; this device by
 * the short address the orphan was given. panId is left holding the first
 * two bytes of the orphan's IEEE address: nothing writes +0. Telink's SDK
 * comment on the indication says it is "currently used after
 * MLME-ASSOCIATE.response only", so this path fills in only what NWK reads.
 */
void tl_zbMacOrphanResponseStatusCheck(void *pBuf, u8 status)
{
	mac_mlme_orphan_resp_t resp = *(mac_mlme_orphan_resp_t *)pBuf;
	zb_mlme_comm_status_ind_t *pInd = pBuf;

	if (status == 0) {
		pInd->status = status;

		memcpy(pInd->srcAddr.addr.extAddr, resp.orphanAddr,
		       sizeof(resp.orphanAddr));
		pInd->srcAddr.addrMode = ZB_ADDR_64BIT_DEV;

		memcpy(pInd->dstAddr.addr.extAddr, &resp.shortAddr,
		       sizeof(resp.shortAddr));
		pInd->dstAddr.addrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;

		tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_COMM_STATUS_IND, pInd);
	} else {
		zb_buf_free(pBuf);
	}
}

/*
 * MLME-ORPHAN.response from NWK: answer a device that lost its parent and
 * sent an orphan notification.
 *
 * The answer is a coordinator realignment command, sent to the orphan alone:
 * the PAN id, the channel and the short address NWK is holding for it. The
 * response says only which device and what address; the rest comes from
 * what this device currently is.
 *
 * The response is copied out first. The realignment request
 * (zb_mac_mlme_start_req_t) is written over the same buffer, and its PAN id
 * lands on bytes the response still needs. If the frame cannot be queued,
 * the failure goes through tl_zbMacOrphanResponseStatusCheck, which frees
 * the buffer.
 */
void tl_zbMacOrphanResponseHandler(void *arg)
{
	mac_mlme_orphan_resp_t resp = {0};
	zb_mac_mlme_start_req_t *pRealign = arg;

	memcpy(&resp, arg, sizeof(mac_mlme_orphan_resp_t));

	pRealign->panId = g_zbInfo.macPib.panId;
	pRealign->logicalChannel = g_zbMacCtx.curChannel;
	pRealign->channelPage = 0;

	((zb_buf_t *)arg)->hdr.handle = MAC_TX_HANDLE_ORPHAN_RESP;

	if (tl_zbMacMlmeCoordRealignmentCmdSend(0, resp.orphanAddr,
	                                       resp.shortAddr, arg)) {
		tl_zbMacOrphanResponseStatusCheck(arg, MAC_STA_TRANSACTION_OVERFLOW);
	}
}

/*
 * The coordinator realignment payload, nine bytes on the air. The two
 * halfword fields at +1 and +3 sit on odd offsets and are copied rather
 * than assigned.
 */
typedef struct {
	u8  cmdId;                  /* +0 */
	u16 panId;                  /* +1 */
	u16 coordShortAddr;         /* +3 */
	u8  logicalChannel;         /* +5 */
	u16 shortAddr;              /* +6 */
	u8  channelPage;            /* +8 */
} mac_coordRealignPayload_t;    /* 9 */

/*
 * Send a coordinator realignment command: to the whole PAN if `broadcast' is
 * non-zero, otherwise to the orphan at pOrphanAddr, giving it shortAddr. arg
 * is the zb_mac_mlme_start_req_t that supplies the PAN id, channel and page;
 * the frame is built in it. Returns the transmit result, 0 if queued.
 *
 * One command, two frames. A realignment to a single orphan answers its
 * orphan notification: it is addressed by extended address, carries the
 * short address being assigned and asks for an acknowledgement. A broadcast
 * announces a change to everybody: it goes to 0xffff, carries 0xffff where
 * the assigned address would be, and asks for no acknowledgement.
 *
 * The destination PAN id is 0xffff in both cases: an orphan does not know
 * what PAN it is in, which is why it is asking. The source PAN id is this
 * device's, and is what the receiver learns from.
 *
 * The payload is assembled in a local and copied in after the header is
 * built. Both arms are written out in full.
 */
u8 tl_zbMacMlmeCoordRealignmentCmdSend(u8 broadcast, u8 *pOrphanAddr,
                                       u16 shortAddr, void *arg)
{
	zb_mac_mlme_start_req_t *pReq = arg;
	tl_zb_mac_mhr_t mhr;
	mac_coordRealignPayload_t payload;
	u8 *pFrame;
	u8 *pPayload;
	u8  len;
	u8  txOption;
	u16 bcastAddr = MAC_SHORT_ADDR_BROADCAST;

	memset(&mhr, 0, sizeof(tl_zb_mac_mhr_t));

	mhr.dstPanId = MAC_PAN_ID_BROADCAST;
	mhr.srcPanId = g_zbInfo.macPib.panId;
	memcpy(&mhr.dstAddr.shortAddr, &bcastAddr, sizeof(u16));

	memcpy(mhr.srcAddr.extAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

	if (broadcast) {
		mhr.frameCtrl = MAC_FCF_REALIGN_BROADCAST;

		len = tl_zbMacHdrSize(mhr.frameCtrl)
		      + MAC_COORD_REALIGN_PAYLOAD_LEN;

		payload.cmdId = MAC_CMD_COORDINATOR_REALIGNMENT;

		memcpy(&payload.panId, &pReq->panId, sizeof(u16));
		memcpy(&payload.coordShortAddr, &g_zbInfo.macPib.shortAddress,
		       sizeof(u16));

		payload.logicalChannel = pReq->logicalChannel;
		payload.shortAddr = MAC_SHORT_ADDR_BROADCAST;

		txOption = 0;
	} else {
		memcpy(mhr.dstAddr.extAddr, pOrphanAddr, EXT_ADDR_LEN);

		mhr.frameCtrl = MAC_FCF_REALIGN_TO_ORPHAN;

		len = tl_zbMacHdrSize(mhr.frameCtrl)
		      + MAC_COORD_REALIGN_PAYLOAD_LEN;

		payload.cmdId = MAC_CMD_COORDINATOR_REALIGNMENT;

		memcpy(&payload.panId, &pReq->panId, sizeof(u16));
		memcpy(&payload.coordShortAddr, &g_zbInfo.macPib.shortAddress,
		       sizeof(u16));

		payload.logicalChannel = pReq->logicalChannel;
		memcpy(&payload.shortAddr, &shortAddr, sizeof(u16));

		txOption = 1;
	}

	payload.channelPage = pReq->channelPage;

	pFrame = tl_bufInitalloc(pReq, len);

	pPayload = tl_zbMacHdrBuilder(pFrame, &mhr);

	memcpy(pPayload, &payload, MAC_COORD_REALIGN_PAYLOAD_LEN);

	/*
	 * A refusal by the transmit queue is passed back: the start-request
	 * caller confirms the failure, and the orphan-response caller reports it
	 * and frees the buffer.
	 */
	return tl_zbMacTx(pReq, pFrame, len, txOption, 0);
}

/*
 * What tl_zbMacBeaconRequestCb hands the beacon builder. No SDK header
 * declares a type for it. Eight bytes; the superframe order is a u16 on an
 * odd offset. The builder reads +0 and +2..+6; +1 is set to zero by the one
 * producer and never read, and +7 is neither written nor read.
 */
typedef struct {
	u8  srcAddrMode;            /* +0 */
	u8  unused1;                /* +1, zeroed by the producer, never read */
	u8  frameCtrlFlags;         /* +2, shifted into the frame control */
	u8  battLifeExt;            /* +3 */
	u8  beaconOrder;            /* +4 */
	u16 superframeOrder;        /* +5 */
	u8  unused7;                /* +7, never written or read */
} zb_mac_mlme_beacon_req_t;     /* 8 */

/*
 * Build a beacon in the MAC's raw transmit buffer and post its send behind a
 * random 1 to 128 ms delay. Always returns 0.
 *
 * A beacon carries no command byte: everything it says is in the header,
 * the superframe specification, and NWK's beacon payload copied in whole
 * (the Zigbee beacon payload, refreshed by the caller).
 *
 * The source address is short or extended as the caller asks. If the raw
 * transmit buffer is already carrying something the beacon is dropped --
 * the requester will hear other beacons, or ask again. The frame is zeroed
 * after allocation, which leaves the GTS and pending-address fields empty:
 * this device offers neither.
 *
 * The send is delayed because several coordinators can hear one beacon
 * request and would otherwise answer together. The random number is
 * narrowed to u16 before it is masked; the mask keeps fewer bits, so the
 * value is the same.
 */
u8 tl_zbMacMlmeBeaconCmdSend(zb_mac_mlme_beacon_req_t *pReq)
{
	tl_zb_mac_mhr_t mhr;
	zb_buf_t *pTxBuf;
	u8 *pFrame;
	u8 *pPayload;
	u8  len;
	u8  beaconPayloadLen;

	memset(&mhr, 0, sizeof(tl_zb_mac_mhr_t));

	mhr.srcPanId = g_zbInfo.macPib.panId;

	if (pReq->srcAddrMode == ZB_ADDR_64BIT_DEV) {
		memcpy(mhr.srcAddr.extAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);
	} else {
		memcpy(&mhr.srcAddr.shortAddr, &g_zbInfo.macPib.shortAddress,
		       sizeof(u16));
	}

	mhr.frameCtrl = (pReq->frameCtrlFlags << MAC_FCF_FLAGS_SHIFT)
	                | (pReq->srcAddrMode << MAC_FCF_SRC_ADDR_MODE_SHIFT);

	len = tl_zbMacHdrSize(mhr.frameCtrl);

	/* The payload length is read before the buffer is looked at. */
	beaconPayloadLen = g_zbInfo.macPib.beaconPayloadLen;

	pTxBuf = (zb_buf_t *)g_zbMacCtx.txRawDataBuf;

	if (pTxBuf->hdr.active) {
		return 0;
	}

	len += beaconPayloadLen + MAC_SUPERFRAME_SPEC_LEN
	       + MAC_BEACON_GTS_PENDING_LEN;

	pTxBuf->hdr.active = 1;

	pFrame = tl_bufInitalloc(pTxBuf, len);

	((mac_pendingTx_t *)pTxBuf->buf)->pData = pFrame;
	((mac_pendingTx_t *)pTxBuf->buf)->len = len;

	memset(pFrame, 0, len);

	pPayload = tl_zbMacHdrBuilder(pFrame, &mhr);

	pPayload[0] = (pReq->beaconOrder & 0x0f)
	              | (pReq->superframeOrder << 4);

	pPayload[1] = MAC_SUPERFRAME_FINAL_CAP_SLOT
	              | ((pReq->battLifeExt & 1) << MAC_SUPERFRAME_BLE_SHIFT)
	              | (g_zbInfo.macPib.associationPermit
	                 << MAC_SUPERFRAME_ASSOC_PERMIT_SHIFT);

	memcpy(&pPayload[MAC_SUPERFRAME_SPEC_LEN + MAC_BEACON_GTS_PENDING_LEN],
	       &g_zbInfo.macPib.beaconPayload, g_zbInfo.macPib.beaconPayloadLen);

	ev_timer_taskPost(tl_zbMacPacketDelaySend, 0,
	                  ((u16)drv_u32Rand() & MAC_BEACON_JITTER_MASK) + 1);

	return 0;
}

/*
 * A beacon request has been received (or a failed beacon is being retried):
 * answer with a beacon, or do not.
 *
 * Two reasons not to answer, both about having nothing to say: a device that
 * is not a router or coordinator has no network to advertise, and one whose
 * beacon payload is empty has nothing to put in the frame.
 *
 * The beacon payload is refreshed first. What it carries -- depth, router
 * and end-device capacity -- changes as devices join and leave, and the
 * beacon is its only reader. The source address mode is short: a device
 * answering a beacon request has one.
 *
 * `arg' is not read; tl_zbMacMlmeBeaconSendConfirm retries by calling this
 * with null. beaconTriesNum is decremented after every attempt that gets as
 * far as building, whether or not the raw transmit buffer was free.
 */
void tl_zbMacBeaconRequestCb(void *arg)
{
	zb_mac_mlme_beacon_req_t req;

	if (!g_zbInfo.nwkNib.capabilityInfo.devType) {
		return;
	}

	if (!g_zbInfo.macPib.beaconPayloadLen) {
		return;
	}

	tl_zbNwkBeaconPayloadUpdate();

	req.srcAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
	req.unused1 = 0;

	req.beaconOrder = g_zbInfo.macPib.beaconOrder;
	req.superframeOrder = g_zbInfo.macPib.superframeOrder;
	req.battLifeExt = g_zbInfo.macPib.battLifeExt;

	req.frameCtrlFlags = 0;

	tl_zbMacMlmeBeaconCmdSend(&req);

	g_zbMacCtx.beaconTriesNum--;
}
