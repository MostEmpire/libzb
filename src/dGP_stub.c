/*
 * dGP_stub.c -- the Green Power dGP stub.
 *
 * In the Green Power architecture (Zigbee Green Power specification, A.1.2)
 * the dGP stub sits between the cGP stub, which talks to the MAC, and the
 * Green Power endpoint (the proxy or sink application). Its jobs:
 *
 *   * receiving: dGp_dataInd parses each Green Power device frame (GPDF)
 *     the cGP stub passes up, works out which device sent it, where its
 *     payload and integrity code are, and hands it to gpDataFrameProcess,
 *     which parks it in the security-request table and asks the endpoint
 *     for the key (GP-SEC.request). gpSecRsp then checks and decrypts the
 *     frame with CCM* (A.1.5.4) and passes it up as a GP-DATA.indication;
 *   * transmitting: the endpoint queues a GP-DATA.request in the one-entry
 *     transmit queue (gpTxQueueCheck); when the device next opens its short
 *     receive window, gp_gpdfTransSchedule builds the GPDF around the
 *     payload (gp_gpdfGenerate, gp_gpdfCreat) and hands it to the cGP stub,
 *     and cGpDataCnfHandler reports the MAC's confirm.
 *
 * Interface: gp_dgp_stub.h (the SDK's dGP_stub.h); the state is declared in
 * gp_storage.h, the frame types in gp_receive.h and gp_transmit.h.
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
#include "gp_transmit.h"
#include "gp_dgp_stub.h"
#include "zb_buffer_model.h"

/*
 * The stub's state. gpTxQueue (the one transmit queue entry) and
 * g_gpDataIndSecReqTab (the security-request table) are defined under second
 * C names that carry their assembler names, so that the code in this unit
 * reaches them only through gp_storage.h's extern declarations, as code in
 * any other unit would. gpTxQueue is defined before gp_storage.h is included
 * and asks only for two-byte alignment, so that it occupies exactly its six
 * bytes.
 */
gp_data_req_pending_t gpTxQueue_object __asm__("gpTxQueue") __attribute__((aligned(2)));

#include "gp_storage.h"

/*
 * The security-request handle counter boots at 112; the endpoint's
 * callbacks and the security-request table start zero-filled.
 */
u8 dGpStubHandle = 112;
gp_epCb_t *gpEpCb;
gp_data_ind_entry_t g_gpDataIndSecReqTab_object[GP_SEC_REQ_TBL_SIZE] __asm__("g_gpDataIndSecReqTab") __attribute__((aligned(4)));
#include "sdk_string.h"
#include "gp_receive.h"
#include "mac_frame.h"
#include "sdk_zb_mac.h"
#include "sdk_ev_buffer.h"
#include "ss_ccm.h"            /* aes_ccmDecTran */
#include "ss_tlCCM.h"          /* aes_ccmDecAuthTran */
#include "zb_task_queue.h"     /* tl_zbTaskPost */
#include "sdk_ev_timer.h"
#include "zb_info.h"
#include "gp_cgp_data.h"

/* The status cGpDataCnfHandler reports for a confirmed queue entry. */
#define GP_DATA_CNF_STATUS_TX_QUEUE_ENTRY_DONE  5

/*
 * GPD command ids from 0xf0 up are the manufacturer-specific range. This
 * stack has no handler for one: dGp_dataInd drops such a maintenance frame,
 * and such a data frame whose security level leaves the command id in the
 * clear.
 */
#define GP_CMD_ID_MANU_SPEC_MASK        0xf0

/* A queued GP-DATA.request lives until it is sent: the u24 maximum. */
#define GP_TX_QUEUE_ENTRY_LIFETIME_INFINITE  0xffffff

/* gpSecHeaderBuild's answers: built, no buffer, or a level it cannot secure. */
#define GP_SEC_HDR_SUCCESS        0
#define GP_SEC_HDR_NO_MEMORY      1
#define GP_SEC_HDR_FAILURE        2

/* The CCM* nonce's security control octet (dGP_stub.h). */
#define GP_NONCE_SEC_CTRL                     0x05
#define GP_NONCE_SEC_CTRL_OUTGOING_APP_ID_GP  0xc5

/* The CCM* nonce: source address (8), frame counter (4), security control. */
#define GP_NONCE_LEN                          13
#define GP_NONCE_SEC_CTRL_POS                 12

/* gpSecNonceBuild's answers. */
#define GP_NONCE_SUCCESS                      0
#define GP_NONCE_INVALID_APP_ID               2

/* gpCcmStar's answers. */
#define GP_CCM_SUCCESS            0
#define GP_CCM_FAILURE            1

/*
 * The direction bit of every frame this stack sends: towards the device
 * (zb_config.h). Frames go out unsecured at this layer.
 */
#define GP_NWK_FC_DIRECTION_TO_GPD      1

/* How long the cGP request waits before it is handed on, in milliseconds. */
#define GP_CGP_DATA_REQ_DELAY_MS        20

/* The Green Power NWK protocol version (gp.h). */
#define GP_ZB_PROTOCOL_VERSION      0x03

/*
 * The endpoint value that matches whatever is queued: 0xff means "any", as
 * elsewhere in Zigbee. It is tested before the queued endpoint is compared.
 */
#define GP_ENDPOINT_ANY             0xff

/*
 * The timeout a security-request table entry starts with. Nothing ages the
 * entries: a slot is held until gpSecRsp releases it.
 */
#define GP_DATA_IND_TIMEOUT_INIT  0xff

/*
 * Deliver a GP-DATA.confirm (a status and the handle the request went out
 * with, two bytes passed by value) to the endpoint's confirm callback, if it
 * registered one.
 */
void gpDataCnfDeliver(gp_data_cnf_t cnf)
{
	if (gpEpCb && gpEpCb->gpDataCnfCb) {
		gpEpCb->gpDataCnfCb(cnf);
	}
}

/*
 * The MAC has confirmed a GPDF this device sent (the cGP stub's
 * CGP-DATA.confirm: a status and the handle, in pCnf).
 *
 * The handle has to match the one in the queue. A confirm for any other
 * handle is for a frame the queue no longer owns -- the entry was cleared and
 * reused while the frame was in flight -- and is not reported; its buffer is
 * freed. On a match the endpoint is told the entry is done and the queue
 * entry is cleared, which frees the queue's buffer, the same one the
 * confirm was written in.
 */
void cGpDataCnfHandler(void *pCnf)
{
	u8 *p = pCnf;

	if (gpTxQueue.used && p[1] == gpTxQueue.gpepHandle) {
		gp_data_cnf_t cnf;

		cnf.status = GP_DATA_CNF_STATUS_TX_QUEUE_ENTRY_DONE;
		cnf.gpepHandle = gpTxQueue.gpepHandle;

		gpDataCnfDeliver(cnf);

		gpTxQueueListClear(&gpTxQueue);

		return;
	}

	zb_buf_free(pCnf);
}

/*
 * Build a GPDF (A.1.4.1) around a payload that is already in the buffer, and
 * return where the frame starts. *pLen (zero on entry) receives the frame's
 * length.
 *
 * The payload does not move. gpdAsdu points at it, the header is written in
 * front of it and the integrity code behind it, so the frame starts at
 * gpdAsdu minus the length of what goes in front -- which is why everything
 * is counted before anything is written. Each condition on the two
 * frame-control octets therefore appears twice, once while counting and
 * once while writing, in the same order.
 *
 * The two secured levels both carry a four-byte frame counter before the
 * payload and a four-byte integrity code after it (the eight counted in one
 * go). A data frame carries either a four-byte source id or, for an
 * IEEE-addressed device whose address travels in the MAC header, a one-byte
 * endpoint; a maintenance frame carries neither. The payload length is added
 * after the frame start is computed, since only what goes in front decides
 * where the frame begins.
 *
 * The frame-control octets are passed by value as unions, so that each can
 * be tested field by field and written out whole.
 */
u8 *gp_gpdfCreat(gp_data_req_t *pReq, gp_nwkHdrFrameCtrlVal_t nwkFrameCtrl,
                  gp_extNwkFrameCtrlVal_t extNwkFrameCtrl, u32 secFrameCnt,
                  u32 mic, u8 *pLen)
{
	u8 *pFrame;
	u8 *pCur;

	*pLen += GP_NWK_FC_LEN + GP_CMD_ID_LEN;

	if (nwkFrameCtrl.f.nwkFrameCtrlExtension) {
		*pLen += GP_EXT_NWK_FC_LEN;

		if (extNwkFrameCtrl.f.securityLevel == GP_SEC_LEVEL_4BFC_4BMIC
		   || extNwkFrameCtrl.f.securityLevel == GP_SEC_LEVEL_4BFC_4BMIC_ENCRYPTION) {
			*pLen += GP_SEC_FRAME_CNT_LEN + GP_MIC_LEN;
		}
	}

	if (nwkFrameCtrl.f.frameType == GP_NWK_FRAME_TYPE_DATA) {
		if (pReq->appId == GP_APP_ID_GPD) {
			*pLen += GP_ENDPOINT_LEN;
		} else {
			*pLen += SRC_ID_LEN;
		}
	}

	pFrame = pReq->gpdAsdu - *pLen;

	*pLen += pReq->gpdAsduLen;

	pCur = pFrame;

	*pCur = nwkFrameCtrl.v;

	pCur++;

	if (nwkFrameCtrl.f.nwkFrameCtrlExtension) {
		*pCur = extNwkFrameCtrl.v;

		pCur++;
	}

	if (nwkFrameCtrl.f.frameType == GP_NWK_FRAME_TYPE_DATA) {
		if (pReq->appId == GP_APP_ID_GPD) {
			*pCur = pReq->endpoint;

			pCur++;
		} else {
			pCur[0] = pReq->gpdId.gpdIeeeAddr[0];
			pCur[1] = pReq->gpdId.gpdIeeeAddr[1];
			pCur[2] = pReq->gpdId.gpdIeeeAddr[2];
			pCur[3] = pReq->gpdId.gpdIeeeAddr[3];

			pCur += SRC_ID_LEN;
		}
	}

	if (nwkFrameCtrl.f.nwkFrameCtrlExtension
	   && (extNwkFrameCtrl.f.securityLevel == GP_SEC_LEVEL_4BFC_4BMIC
	       || extNwkFrameCtrl.f.securityLevel == GP_SEC_LEVEL_4BFC_4BMIC_ENCRYPTION)) {
		pCur[0] = (u8)secFrameCnt;
		pCur[1] = (u8)(secFrameCnt >> 8);
		pCur[2] = (u8)(secFrameCnt >> 16);
		pCur[3] = (u8)(secFrameCnt >> 24);

		pCur += GP_SEC_FRAME_CNT_LEN;
	}

	*pCur = pReq->gpdCmdId;

	pCur++;

	if (pReq->gpdAsduLen) {
		pCur += pReq->gpdAsduLen;
	}

	if (nwkFrameCtrl.f.nwkFrameCtrlExtension
	   && (extNwkFrameCtrl.f.securityLevel == GP_SEC_LEVEL_4BFC_4BMIC
	       || extNwkFrameCtrl.f.securityLevel == GP_SEC_LEVEL_4BFC_4BMIC_ENCRYPTION)) {
		pCur[0] = (u8)mic;
		pCur[1] = (u8)(mic >> 8);
		pCur[2] = (u8)(mic >> 16);
		pCur[3] = (u8)(mic >> 24);
	}

	return pFrame;
}

/*
 * The dGP stub data indication: a frame the cGP stub lifted off the air
 * (posted by cGp_mcpsDataInd). Parse its Green Power NWK header, establish
 * the sending device, locate the payload and its integrity code, and hand it
 * to gpDataFrameProcess -- or drop it.
 *
 * Every drop frees the buffer; the hand-off does not, because
 * gpDataFrameProcess owns the indication from there.
 *
 * A header that does not parse, or leaves no payload, is dropped. The
 * sending device is identified by the application id in the extension
 * octet:
 *
 *   * no extension octet: a source-id frame by default, identified by the
 *     source id the header parse recovered, with no security level;
 *   * application id 0: the same identifier, with the extension's security
 *     level honoured;
 *   * application id 2: an IEEE-addressed device, whose address is the MAC
 *     source address; a frame claiming it without an extended MAC source
 *     address is dropped.
 *
 * Any other application id would be carried on with a zero identifier, but
 * the header parse has already refused those.
 *
 * At the two secured levels the last four bytes are the integrity code, read
 * out little-endian, and not payload; otherwise the code is reported as zero.
 * Either way the payload length is what the MAC length leaves after the
 * header.
 *
 * A maintenance frame with a manufacturer-specific command id is dropped. A
 * maintenance frame that is not auto-commissioning releases what is queued
 * for transmission (gp_gpdfTransSchedule with a zero identifier, since a
 * maintenance frame carries none), and is passed on as a source-id frame. A
 * reserved security level is dropped, and so is a manufacturer-specific
 * command id in a frame whose level leaves it in the clear.
 */
void dGp_dataInd(void *arg)
{
	dgp_data_ind_t *pInd = (dgp_data_ind_t *)arg;
	gpdId_t         gpdId;
	gp_nwkHdr_t     nwkHdr;
	u8             *pGpdAsdu;
	u8             *pMic;
	u8              hdrLen;
	u8              gpdAsduLen;
	u8              appId;
	u8              cmdId;
	u32             mic;

	memset(&gpdId, 0, sizeof(gpdId_t));
	memset(&nwkHdr, 0, sizeof(gp_nwkHdr_t));

	hdrLen = gpNwkHdrParse(&nwkHdr, pInd->gpMpdu);

	/*
	 * Nothing parsed, or a header that claims the whole frame and leaves no
	 * payload at all.
	 */
	if (!hdrLen || hdrLen >= pInd->gpMpduLen) {
		zb_buf_free(pInd);

		return;
	}

	appId = GP_APP_ID_SRC_ID;

	if (nwkHdr.nwkFrameCtrl.nwkFrameCtrlExtension) {
		appId = nwkHdr.extNwkFrameCtrl.appId;
	}

	if (appId == GP_APP_ID_SRC_ID) {
		gpdId.srcId = nwkHdr.gpdSrcId;
	} else if (appId == GP_APP_ID_GPD) {
		if (pInd->srcAddrMode != ZB_ADDR_64BIT_DEV) {
			zb_buf_free(pInd);

			return;
		}

		memcpy(gpdId.gpdIeeeAddr, pInd->srcAddr, EXT_ADDR_LEN);
	}

	pGpdAsdu = pInd->gpMpdu + hdrLen;

	if (nwkHdr.nwkFrameCtrl.nwkFrameCtrlExtension
	   && nwkHdr.extNwkFrameCtrl.securityLevel > GP_SEC_LEVEL_RESERVED) {
		gpdAsduLen = (u8)(pInd->gpMpduLen - GP_MIC_LEN - hdrLen);

		pMic = pGpdAsdu + gpdAsduLen;
		mic = ((u32)pMic[3] << 24) + ((u32)pMic[2] << 16)
		      + ((u32)pMic[1] << 8) + pMic[0];
	} else {
		gpdAsduLen = (u8)(pInd->gpMpduLen - hdrLen);

		mic = 0;
	}

	cmdId = pGpdAsdu[0];

	if (nwkHdr.nwkFrameCtrl.frameType == GP_NWK_FRAME_TYPE_MAINTENANCE) {
		if ((cmdId & GP_CMD_ID_MANU_SPEC_MASK) == GP_CMD_ID_MANU_SPEC_MASK) {
			zb_buf_free(pInd);

			return;
		}

		if (!nwkHdr.nwkFrameCtrl.autoCommissioning) {
			memset(&gpdId, 0, sizeof(gpdId_t));

			gp_gpdfTransSchedule(nwkHdr.nwkFrameCtrl.frameType,
			                     GP_APP_ID_SRC_ID, gpdId, 0, 0);

			appId = GP_APP_ID_SRC_ID;
		}
	}

	if (nwkHdr.nwkFrameCtrl.nwkFrameCtrlExtension) {
		if (nwkHdr.extNwkFrameCtrl.securityLevel == GP_SEC_LEVEL_RESERVED) {
			zb_buf_free(pInd);

			return;
		}

		if (nwkHdr.extNwkFrameCtrl.securityLevel == GP_SEC_LEVEL_NO_SECURITY
		   || nwkHdr.extNwkFrameCtrl.securityLevel
		      == GP_SEC_LEVEL_4BFC_4BMIC) {
			if ((cmdId & GP_CMD_ID_MANU_SPEC_MASK)
			   == GP_CMD_ID_MANU_SPEC_MASK) {
				zb_buf_free(pInd);

				return;
			}
		}
	}

	gpDataFrameProcess(pInd, &nwkHdr, appId, pGpdAsdu, gpdAsduLen, mic);
}

/*
 * Allocate the next dGP stub handle, cycling through 112..190 as
 * gpDataIndSecReqEntryAdd does.
 */
u8 dGpStubHandleGet(void)
{
	dGpStubHandle++;

	if (dGpStubHandle > DGP_STUB_HANDLE_LAST) {
		dGpStubHandle = DGP_STUB_HANDLE_FIRST;
	}

	return dGpStubHandle;
}

/* The pending security-request slot that went out with `handle', or null. */
gp_data_ind_entry_t *gpDataIndGet(u8 handle)
{
	u8 i;

	for (i = 0; i < GP_SEC_REQ_TBL_SIZE; i++) {
		if (g_gpDataIndSecReqTab[i].used && g_gpDataIndSecReqTab[i].dGpStubHandle == handle) {
			return &g_gpDataIndSecReqTab[i];
		}
	}

	return 0;
}

/* Release a slot's buffer, if it holds one, and blank the slot. */
void gpDataIndSecReqEntryClear(gp_data_ind_entry_t *pEntry)
{
	if (pEntry->buf) {
		zb_buf_free(pEntry->buf);
	}

	memset(pEntry, 0, sizeof(gp_data_ind_entry_t));
}

/* Empty the whole security-request table. */
void gpDataIndSecReqTabInit(void)
{
	u8 i;

	for (i = 0; i < GP_SEC_REQ_TBL_SIZE; i++) {
		gpDataIndSecReqEntryClear(&g_gpDataIndSecReqTab[i]);
	}
}

/*
 * Hand a GP-DATA.indication (the security-request table entry holding it) to
 * the endpoint; with no endpoint callback the entry is cleared instead,
 * which frees the indication.
 */
void gpDataIndSend(void *arg)
{
	if (gpEpCb && gpEpCb->gpDataIndCb) {
		gpEpCb->gpDataIndCb(arg);
	} else {
		gpDataIndSecReqEntryClear(arg);
	}
}

/* Empty the transmit queue. */
void gpTxQueueInit(void)
{
	gpTxQueueListClear(&gpTxQueue);
}

/* Empty the transmit queue: the public name for gpTxQueueInit. */
void gpTxQueueFree(void)
{
	gpTxQueueInit();
}

/*
 * Reset the transmit queue and the security-request table, then register
 * the endpoint's callbacks.
 */
void gpStubCbInit(gp_epCb_t *cb)
{
	gpTxQueueInit();
	gpDataIndSecReqTabInit();

	gpEpCb = cb;
}

/* Put a request into a queue entry, if the entry is free. */
void gpTxQueueListAdd(gp_data_req_pending_t *pGpTxQueueList, gp_data_req_t *pGpDataReq)
{
	if (pGpDataReq && !pGpTxQueueList->used) {
		pGpTxQueueList->buf = pGpDataReq;
		pGpTxQueueList->gpepHandle = pGpDataReq->gpepHandle;
		pGpTxQueueList->used = 1;
	}
}

/* Replace the request an occupied queue entry holds, freeing the old one. */
void gpTxQueueListReplace(gp_data_req_pending_t *pGpTxQueueList, gp_data_req_t *pGpDataReq)
{
	if (pGpTxQueueList->used) {
		if (pGpTxQueueList->buf) {
			zb_buf_free(pGpTxQueueList->buf);
		}

		pGpTxQueueList->buf = pGpDataReq;
		pGpTxQueueList->gpepHandle = pGpDataReq->gpepHandle;
	}
}

/*
 * GP-DATA.request from the endpoint. Only queued transmission (the GPD's
 * receive window) is supported, and only for the two GPD id kinds; a
 * source-id request cannot ask for matching-endpoint transmission. Anything
 * else is dropped. A queued request lives until it is sent.
 */
void gpDataReq(void *arg)
{
	gp_data_req_t *pGpDataReq = (gp_data_req_t *)arg;

	if (!pGpDataReq->txOptions.useGpTxQueue) {
		zb_buf_free(arg);
		return;
	}

	if (pGpDataReq->appId == GP_APP_ID_SRC_ID) {
		pGpDataReq->txOptions.txOnMatchingEndpoint = 0;
	} else if (pGpDataReq->appId != GP_APP_ID_GPD) {
		zb_buf_free(arg);
		return;
	}

	pGpDataReq->gpTxQueueEntryLifetime = GP_TX_QUEUE_ENTRY_LIFETIME_INFINITE;
	gpTxQueueCheck(pGpDataReq);
}

/*
 * From here on this unit uses the word-aligned view of gpTxQueue, and reads
 * its buffer pointer with word loads.
 */
extern gp_data_req_pending_t gpTxQueue __attribute__((aligned(4)));

/*
 * Apply a GP-DATA.request to the transmit queue (A.1.4.1.2). An entry for the
 * same GPD (and, when the request asks for it, the same endpoint) is replaced
 * by an add request or removed by a remove request; otherwise an add takes a
 * free entry, or fails with the queue full. Every outcome is confirmed to the
 * endpoint, and a request the queue does not keep is freed.
 *
 * needBrk is set only by a source-id replace and by a remove: an
 * IEEE-addressed GPD may have one queued entry per endpoint, so the walk goes
 * on after replacing one. With one queue entry the difference never shows.
 */
void gpTxQueueCheck(gp_data_req_t *pGpDataReq)
{
	gp_data_cnf_t gpDataCnf;
	gp_data_req_pending_t *pEntry;
	u8 i;
	u8 freeEntryIdx = GP_TX_QUEUE_MAX_NUM;	/* none free yet */
	u8 gpdLen;
	bool remove = FALSE;
	bool replace = FALSE;
	bool needBrk = FALSE;

	memset(&gpDataCnf, 0, sizeof(gpDataCnf));

	if (pGpDataReq->appId == GP_APP_ID_SRC_ID) {
		gpdLen = SRC_ID_LEN;
	} else if (pGpDataReq->appId == GP_APP_ID_GPD) {
		gpdLen = EXT_ADDR_LEN;
	} else {
		gpdLen = 0;
	}

	for (i = 0; i < GP_TX_QUEUE_MAX_NUM; i++) {
		pEntry = &gpTxQueue + i;	/* &gpTxQueue[i]: the queue has one entry */

		if (!pEntry->used) {
			if (freeEntryIdx == GP_TX_QUEUE_MAX_NUM) {
				freeEntryIdx = i;
			}
			continue;
		}

		if (pEntry->buf->appId == pGpDataReq->appId &&
		   !memcmp(&pEntry->buf->gpdId, &pGpDataReq->gpdId, gpdLen)) {
			if (pGpDataReq->action) {
				if (pGpDataReq->appId == GP_APP_ID_SRC_ID ||
				   !pGpDataReq->txOptions.txOnMatchingEndpoint ||
				   pGpDataReq->endpoint == pEntry->buf->endpoint) {
					gpDataCnf.gpepHandle = pEntry->buf->gpepHandle;
					gpTxQueueListReplace(pEntry, pGpDataReq);
					gpDataCnf.status = GP_DATA_CNF_STATUS_ENTRY_REPLACED;
					gpDataCnfDeliver(gpDataCnf);
					replace = TRUE;
					if (pGpDataReq->appId == GP_APP_ID_SRC_ID) {
						needBrk = TRUE;
					}
				}
			} else {
				if (pGpDataReq->appId != GP_APP_ID_GPD ||
				   !pGpDataReq->txOptions.txOnMatchingEndpoint ||
				   pGpDataReq->endpoint == pEntry->buf->endpoint) {
					gpDataCnf.gpepHandle = pEntry->buf->gpepHandle;
					zb_buf_free(pGpDataReq);
					gpTxQueueListClear(pEntry);
					gpDataCnf.status = GP_DATA_CNF_STATUS_ENTRY_REMOVED;
					gpDataCnfDeliver(gpDataCnf);
					remove = TRUE;
					needBrk = TRUE;
				}
			}
		}

		if (needBrk) {
			break;
		}
	}

	if (!replace && !remove) {
		gpDataCnf.gpepHandle = pGpDataReq->gpepHandle;

		if (freeEntryIdx == GP_TX_QUEUE_MAX_NUM) {
			zb_buf_free(pGpDataReq);
			gpDataCnf.status = pGpDataReq->action ? GP_DATA_CNF_STATUS_TX_QUEUE_FULL
			                                      : GP_DATA_CNF_STATUS_ENTRY_REMOVED;
		} else if (pGpDataReq->action) {
			gpTxQueueListAdd(&gpTxQueue + freeEntryIdx, pGpDataReq);
			gpDataCnf.status = GP_DATA_CNF_STATUS_ENTRY_ADDED;
		} else {
			zb_buf_free(pGpDataReq);
			gpDataCnf.status = GP_DATA_CNF_STATUS_ENTRY_REMOVED;
		}

		gpDataCnfDeliver(gpDataCnf);
	}
}

/*
 * Build the CCM* header ("a" data) of a received GPDF for its security
 * check: both frame-control octets, the source id or endpoint, and the frame
 * counter -- and, at the authentication-only level, the payload too, since
 * that level protects it without encrypting it. The header goes in a fresh
 * buffer the caller frees. Returns GP_SEC_HDR_SUCCESS, GP_SEC_HDR_NO_MEMORY,
 * or GP_SEC_HDR_FAILURE for a level it cannot secure.
 */
u8 gpSecHeaderBuild(gp_data_ind_entry_t *pEntry, u8 **header, u8 *headerLen)
{
	gp_data_ind_t *pGpDataInd = pEntry->buf;
	gp_nwkHdrFrameCtrl_t gpNwkFrameCtrl;
	gp_extNwkFrameCtrl_t extNwkFrameCtrl;
	u8 *pBuf;

	memset(&gpNwkFrameCtrl, 0, sizeof(gpNwkFrameCtrl));
	memset(&extNwkFrameCtrl, 0, sizeof(extNwkFrameCtrl));

	*headerLen = GP_NWK_FC_LEN + GP_EXT_NWK_FC_LEN;
	*headerLen = GP_NWK_FC_LEN + GP_EXT_NWK_FC_LEN + GP_SEC_FRAME_CNT_LEN +
	             ((pGpDataInd->appId == GP_APP_ID_SRC_ID) ? SRC_ID_LEN :
	              (pGpDataInd->appId == GP_APP_ID_GPD) ? GP_ENDPOINT_LEN : 0);

	*(u8 *)&gpNwkFrameCtrl = gpNwkHdrFrameCtrlBuild(GP_NWK_FRAME_TYPE_DATA, pGpDataInd->autoCommissioning,
	                                        pGpDataInd->appId, pGpDataInd->gpdfSecurityLevel,
	                                        pEntry->gpdfSecKey, pGpDataInd->rxAfterTx, 0,
	                                        &extNwkFrameCtrl);

	if (pGpDataInd->gpdfSecurityLevel == GP_SEC_LEVEL_4BFC_4BMIC_ENCRYPTION) {
		*header = ev_buf_allocate(*headerLen);
	} else if (pGpDataInd->gpdfSecurityLevel == GP_SEC_LEVEL_4BFC_4BMIC) {
		*headerLen += pGpDataInd->gpdAsduLen;
		*header = ev_buf_allocate(*headerLen);
	} else {
		return GP_SEC_HDR_FAILURE;
	}

	if (!*header) {
		return GP_SEC_HDR_NO_MEMORY;
	}

	pBuf = *header;

	*pBuf++ = *(u8 *)&gpNwkFrameCtrl;
	*pBuf++ = *(u8 *)&extNwkFrameCtrl;

	if (pGpDataInd->appId == GP_APP_ID_SRC_ID) {
		*pBuf++ = (u8)(pGpDataInd->srcId);
		*pBuf++ = (u8)(pGpDataInd->srcId >> 8);
		*pBuf++ = (u8)(pGpDataInd->srcId >> 16);
		*pBuf++ = (u8)(pGpDataInd->srcId >> 24);
	} else if (pGpDataInd->appId == GP_APP_ID_GPD) {
		*pBuf++ = pGpDataInd->endpoint;
	}

	*pBuf++ = (u8)(pGpDataInd->gpdSecFrameCnt);
	*pBuf++ = (u8)(pGpDataInd->gpdSecFrameCnt >> 8);
	*pBuf++ = (u8)(pGpDataInd->gpdSecFrameCnt >> 16);
	*pBuf++ = (u8)(pGpDataInd->gpdSecFrameCnt >> 24);

	if (pGpDataInd->gpdfSecurityLevel == GP_SEC_LEVEL_4BFC_4BMIC) {
		memcpy(pBuf, pGpDataInd->gpdAsdu, pGpDataInd->gpdAsduLen);
	}

	return GP_SEC_HDR_SUCCESS;
}

/*
 * Build the CCM* nonce for a GPDF (A.1.5.3.2) in `nonce'. A source id fills
 * the address twice, except that an outgoing frame zeroes its first half; an
 * IEEE address fills it once, and an outgoing frame marks the control
 * octet. Returns GP_NONCE_SUCCESS, or GP_NONCE_INVALID_APP_ID.
 */
u8 gpSecNonceBuild(u8 isOutgoingMsg, u8 appId, gpdId_t gpdId, u32 frameCounter, u8 *nonce)
{
	u32 srcId = gpdId.srcId;

	nonce[GP_NONCE_SEC_CTRL_POS] = GP_NONCE_SEC_CTRL;

	if (appId == GP_APP_ID_SRC_ID) {
		nonce[4] = (u8)srcId;
		nonce[5] = (u8)(srcId >> 8);
		nonce[6] = (u8)(srcId >> 16);
		nonce[7] = (u8)(srcId >> 24);

		if (isOutgoingMsg) {
			memset(nonce, 0, SRC_ID_LEN);
		} else {
			nonce[0] = (u8)srcId;
			nonce[1] = (u8)(srcId >> 8);
			nonce[2] = (u8)(srcId >> 16);
			nonce[3] = (u8)(srcId >> 24);
		}
	} else if (appId == GP_APP_ID_GPD) {
		memcpy(nonce, gpdId.gpdIeeeAddr, EXT_ADDR_LEN);

		if (isOutgoingMsg) {
			nonce[GP_NONCE_SEC_CTRL_POS] = GP_NONCE_SEC_CTRL_OUTGOING_APP_ID_GP;
		}
	} else {
		return GP_NONCE_INVALID_APP_ID;
	}

	nonce[8] = frameCounter;
	nonce[9] = frameCounter >> 8;
	nonce[10] = frameCounter >> 16;
	nonce[11] = frameCounter >> 24;

	return GP_NONCE_SUCCESS;
}

/*
 * Check (and, at the encrypting level, decrypt in place) the received GPDF
 * held by pEntry with `pKey' (A.1.5.4.3). Returns GP_CCM_SUCCESS or
 * GP_CCM_FAILURE; a frame that fails keeps its payload and MIC as they
 * arrived. An unsecured frame succeeds untouched.
 */
u8 gpCcmStar(gp_data_ind_entry_t *pEntry, u8 *pKey)
{
	gp_data_ind_t *pGpDataInd = pEntry->buf;
	u32 mic = pGpDataInd->mic;
	u8 *header = 0;
	u8 headerLen = 0;
	gpdId_t gpdId;
	u8 nonce[GP_NONCE_LEN];
	u8 status = GP_CCM_SUCCESS;
	u8 *pData;
	u8 dataLen;

	memset(&gpdId, 0, sizeof(gpdId));
	memset(nonce, 0, sizeof(nonce));

	if (pGpDataInd->gpdfSecurityLevel == GP_SEC_LEVEL_NO_SECURITY) {
		return status;
	}

	if (pGpDataInd->appId == GP_APP_ID_SRC_ID) {
		gpdId.srcId = pGpDataInd->srcId;
	} else if (pGpDataInd->appId == GP_APP_ID_GPD) {
		memcpy(gpdId.gpdIeeeAddr, pGpDataInd->srcAddr, EXT_ADDR_LEN);
	} else {
		return GP_CCM_FAILURE;
	}

	gpSecNonceBuild(FALSE, pGpDataInd->appId, gpdId, pGpDataInd->gpdSecFrameCnt, nonce);

	gpSecHeaderBuild(pEntry, &header, &headerLen);

	if (pGpDataInd->gpdfSecurityLevel == GP_SEC_LEVEL_4BFC_4BMIC) {
		aes_ccmDecTran(GP_MIC_LEN, pKey, nonce, 0, 0, header, headerLen, (u8 *)&pGpDataInd->mic);

		if (aes_ccmDecAuthTran(GP_MIC_LEN, pKey, nonce, 0, 0, header, headerLen, (u8 *)&pGpDataInd->mic)) {
			pGpDataInd->mic = mic;
			status = GP_CCM_FAILURE;
		}
	} else if (pGpDataInd->gpdfSecurityLevel == GP_SEC_LEVEL_4BFC_4BMIC_ENCRYPTION) {
		dataLen = pGpDataInd->gpdAsduLen;
		pData = ev_buf_allocate(dataLen);

		if (!pData && dataLen) {
			status = GP_CCM_FAILURE;
		} else {
			memcpy(pData, pGpDataInd->gpdAsdu, dataLen);

			aes_ccmDecTran(GP_MIC_LEN, pKey, nonce, pGpDataInd->gpdAsdu, pGpDataInd->gpdAsduLen,
			               header, headerLen, (u8 *)&pGpDataInd->mic);

			if (aes_ccmDecAuthTran(GP_MIC_LEN, pKey, nonce, pGpDataInd->gpdAsdu, pGpDataInd->gpdAsduLen,
			                      header, headerLen, (u8 *)&pGpDataInd->mic)) {
				memcpy(pGpDataInd->gpdAsdu, pData, dataLen);
				pGpDataInd->mic = mic;
				status = GP_CCM_FAILURE;
			}

			if (pData) {
				ev_buf_free(pData);
			}
		}
	} else {
		status = GP_CCM_FAILURE;
	}

	if (header) {
		ev_buf_free(header);
	}

	return status;
}

/* Strip the GPD command id off the front of the payload into its own field. */
static inline void gpDataIndCmdIdTake(gp_data_ind_t *pGpDataInd)
{
	pGpDataInd->gpdCmdId = *pGpDataInd->gpdAsdu;
	pGpDataInd->gpdAsdu++;
	pGpDataInd->gpdAsduLen--;
}

/* Pass a frame up with `status', its command id stripped off. */
static inline void gpDataIndPost(gp_data_ind_entry_t *pEntry, gp_data_ind_t *pGpDataInd, u8 status)
{
	pGpDataInd->status = status;
	gpDataIndCmdIdTake(pGpDataInd);
	tl_zbTaskPost(gpDataIndSend, pEntry);
}

/*
 * GP-SEC.response from the endpoint (A.1.5.4.3). The frame waiting under the
 * response's handle is checked with the supplied key when the endpoint found
 * one, passed up unchecked or dropped as it says, and -- unless it was
 * dropped -- answered in the GPD's receive window if it asked for that
 * (RxAfterTx), by releasing what is queued for it.
 */
void gpSecRsp(void *arg)
{
	gp_sec_rsp_t *pRsp = (gp_sec_rsp_t *)arg;
	gp_data_ind_entry_t *pEntry;
	gp_data_ind_t *pGpDataInd;
	gpdId_t gpdID;
	u8 appID;

	pEntry = gpDataIndGet(pRsp->dgpStubHandle);
	if (!pEntry) {
		/* No frame is waiting under this handle. */
		zb_buf_free(arg);
		return;
	}

	pEntry->buf->gpdfKeyType = pRsp->gpdfKeyType;

	switch (pRsp->status) {
	case GP_SEC_RSP_STATUS_MATCH:
		if (gpCcmStar(pEntry, pRsp->gpdKey) == GP_CCM_FAILURE) {
			gpDataIndPost(pEntry, pEntry->buf, GP_DATA_IND_STATUS_AUTH_FAILURE);
		} else {
			pGpDataInd = pEntry->buf;
			gpDataIndCmdIdTake(pGpDataInd);
			if (GPD_CMD_ID_IS_INVALID(pGpDataInd->gpdCmdId)) {
				zb_buf_free(arg);
				gpDataIndSecReqEntryClear(pEntry);
				return;
			}
			if (pGpDataInd->gpdfSecurityLevel != GP_SEC_LEVEL_NO_SECURITY) {
				pGpDataInd->status = GP_DATA_IND_STATUS_SEC_SUCCESS;
			} else {
				pGpDataInd->status = GP_DATA_IND_STATUS_NO_SECURITY;
			}
			tl_zbTaskPost(gpDataIndSend, pEntry);
		}
		break;

	case GP_SEC_RSP_STATUS_DROP_FRAME:
		zb_buf_free(arg);
		gpDataIndSecReqEntryClear(pEntry);
		return;

	case GP_SEC_RSP_STATUS_PASS_UNPROCESSED:
		gpDataIndPost(pEntry, pEntry->buf, GP_DATA_IND_STATUS_UNPROCESSED);
		break;

	case GP_SEC_RSP_STATUS_TX_THEN_DROP:
		if (gpCcmStar(pEntry, pRsp->gpdKey) == GP_CCM_FAILURE) {
			gpDataIndPost(pEntry, pEntry->buf, GP_DATA_IND_STATUS_AUTH_FAILURE);
		} else {
			pGpDataInd = pEntry->buf;
			gpDataIndCmdIdTake(pGpDataInd);
			if (GPD_CMD_ID_IS_INVALID(pGpDataInd->gpdCmdId)) {
				zb_buf_free(arg);
				gpDataIndSecReqEntryClear(pEntry);
				return;
			}
			gpDataIndSecReqEntryClear(pEntry);
		}
		break;

	default:
		break;
	}

	zb_buf_free(arg);

	/* A GPD that keeps its receiver on after this frame gets what is queued. */
	pGpDataInd = pEntry->buf;
	if (pGpDataInd && pGpDataInd->rxAfterTx) {
		appID = pGpDataInd->appId;
		memset(&gpdID, 0, sizeof(gpdID));

		if (appID == GP_APP_ID_SRC_ID) {
			gpdID.srcId = pGpDataInd->srcId;
		} else {
			memcpy(gpdID.gpdIeeeAddr, pGpDataInd->srcAddr, EXT_ADDR_LEN);
		}

		gp_gpdfTransSchedule(GP_NWK_FRAME_TYPE_DATA, appID, gpdID, pGpDataInd->endpoint, TRUE);
	}
}

/*
 * Build the GPDF for the queued request in pEntry and post it, after
 * GP_CGP_DATA_REQ_DELAY_MS, to the cGP stub as a CGP-DATA.request.
 *
 * One buffer, two structures: the request arrives as a gp_data_req_t and
 * leaves as a cgp_data_req_t in the same memory. The device id sits at +8 in
 * the request and the source address at +8 in what replaces it, so the id is
 * copied out first; the handle and the two transmit options are read out
 * for the same reason.
 *
 * A maintenance frame carries no extended frame control: the null pointer
 * leaves the extension bit clear, and with no application id the addressing
 * falls to the source-id case. A data frame passes the request's
 * application id. Both ask for direction one, towards the device, the only
 * direction this stack sends in.
 *
 * gp_gpdfCreat returns the frame start, which becomes the MPDU pointer; the
 * cGP request is then taken from the entry again. The addressing follows
 * the application id: a source-id device has no address to send to, so the
 * frame is broadcast (PAN id and short address 0xffff); an IEEE-addressed
 * one is sent to the saved id. The buffer header's handle is set to the
 * request's handle, which is what the MAC confirm is matched against.
 *
 * The three locals are cleared with memset, as the SDK's
 * TL_SETSTRUCTCONTENT(s, 0) does.
 */
void gp_gpdfGenerate(gp_data_req_pending_t *pEntry, u8 frameType)
{
	gp_data_req_t  *pReq;
	cgp_data_req_t *pCgpReq;
	u8 *pMpdu;
	gpdId_t gpdId;
	gp_nwkHdrFrameCtrlVal_t nwkFrameCtrl;
	gp_extNwkFrameCtrlVal_t extNwkFrameCtrl;
	u8 gpMpduLen;
	u8 gpepHandle;
	u8 useCSMACA;
	u8 useMACACK;

	memset(&gpdId, 0, sizeof(gpdId));
	memset(&nwkFrameCtrl, 0, sizeof(nwkFrameCtrl));
	memset(&extNwkFrameCtrl, 0, sizeof(extNwkFrameCtrl));

	pReq = pEntry->buf;

	memcpy(&gpdId, &pReq->gpdId, sizeof(gpdId));

	gpepHandle = pReq->gpepHandle;

	useCSMACA = pReq->txOptions.useCSMACA;
	useMACACK = pReq->txOptions.useMACACK;

	if (frameType == GP_NWK_FRAME_TYPE_MAINTENANCE) {
		nwkFrameCtrl.v = gpNwkHdrFrameCtrlBuild(
			GP_NWK_FRAME_TYPE_MAINTENANCE, 0, GP_APP_ID_SRC_ID, 0, 0, 0,
			GP_NWK_FC_DIRECTION_TO_GPD, 0);
	} else {
		nwkFrameCtrl.v = gpNwkHdrFrameCtrlBuild(
			frameType, 0, pReq->appId, 0, 0, 0,
			GP_NWK_FC_DIRECTION_TO_GPD, &extNwkFrameCtrl.f);
	}

	gpMpduLen = 0;

	pMpdu = gp_gpdfCreat(pEntry->buf, nwkFrameCtrl, extNwkFrameCtrl, 0, 0,
	                     &gpMpduLen);

	pCgpReq = (cgp_data_req_t *)pEntry->buf;

	pCgpReq->gpMpdu = pMpdu;

	pCgpReq->gpMpduLen = gpMpduLen;

	pCgpReq->srcPanId = g_zbInfo.nwkNib.panId;

	pCgpReq->dstPanId = 0xffff;

	pCgpReq->srcAddrMode = 0;

	if (extNwkFrameCtrl.f.appId == GP_APP_ID_SRC_ID) {
		pCgpReq->dstAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;

		/* A source-id device has no address of its own to send to. */
		pCgpReq->dstAddr[0] = (u8)MAC_SHORT_ADDR_BROADCAST;
		pCgpReq->dstAddr[1] = (u8)(MAC_SHORT_ADDR_BROADCAST >> 8);
	} else if (extNwkFrameCtrl.f.appId == GP_APP_ID_GPD) {
		pCgpReq->dstAddrMode = ZB_ADDR_64BIT_DEV;

		memcpy(pCgpReq->dstAddr, &gpdId, sizeof(gpdId));
	}

	pCgpReq->gpMpduHandle = gpepHandle;

	pCgpReq->txOptions.useCSMACA = useCSMACA;
	pCgpReq->txOptions.useMACACK = useMACACK;

	((zb_buf_t *)pEntry->buf)->hdr.handle = gpepHandle;

	ev_timer_taskPost(cGp_dataReq, pCgpReq, GP_CGP_DATA_REQ_DELAY_MS);
}

/*
 * Assemble the frame-control octets of a GPDF (A.1.4.1.1 and A.1.4.1.2).
 *
 * The basic octet is the return value and the extended one is written
 * through pExtNwkFrameCtrl, because a GPDF carries the extended octet only
 * when it has something to say in it. A caller with nothing to say passes
 * null and the extension bit stays clear: the octet starts from zero, so
 * the bit is set only inside the test. The protocol version is always 3.
 * Any non-zero key selector sets the securityKey bit.
 *
 * Kept out of line (noinline): its callers in this file call it.
 */
__attribute__((noinline))
u8 gpNwkHdrFrameCtrlBuild(u8 frameType, u8 autoCommissioning, u8 appId,
                          u8 securityLevel, u8 securityKey, u8 rxAfterTx,
                          u8 direction, gp_extNwkFrameCtrl_t *pExtNwkFrameCtrl)
{
	gp_nwkHdrFrameCtrl_t nwkFrameCtrl = {0};

	nwkFrameCtrl.frameType = frameType;
	nwkFrameCtrl.protocolVer = GP_ZB_PROTOCOL_VERSION;
	nwkFrameCtrl.autoCommissioning = autoCommissioning;

	if (pExtNwkFrameCtrl) {
		nwkFrameCtrl.nwkFrameCtrlExtension = 1;

		pExtNwkFrameCtrl->appId = appId;
		pExtNwkFrameCtrl->securityLevel = securityLevel;
		pExtNwkFrameCtrl->securityKey = securityKey ? 1 : 0;
		pExtNwkFrameCtrl->rxAfterTx = rxAfterTx;
		pExtNwkFrameCtrl->direction = direction;
	}

	return *(u8 *)&nwkFrameCtrl;
}

/*
 * Read the Green Power NWK header (A.1.4.1) of the received frame pFrame
 * into pNwkHdr. Returns the number of octets it takes, or zero for a frame
 * this stack will not look at -- a header is never empty, so the two do not
 * overlap.
 *
 * Everything after the first octet is optional, each part present only when
 * something already read says so, so the header is walked with a cursor.
 *
 * Two application ids are accepted, SrcID (0) and IEEE address (2), and the
 * rest refused. A frame whose direction bit says it travels towards a
 * device is refused too: this stack is on the receiving side.
 *
 * The source id is read for a source-id data frame, or a source-id
 * maintenance frame that carries the extended octet; the endpoint for an
 * IEEE-addressed frame. The frame counter is read for the two security
 * levels above the reserved one, both of which begin with a four-byte frame
 * counter ("4BFC"). The length is the distance the cursor moved.
 */
u8 gpNwkHdrParse(gp_nwkHdr_t *pNwkHdr, u8 *pFrame)
{
	u8 *pCur = pFrame + 1;
	u8  appId = GP_APP_ID_SRC_ID;

	pNwkHdr->nwkFrameCtrl = *(gp_nwkHdrFrameCtrl_t *)pFrame;

	if (pNwkHdr->nwkFrameCtrl.nwkFrameCtrlExtension) {
		pNwkHdr->extNwkFrameCtrl = *(gp_extNwkFrameCtrl_t *)(pFrame + 1);

		if (pNwkHdr->extNwkFrameCtrl.appId != GP_APP_ID_SRC_ID
		   && pNwkHdr->extNwkFrameCtrl.appId != GP_APP_ID_GPD) {
			return 0;
		}

		if (pNwkHdr->extNwkFrameCtrl.direction) {
			return 0;
		}

		pCur++;

		appId = pNwkHdr->extNwkFrameCtrl.appId;
	}

	if (appId == GP_APP_ID_SRC_ID
	   && (pNwkHdr->nwkFrameCtrl.frameType == GP_NWK_FRAME_TYPE_DATA
	       || (pNwkHdr->nwkFrameCtrl.frameType == GP_NWK_FRAME_TYPE_MAINTENANCE
	           && pNwkHdr->nwkFrameCtrl.nwkFrameCtrlExtension))) {
		memcpy(&pNwkHdr->gpdSrcId, pCur, sizeof(pNwkHdr->gpdSrcId));

		pCur += sizeof(pNwkHdr->gpdSrcId);
	}

	if (appId == GP_APP_ID_GPD) {
		pNwkHdr->endpoint = *pCur;

		pCur++;
	}

	if (pNwkHdr->nwkFrameCtrl.nwkFrameCtrlExtension
	   && pNwkHdr->extNwkFrameCtrl.securityLevel > GP_SEC_LEVEL_RESERVED) {
		memcpy(&pNwkHdr->secFrameCnt, pCur, sizeof(pNwkHdr->secFrameCnt));

		pCur += sizeof(pNwkHdr->secFrameCnt);
	}

	return pCur - pFrame;
}

/*
 * Process a parsed GPDF (from dGp_dataInd): convert the cGP indication in
 * place into a GP-DATA.indication, park it in the security-request table,
 * and post a GP-SEC.request to the endpoint asking how to secure it
 * (A.1.5.4.1). The full incoming indication is copied first, because its
 * IEEE source address has to survive the buffer being cleared.
 *
 * The frame counter reported is the header's at a secured level and the MAC
 * sequence number otherwise. With no buffer for the request, or no free
 * table slot, the frame is dropped. A failure to post the request is
 * ignored; the table entry still owns the frame.
 */
void gpDataFrameProcess(dgp_data_ind_t *ind, gp_nwkHdr_t *header, u8 appId,
                       u8 *payload, u8 length, u32 mic)
{
	dgp_data_ind_t saved;
	gp_data_ind_t *output = (void *)ind;
	gp_sec_req_t *request;
	gp_data_ind_entry_t *entry;
	u16 panId;
	u8 addressMode, lqi, sequence;
	s8 rssi;

	memcpy(&saved, ind, sizeof(saved));
	panId = ind->srcPanId;
	addressMode = ind->srcAddrMode;
	rssi = ind->rssi;
	lqi = ind->lqi;
	sequence = ind->seqNum;
	memset(output, 0, sizeof(*output));
	output->status = GP_DATA_IND_STATUS_NO_SECURITY;
	output->rssi = rssi;
	output->lqi = lqi;
	output->seqNum = sequence;
	output->srcAddrMode = addressMode;
	output->srcPanId = panId;
	memcpy(output->srcAddr, saved.srcAddr, 8);
	output->appId = appId;
	output->gpdfSecurityLevel = header->nwkFrameCtrl.nwkFrameCtrlExtension
		? header->extNwkFrameCtrl.securityLevel : 0;
	output->gpdfKeyType = 0;
	output->autoCommissioning = header->nwkFrameCtrl.autoCommissioning;
	output->rxAfterTx = header->nwkFrameCtrl.nwkFrameCtrlExtension
		? header->extNwkFrameCtrl.rxAfterTx : 0;
	output->srcId = header->gpdSrcId;
	output->endpoint = header->endpoint;
	output->gpdSecFrameCnt = output->gpdfSecurityLevel ? header->secFrameCnt : sequence;
	output->gpdCmdId = payload[0];
	output->gpdAsdu = payload;
	output->gpdAsduLen = length;
	output->mic = mic;
	output->frameType = header->nwkFrameCtrl.frameType;

	request = zb_buf_allocate();
	if (!request) {
		zb_buf_free(ind);
		return;
	}
	entry = gpDataIndSecReqEntryAdd(output);
	if (!entry) {
		zb_buf_free(request);
		zb_buf_free(ind);
		return;
	}
	entry->gpdfSecKey = header->nwkFrameCtrl.nwkFrameCtrlExtension
		? header->extNwkFrameCtrl.securityKey : 0;
	entry->gpdfSecLevel = header->nwkFrameCtrl.nwkFrameCtrlExtension
		? header->extNwkFrameCtrl.securityLevel : 0;
	memset(request, 0, sizeof(*request));
	request->appId = appId;
	if (appId == GP_APP_ID_SRC_ID) {
		request->gpdId.srcId = header->gpdSrcId;
	} else if (appId == GP_APP_ID_GPD) {
		memcpy(request->gpdId.gpdIeeeAddr, saved.srcAddr, 8);
		request->endpoint = output->endpoint;
	}
	request->gpdfSecurityLevel = header->nwkFrameCtrl.nwkFrameCtrlExtension
		? header->extNwkFrameCtrl.securityLevel : 0;
	request->gpdfKeyType = header->nwkFrameCtrl.nwkFrameCtrlExtension
		? header->extNwkFrameCtrl.securityKey : 0;
	request->gpdSecFrameCnt = request->gpdfSecurityLevel ? header->secFrameCnt : sequence;
	request->dgpStubHandle = entry->dGpStubHandle;
	tl_zbTaskPost(gpSecReqSend, request);
}

/*
 * The device has opened its receive window (it sent a frame with RxAfterTx,
 * or a maintenance frame): send what is queued for it, if anything.
 *
 * The queue is walked -- it has one entry (GP_TX_QUEUE_MAX_NUM) -- and an
 * entry is sent if it is in use and holds a request for this device: same
 * application id and the same identity, compared over four bytes for a
 * source id or eight for an IEEE address. An application id that is
 * neither returns at once. For an IEEE-addressed device the endpoint must
 * match too, unless the caller passes GP_ENDPOINT_ANY.
 *
 * CSMA-CA and the MAC acknowledgement are switched off on the way out: the
 * device's receive window is a few milliseconds wide and closes whether or
 * not the frame gets out, so backing off for a busy channel or waiting for
 * an acknowledgement would spend the window rather than use it.
 *
 * The fifth argument is not read; the one caller that passes it, dGp_dataInd,
 * passes zero.
 */
void gp_gpdfTransSchedule(u8 frameType, u8 appId, gpdId_t gpdId, u8 endpoint,
                          u8 unusedZero)
{
	gp_data_req_pending_t *pEntry;
	u8 gpdIdLen;
	u8 i;

	if (appId == GP_APP_ID_SRC_ID) {
		gpdIdLen = SRC_ID_LEN;
	} else if (appId == GP_APP_ID_GPD) {
		gpdIdLen = EXT_ADDR_LEN;
	} else {
		return;
	}

	for (i = 0; i < GP_TX_QUEUE_MAX_NUM; i++) {
		pEntry = &gpTxQueue + i;	/* &gpTxQueue[i]: the queue has one entry */

		if (pEntry->used && pEntry->buf->appId == appId
		   && !memcmp(&pEntry->buf->gpdId, &gpdId, gpdIdLen)) {
			if (appId == GP_APP_ID_GPD) {
				if (endpoint != GP_ENDPOINT_ANY
				   && pEntry->buf->endpoint != endpoint) {
					continue;
				}
			}

			pEntry->buf->txOptions.useCSMACA = 0;
			pEntry->buf->txOptions.useMACACK = 0;

			gp_gpdfGenerate(pEntry, frameType);
		}
	}
}

/*
 * Take a free slot in the security-request table for the indication in pBuf,
 * a frame waiting for the endpoint to supply a key, and stamp it with a fresh
 * handle (cycling through DGP_STUB_HANDLE_FIRST..LAST). Returns the slot, or
 * null if all four are taken; the caller then drops the frame.
 *
 * The table is walked from the bottom and the first free slot wins; a slot
 * is held until gpSecRsp releases it. It is marked taken before anything else
 * is written into it. The security fields are filled in by the caller.
 */
gp_data_ind_entry_t *gpDataIndSecReqEntryAdd(void *pBuf)
{
	u8 i;

	for (i = 0; i < GP_SEC_REQ_TBL_SIZE; i++) {
		if (!g_gpDataIndSecReqTab[i].used) {
			g_gpDataIndSecReqTab[i].used = 1;

			g_gpDataIndSecReqTab[i].buf = pBuf;

			g_gpDataIndSecReqTab[i].timeout = GP_DATA_IND_TIMEOUT_INIT;

			dGpStubHandle++;

			if (dGpStubHandle > DGP_STUB_HANDLE_LAST) {
				dGpStubHandle = DGP_STUB_HANDLE_FIRST;
			}

			g_gpDataIndSecReqTab[i].dGpStubHandle = dGpStubHandle;

			return &g_gpDataIndSecReqTab[i];
		}
	}

	return 0;
}

/*
 * Empty a transmit queue entry: free its buffer if it has one, then clear
 * the whole entry, the pointer included, so that clearing it twice is
 * harmless. The entry has no alignment guarantee, so the pointer is read and
 * written a byte at a time.
 */
void gpTxQueueListClear(gp_data_req_pending_t *pEntry)
{
	if (pEntry->buf) {
		zb_buf_free(pEntry->buf);
	}

	pEntry->buf = 0;
	pEntry->gpepHandle = 0;
	pEntry->used = 0;
}

/*
 * Hand a GP-SEC.request to the endpoint's security callback, or free it if
 * the endpoint registered none.
 */
void gpSecReqSend(void *pBuf)
{
	if (!gpEpCb || !gpEpCb->gpSecReqCb) {
		zb_buf_free(pBuf);

		return;
	}

	gpEpCb->gpSecReqCb(pBuf);
}
