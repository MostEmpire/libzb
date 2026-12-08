/*
 * ss_apsEnDecrypt.c -- APS frame encryption and decryption.
 *
 * APS-layer frame security (Zigbee spec 4.4.1): ss_apsEnAuxHdrFill builds the
 * auxiliary security header of an outgoing APS frame, ss_apsSecureFrame
 * chooses the key and secures the frame in place, and ss_apsDecryptFrame
 * checks, authenticates and decrypts an incoming one. Frames are protected
 * with CCM* at security level 5 (ss_tlCCM.c) using a link key: the data key
 * as it stands, or the key-transport or key-load key derived from it with
 * the keyed hash (spec 4.5.3). Interfaces: ss_apsEnDecrypt.h (transmit) and
 * ss_aps_decrypt.h (receive).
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
#include "zb_info.h"

/*
 * The security control byte, first in the auxiliary header (spec 4.5.1.1):
 *
 *   bits 0-2  security level
 *   bits 3-4  key identifier
 *   bit  5    extended nonce -- the sender's IEEE address follows the counter
 *
 * Testing bit 4 alone asks whether the key identifier is 2 or 3, the
 * key-transport or key-load key. Those two are the ones that carry the
 * extended nonce, so one bit test answers both questions.
 */
#include "ss_sec_ctrl.h"        /* ss_secCtrl_t and ss_apsAuxHdr_t */
#include "ss_apsEnDecrypt.h"
#include "ss_aps_security.h"
#include "ss_ccm.h"
#include "ss_tlCCM.h"
#include "ss_zdo_security.h"
#include "zdo_nwk_manager.h"
#include "zb_storage.h"
#include "sdk_ss.h"
#include "aps_cmd.h"            /* APS_CMD_TRANSPORT_KEY */
#include "aps_frame_ctrl.h"     /* APS_FC_SECURITY */
#include "ss_info_base.h"
#include "nwk_ctx.h"
#include "ss_dev_pair.h"
#include "nwk_primitives.h"
#include "nwk_nlme_types.h"      /* nlme_nwkStatus_ind_t */
#include "sdk_ev_buffer.h"
#include "nwk_neighbor.h"
#include "aps_ib.h"
#include "sys_diags.h"
#include "aps_rx.h"
#include "nwk_addr_map.h"
#include "ss_aps_decrypt.h"
#include "zb_api_fns.h"
#include "security_keys.h"      /* linkKeyDistributedMaster */
#include "sdk_zb_config.h"

/* Bit 4 of the security control byte: key identifier 2 or 3. */
#define SS_SEC_CTRL_KEY_ID_HIGH         0x10

/*
 * The key identifier field of the security control byte, bits 3 and 4,
 * already shifted into place so it can be compared without moving it.
 */
#define SS_SEC_CTRL_KEY_ID_MASK         0x18
#define SS_SEC_CTRL_KEY_ID_DATA         (SS_SECUR_DATA_KEY << 3)
#define SS_SEC_CTRL_KEY_ID_NWK          (SS_SECUR_NWK_KEY << 3)
#define SS_SEC_CTRL_KEY_ID_KEY_LOAD     (SS_SECUR_KEY_LOAD_KEY << 3)

#define SS_SEC_CTRL_LEVEL_MASK          0x07

/*
 * The one-byte input the keyed hash is applied to (spec 4.5.3). Zero derives
 * the key-transport key and two the key-load key, which is what the two key
 * identifiers above mean on the wire.
 */
#define SS_KEY_HASH_INPUT_TRANSPORT     0
#define SS_KEY_HASH_INPUT_LOAD          2

/*
 * One entry of the network security material set in ss_ib, and the offset of
 * the first entry.
 */
#define SS_NWK_SEC_MATERIAL_SIZE        18
#define SS_NWK_SEC_MATERIAL_OFF         16

/* The CCM* nonce: source address, frame counter, security control. */
#define SS_NONCE_LEN                    13

/* The MIC of security level 5, at the end of every secured frame. */
#define SS_MIC_LEN                      4

/* The extended nonce: the sender's IEEE address, after the frame counter. */
#define SS_EXT_NONCE_LEN                8

/*
 * The NWK status reported up when a frame cannot be secured: the frame never
 * went out.
 */
#define NWK_STATUS_APS_SECURE_FAIL      0xad

/* The same keyed-hash inputs, as ss_apsDecryptFrame names them. */
#define SS_KEY_HASH_TRANSPORT           0
#define SS_KEY_HASH_LOAD                2

/*
 * Fill in the auxiliary security header at pAuxHdr ahead of an outgoing APS
 * frame and return its length: 5 bytes, or 13 when the sender's IEEE address
 * (the extended nonce) is appended. pApsCmd is the APS command payload when
 * the frame is a command, else NULL; secCtrl is the caller's security control
 * byte, consulted only when there is no command.
 *
 * The outgoing frame counter is taken and advanced in the same breath. It must
 * never repeat for a given key -- a repeat lets a listener replay a frame --
 * so it is consumed here, at the point of no return, rather than after the
 * frame is successfully sent. Losing a counter value to a frame that never
 * goes out is the cheap failure; reusing one is not.
 *
 * The key identifier is chosen from what is being sent. A command always
 * carries the extended nonce. A transport-key command carrying the network
 * key is protected with the key-transport key; carrying anything else -- a
 * link key -- with the key-load key (spec 4.4.1.1). Every other frame uses
 * the data key. Without a command, the caller's security control decides
 * whether the extended nonce is included: it is for key identifiers 2 and 3.
 * The security level is always 5, the only one Zigbee PRO uses.
 */
u8 ss_apsEnAuxHdrFill(u8 *pAuxHdr, u8 *pApsCmd, u8 secCtrl)
{
	ss_apsAuxHdr_t *pHdr = (ss_apsAuxHdr_t *)pAuxHdr;
	u8 *p = pAuxHdr + SS_AUX_HDR_LEN_SHORT;
	u32 frameCounter = ss_ib.outgoingFrameCounter;

	pHdr->frameCounter = frameCounter;

	ss_ib.outgoingFrameCounter = frameCounter + 1;

	pHdr->secCtrl.secLevel = SS_SEC_LEVEL_ENC_MIC32;

	if (pApsCmd) {
		pHdr->secCtrl.extNonce = 1;

		memcpy(p, g_zbInfo.macPib.extAddress, 8);

		p += 8;

		if (pApsCmd[0] == APS_CMD_TRANSPORT_KEY) {
			if (unlikely(pApsCmd[1] == SS_STANDARD_NETWORK_KEY)) {
				pHdr->secCtrl.keyId = SS_SECUR_KEY_TRANSPORT_KEY;
			} else {
				pHdr->secCtrl.keyId = SS_SECUR_KEY_LOAD_KEY;
			}

			return (u8)(p - pAuxHdr);
		}
	} else if (secCtrl & SS_SEC_CTRL_KEY_ID_HIGH) {
		pHdr->secCtrl.extNonce = 1;

		memcpy(p, g_zbInfo.macPib.extAddress, 8);

		p += 8;
	}

	pHdr->secCtrl.keyId = SS_SECUR_DATA_KEY;

	return (u8)(p - pAuxHdr);
}

/*
 * nlde_data_req_t (nwk_primitives.h) is the complete NWK request passed by
 * the APS data, command and ACK producers; its packed payload pointer at +16
 * is read byte by byte and the payload length is at +20. When securing fails,
 * an nlme_nwkStatus_ind_t is written over the front of that same buffer,
 * which is why the destination is read out of it before either field is
 * written. The buffer then goes up as a status indication instead of out as a
 * frame.
 */

/* Declared 4-aligned here, so its word fields are read with word loads. */
extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));

/*
 * Encrypt and authenticate one outgoing APS frame in place. arg is the NWK
 * data request carrying the APS frame (nsdu), hdrLen the APS header length
 * including the auxiliary header, which starts auxOffset bytes into the
 * frame; pDstExtAddr is the destination's IEEE address. Returns 0 on success,
 * 1 on failure.
 *
 * Which key is used is decided by the key identifier in the auxiliary
 * header's security control byte:
 *
 *   * the network key comes from the active entry of the security material
 *     set, picked by the index the security base carries;
 *   * a data key is the link key for this destination, used as it stands;
 *   * a key-transport or key-load key is that same link key put through the
 *     keyed hash, the one-byte input being the only difference between the
 *     two. Should the hash fail, the frame fails: securing it with the
 *     unhashed link key would use a key the receiver does not expect.
 *
 * The link key is the destination's pairwise key when there is one. Without
 * one, a distributed-security network falls back to its distributed link key
 * and a centralised one to the trust-centre link key. A trust centre whose
 * security base says link keys are unique (tcLinkKeyType 0) is stricter: it
 * secures only with the destination's pairwise key, and only when that record
 * is itself a unique key; with no record, or a global one, the frame fails.
 *
 * The nonce (spec 4.5.2.2) is this device's IEEE address, the frame counter
 * from the auxiliary header and its security control byte with the level set
 * to 5. The level is then cleared back out of the frame: both ends rebuild
 * the same nonce, and the receiver restores the level before authenticating
 * (spec 4.4.1.1).
 *
 * Failure is not silent: when no acceptable key exists, the key cannot be
 * hashed, or the encryption itself fails, the transmit buffer is rewritten
 * from the front as an NLME network-status indication (status 0xad, the
 * destination's short address) and posted to zdo_nlme_status_indication,
 * so the layer that asked to send learns the frame never went out. Reading
 * the destination before writing either field is what makes that safe --
 * the two overlays share the same bytes.
 */
u8 ss_apsSecureFrame(void *arg, u8 hdrLen, u8 auxOffset, u8 *pDstExtAddr)
{
	nlde_data_req_t   *pTx = (nlde_data_req_t *)arg;
	nlme_nwkStatus_ind_t *pStatus = (nlme_nwkStatus_ind_t *)arg;
	ss_dev_pair_set_t  keyPair;
	ss_dev_pair_set_t *pKeyPair;
	u8                 auxHdr[14];
	u8                 hashedKey[SEC_KEY_LEN];
	u8                 nonce[SS_NONCE_LEN];
	u8                *pFrame;
	u8                *pAuxOnAir;
	u8                *pKey;
	u8                 keyId;
	u8                 hashInput;
	u8                 msgLen;
	u16                dstAddr;

	memset(auxHdr, 0, sizeof(auxHdr));
	memset(hashedKey, 0, sizeof(hashedKey));

	pFrame = pTx->nsdu;

	/* Set the APS frame control security sub-field. */
	pFrame[0] &= ~APS_FC_SECURITY;
	pFrame[0] |= APS_FC_SECURITY;

	pAuxOnAir = pFrame + auxOffset;

	memcpy(auxHdr, pAuxOnAir, (u32)(hdrLen - auxOffset));

	keyId = (u8)(auxHdr[0] & SS_SEC_CTRL_KEY_ID_MASK);

	if (keyId == SS_SEC_CTRL_KEY_ID_NWK) {
		pKey = (u8 *)&ss_ib + SS_NWK_SEC_MATERIAL_OFF
		       + ss_ib.activeSecureMaterialIndex * SS_NWK_SEC_MATERIAL_SIZE;
	} else {
		pKeyPair = 0;

		if (ss_devKeyPairFind(pDstExtAddr, &keyPair) == 0) {
			pKeyPair = &keyPair;
		}

		if (!ss_ib.tcLinkKeyType && g_zbNwkCtx.is_tc) {
			/*
			 * A trust centre configured for unique link keys may only
			 * secure with the pairwise key, and only one recorded as
			 * unique (apsLinkKeyType). Any other device falls through
			 * to the ordinary chain below.
			 */
			if (!pKeyPair
			    || pKeyPair->apsLinkKeyType != SS_UNIQUE_LINK_KEY) {
				goto secureFailed;
			}

			pKey = pKeyPair->linkKey;
		} else if (pKeyPair) {
			pKey = pKeyPair->linkKey;
		} else if (ss_securityModeIsDistributed()) {
			pKey = ss_ib.distibuteLinkKey;
		} else {
			pKey = ss_ib.tcLinkKey;
		}

		if (keyId != SS_SEC_CTRL_KEY_ID_DATA) {
			hashInput = SS_KEY_HASH_INPUT_TRANSPORT;

			if (keyId == SS_SEC_CTRL_KEY_ID_KEY_LOAD) {
				hashInput = SS_KEY_HASH_INPUT_LOAD;
			}

			if (ss_keyHash(&hashInput, pKey, hashedKey) != 0) {
				goto secureFailed;
			}

			pKey = hashedKey;
		}
	}

	memset(nonce, 0, sizeof(nonce));

	*(u32 *)&nonce[8] = ((u32)auxHdr[4] << 24) | (*(u32 *)auxHdr >> 8);

	((ss_secCtrl_t *)auxHdr)->secLevel = SS_SEC_LEVEL_ENC_MIC32;

	nonce[12] = auxHdr[0];

	memcpy(nonce, g_zbInfo.macPib.extAddress, 8);

	msgLen = (u8)(pTx->nsduLen - hdrLen);

	msgLen = ss_ccmEncryption(pKey, nonce, hdrLen, pFrame, msgLen,
	                          pFrame + hdrLen);

	if (!msgLen) {
		dstAddr = pTx->dstAddr;

		pStatus->status    = NWK_STATUS_APS_SECURE_FAIL;
		pStatus->nwkAddr   = dstAddr;

		tl_zbTaskPost(zdo_nlme_status_indication, pTx);

		return 1;
	}

	pTx->nsduLen = (u8)(msgLen + hdrLen);

	pAuxOnAir[0] = (u8)(pAuxOnAir[0] & ~SS_SEC_CTRL_LEVEL_MASK);

	return 0;

secureFailed:
	dstAddr = pTx->dstAddr;

	pStatus->status    = NWK_STATUS_APS_SECURE_FAIL;
	pStatus->nwkAddr   = dstAddr;

	tl_zbTaskPost(zdo_nlme_status_indication, pTx);

	return 1;
}

/*
 * Check, authenticate and decrypt an incoming secured APS frame in place
 * (spec 4.4.1.2). arg is the received APS frame. Returns 0 on success, with
 * the frame's NWK payload advanced past the auxiliary header and shortened by
 * the header and the 4-byte MIC; nonzero on failure. The caller keeps the
 * buffer on every return; only an optional ciphertext backup is allocated
 * here.
 *
 * In order:
 *
 *   * A frame too short to hold its auxiliary header (with the extended
 *     nonce when the control byte announces one) and the 4-byte MIC is
 *     refused before any of it is read.
 *   * An exhausted frame counter (0xffffffff), or a frame claiming the
 *     network key, is refused.
 *   * The sender's IEEE address is looked up from its short address; when it
 *     is unknown and the APS IB says the device is authenticated, the frame
 *     is refused. With the extended nonce, the address in the auxiliary
 *     header is used instead.
 *   * The sender's key pair is the pending new pair (ss_ib.keyPairSetNew)
 *     when that one is in use and matches the address, otherwise the record
 *     in NV. A trust centre with unique link keys refuses a sender without a
 *     unique pair (apsUnauthorizedKey).
 *   * The link key defaults to the trust-centre link key. For the
 *     key-transport key, a sender that is a neighbour other than the
 *     coordinator and whose recorded address matches uses the distributed
 *     link key instead. A pairwise key, if found, overrides both.
 *   * The implicit security level 5 is restored in the on-air header, which
 *     is authenticated with it.
 *   * With a unique pair, the stored incoming counter is the next value
 *     expected: a frame counter below it fails (apsFCFailure), so a repeated
 *     counter is refused as a replay.
 *   * A factory-new device receiving a key-transport-key frame keeps a copy
 *     of the ciphertext, so that it can retry with other well-known keys.
 *   * Key-transport and key-load frames are decrypted with the key hashed
 *     from the link key, data frames with the link key itself. A hash that
 *     cannot be computed counts as a failed authentication.
 *   * Only once the frame has authenticated is the pair's incoming counter
 *     advanced to the received counter plus one (spec 4.4.1.2), so a forged
 *     frame cannot move it on.
 *
 * Factory-new fallback: when a key-transport-key frame fails to authenticate,
 * it is decrypted again from the backup with other preconfigured keys. A
 * distributed network tries the distributed master key (if it was not the key
 * just used) and then the distributed certification key; a centralised one
 * tries the default trust-centre link key. The key that works is remembered:
 * as the distributed link key, or as the trust-centre link key, with
 * tcLinkKeyType and preConfiguredKeyType recording whether it was the default
 * (global) key.
 */
u8 ss_apsDecryptFrame(void *arg)
{
	aps_rx_frame_t *frame = arg;
	u8 *auxOnAir = frame->network.nsdu + frame->header.hdrLen;
	ss_apsAuxHdrFixed_t auxiliary;
	ss_ccmNonce_t nonce;
	ss_dev_pair_set_t localPair, *pair;
	u8 hashedKey[16], neighborAddress[8];
	u8 *message, *key, *saved = 0;
	u8 distributed = 0, messageLength, result, hashInput;
	u16 index;
	s32 available = frame->network.nsduLen - frame->header.hdrLen;

	/* Room for the fixed auxiliary header and the MIC, at least. */
	if (available < SS_AUX_HDR_LEN_SHORT + SS_MIC_LEN) {
		return 1;
	}
	memcpy(&auxiliary, auxOnAir, SS_AUX_HDR_LEN_SHORT);
	/* extNonce is tested on the on-air control byte, read once here. */
	ss_secCtrl_t control = ((ss_apsAuxHdr_t *)auxOnAir)->secCtrl;
	if (control.extNonce
	    && available < SS_AUX_HDR_LEN_SHORT + SS_EXT_NONCE_LEN + SS_MIC_LEN) {
		return 1;
	}
	/* An exhausted counter, or a frame claiming the network key, is refused. */
	if (auxiliary.frameCounter == 0xffffffff
	    || auxiliary.secCtrl.keyId == SS_SECUR_NWK_KEY) {
		return 1;
	}
	if (tl_zbExtAddrByShortAddr(frame->header.srcAddr, nonce.srcAddr, &index) == 0xff
	    && aps_ib.aps_authenticated) {
		return 1;
	}
	message = auxOnAir + SS_AUX_HDR_LEN_SHORT;
	if (control.extNonce) {
		memcpy(nonce.srcAddr, message, SS_EXT_NONCE_LEN);
		message += SS_EXT_NONCE_LEN;
	}
	pair = (ss_dev_pair_set_t *)ss_ib.keyPairSetNew;
	if (!pair->used || memcmp(pair->device_address, nonce.srcAddr, 8)) {
		pair = ss_devKeyPairFind(nonce.srcAddr, &localPair) == 0 ? &localPair : 0;
	}
	if (!ss_ib.tcLinkKeyType && g_zbNwkCtx.is_tc
	    && (!pair || pair->apsLinkKeyType)) {
		g_sysDiags.apsUnauthorizedKey++;
		return 1;
	}
	key = ss_ib.tcLinkKey;
	if (auxiliary.secCtrl.keyId == SS_SECUR_KEY_TRANSPORT_KEY) {
		tl_zb_normal_neighbor_entry_t *neighbor =
			tl_zbNeighborTableSearchFromShortAddr(frame->header.srcAddr, neighborAddress, &index);
		if (neighbor && neighbor->deviceType
		    && !memcmp(neighborAddress, nonce.srcAddr, 8)) {
			key = ss_ib.distibuteLinkKey;
			distributed = 1;
		}
	}
	if (pair) {
		key = pair->linkKey;
	}
	messageLength = (u8)(frame->network.nsdu + frame->network.nsduLen - message);
	/*
	 * Restore the security level the sender cleared on the air (the header
	 * is authenticated with it).
	 */
	((ss_apsAuxHdr_t *)auxOnAir)->secCtrl.secLevel = SS_SEC_LEVEL_ENC_MIC32;
	if (pair && !pair->apsLinkKeyType
	    && pair->incomingFrameCounter > auxiliary.frameCounter) {
		g_sysDiags.apsFCFailure++;
		return 1;
	}
	if (zb_isDeviceFactoryNew() && auxiliary.secCtrl.keyId == SS_SECUR_KEY_TRANSPORT_KEY) {
		saved = ev_buf_allocate(messageLength);
		if (saved) {
			memcpy(saved, message, messageLength);
		}
	}
	nonce.frameCounter = auxiliary.frameCounter;
	auxiliary.secCtrl.secLevel = SS_SEC_LEVEL_ENC_MIC32;
	nonce.secCtrl = *(u8 *)&auxiliary.secCtrl;
	/* Key-transport and key-load frames use a key hashed from the link key. */
	result = 1;
	if (auxiliary.secCtrl.keyId == SS_SECUR_DATA_KEY) {
		result = ss_ccmDecryption(key, (u8 *)&nonce,
		                          (u8)(message - frame->network.nsdu),
		                          auxOnAir - frame->header.hdrLen,
		                          messageLength, message);
	} else {
		hashInput = SS_KEY_HASH_TRANSPORT;
		if (auxiliary.secCtrl.keyId == SS_SECUR_KEY_LOAD_KEY) {
			hashInput = SS_KEY_HASH_LOAD;
		}
		if (ss_keyHash(&hashInput, key, hashedKey) == 0) {
			result = ss_ccmDecryption(hashedKey, (u8 *)&nonce,
			                          (u8)(message - frame->network.nsdu),
			                          auxOnAir - frame->header.hdrLen,
			                          messageLength, message);
		}
	}
	if (zb_isDeviceFactoryNew() && auxiliary.secCtrl.keyId == SS_SECUR_KEY_TRANSPORT_KEY) {
		if (result && saved) {
			u8 attempt = 2;
			for (;;) {
				if (distributed) {
					if (attempt == 2 && memcmp(key, linkKeyDistributedMaster, 16)) {
						key = (u8 *)linkKeyDistributedMaster;
					} else {
						attempt = 0;
						key = (u8 *)linkKeyDistributedCertification;
					}
				} else {
					if (memcmp(key, tcLinkKeyCentralDefault, 16)) {
						key = (u8 *)tcLinkKeyCentralDefault;
					}
					attempt = 0;
				}
				hashInput = SS_KEY_HASH_TRANSPORT;
				memcpy(message, saved, messageLength);
				result = 1;
				if (ss_keyHash(&hashInput, key, hashedKey) == 0) {
					result = ss_ccmDecryption(hashedKey, (u8 *)&nonce,
					                          (u8)(message - frame->network.nsdu),
					                          auxOnAir - frame->header.hdrLen,
					                          messageLength, message);
				}
				if (!result || attempt != 2) {
					break;
				}
				attempt = 1;
			}
		}
		if (!result) {
			if (distributed) {
				ss_ib.distibuteLinkKey = key;
			} else {
				ss_ib.tcLinkKeyType = !memcmp(key, tcLinkKeyCentralDefault, 16);
				if (ss_ib.tcLinkKeyType) {
					ss_ib.tcLinkKey = (u8 *)tcLinkKeyCentralDefault;
					ss_ib.preConfiguredKeyType |= 1;
				} else {
					ss_ib.tcLinkKey = key;
					ss_ib.preConfiguredKeyType |= 2;
				}
			}
		}
	}
	if (saved) {
		ev_buf_free(saved);
	}
	if (result) {
		g_sysDiags.apsDecryptFailures++;
		return result;
	}
	if (pair && !pair->apsLinkKeyType) {
		pair->incomingFrameCounter = auxiliary.frameCounter + 1;
	}
	frame->network.nsduLen = frame->network.nsduLen - SS_MIC_LEN - (message - auxOnAir);
	frame->network.nsdu += message - auxOnAir;
	return 0;
}
