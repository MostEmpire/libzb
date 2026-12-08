/*
 * mac_mlme.c -- MLME requests from NWK and MAC commands received.
 *
 * The MLME side of the MAC (IEEE 802.15.4-2006, 7.1 and 7.3): the reset,
 * start and poll requests NWK hands down, the comm-status and start
 * confirms, and the handlers of received MAC command frames -- association
 * request and response, beacon request, data request, orphan notification
 * and coordinator realignment -- reached through tl_zbPhyMlmeIndicate and
 * the command table in mac.c. Each turns the buffer that carried the frame
 * into the primitive it reports to NWK.
 *
 * Interface: mac_mlme.h; the handlers named in the dispatch tables are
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
#include "sdk_string.h"
#include "mac_primitives.h"
#include "zb_buffer_model.h"
#include "mac_data_primitives.h"
#include "mac_dispatch.h"
#include "mac_receive.h"
#include "zb_mac_ctx.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "mac_tx.h"

extern tl_zb_mac_ctx_t g_zbMacCtx __attribute__((aligned(4)));	/* this unit's word-aligned view */
#include "zb_info.h"
#include "nwk_ctx.h"
#include "rf_phy_api.h"
#include "mac.h"
#include "mac_associate.h"
#include "mac_common.h"
#include "mac_cr_coordinator.h"
#include "mac_indirect_data.h"
#include "mac_mlme.h"
#include "zb_task_queue.h"
#include "mac_scan.h"
#include "mac_state_data.h"
#include "sdk_mac_phy.h"
#include "mac_indirect.h"            /* mac_mlme_poll_req_t, zb_mlme_data_req_cmd_t */

extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));	/* this unit's word-aligned view */

/* The source address mode, as bits 6..7 of the frame control's high byte. */
#define MAC_FCF_SRC_ADDRMODE_SHIFT  6

/*
 * Offset of the source address in a parsed MAC header (tl_zb_mac_mhr_t):
 * where the orphan and association handlers find the sender's extended
 * address.
 */
#define MAC_ORPHAN_SRC_ADDR_OFF     18
#define MAC_ASSOC_SRC_ADDR_OFF      18

/*
 * The link cost of a beacon request's LQI at which it is ignored: the cost
 * ladder of tl_zbMlmeCmdBeaconReqRecvd is the one the link status and route
 * discovery paths use, and 7 (LQI 45 or below) means a requester too far
 * off to become a child.
 */
#define MAC_BEACON_REQ_COST_UNUSABLE    7

/*
 * The beacon tries an answered beacon request gets (beaconTriesNum): the
 * beacon is queued, and a failed send is retried while tries remain.
 */
#define MAC_BEACON_PENDING              3

/*
 * The association response payload: the command id, the short address the
 * coordinator assigned (+1) and the association status (+3).
 */
#define MAC_ASSOC_RESP_SHORT_ADDR_OFF   1
#define MAC_ASSOC_RESP_STATUS_OFF       3

/*
 * The coordinator realignment payload (IEEE 802.15.4-2006, 7.3.8): command
 * id, PAN id, coordinator short address, logical channel, short address.
 */
#define MAC_REALIGN_PANID_OFF           1
#define MAC_REALIGN_COORD_ADDR_OFF      3
#define MAC_REALIGN_CHANNEL_OFF         5
#define MAC_REALIGN_SHORT_ADDR_OFF      6

/* MLME-RESET.confirm. */
typedef struct {
	u8 status;                  /* +0 */
} mac_resetCnf_t;

/*
 * MLME-RESET.request: the request buffer becomes the MLME-RESET.confirm,
 * status SUCCESS, posted back to NWK. The status is unconditional; the reset
 * itself (tl_zbMacReset) is done by the caller.
 */
void tl_zbMacResetRequestHandler(void *pBuf)
{
	((mac_resetCnf_t *)pBuf)->status = 0;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_RESET_CNF, pBuf);
}

/*
 * An orphan notification command was received: a device that has lost its
 * parent is asking which coordinator it belongs to (IEEE 802.15.4-2006,
 * 7.5.2.1.4). It can only be recognised by its extended address -- a short
 * address is exactly what it may no longer legitimately hold -- so the
 * frame's source address mode must be extended; otherwise the buffer is
 * freed. The eight address bytes are copied to the front of the buffer, which
 * is posted to NWK as the MLME-ORPHAN.indication.
 */
void tl_zbMlmeCmdOrphanNotifyRecvd(void *pBuf, tl_zb_mac_mhr_t *pMhr, u8 headerLength)
{
	u8 *pFrame = (u8 *)pMhr;
	if ((pFrame[1] >> MAC_FCF_SRC_ADDRMODE_SHIFT) != ZB_ADDR_64BIT_DEV) {
		zb_buf_free(pBuf);

		return;
	}

	memcpy(pBuf, pFrame + MAC_ORPHAN_SRC_ADDR_OFF, 8);

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_ORPHAN_IND, pBuf);
}

/*
 * What a comm-status report arrives holding: a pointer to the frame it is
 * about. The pointer sits in a packed structure, so it is read a byte at a
 * time.
 */
typedef struct {
	u8 *pFrame;                 /* +0 */
} zb_mac_commStatusReq_t;

/*
 * Report the outcome of a frame this device sent in answer to another
 * device (an association response) as an MLME-COMM-STATUS.indication.
 * Returns 0.
 *
 * The buffer arrives holding a pointer to the frame and leaves holding the
 * indication, so the pointer is used before anything is written. panId is
 * not assigned and keeps the low two bytes of that pointer.
 *
 * Both addresses come from the frame's own header, parsed again here, each
 * with its own mode: a comm status names the two ends the way the frame
 * did.
 */
u8 tl_zbMacCommStatusSend(void *arg, u8 status)
{
	zb_mac_commStatusReq_t *pReq = arg;
	zb_mlme_comm_status_ind_t *pInd = arg;
	tl_zb_mac_mhr_t mhr;

	tl_zbMacHdrParse(&mhr, pReq->pFrame);

	pInd->status = status;

	memcpy(pInd->srcAddr.addr.extAddr, mhr.srcAddr.extAddr, 8);
	pInd->srcAddr.addrMode = mhr.srcAddrMode;

	memcpy(pInd->dstAddr.addr.extAddr, mhr.dstAddr.extAddr, 8);
	pInd->dstAddr.addrMode = mhr.dstAddrMode;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_COMM_STATUS_IND, pInd);

	return 0;
}

/*
 * A beacon request command was received: answer with a beacon if the
 * requester is near enough and this device has a network to advertise.
 *
 * The request's LQI is turned into a link cost with the stack's usual
 * ladder (above 118: 1, 94: 2, 69: 3, 45: 5, else 7); a cost of 7 means the
 * requester is too far off to become a child, and answering would only add
 * traffic. Otherwise the beacon is sent if this device is joined and
 * g_zbNwkCtx.joined_pro is clear -- that flag is set when the device joined
 * a network of another stack profile as an end device (see
 * tl_zbNwkParentChoose).
 *
 * The buffer is freed on every path: the beacon is built in the MAC's raw
 * transmit buffer.
 */
void tl_zbMlmeCmdBeaconReqRecvd(void *arg, tl_zb_mac_mhr_t *pMhr, u8 headerLength)
{
	tl_zb_mac_data_ind_t *pBuf = arg;
	u8 cost;

	if (pBuf->lqi > 118) {
		cost = 1;
	} else if (pBuf->lqi > 94) {
		cost = 2;
	} else if (pBuf->lqi > 69) {
		cost = 3;
	} else if (pBuf->lqi > 45) {
		cost = 5;
	} else {
		cost = MAC_BEACON_REQ_COST_UNUSABLE;
	}

	if (cost != MAC_BEACON_REQ_COST_UNUSABLE) {
		if (likely(g_zbNwkCtx.joined && !g_zbNwkCtx.joined_pro)) {
			g_zbMacCtx.beaconTriesNum = MAC_BEACON_PENDING;

			tl_zbMacBeaconRequestCb(pBuf);
		}
	}

	zb_buf_free(pBuf);
}

/* MLME-START.confirm. */
typedef struct {
	u8 status;                  /* +0 */
} zb_mac_mlme_start_cnf_t;

/*
 * Confirm an MLME-START.request with `status' (from the request handler, or
 * from the transmit confirm of the broadcast realignment). The request
 * buffer becomes the MLME-START.confirm.
 *
 * On success the PIB takes on what the request asked for: beacon order,
 * superframe order, PAN id, channel page and channel. The superframe order
 * means something only in a beacon-enabled PAN, so a beacon order of 15 (no
 * beacons) forces the superframe order to 15 too, whatever the request
 * said. The radio is then retuned and put back into receive, after the PIB
 * is written.
 */
void tl_zbMacStartReqConfirm(void *arg, u8 status)
{
	zb_mac_mlme_start_req_t *pReq = arg;
	zb_mac_mlme_start_cnf_t *pCnf = arg;

	if (status == MAC_SUCCESS) {
		u8 beaconOrder = pReq->beaconOrder;

		g_zbInfo.macPib.beaconOrder = beaconOrder;

		if (beaconOrder == ZB_TURN_OFF_ORDER) {
			g_zbInfo.macPib.superframeOrder = beaconOrder;
		} else {
			g_zbInfo.macPib.superframeOrder = pReq->superframeOrder;
		}

		g_zbInfo.macPib.panId      = pReq->panId;
		g_zbInfo.macPib.phyPageCur = pReq->channelPage;

		{
			u8 logicalChannel = pReq->logicalChannel;

			g_zbInfo.macPib.phyChannelCur = logicalChannel;

			tl_zbMacChannelSet(logicalChannel);
		}

		rf_setTrxState(RF_STATE_RX);
	}

	pCnf->status = status;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_START_CNF, pCnf);
}

/*
 * MLME-START.request: start (or reconfigure) the PAN this device runs.
 *
 * The parameter check is the standard's (IEEE 802.15.4-2006, 7.1.14.1): a
 * beacon order above 15 is not a legal encoding, and the superframe order
 * must not exceed the beacon order -- except at 15, "no superframe", which is
 * legal beside any beacon order. Anything else is INVALID_PARAMETER.
 * Starting also needs a short address (anything but 0xffff), because the
 * beacons and realignment this device is about to send come from it; without
 * one the answer is NO_SHORT_ADDRESS.
 *
 * Whatever the parameters said, a device with g_zbNwkCtx.joined_pro set
 * (joined a network of another stack profile as an end device) refuses with
 * INVALID_PARAMETER.
 *
 * A start that asks for no coordinator realignment is confirmed at once.
 * One that does sends the broadcast realignment (transmit handle
 * MAC_TX_HANDLE_COORD_REALIGN) and is confirmed from its transmit confirm --
 * or here, with CHANNEL_ACCESS_FAILURE, if the frame could not be queued.
 */
void tl_zbMacStartRequestHandler(void *arg)
{
	zb_mac_mlme_start_req_t *pReq = arg;
	u8 status;

	if (pReq->beaconOrder > ZB_TURN_OFF_ORDER
	   || (pReq->superframeOrder > pReq->beaconOrder
	       && pReq->superframeOrder != ZB_TURN_OFF_ORDER)) {
		status = MAC_STA_INVALID_PARAMETER;
	} else {
		status = MAC_SUCCESS;

		if (g_zbInfo.macPib.shortAddress == MAC_SHORT_ADDR_NONE) {
			status = MAC_STA_NO_SHORT_ADDRESS;
		}
	}

	if (g_zbNwkCtx.joined_pro) {
		status = MAC_STA_INVALID_PARAMETER;
	}

	if (status == MAC_SUCCESS) {
		if (pReq->coordRealignment) {
			((zb_buf_t *)arg)->hdr.handle = MAC_TX_HANDLE_COORD_REALIGN;

			if (tl_zbMacMlmeCoordRealignmentCmdSend(1, (u8 *)0, 0, pReq)) {
				tl_zbMacStartReqConfirm(pReq, MAC_STA_CHANNEL_ACCESS_FAILURE);
			}
		} else {
			tl_zbMacStartReqConfirm(pReq, MAC_SUCCESS);
		}
	} else {
		tl_zbMacStartReqConfirm(pReq, status);
	}
}

/* tl_zb_mac.h's MLME-ASSOCIATE.indication: what the buffer becomes. */
typedef struct {
	u8 devAddress[8];           /* +0  */
	u8 capbilityInfo;           /* +8  */
	u8 lqi;                     /* +9  */
	u8 sec[11];                 /* +10 */
} zb_mlme_associate_ind_t;     /* 21 */

/*
 * An association request command was received: turn it into the
 * MLME-ASSOCIATE.indication NWK expects, after giving the application a
 * chance to refuse it.
 *
 * The buffer is both source and destination. The payload pointer is read
 * first, since the address copy lands on it; the link quality lies beyond
 * what the copy touches; and the capability information is the payload's
 * second byte, after the command id.
 *
 * An application that registered macAssociationReqRcvCb sees every
 * association request first: a non-zero return lets it through to NWK, and
 * zero drops it here. That is how a product can enforce a joining policy
 * below the stack. With no hook registered the request goes up.
 */
void tl_zbMlmeCmdAssociateReqRecvd(void *pBuf, tl_zb_mac_mhr_t *pMhr, u8 headerLength)
{
	u8 *pFrame = (u8 *)pMhr;
	tl_zb_mac_data_ind_t *pRxFrame = pBuf;
	u8 *pMsdu = pRxFrame->msdu;

	memcpy(pBuf, pFrame + MAC_ASSOC_SRC_ADDR_OFF, 8);

	((zb_mlme_associate_ind_t *)pBuf)->lqi = pRxFrame->lqi;
	((zb_mlme_associate_ind_t *)pBuf)->capbilityInfo = pMsdu[1];

	if (macAppIndCb && macAppIndCb->macAssociationReqRcvCb
	   && !macAppIndCb->macAssociationReqRcvCb(pBuf)) {
		zb_buf_free(pBuf);

		return;
	}

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_ASSOCIATE_IND, pBuf);
}

/*
 * A data request command was received: a child polling for data held for
 * it. Forwarded to the indirect-data layer (tl_zbMacMlmeDataRequestCb),
 * where the pending queue lives; this wrapper gives it the command
 * handler's signature for the command table.
 */
void tl_zbMlmeCmdDataReqRecvd(void *arg, tl_zb_mac_mhr_t *pMhr, u8 headerLength)
{
	tl_zbMacMlmeDataRequestCb(arg);
}

/*
 * MLME-POLL.request: ask the coordinator whether anything is waiting, by
 * sending it a data request command.
 *
 * Each end of the frame is chosen independently. The source is this
 * device's short address if it has one and its extended address if not:
 * 0xfffe means "use the extended address" and 0xffff "none", and neither is
 * an address a device may send from. The destination is whatever NWK asked
 * for, in the mode it asked for. The transmit handle MAC_TX_HANDLE_DATA_REQ
 * marks the poll as NWK's, owed an MLME-POLL.confirm.
 */
void tl_zbMacPollRequestHandler(void *arg)
{
	mac_mlme_poll_req_t *pReq = arg;
	zb_mlme_data_req_cmd_t addrInfo;

	if (likely(g_zbInfo.macPib.shortAddress < MAC_ADDR_USE_EXT)) {
		addrInfo.srcAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;

		memcpy(addrInfo.srcAddr, &g_zbInfo.macPib.shortAddress, 2);

		addrInfo.dstAddrMode = pReq->coordAddrMode;

		if (pReq->coordAddrMode == ZB_ADDR_64BIT_DEV) {
			memcpy(addrInfo.dstAddr, pReq->coordAddr.extAddr, 8);
		} else {
			memcpy(addrInfo.dstAddr, &pReq->coordAddr.shortAddr, 2);
		}
	} else {
		addrInfo.srcAddrMode = ZB_ADDR_64BIT_DEV;

		memcpy(addrInfo.srcAddr, g_zbInfo.macPib.extAddress, 8);

		addrInfo.dstAddrMode = pReq->coordAddrMode;

		if (pReq->coordAddrMode == ZB_ADDR_64BIT_DEV) {
			memcpy(addrInfo.dstAddr, pReq->coordAddr.extAddr, 8);
		} else {
			memcpy(addrInfo.dstAddr, &pReq->coordAddr.shortAddr, 2);
		}
	}

	addrInfo.cbType = 1;

	tl_zbMacMlmeDataRequestCmdSend(&addrInfo, pReq, MAC_TX_HANDLE_DATA_REQ);
}

/*
 * A MAC command frame has been received (tl_zbPhyIndication, mac.c): find
 * its handler in g_zbMacMlmeEventFromPhyTbl by command id and call it.
 *
 * An entry with no handler is skipped, so a command with an entry but no
 * handler is treated like an unknown one.
 *
 * While the MAC is in the indirect-data state it is waiting for one frame,
 * the association response it went to fetch, and any other command is
 * dropped without being dispatched.
 *
 * A handler that ran owns the buffer; it is freed only when nothing took it.
 */
void tl_zbPhyMlmeIndicate(void *pBuf, tl_zb_mac_mhr_t *pMhr, u8 headerLength)
{
	tl_zb_mac_data_ind_t *pRxFrame = pBuf;
	u8 *pMsdu = pRxFrame->msdu;
	u8 cmdId;
	u32 i;

	if (g_zbMacCtx.status == ZB_MAC_STATE_INDIRECT_DATA) {
		if (pMsdu[0] == MAC_CMD_ASSOCIATION_RESPONSE) {
			cmdId = MAC_CMD_ASSOCIATION_RESPONSE;
		} else {
			goto drop;
		}
	} else {
		cmdId = pMsdu[0];
	}

	i = 0;

	while (i < MAC_MLME_EVENT_FROM_PHY_NUM) {
		if (g_zbMacMlmeEventFromPhyTbl[i].cmdId == cmdId
		   && g_zbMacMlmeEventFromPhyTbl[i].handler) {
			g_zbMacMlmeEventFromPhyTbl[i].handler(pBuf, pMhr, headerLength);

			break;
		}

		i++;
	}

	if (i == MAC_MLME_EVENT_FROM_PHY_NUM) {
drop:
		zb_buf_free(pBuf);
	}
}

/* tl_zb_mac.h's MLME-ASSOCIATE.confirm, 22 bytes, all cleared below. */
typedef struct {
	u8  parentAddress[8];       /* +0  */
	u16 shortAddress;           /* +8  */
	u8  status;                 /* +10 */
	u8  sec[11];                /* +11 */
} zb_mlme_associate_conf_t;    /* 22 */

/*
 * An association response command was received: turn it into the
 * MLME-ASSOCIATE.confirm and take the short address it grants.
 *
 * The parent is named by its extended address, and only if the response
 * carried one; otherwise the field is left zero.
 *
 * Nothing is accepted unless the MAC is still in the indirect-data state
 * with the original request buffer in hand: a response arriving outside
 * that window is a duplicate or someone else's, and the buffer is freed.
 * Closing the exchange stops the indirect-data timer and frees and forgets
 * the request buffer, so that a second response is dropped.
 *
 * The short address from the payload is written into the PIB only when the
 * association succeeded (IEEE 802.15.4-2006, 7.5.3.1): the MAC needs it to
 * receive frames addressed to it, and an unsuccessful response carries no
 * address this device may use.
 */
void tl_zbMlmeCmdAssociateRespRecvd(void *pBuf, tl_zb_mac_mhr_t *pMhr, u8 headerLength)
{
	tl_zb_mac_data_ind_t *pRxFrame = pBuf;
	zb_mlme_associate_conf_t *pCnf = pBuf;
	u8 *pMsdu = pRxFrame->msdu;

	memset(pBuf, 0, sizeof(zb_mlme_associate_conf_t));

	if (pMhr->srcAddrMode == ZB_ADDR_64BIT_DEV) {
		memcpy(pCnf->parentAddress, pMhr->srcAddr.extAddr, 8);
	} else {
		memset(pCnf->parentAddress, 0, 8);
	}

	if (g_zbMacCtx.status == ZB_MAC_STATE_INDIRECT_DATA
	   && associationReqOrigBuffer) {
		tl_zbMacAssociateRespReceived(0);

		zb_buf_free(associationReqOrigBuffer);

		associationReqOrigBuffer = 0;

		pMsdu++;

		memcpy(&pCnf->shortAddress, pMsdu, 2);

		pCnf->status = pMsdu[MAC_ASSOC_RESP_STATUS_OFF - 1];

		if (pCnf->status == MAC_SUCCESS) {
			memcpy(&g_zbInfo.macPib.shortAddress, &pCnf->shortAddress, 2);
		}

		tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_ASSOCIATE_CNF, pBuf);

		return;
	}

	zb_buf_free(pBuf);
}

/*
 * A coordinator realignment command was received: if it answers this
 * device's orphan scan, take the coordinator it names.
 *
 * Four things have to agree, each ruling out a different wrong frame: the
 * payload's PAN id must be this device's, its logical channel the one the
 * radio is on, and its short address this device's own -- a realignment
 * names the orphan it is answering -- and the MAC must be in the
 * orphan-scan state, the only time this device asked.
 *
 * It then takes the coordinator's short address, and its extended address
 * if the frame's source was extended; otherwise the extended address is
 * zeroed rather than left stale. The scan is told the orphan has been
 * answered. The buffer is freed on every path.
 */
void tl_zbMlmeCmdCoordRealignRecvd(void *pBuf, tl_zb_mac_mhr_t *pMhr, u8 headerLength)
{
	tl_zb_mac_data_ind_t *pRxFrame = pBuf;
	u8 *pMsdu = pRxFrame->msdu;
	u8  srcAddrMode = MAC_FCF_ADDR_MODE(pMhr->frameCtrl,
	                                    MAC_FCF_SRC_ADDR_MODE_SHIFT);
	u16 coordShortAddr = pMsdu[MAC_REALIGN_COORD_ADDR_OFF]
	                     + (pMsdu[MAC_REALIGN_COORD_ADDR_OFF + 1] << 8);
	u8  logicalChannel = pMsdu[MAC_REALIGN_CHANNEL_OFF];
	u16 shortAddr = pMsdu[MAC_REALIGN_SHORT_ADDR_OFF]
	                + (pMsdu[MAC_REALIGN_SHORT_ADDR_OFF + 1] << 8);

	if ((u16)(pMsdu[MAC_REALIGN_PANID_OFF]
	         + (pMsdu[MAC_REALIGN_PANID_OFF + 1] << 8)) == g_zbInfo.macPib.panId
	   && g_zbInfo.macPib.phyChannelCur == logicalChannel
	   && shortAddr == g_zbInfo.macPib.shortAddress
	   && g_zbMacCtx.status == ZB_MAC_STATE_ORPHAN_SCAN) {
		g_zbInfo.macPib.coordShortAddress = coordShortAddr;

		if (srcAddrMode == ZB_ADDR_64BIT_DEV) {
			memcpy(g_zbInfo.macPib.coordExtAddress, pMhr->srcAddr.extAddr, 8);
		} else {
			memset(g_zbInfo.macPib.coordExtAddress, 0, 8);
		}

		tl_zbMacOrphanScanStatusUpdate();
	}

	zb_buf_free(pBuf);
}
