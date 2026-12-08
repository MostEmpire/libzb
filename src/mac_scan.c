/*
 * mac_scan.c -- the MLME-SCAN service.
 *
 * Energy-detect, active, passive and orphan scans (IEEE 802.15.4-2006,
 * 7.5.2.1). A scan borrows the radio: tl_zbMacScanRequestHandler saves the
 * channel and transceiver state and starts a timer, and tl_zbMacScanRunning,
 * called from the timer, does one channel's work per call -- start an energy
 * detect, send a beacon request, just listen, or send an orphan
 * notification -- until the channel mask is used up or an orphan scan has
 * been answered. It then writes the MLME-SCAN.confirm over the request,
 * restores the radio and stops the timer. Beacons heard during an active or
 * passive scan are counted by tl_zbMacActiveScanListAdd (NWK records the
 * candidates in its neighbour table); a coordinator realignment answering an
 * orphan scan is noted by tl_zbMacOrphanScanStatusUpdate.
 *
 * Interface: mac_scan.h; the scan state is declared in mac_state_data.h.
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
#include "sdk_ev_timer.h"
#include "sdk_mac_phy.h"
#include "sdk_string.h"
#include "mac_scan.h"
#include "mac_state_data.h"
#include "mac_dispatch.h"
#include "zb_mac_ctx.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "zb_storage.h"
#include "sdk_mac_pib.h"
#include "mac_tx.h"
#include "zb_info.h"
#include "zb_buffer_model.h"
#include "rf_phy_api.h"
#include "mac.h"
#include "mac_common.h"
#include "mac_trx.h"
#include "zb_task_queue.h"
#include "mac_indirect.h"   /* mac_pendingEntry_t */

/*
 * The beacon request frame (IEEE 802.15.4-2006, 7.3.7): a MAC command,
 * destination short, no source address -- the sender has joined nothing and
 * has none to give -- sent to the broadcast PAN and short address. A bare
 * MAC header and one command octet, eight bytes.
 */
#define MAC_FCF_BEACON_REQ          0x0803
#define MAC_BEACON_REQ_FRAME_LEN    8

/*
 * The orphan notification frame (7.3.6): a MAC command, destination short
 * (broadcast), source extended. A device that has lost its parent has no
 * short address it can trust, so it identifies itself by its extended one.
 */
#define MAC_FCF_ORPHAN_NOTIFY       0xc803

#define MAC_TX_OPTION_NONE          0
#define MAC_TX_NO_DELAY             0

/* The largest scan duration the standard allows (7.1.11.1.1). */
#define MAC_SCAN_DURATION_MAX       14

/*
 * The scan state, zero at boot, and the two channel words: the scan cursor,
 * starting at the first channel, and the channel an energy detect is
 * running on, none at boot.
 */
mac_scan_param_t g_macScanParam __attribute__((aligned(4)));
u32 g_macScanChannel = TL_ZB_MAC_CHANNEL_START;
u32 g_macEdScanChannel = MAC_SCAN_ED_CHANNEL_NONE;

/*
 * Note that the orphan scan has been answered (a coordinator realignment
 * addressed to this device arrived). The next pass of tl_zbMacScanRunning
 * ends the scan with SUCCESS. Scan start clears the flag.
 */
void tl_zbMacOrphanScanStatusUpdate(void)
{
	g_macScanParam.orphanScanDone = 1;
}

/*
 * Count one more beacon heard during an active or passive scan (or, for an
 * energy scan, one more reading). The argument is not read; the receive path
 * passes zero. There is no bound check here.
 */
void tl_zbMacActiveScanListAdd(void *arg)
{
	g_macScanParam.activeScanListCnt++;
}

/*
 * Start a MAC command frame in the MAC's one raw transmit buffer: clear the
 * header, then claim the buffer. Returns the buffer, or null if it is still
 * in flight, in which case the caller reports failure rather than queueing.
 */
static inline __attribute__((always_inline)) zb_buf_t *
mac_rawTxBufClaim(tl_zb_mac_mhr_t *pMhr)
{
	zb_buf_t *pBuf;

	memset(pMhr, 0, sizeof(tl_zb_mac_mhr_t));

	pBuf = (zb_buf_t *)g_zbMacCtx.txRawDataBuf;

	if (pBuf->hdr.active) {
		return 0;
	}

	pBuf->hdr.active = 1;

	return pBuf;
}

/*
 * Send a beacon request command (the active scan's question on each
 * channel). Returns the transmit status, or 0 without sending if the raw
 * transmit buffer is still in flight.
 *
 * There is one raw transmit buffer for the whole MAC, so it is claimed first;
 * a second request while the first is still going out would overwrite it.
 * The header is zeroed and only the destination and frame control set:
 * everything else about a beacon request is absent.
 */
u8 tl_zbMacMlmeBeaconRequestCmdSend(void)
{
	tl_zb_mac_mhr_t mhr;
	zb_buf_t *pBuf;
	u8 *pFrame;
	u8  status = 0;

	pBuf = mac_rawTxBufClaim(&mhr);

	if (!pBuf) {
		return status;
	}

	mhr.dstPanId          = MAC_PAN_ID_BROADCAST;
	mhr.dstAddr.shortAddr = MAC_SHORT_ADDR_BROADCAST;
	mhr.frameCtrl         = MAC_FCF_BEACON_REQ;

	pBuf->hdr.handle = MAC_TX_HANDLE_BEACON_REQ;

	pFrame = tl_bufInitalloc(pBuf, MAC_BEACON_REQ_FRAME_LEN);

	*tl_zbMacHdrBuilder(pFrame, &mhr) = MAC_CMD_BEACON_REQUEST;

	status = tl_zbMacTx(pBuf, pFrame, MAC_BEACON_REQ_FRAME_LEN,
	                    MAC_TX_OPTION_NONE, MAC_TX_NO_DELAY);

	return status;
}

/*
 * Send an orphan notification command (the orphan scan's question on each
 * channel): from this device's extended address to the broadcast PAN and
 * short address. Returns the transmit status, or 0 without sending if the
 * raw transmit buffer is still in flight.
 */
static u8 tl_zbMacMlmeOrphanNotificationCmdSend(void)
{
	tl_zb_mac_mhr_t mhr;
	zb_buf_t *pBuf;
	u8 *pFrame;
	u8  hdrLen;
	u8  len;
	u8  status = 0;

	pBuf = mac_rawTxBufClaim(&mhr);

	if (!pBuf) {
		return status;
	}

	mhr.dstPanId          = MAC_PAN_ID_BROADCAST;
	mhr.srcPanId          = MAC_PAN_ID_BROADCAST;
	mhr.dstAddr.shortAddr = MAC_SHORT_ADDR_BROADCAST;

	memcpy(mhr.srcAddr.extAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

	mhr.frameCtrl = MAC_FCF_ORPHAN_NOTIFY;

	hdrLen = tl_zbMacHdrSize(MAC_FCF_ORPHAN_NOTIFY);
	len = (u8)(hdrLen + 1);

	pBuf->hdr.handle = MAC_TX_HANDLE_ORPHAN_NOTIFY;

	pFrame = tl_bufInitalloc(pBuf, len);

	*tl_zbMacHdrBuilder(pFrame, &mhr) = MAC_CMD_ORPHAN_NOTIFICATION;

	status = tl_zbMacTx(pBuf, pFrame, len, MAC_TX_OPTION_NONE,
	                    MAC_TX_NO_DELAY);

	return status;
}

/*
 * One step of a scan: the timer callback, also called once directly when the
 * scan starts. Returns 0 to be called again and -1, which stops the timer,
 * when the scan is over. Each call does one channel's work and returns, so a
 * scan of sixteen channels never blocks everything else for its duration.
 *
 * The scan ends when the cursor has passed the last channel or an orphan
 * scan has been answered. The MLME-SCAN.confirm is then written over the
 * request: an energy scan always succeeds, any other succeeds if something
 * answered, and otherwise the status is NO_BEACON. The result count is the
 * number of beacons heard (active) or readings taken (energy detect). The
 * MAC returns to its normal state and the radio to the channel and
 * transceiver state it had before the scan.
 *
 * An energy detect is collected one pass after it is started: the radio
 * needs time on the channel, so a pass starts the detect and returns, and the
 * next pass reads the result before doing anything else. That is why the
 * channel the detect runs on (g_macEdScanChannel) is kept apart from the
 * cursor, which has moved on. The readings accumulate in the request buffer,
 * in the confirm's energyDetectList, and are still there when the confirm is
 * written over the front.
 *
 * The channel mask is consumed as the scan goes: each channel is cleared
 * once its work has started, so the walk never revisits one, and the cursor
 * is advanced to the next set bit of what is left.
 */
s32 tl_zbMacScanRunning(void *arg)
{
	zb_mac_mlme_scan_conf_t *pCnf;
	u8               scanType;
	u8               isEd;
	u8               edResult;
	u8               resultIdx;

	scanType = g_macScanParam.scanType;
	isEd     = (scanType == ED_SCAN);
	pCnf     = (zb_mac_mlme_scan_conf_t *)g_macScanParam.pReq;

	if (g_macScanChannel > TL_ZB_MAC_CHANNEL_STOP
	   || g_macScanParam.orphanScanDone) {
		g_macScanChannel   = TL_ZB_MAC_CHANNEL_START;
		g_macEdScanChannel = MAC_SCAN_ED_CHANNEL_NONE;

		pCnf->scanType        = scanType;
		pCnf->status          = MAC_STA_NO_BEACON;
		pCnf->resultListSize  = g_macScanParam.activeScanListCnt;

		/*
		 * An energy scan always succeeds -- it measures rather than
		 * asks -- and any other scan succeeds if something answered or
		 * if an orphan scan was already resolved.
		 */
		if (isEd
		   || g_macScanParam.activeScanListCnt
		   || g_macScanParam.orphanScanDone) {
			pCnf->status = MAC_SUCCESS;
		}

		tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_SCAN_CNF, pCnf);

		g_zbMacCtx.status = 0;

		tl_zbMacChannelSet(g_macScanParam.savedChannel);
		rf_setTrxState(g_macScanParam.savedTrxState);

		g_macScanParam.timer = 0;

		return -1;
	}

	if (isEd
	   && g_macEdScanChannel != MAC_SCAN_ED_CHANNEL_NONE) {
		resultIdx = g_macScanParam.activeScanListCnt;
		edResult  = rf_stopED();

		pCnf->resultList.energyDetectList[resultIdx] = edResult;

		g_macScanParam.activeScanListCnt = (u8)(resultIdx + 1);

		if (g_macScanChannel > TL_ZB_MAC_CHANNEL_STOP) {
			return 0;
		}
	}

	if (!(g_macScanParam.scanChannels & (1u << g_macScanChannel))) {
		u32 channel = g_macScanChannel + 1;

		while (channel != TL_ZB_MAC_CHANNEL_STOP + 1) {
			if (g_macScanParam.scanChannels & (1u << channel)) {
				break;
			}

			channel++;
		}

		g_macScanChannel = channel;

		if (channel == TL_ZB_MAC_CHANNEL_STOP + 1) {
			return 0;
		}
	}

	tl_zbMacChannelSet((u8)g_macScanChannel);

	g_macScanParam.currentChannel = (u8)g_macScanChannel;

	if (scanType == ED_SCAN) {
		rf_startED();

		g_macEdScanChannel = g_macScanChannel;
	} else if (scanType == ORPHAN_SCAN) {
		tl_zbMacMlmeOrphanNotificationCmdSend();
	} else if (scanType == ACTIVE_SCAN) {
		tl_zbMacMlmeBeaconRequestCmdSend();
	} else if (scanType == PASSIVE_SCAN) {
		rf_setTrxState(RF_STATE_RX);
	}

	g_macScanParam.scanChannels &= ~(1u << g_macScanChannel);

	return 0;
}

/*
 * MLME-SCAN.request from NWK: start a scan.
 *
 * Two refusals, checked in this order: a scan already running cannot be
 * joined (IN_SCAN_DOING), and a duration above 14 is INVALID_PARAMETER --
 * which wins when both apply. A scan type other than energy detect, active,
 * passive or orphan is refused with INVALID_PARAMETER too, after the scan
 * state has been set up. A refusal is confirmed at once, in the request
 * buffer.
 *
 * The channel and transceiver state are saved before anything is retuned:
 * the scan borrows the radio, and its end gives it back as it was. The
 * progress counters are cleared here, at the start, so whatever an
 * interrupted scan left behind is discarded.
 *
 * The first channel's work is done at once; the timer then runs every
 * aBaseSuperframeDuration times a count of unit periods. For an energy,
 * active or passive scan the count is 2^duration + 1, the standard's
 * formula; for an orphan scan it is macResponseWaitTime, the time a
 * coordinator has to answer with a realignment. A passive scan sends
 * nothing: it listens on each channel for that long and takes the beacons
 * other devices' requests draw.
 */
void tl_zbMacScanRequestHandler(void *arg)
{
	zb_mac_mlme_scan_req_t *pReq = arg;
	zb_mac_mlme_scan_conf_t *pCnf = arg;
	u8 scanType = pReq->scanType;
	u8 status = MAC_SUCCESS;
	u32 units;

	/* The four scanning states are consecutive: one range test covers them. */
	if ((u8)(g_zbMacCtx.status - ZB_MAC_STATE_ED_SCAN)
	   <= ZB_MAC_STATE_PASSIVE_SCAN - ZB_MAC_STATE_ED_SCAN) {
		status = MAC_STA_IN_SCAN_DOING;
	}

	if (pReq->scanDuration > MAC_SCAN_DURATION_MAX) {
		status = MAC_STA_INVALID_PARAMETER;
	}

	if (status == MAC_SUCCESS) {
		g_macScanParam.scanType     = scanType;
		g_macScanParam.scanChannels = pReq->scanChannels;
		g_macScanParam.scanDuration = pReq->scanDuration;
		g_macScanParam.pReq         = pReq;

		g_macScanParam.activeScanListCnt = 0;
		g_macScanParam.orphanScanDone    = 0;

		g_macScanParam.savedChannel  = rf_getChannel();
		g_macScanParam.savedTrxState = rf_TrxStateGet();

		if (pReq->scanType == ED_SCAN) {
			g_zbMacCtx.status = ZB_MAC_STATE_ED_SCAN;
		} else if (pReq->scanType == ACTIVE_SCAN) {
			g_zbMacCtx.status = ZB_MAC_STATE_ACTIVE_SCAN;
		} else if (pReq->scanType == ORPHAN_SCAN) {
			g_zbMacCtx.status = ZB_MAC_STATE_ORPHAN_SCAN;
		} else if (pReq->scanType == PASSIVE_SCAN) {
			g_zbMacCtx.status = ZB_MAC_STATE_PASSIVE_SCAN;
		} else {
			status = MAC_STA_INVALID_PARAMETER;

			goto CONFIRM;
		}

		tl_zbMacScanRunning(0);

		if (g_macScanParam.timer) {
			ev_timer_taskCancel(&g_macScanParam.timer);
		}

		if (pReq->scanType == ORPHAN_SCAN) {
			units = g_zbInfo.macPib.respWaitTime;
		} else {
			units = (1u << g_macScanParam.scanDuration) + 1;
		}

		g_macScanParam.timer =
			ev_timer_taskPost(tl_zbMacScanRunning, 0,
			                  units * ZB_MAC_BASE_SUPERFRAME_DURATION_US
			                  / US_PER_MS);

		return;
	}

CONFIRM:
	pCnf->status   = status;
	pCnf->scanType = scanType;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_SCAN_CNF, pCnf);
}

