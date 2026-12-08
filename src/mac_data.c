/*
 * mac_data.c -- the MCPS-DATA service.
 *
 * The MAC data service (IEEE 802.15.4-2006, 7.1.1): tl_zbMacMcpsDataRequestProc
 * turns an MCPS-DATA.request from NWK or the Green Power stub into a frame,
 * building the MAC header in front of the payload in the same buffer, and
 * either sends it or parks it for indirect transmission;
 * tl_zbMacMcpsDataRequestSendConfirm turns the finished transmission into an
 * MCPS-DATA.confirm (or a CGP-DATA.confirm for a Green Power handle); and
 * tl_zbPhyMldeIndication turns a received data frame into an
 * MCPS-DATA.indication. Each primitive is written in place over the buffer
 * that carried the previous one; the layouts are in mac_request.h,
 * mac_indirect.h and mac_data_primitives.h, and the Green Power confirm in
 * gp_cgp_data.h. Interface: mac_data.h.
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
#include "sdk_mac_phy.h"
#include "sdk_string.h"
#include "mac_receive.h"
#include "mac_request.h"
#include "zb_buffer_model.h"
#include "zb_info.h"
#include "sys_diags.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "zb_storage.h"

#include "mac_indirect.h"
#include "gp_cgp_data.h"
#include "mac_common.h"
#include "mac_data.h"
#include "mac_indirect_data.h"
#include "mac_trx.h"
#include "zb_task_queue.h"
#include "sdk_zb_config.h"

/*
 * MSDU handles in this range belong to the Green Power stub rather than to
 * an MCPS-DATA.request from NWK.
 */
#define GP_TX_HANDLE_FIRST          112
#define GP_TX_HANDLE_LAST           191

/* A PAN id mode of zero means the two PAN ids were sent separately. */
#define MAC_PANID_MODE_BOTH         0

/* The PAN id compression bit's position (the SDK's mac_trx_api.h). */
#define MAC_FCF_INTRA_PAN_POS           6

/*
 * A data frame's transmission has finished: tell whoever asked for it. arg
 * is the buffer holding the MCPS-DATA.request; the confirm is built over its
 * front.
 *
 * The destination is read before anything is written, while the request's
 * addressing fields still exist. Only a short destination is reported as
 * itself; anything else becomes 0xfffe, "no short address".
 *
 * The buffer's transmit-FIFO flag is cleared on every path: the frame has
 * left the radio whatever kind of confirm it turns into.
 *
 * A Green Power handle gets a CGP-DATA.confirm (the status and the handle)
 * posted as a task to cGp_dataCnf; it does not go up the MAC-to-NWK queue.
 * Anything else becomes an MCPS-DATA.confirm for NWK, whose link quality is
 * derived from the RSSI the radio recorded for this frame. The confirm's
 * timestamp is not written.
 */
void tl_zbMacMcpsDataRequestSendConfirm(void *arg, u8 status)
{
	zb_mscp_data_req_t   *pReq = arg;
	zb_mscp_data_conf_t   *pCnf = arg;
	cgp_data_cnf_t    *pGpCnf = arg;
	zb_buf_t *pBuf = arg;
	u8  handle = pReq->msduHandle;
	u16 dstShortAddr = MAC_ADDR_USE_EXT;

	if (pReq->dstAddr.addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		dstShortAddr = pReq->dstAddr.addr.shortAddr;
	}

	pBuf->hdr.macTxFifo = 0;

	if ((u8)(handle - GP_TX_HANDLE_FIRST)
	   <= GP_TX_HANDLE_LAST - GP_TX_HANDLE_FIRST) {
		pGpCnf->gpMpduHandle = handle;
		pGpCnf->status     = status;

		tl_zbTaskPost(cGp_dataCnf, pGpCnf);

		return;
	}

	pCnf->msduHandle   = handle;
	pCnf->status       = status;
	pCnf->dstShortAddr = dstShortAddr;

	pCnf->msdu = pReq->msdu;

	pCnf->rssi = pBuf->hdr.rssi;
	pCnf->lqi  = rf_getLqi(pCnf->rssi);

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MCPS_DATA_CNF, pCnf);
}

/*
 * MCPS-DATA.request: turn the request in arg into a frame and get it onto
 * the air, or onto the pending-data queue.
 *
 * The header is built in front of the payload, in the same buffer: the
 * request points at its MSDU, and the header goes at that pointer minus the
 * header size. The caller left room; nothing here allocates.
 *
 * The frame control is assembled here: the frame type is data, the
 * acknowledgement request comes from the request's TxOptions, and the two
 * address modes from the request's addresses. PAN id compression is set when
 * the two PAN ids are equal, but only when both addresses are present; with
 * either mode zero there is nothing to compress.
 *
 * The source address comes from the PIB and the destination from the
 * request. All eight bytes of the destination union are copied whatever the
 * mode.
 *
 * A short-addressed frame is counted in g_sysDiags as a broadcast (0xffff)
 * or a unicast; one addressed by extended address is counted as neither.
 *
 * Indirect and direct transmission split at the end. An indirect frame is
 * parked for a sleeping child: the frame pointer and length are written over
 * the front of the request (mac_pendingTx_t) and the destination is handed
 * to macDataPending by value. A direct frame goes to the radio, with the
 * acknowledgement flag read back from the frame control just written.
 *
 * Either way a non-zero status is a failure that never reached the air, and
 * the confirm is sent here. Zero means the frame is the transmit path's (or
 * the pending queue's) now, and the confirm will come from there.
 */
void tl_zbMacMcpsDataRequestProc(void *arg)
{
	zb_mscp_data_req_t   *pReq = (zb_mscp_data_req_t *)arg;
	zb_buf_t *pBuf = (zb_buf_t *)arg;
	tl_zb_mac_mhr_t    mhr;
	mac_pendAddr_t     dstAddr;
	u8                *pFrame;
	u8                 hdrLen;
	u8                 frameLen;
	u8                 status;
	u16                panIdCompression;

	memset(&mhr, 0, sizeof(tl_zb_mac_mhr_t));

	if (pReq->dstAddr.addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		if (pReq->dstAddr.addr.shortAddr == MAC_SHORT_ADDR_BROADCAST) {
			g_sysDiags.macTxBcast++;
		} else {
			g_sysDiags.macTxUcast++;
		}
	}

	mhr.dstPanId = pReq->dstPanId;
	mhr.srcPanId = g_zbInfo.macPib.panId;

	panIdCompression = 0;

	if (pReq->srcAddr.addrMode && pReq->dstAddr.addrMode) {
		panIdCompression = (mhr.dstPanId == mhr.srcPanId);
		panIdCompression <<= MAC_FCF_INTRA_PAN_POS;
	}

	mhr.frameCtrl = (u16)(MAC_FRAME_DATA
	                      | ((pReq->txOptions
	                          & MAC_TX_OPTION_ACKNOWLEDGED_BIT) << 5)
	                      | panIdCompression
	                      | (pReq->dstAddr.addrMode
	                         << MAC_FCF_DST_ADDR_MODE_SHIFT)
	                      | (pReq->srcAddr.addrMode
	                         << MAC_FCF_SRC_ADDR_MODE_SHIFT));

	memcpy(mhr.dstAddr.extAddr, pReq->dstAddr.addr.extAddr, EXT_ADDR_LEN);

	if (pReq->srcAddr.addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		mhr.srcAddr.shortAddr = g_zbInfo.macPib.shortAddress;
	} else if (pReq->srcAddr.addrMode == ZB_ADDR_64BIT_DEV) {
		memcpy(mhr.srcAddr.extAddr, g_zbInfo.macPib.extAddress,
		       EXT_ADDR_LEN);
	}

	hdrLen = tl_zbMacHdrSize(mhr.frameCtrl);

	pBuf->hdr.handle = pReq->msduHandle;

	frameLen = (u8)(hdrLen + pReq->msduLength);
	pFrame   = pReq->msdu - hdrLen;

	tl_zbMacHdrBuilder(pFrame, &mhr);

	pBuf->hdr.macTxFifo = 1;

	if (pReq->txOptions & MAC_TX_OPTION_INDIRECT_TRANSMISSION_BIT) {
		((mac_pendingTx_t *)pReq)->pData = pFrame;
		((mac_pendingTx_t *)pReq)->len = frameLen;

		dstAddr.addrMode = pReq->dstAddr.addrMode;

		memcpy(dstAddr.extAddr, pReq->dstAddr.addr.extAddr, EXT_ADDR_LEN);

		status = macDataPending(pReq, dstAddr);

		if (status) {
			tl_zbMacMcpsDataRequestSendConfirm(pReq, status);
		}
	} else {
		status = tl_zbMacTx(pReq, pFrame, frameLen,
		                    pFrame[0] & MAC_FCF_ACK_REQ_BIT, 0);

		if (status) {
			tl_zbMacMcpsDataRequestSendConfirm(pReq, status);
		}
	}
}

/*
 * A data frame has arrived (tl_zbPhyIndication, mac.c): turn the receive
 * indication in arg into an MCPS-DATA.indication in place and post it to NWK.
 * pMhr is the parsed header and hdrLen its length.
 *
 * In place, which dictates the order: the indication's fields land on top of
 * the receive indication, so the link quality (+20), which the source
 * address is about to cover, is read first. The payload length is the frame
 * length less the header length the caller measured.
 *
 * A source PAN id is copied only when the frame carried one. Under PAN id
 * compression the indication's srcPanId is left as it was, holding bytes of
 * the receive indication; the source PAN id is then the destination's.
 *
 * The frame-pending bit is acted on only by a device that does not keep its
 * receiver on: it means the coordinator holds more data and the device
 * should poll again, so the buffer is marked pending for NWK. A device that
 * listens continuously will hear the rest anyway.
 */
void tl_zbPhyMldeIndication(void *arg, tl_zb_mac_mhr_t *pMhr, u8 hdrLen)
{
	tl_zb_mac_data_ind_t *pFrame = arg;
	zb_mscp_data_ind_t *pInd = arg;
	zb_buf_t *pBuf = arg;
	u8 lqi = pFrame->lqi;

	pInd->msdu = pFrame->msdu;

	pInd->msduLength = pFrame->msduLength - hdrLen;

	pInd->dstAddr.addrMode = pMhr->dstAddrMode;

	memcpy(pInd->dstAddr.addr.extAddr, pMhr->dstAddr.extAddr, 8);

	pInd->dstPanId = pMhr->dstPanId;

	pInd->srcAddr.addrMode = pMhr->srcAddrMode;

	memcpy(pInd->srcAddr.addr.extAddr, pMhr->srcAddr.extAddr, 8);

	if (pMhr->panIdMode == MAC_PANID_MODE_BOTH) {
		pInd->srcPanId = pMhr->srcPanId;
	}

	pInd->dsn = pMhr->seqNum;
	pInd->mpduLinkQuality    = lqi;

	if (!g_zbInfo.macPib.rxOnWhenIdle
	   && (pMhr->frameCtrl & MAC_FCF_FRAME_PENDING)) {
		pBuf->hdr.pending = 1;
	}

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MCPS_DATA_IND, pInd);
}

