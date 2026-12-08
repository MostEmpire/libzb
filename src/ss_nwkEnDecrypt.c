/*
 * ss_nwkEnDecrypt.c -- NWK frame encryption and decryption.
 *
 * NWK-layer frame security (Zigbee spec 4.3.1): ss_nwkSecureFrame secures an
 * outgoing frame with the active network key, and ss_nwkDecryptFrame checks
 * and decrypts an incoming one, maintaining each neighbour's incoming frame
 * counter and promoting an unauthenticated child once one of its frames
 * authenticates. Both use the CCM* engine in ss_tlCCM.c at security level 5
 * (encryption with a 32-bit MIC) and the network keys held by
 * ss_zdoSecurityME.c. Interface: ss_nwk_crypto.h.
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
#include "nwk_addr_map.h"   /* zb_address_ieee_by_short_u16 */
#include "zb_storage.h"       /* g_zero_addr */
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_string.h"
#include "zb_info.h"
#include "ss_nwk_crypto.h"

/* ss_secCtrl_t, the security control byte, shared with ss_apsEnDecrypt.c. */
#include "ss_sec_ctrl.h"
#include "nwk_addr_conflict.h"
#include "ss_tlCCM.h"
#include "ss_zdoSecurityME.h"
#include "zb_api_fns.h"
#include "zdo_nwk_manager.h"
#include "sdk_nwk.h"

/*
 * The NWK auxiliary security header (spec 4.5.1): the APS one plus a key
 * sequence number. The extended source address is always present in a NWK
 * frame, which is why extNonce is set unconditionally here where the APS
 * version has to decide.
 */
typedef struct {
	ss_secCtrl_t secCtrl;       /* +0  */
	u32 frameCounter;           /* +1, unaligned by construction */
	u8  srcAddr[8];             /* +5  */
	u8  keySeqNum;              /* +13 */
} ss_nwkAuxHdr_t;              /* 14 */

/* The complete MAC request, passed directly from nwk_tx. */
#include "mac_request.h"

#include "ss_info_base.h"
#include "sdk_zb_config.h"
#include "mac_data_primitives.h"
#include "nwk_neighbor.h"
#include "sys_diags.h"
#include "zb_buffer_model.h"
#include "nwk_nlme_types.h"      /* nlme_nwkStatus_ind_t */

#define SS_NWK_AUX_HDR_LEN              14

#define SS_STATUS_OK                    0
#define SS_STATUS_FAIL                  1

/* NWK status codes (spec 3.4.3.3) and neighbour-table relationships. */
#define NWK_COMMAND_STATUS_BAD_FRAME_COUNTER        0x11
#define NWK_COMMAND_STATUS_BAD_KEY_SEQUENCE_NUMBER  0x12
#define NWK_RELATIONSHIP_CHILD                      1
#define NWK_RELATIONSHIP_SIBLING                    2
#define NWK_RELATIONSHIP_UNAUTH_CHILD               5

/*
 * Encrypt a NWK frame in place and fill in its auxiliary header, using the
 * active network key. hdrLen is the length of the NWK header including the
 * 14-byte auxiliary header at its end. Returns SS_STATUS_OK, or
 * SS_STATUS_FAIL when the key cannot be found or CCM* fails.
 *
 * The header is built on the stack and copied into the frame rather than
 * written there directly: the nonce is assembled from the same fields
 * afterwards, and the copy in the frame has its security level cleared before
 * it goes out (spec 4.3.1.1: the level is implicit on the air and the receiver
 * restores it before authenticating). The local copy keeps level 5 for the
 * CCM* nonce.
 *
 * The frame counter is consumed here, at the point of no return, rather than
 * after a successful send. It must never repeat for a given key -- a repeat
 * lets a listener replay a frame -- and losing a value to a frame that never
 * goes out is the cheap failure.
 *
 * A missing key is reported rather than recovered from. The key sequence
 * number came from the security information base a moment ago, so a lookup
 * that fails means the key set has changed underneath this frame, and the
 * frame is dropped for the upper layer to decide.
 */
u8 ss_nwkSecureFrame(void *arg, u8 hdrLen)
{
	zb_mscp_data_req_t  *pBuf = arg;
	ss_nwkAuxHdr_t  auxHdr;
	ss_ccmNonce_t   nonce;
	u32 frameCounter;
	u8  keySeqNum;
	u8  auxOffset;
	u8 *pKey;
	u8  status = SS_STATUS_FAIL;
	u8  encLen;              /* ciphertext plus MIC, 0 on failure */

	memset(&auxHdr, 0, sizeof(ss_nwkAuxHdr_t));

	auxHdr.secCtrl.keyId    = SS_SECUR_NWK_KEY;
	auxHdr.secCtrl.extNonce = 1;

	frameCounter = ss_ib.outgoingFrameCounter;

	auxHdr.frameCounter = frameCounter;

	ss_ib.outgoingFrameCounter = frameCounter + 1;

	keySeqNum = ss_ib.activeKeySeqNum;

	auxHdr.keySeqNum = keySeqNum;

	memcpy(auxHdr.srcAddr, g_zbInfo.macPib.extAddress, 8);

	auxHdr.secCtrl.secLevel = SS_SEC_LEVEL_ENC_MIC32;

	auxOffset = hdrLen - SS_NWK_AUX_HDR_LEN;

	memcpy(pBuf->msdu + auxOffset, &auxHdr, SS_NWK_AUX_HDR_LEN);

	pKey = ss_zdoGetNwkKeyBySeqNum(keySeqNum);

	if (!pKey) {
		return status;
	}

	nonce.frameCounter = frameCounter;
	nonce.secCtrl      = *(u8 *)&auxHdr.secCtrl;

	memcpy(nonce.srcAddr, auxHdr.srcAddr, 8);

	encLen = ss_ccmEncryption(pKey, (u8 *)&nonce, hdrLen, pBuf->msdu,
	                          (u8)(pBuf->msduLength - hdrLen),
	                          pBuf->msdu + hdrLen);

	if (!encLen) {
		return status;
	}

	pBuf->msduLength = encLen + hdrLen;

	((ss_nwkAuxHdr_t *)(pBuf->msdu + auxOffset))->secCtrl.secLevel = 0;

	status = SS_STATUS_OK;

	return status;
}

/*
 * Check, authenticate and decrypt an incoming secured NWK frame in place
 * (spec 4.3.1.2). arg is the MCPS data indication, frame its NWK frame of
 * frameLen bytes with a NWK header (auxiliary header included) of hdrLen.
 * The fifth argument, the caller's parsed header, is ignored; lqi is the
 * frame's link quality. Returns SS_STATUS_OK when the frame is good and
 * SS_STATUS_FAIL otherwise.
 *
 * In order:
 *
 *   * The implicit security level 5 is written back into the frame's
 *     auxiliary header before anything is validated, since it is part of the
 *     authenticated data.
 *   * A payload of 3 bytes or fewer (compared as a signed byte) is dropped.
 *   * When the sender's short address maps to a known IEEE address that
 *     differs from the auxiliary header's source, the frame is dropped.
 *   * A known neighbour has its LQI averaged with this frame's, even if the
 *     frame later fails. The neighbour's stored incoming counter is the
 *     next value expected, one past the last accepted frame's (spec
 *     4.3.1.2). A counter of 0xffffffff (exhausted: one past it cannot be
 *     stored) and, under the active key, a counter below the stored one are
 *     reported as NWK status "bad frame counter", so a repeated counter is
 *     refused as a replay.
 *   * An unknown key sequence number, or one numerically below the active
 *     one, is reported as "bad key sequence number".
 *   * CCM* authentication and decryption; a failure is dropped.
 *   * Only after authentication: the neighbour's age is reset, its counter
 *     set to the received one plus one, and an unauthenticated child is
 *     promoted -- to sibling if it is a router, to child (and stored in the
 *     child table) if an end device.
 *   * A frame under a newer key switches to that key, unless a key switch
 *     is waiting for a rejoin.
 *   * Address-conflict detection runs on the sender; a detected conflict
 *     drops the frame, and the conflict helper keeps the buffer it was
 *     given.
 *
 * Buffer ownership: a dropped frame's buffer is freed; a status indication
 * reuses the original buffer and posts it to zdo_nlme_status_indication; on
 * success the buffer stays with the caller.
 */
u8 ss_nwkDecryptFrame(void *arg, u8 hdrLen, u8 frameLen, u8 *frame,
                      nwk_hdr_t *header, u8 lqi)
{
	zb_mscp_data_ind_t *ind = arg;
	nlme_nwkStatus_ind_t *status = arg;
	ss_nwkAuxHdr_t aux;
	ss_ccmNonce_t nonce;
	u8 mappedExtAddr[8];
	tl_zb_normal_neighbor_entry_t *neighbor;
	u8 *key;
	void *conflict;
	u8 auxOffset = hdrLen - SS_NWK_AUX_HDR_LEN;
	u8 messageLen;
	u16 sender;

	((ss_nwkAuxHdr_t *)(frame + auxOffset))->secCtrl.secLevel = SS_SEC_LEVEL_ENC_MIC32;
	memcpy(&aux, frame + auxOffset, SS_NWK_AUX_HDR_LEN);
	messageLen = frameLen - SS_NWK_AUX_HDR_LEN - auxOffset;
	sender = ind->srcAddr.addr.shortAddr;
	if ((s8)messageLen <= 3) {
		g_sysDiags.nwkDecryptFailures++;
		zb_buf_free(ind);
		return SS_STATUS_FAIL;
	}
	if (sender != g_zbInfo.nwkNib.nwkAddr
	    && !zb_address_ieee_by_short_u16(sender, mappedExtAddr)) {
		if (memcmp(mappedExtAddr, g_zero_addr, 8)
		    && memcmp(mappedExtAddr, aux.srcAddr, 8)) {
			g_sysDiags.nwkDecryptFailures++;
			zb_buf_free(ind);
			return SS_STATUS_FAIL;
		}
	}
	neighbor = nwk_neTblGetByShortAddr(sender);
	if (neighbor) {
		neighbor->lqi = (neighbor->lqi + lqi) >> 1;
		if (aux.frameCounter == 0xffffffff
		    || (aux.keySeqNum == ss_ib.activeKeySeqNum
		        && neighbor->incomingFrameCnt > aux.frameCounter)) {
			g_sysDiags.nwkFCFailure++;
			status->status = NWK_COMMAND_STATUS_BAD_FRAME_COUNTER;
			status->nwkAddr = sender;
			tl_zbTaskPost(zdo_nlme_status_indication, ind);
			return SS_STATUS_FAIL;
		}
	}
	key = ss_zdoGetNwkKeyBySeqNum(aux.keySeqNum);
	if (!key || aux.keySeqNum < ss_ib.activeKeySeqNum) {
		status->status = NWK_COMMAND_STATUS_BAD_KEY_SEQUENCE_NUMBER;
		status->nwkAddr = sender;
		tl_zbTaskPost(zdo_nlme_status_indication, ind);
		return SS_STATUS_FAIL;
	}
	memcpy(nonce.srcAddr, aux.srcAddr, sizeof(nonce.srcAddr));
	nonce.frameCounter = aux.frameCounter;
	nonce.secCtrl = *(u8 *)&aux.secCtrl;
	if (ss_ccmDecryption(key, (u8 *)&nonce, hdrLen, frame, messageLen,
	                     frame + SS_NWK_AUX_HDR_LEN + auxOffset)) {
		g_sysDiags.nwkDecryptFailures++;
		zb_buf_free(ind);
		return SS_STATUS_FAIL;
	}
	if (neighbor) {
		neighbor->age = 0;
		neighbor->incomingFrameCnt = aux.frameCounter + 1;
		if (neighbor->relationship == NWK_RELATIONSHIP_UNAUTH_CHILD) {
			if (neighbor->deviceType == NWK_DEVICE_TYPE_ROUTER) {
				neighbor->relationship = NWK_RELATIONSHIP_SIBLING;
			} else if (neighbor->deviceType == NWK_DEVICE_TYPE_ED) {
				neighbor->relationship = NWK_RELATIONSHIP_CHILD;
				ss_zdoChildTableStore(neighbor);
			}
		}
	}
	if (aux.keySeqNum != ss_ib.activeKeySeqNum
	    && !(zdo_mgmt_nwk_flag & ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN)) {
		ss_zdoNwkKeySwitch(aux.keySeqNum);
	}
	conflict = zb_buf_allocate();
	if (conflict) {
		if (tl_zbNwkAddrConflictDetect(conflict, sender, aux.srcAddr)) {
			zb_buf_free(ind);
			return SS_STATUS_FAIL;
		}
		zb_buf_free(conflict);
	}
	return SS_STATUS_OK;
}
