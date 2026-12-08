/*
 * cGP_stub.c -- the Green Power cGP stub, between the MAC and the dGP stub.
 *
 * In the Green Power architecture (Zigbee Green Power specification, A.1.2)
 * the cGP stub is the thin layer that connects the dGP stub, which handles
 * Green Power device frames (GPDFs), to the IEEE 802.15.4 MAC. Going down,
 * cGp_dataReq turns a CGP-DATA.request into an MCPS-DATA.request; going
 * up, cGp_mcpsDataInd filters MCPS-DATA.indications for GPDFs and turns
 * each into a dGP indication, and cGp_dataCnf passes the MAC's confirm on.
 * Both requests and indications are rewritten in place in the buffer that
 * carries them. Interface: gp_cgp_data.h.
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
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_string.h"
#include "mac_data_primitives.h"
#include "gp_receive.h"
#include "gp_cgp_data.h"
#include "gp_dgp_stub.h"
#include "mac_data.h"
#include "zb_buffer_model.h"
#include "sdk_zb_mac.h"
#include "mac_request.h"

/*
 * The Green Power NWK protocol version a GPDF must carry; anything else is a
 * different protocol using the same frame type.
 */
#define GP_NWK_PROTOCOL_VERSION         3

/*
 * MCPS-DATA.request transmit options (tl_zb_mac.h; the acknowledged bit is
 * sdk_zb_mac.h's). The CSMA option was added to the MAC for Green Power,
 * and cGp_dataReq is what sets it.
 */
#define MAC_TX_OPTION_GTS_CAP_BIT           2
#define MAC_TX_OPTION_USE_CSMA_BIT          8

/*
 * The MAC's confirm of a green-power frame (posted by
 * tl_zbMacMcpsDataRequestSendConfirm for a GP transmit handle), passed up to
 * the dGP stub's cGpDataCnfHandler.
 */
void cGp_dataCnf(void *pCnf)
{
	cGpDataCnfHandler(pCnf);
}

/*
 * Decide whether an incoming MAC frame is a GPDF this stub should pass on.
 * pGpdf is the MSDU: the GPDF's NWK frame control and, if present, its
 * extended NWK frame control. Returns non-zero to drop the frame.
 *
 * The checks are in the order the frame can be read, and each is something
 * the frame has to say before the next field means anything:
 *
 *   * the protocol version must be 3. A frame that says anything else is not
 *     a GPDF, and none of the fields below can be trusted.
 *   * the frame type must be data or maintenance; the other two values are
 *     reserved.
 *   * with no extension octet the header ends there and the frame is
 *     accepted. This is the one path that returns zero without reading the
 *     second octet.
 *   * a maintenance frame that does carry an extension is dropped:
 *     maintenance frames are defined without one.
 *   * an auto-commissioning frame must not also ask for a receive window
 *     (RxAfterTx); a device commissioning itself unprompted is not waiting
 *     for an answer.
 *
 * What is finally returned is the direction bit: a frame travelling from a
 * proxy to a device is not one this stub wants. Only the two application
 * ids this build handles get that far -- a SrcID (0) or an IEEE address
 * (2). Anything else, the reserved ids included, is dropped.
 *
 * Both octets are copied into locals with memcpy, and every field of the
 * extension is then copied back into the same local, which leaves it
 * unchanged; only appId and direction are read from it.
 */
u8 cgp_mcpsDataIndFilter(u8 *pGpdf)
{
	gp_extNwkFrameCtrl_t *pExtFc = (gp_extNwkFrameCtrl_t *)(pGpdf + 1);
	gp_nwkHdrFrameCtrl_t nwkFc;
	gp_extNwkFrameCtrl_t extFc;
	u8 frameType;

	memcpy(&nwkFc, pGpdf, 1);

	if (nwkFc.protocolVer != GP_NWK_PROTOCOL_VERSION) {
		return 1;
	}

	frameType = pGpdf[0] & 3;   /* the low two bits: nwkFc.frameType */

	if (frameType > GP_NWK_FRAME_TYPE_MAINTENANCE) {
		return 1;
	}

	if (!nwkFc.nwkFrameCtrlExtension) {
		return 0;
	}

	if (frameType == GP_NWK_FRAME_TYPE_MAINTENANCE) {
		return 1;
	}

	memcpy(&extFc, pExtFc, 1);
	extFc.appId         = pExtFc->appId;
	extFc.securityLevel = pExtFc->securityLevel;
	extFc.securityKey   = pExtFc->securityKey;
	extFc.rxAfterTx     = pExtFc->rxAfterTx;
	extFc.direction     = pExtFc->direction;

	if (nwkFc.autoCommissioning && pExtFc->rxAfterTx) {
		return 1;
	}

	if (extFc.appId == GP_APP_ID_GPD) {
		return extFc.direction;
	}

	if (extFc.appId == GP_APP_ID_SRC_ID) {
		return extFc.direction;
	}

	return 1;
}

/*
 * Send a Green Power MPDU: rewrite the CGP-DATA.request in the buffer `arg'
 * in place into the MCPS-DATA.request the MAC takes, and hand it to the MAC.
 *
 * The two requests do not agree on a single field offset, and the MAC's is
 * the larger, so the request is copied to the stack, the buffer cleared, and
 * the MAC request filled from the copy. Nothing is allocated or freed: the
 * caller's buffer goes down to the MAC as the MAC's own primitive.
 *
 * The source PAN id and source address are not passed (the MAC fills in its
 * own); what crosses is the source address mode -- whether the frame goes
 * out with a short or an extended source address -- the destination, the
 * MPDU and its handle, and the two transmit options, which move to the bits
 * the MAC uses for them: acknowledgement to bit 0 and CSMA-CA to bit 3.
 *
 * Runs as a posted task; returns -1 so that it is not run again.
 */
s32 cGp_dataReq(void *arg)
{
	cgp_data_req_t *pCgpReq = arg;
	zb_mscp_data_req_t *pMacReq = arg;
	cgp_data_req_t cgpReq;

	cgpReq = *pCgpReq;

	memset(pMacReq, 0, sizeof(zb_mscp_data_req_t));

	pMacReq->srcAddr.addrMode = cgpReq.srcAddrMode;
	pMacReq->dstAddr.addrMode = cgpReq.dstAddrMode;

	memcpy(pMacReq->dstAddr.addr.extAddr, cgpReq.dstAddr, 8);

	pMacReq->dstPanId = cgpReq.dstPanId;

	pMacReq->msduHandle = cgpReq.gpMpduHandle;
	pMacReq->msdu = cgpReq.gpMpdu;
	pMacReq->msduLength = cgpReq.gpMpduLen;

	if (cgpReq.txOptions.useMACACK) {
		pMacReq->txOptions |= MAC_TX_OPTION_ACKNOWLEDGED_BIT;
	}

	if (cgpReq.txOptions.useCSMACA) {
		pMacReq->txOptions |= MAC_TX_OPTION_USE_CSMA_BIT;
	}

	tl_zbMacMcpsDataRequestProc(pMacReq);

	return -1;
}

/*
 * A MAC data frame has arrived that might be a GPDF. Filter it, and if it
 * passes, rewrite the MCPS-DATA.indication in the buffer `arg' in place as a
 * dGP indication and post it to dGp_dataInd; otherwise free the buffer.
 *
 * The filter runs on the MSDU before anything is written, because the
 * rewrite destroys the MAC indication. The two indications do not agree on
 * a single field offset, so the whole MAC indication is copied to the stack
 * first and the dGP one filled from the copy; the dGP indication is the
 * smaller, so nothing is written past what the buffer already held.
 *
 * The signal strength does not come from the indication, which has nowhere
 * to carry it: it is read from the buffer header (zb_buffer_model.h) before
 * anything else. Link quality, sequence number and MSDU become the GP LQI,
 * sequence number and MPDU; the addresses and PAN ids cross unchanged, each
 * address mode following its address. The timestamp, the key material and
 * the security level are dropped: a GPDF carries its own security in its own
 * header.
 */
void cGp_mcpsDataInd(void *arg)
{
	zb_buf_t *pBuf = arg;
	zb_mscp_data_ind_t *pMacInd = arg;
	dgp_data_ind_t *pGpInd = arg;
	zb_mscp_data_ind_t macInd;
	s8 rssi = pBuf->hdr.rssi;

	macInd = *pMacInd;

	if (cgp_mcpsDataIndFilter(macInd.msdu)) {
		zb_buf_free(pBuf);

		return;
	}

	pGpInd->lqi = macInd.mpduLinkQuality;
	pGpInd->rssi = rssi;
	pGpInd->seqNum = macInd.dsn;

	pGpInd->srcAddrMode = macInd.srcAddr.addrMode;
	pGpInd->srcPanId = macInd.srcPanId;
	memcpy(pGpInd->srcAddr, macInd.srcAddr.addr.extAddr, 8);

	pGpInd->dstAddrMode = macInd.dstAddr.addrMode;
	pGpInd->dstPanId = macInd.dstPanId;
	memcpy(pGpInd->dstAddr, macInd.dstAddr.addr.extAddr, 8);

	pGpInd->gpMpduLen = macInd.msduLength;
	pGpInd->gpMpdu = macInd.msdu;

	tl_zbTaskPost(dGp_dataInd, pGpInd);
}
