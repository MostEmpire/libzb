/*
 * ss_apsSecurityME.c -- the APS security management entity (APSME).
 *
 * The APS-layer security services of Zigbee spec 4.4: the APSME requests
 * this router issues -- TRANSPORT-KEY, UPDATE-DEVICE, REMOVE-DEVICE,
 * REQUEST-KEY, SWITCH-KEY and VERIFY-KEY -- and the handlers for the
 * matching APS commands it receives (transport key, tunnel, confirm key,
 * remove device, switch key), plus the device link-key pair table kept in
 * the NV module NV_MODULE_KEYPAIR and the network key installers. Received
 * commands are passed up to the ZDO security handlers in ss_zdoSecurityME.c;
 * outgoing ones go through aps_cmd_send. The file also owns the security
 * information base, ss_ib (ss_info_base.h), and the pending key pair it
 * points to.
 *
 * Interfaces: ss_apsSecurityME.h and ss_aps_security.h.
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

/*
 * Ask aps_tx.h to leave out its typed apsTxEventPost prototype: this file
 * declares the function itself, below. Must precede every #include.
 */
#define APS_TX_EVENT_POST_UNTYPED
#include "fw.h"
#include "sdk_zb_common.h"     /* TL_RETURN_INVALID */
#include "zb_storage.h"       /* g_zero_addr */
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "zb_info.h"
#include "nwk_ctx.h"
#include "nwk_addr_map.h"
#include "ss_apsSecurityME.h"
#include "ss_aps_security.h"
#include "ss_zdoSecurityME.h"
#include "ss_zdo_security.h"
#include "zdo_cb_register.h"
#include "sdk_nwk.h"
#include "sdk_ss.h"
#include "ss_dev_pair.h"
#include "zdo_nwk_manager.h"
#include "sdk_zb_mac.h"
#include "sdk_aps.h"

/* Declared 4-aligned here, so its word fields are read with word loads. */
extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));

/*
 * The complete 35-byte incoming APS indication. +12 is the payload pointer
 * and +10 its length; both are overwritten when the buffer is turned into the
 * outgoing request, which is why they are read first.
 */
#include "aps_indication.h"               /* 35 */

/*
 * The indication is rebuilt in place as a 26-byte NWK request; the consumer
 * names +10 as radius, not transmit options. The queue metadata uses the same
 * 20-byte confirmation layout apsTxDataPost consumes.
 */
#include "nwk_primitives.h"
#include "aps_tx.h"

#include "nwk_neighbor.h"
#include "aps_cmd.h"
#include "aps_frame_ctrl.h"     /* APS_FC_ACK_REQUEST */
#include "zb_buffer_model.h"
#include "sdk_bdb.h"
#include "ss_info_base.h"
#include "aps_ib.h"
#include "ss_transport_key.h"
#include "ss_zdo_types.h"        /* ss_apsmeTransportKeyReq_t */
#include "sdk_drv_hw.h"
#include "sdk_drv_nv.h"
#include "ss_ccm.h"
#include "nv_item_info.h"

/*
 * The tunnelled frame starts nine bytes into the payload: one command
 * identifier and the eight-byte destination address in front of it.
 */
#define APS_TUNNEL_HDR_LEN          9

/*
 * The handle a tunnelled command goes out under. aps_get_handle returns
 * `counter++ & 63', so every handle the APS hands to application traffic is
 * below 64, and the values at or above are reserved for the APS to recognise
 * its own confirms -- 0x41 for the tunnel, 73 for the device announce.
 */
#define APS_TX_HANDLE_TUNNEL        0x41

/* The attribute a key-pair record takes once its key is verified. */
#define SS_KEY_ATTR_VERIFIED        2

#define SS_STATUS_SUCCESS           0

/*
 * The key types (ss_api.h) a transport-key command is built or accepted for.
 * The command carries different trailing fields for each.
 */
#define SS_KEY_TYPE_NWK             1
#define SS_KEY_TYPE_APP_LINK        3
#define SS_KEY_TYPE_TC_LINK         4

/*
 * The longest a transport-key command gets: the identifier, the key type, the
 * key, and then the trailing fields of the largest case -- a network key,
 * which adds a sequence number and two extended addresses.
 */
#define APS_TRANSPORT_KEY_MAX_LEN   39

/*
 * Where the real destination is stashed when the command is tunnelled. The
 * allocator leaves room in front of the payload for the headers that have not
 * been built yet, and this writes into it rather than into the command.
 */
#define APS_TUNNEL_DST_BACKOFF      23

/*
 * The handles the commands below are sent under, the second argument of
 * aps_cmd_send: values in the 0x40 range the APS reserves for its own
 * frames, so that the confirm can be told from application traffic. 0x48
 * marks a transport-key command that aps_cmd_send must tunnel through the
 * destination's parent.
 */
#define APS_CMD_SEND_TRANSPORT_KEY          0x40
#define APS_CMD_SEND_TRANSPORT_KEY_TUNNEL   0x48
#define APS_CMD_SEND_TRANSPORT_KEY_NWK      0x4a
#define APS_CMD_SEND_UPDATE_DEVICE          0x42
#define APS_CMD_SEND_REMOVE_DEVICE          0x43
#define APS_CMD_SEND_REQUEST_KEY            0x44
#define APS_CMD_SEND_SWITCH_KEY             0x45
#define APS_CMD_SEND_VERIFY_KEY             0x46

/* The key-pair item in NV_MODULE_KEYPAIR (drv_nv.h's nv_item_t). */
#define NV_ITEM_SS_KEY_PAIR         8

#define CCM_KEY_SIZE                16

/* How far each random word is shifted before its low byte becomes key. */
#define SS_KEY_RAND_DISCARD_BITS    4

/* APSME-REQUEST-KEY: the application-link-key type and the command lengths. */
#define SS_KEYREQ_TYPE_APPLK        0x02
#define APS_REQUEST_KEY_LEN_TCLK    2
#define APS_REQUEST_KEY_LEN_APPLK   10

/* The delay before the APS-encrypted copy of an update-device notification. */
#define SS_UPDATE_DEV_RESEND_MS     20

/* Key-pair keyAttr values, security_service.h. */
#define SS_PROVISIONAL_KEY          0
#define SS_UNVERIFIED_KEY           1
#define SS_VERIFIED_KEY             2

/*
 * The verify-key frame: the command, the key type, this device's own address,
 * and the hash. Twenty-six bytes, the length tl_bufInitalloc is asked for.
 */
#define APS_VERIFY_KEY_LEN          26
#define SS_KEY_HASH_SIZE            16

/*
 * The one-byte input the link key is hashed over to produce the verify-key
 * hash (spec 4.4.8.7). The specification fixes it at 3; it is what makes this
 * hash mean "verify" rather than any other use of a keyed hash of the same key.
 */
#define SS_KEY_HASH_INPUT_VERIFY    3

/*
 * The pending key pair, and the security information base, initialised to
 * point at it.
 *
 * ss_ib is defined under a second C name carrying the assembler name ss_ib,
 * so the code in this file refers to it only through the extern declaration
 * below.
 */
ss_pending_key_pair_t g_ssDevKeyPair __attribute__((aligned(4)));
ss_info_base_t ss_ib_object __asm__("ss_ib") __attribute__((aligned(4))) = {
	.keyPairSetNew = (u8 *)&g_ssDevKeyPair,
};

/* Declared 4-aligned here, so its word fields are read with word loads. */
extern ss_info_base_t ss_ib __attribute__((aligned(4)));

/*
 * The entry apsTxDataPost hands back (see aps_tx.h) goes straight into
 * apsTxEventPost. This file takes the entry as void *, where aps_data.c
 * defines it as aps_txDataEntry_t *, so the prototype is declared here
 * rather than taken from aps_tx.h (APS_TX_EVENT_POST_UNTYPED above).
 */
void  apsTxEventPost(void *pEntry, u8 event, u8 status);

/*
 * Handle an APS Tunnel command (spec 4.4.10.8): the trust centre has
 * tunnelled an APS command through this device.
 *
 * Tunnelling exists for one situation: the trust centre needs to reach a
 * device that cannot yet decrypt NWK-layer traffic, so it wraps the command
 * and sends it to that device's parent to deliver. This is the parent side.
 *
 * The destination has to be a child, authenticated or not, and that is the
 * whole of the authorisation check. A device that is not this node's child
 * has its own parent to be reached through, and forwarding for it would let
 * any neighbour use this node as a relay for commands it should not be
 * carrying. Anything else frees the buffer.
 *
 * The buffer arrives as an indication and leaves as a NWK request to the
 * child's short address, radius 1, rebuilt in place. The payload pointer and
 * length are therefore read before anything is written -- the request's own
 * fields land on top of them. The inner command is posted to the APS transmit
 * queue under handle 0x41 without further APS security.
 *
 * The inner command's own acknowledgement-request sub-field (bit 6 of its
 * APS frame control) is passed to apsTxDataPost as 0 or 1 -- the callee
 * keeps one bit -- so an inner command that asks for an acknowledgement is
 * held in the transmit cache and retried until the child acknowledges it.
 */
void ss_apsTunnelCmdHandle(void *arg)
{
	aps_data_ind_t *pInd = arg;
	nlde_data_req_t *pTx  = arg;
	tl_zb_normal_neighbor_entry_t *pEntry;
	void *pTxEntry;
	apsdeDataConf_t req;
	u8  dstExtAddr[8];
	u8 *pAsdu = pInd->asdu;
	u8 *pInner;
	u8  innerLen;
	u8  ackRequired;
	u16 dstAddr;

	memcpy(dstExtAddr, pAsdu + 1, 8);

	pEntry = nwk_neTblGetByExtAddr(dstExtAddr);

	/* Both relationships pass the same admission path. */
	if (!pEntry
	    || !(pEntry->relationship == NEIGHBOR_IS_UNAUTH_CHILD
	         || pEntry->relationship == NEIGHBOR_IS_CHILD)) {
		zb_buf_free(pInd);

		return;
	}

	dstAddr = tl_zbshortAddrByIdx(pEntry->addrmapIdx);

	pInner   = pAsdu + APS_TUNNEL_HDR_LEN;
	innerLen = (u8)(pInd->asduLength - APS_TUNNEL_HDR_LEN);

	memset(pInd, 0, APS_TX_REQ_CLEAR_LEN);

	pTx->radius     = 1;
	pTx->addrMode   = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
	pTx->dstAddr    = dstAddr;
	pTx->ndsuHandle = APS_TX_HANDLE_TUNNEL;
	pTx->nsduLen    = innerLen;
	pTx->nsdu       = pInner;

	memset(&req, 0, sizeof(req));

	req.apsCnt      = pInner[1];
	req.handle      = APS_TX_HANDLE_TUNNEL;
	req.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;
	req.dstAddr.shortAddr = dstAddr;

	ackRequired = (pAsdu[APS_TUNNEL_HDR_LEN] & APS_FC_ACK_REQUEST) ? 1 : 0;

	pTxEntry = apsTxDataPost(ackRequired, 0, 0, pInd, &req);

	if (pTxEntry) {
		apsTxEventPost(pTxEntry, APS_TX_EVT_SEND, 0);

		return;
	}

	zb_buf_free(pInd);
}

/*
 * Handle an APS Confirm Key command (spec 4.4.10.9): the trust centre has
 * answered this device's verify-key request.
 *
 * The command is the identifier, a status, the key type, and the eight-byte
 * address whose key is confirmed, read with a walking pointer. The pending
 * key pair being negotiated is ss_ib.keyPairSetNew, an ss_pending_key_pair_t
 * (ss_dev_pair.h).
 *
 * Six things are checked and each one rejects the frame outright: a trust
 * centre has no trust centre to confirm with; a distributed network has no
 * trust centre at all; a broadcast cannot be a trust centre answering a
 * unicast request; the address being confirmed has to be this device's own;
 * the key has to be the trust-centre link key (SS_TC_LINK_KEY); and there has
 * to be an exchange in progress to answer.
 *
 * On success the record is marked verified, its incoming frame counter reset,
 * and it replaces any stored record for the same device in flash, before the
 * pending copy is cleared. The clear releases the negotiation state; the
 * persisted copy is what survives. Whatever the status, the negotiation timer
 * is cancelled, only the first 36 bytes (the persisted record, not the timer
 * handle) are cleared, and BDB is told the outcome through
 * bdb_retrieveTcLinkKeyDone. The buffer is always freed.
 */
void ss_apsConfirmKeyCmdHandle(void *arg)
{
	aps_data_ind_t  *pInd = arg;
	u8              *p = pInd->asdu + 1;     /* past the command identifier */
	u8               status  = *p++;
	u8               keyType = *p++;
	ss_pending_key_pair_t *pending = (void *)ss_ib.keyPairSetNew;
	ss_dev_pair_set_t *pKeyPair = &pending->keyPairSet;

	if (g_zbNwkCtx.is_tc) {
		zb_buf_free(pInd);
		return;
	}

	if (!ss_securityModeIsDistributed()
	    && !ZB_NWK_IS_ADDRESS_BROADCAST(pInd->dst_addr)
	    && !memcmp(p, g_zbInfo.macPib.extAddress, 8)
	    && keyType == SS_TC_LINK_KEY
	    && pKeyPair->used) {
		if (status == SS_STATUS_SUCCESS) {
			pKeyPair->keyAttr = SS_KEY_ATTR_VERIFIED;

			pKeyPair->incomingFrameCounter = 0;

			ss_devKeyPairDelete(pKeyPair->device_address);
			ss_devKeyPairSave((u8 *)pKeyPair);
		}

		if (pending->timer) {
			ev_timer_taskCancel(&pending->timer);
		}

		memset(pKeyPair, 0, SS_KEY_PAIR_SET_SIZE);

		bdb_retrieveTcLinkKeyDone(status);
	}

	zb_buf_free(pInd);
}

/*
 * APSME-TRANSPORT-KEY.request (spec 4.4.3), posted as a task with an
 * ss_apsmeTransportKeyReq_t (ss_zdo_types.h) at the front of its buffer:
 * build and send an APS Transport Key command in the same buffer.
 *
 * The command carries the key, its type, and then what that type needs to be
 * understood at the other end -- a sequence number, the destination and the
 * source for a network key; the partner and the initiator flag for an
 * application link key; the destination and this device for a trust-centre
 * link key.
 *
 * A request with no destination (all-zero address) is only allowed for the
 * network key, which then goes out to the broadcast address 0xffff; anything
 * else with no destination is dropped.
 *
 * Tunnelling is the other half of the addressing. A device that has not been
 * authenticated yet cannot be reached directly, so when relayByParent is set
 * the command is addressed to its parent, whose address is in partnerAddr,
 * and the real destination is written into the headroom in front of the
 * payload, where the tunnel header will be built. The handle given to
 * aps_cmd_send tells it which of the two happened. partnerAddr therefore
 * holds the parent when tunnelling and the partner device for an application
 * link key; the two cases never arise together.
 *
 * Security: NWK security is on unless the request turns it off and the
 * command is not tunnelled. APS security is used only for a direct unicast;
 * a tunnelled or broadcast command goes without it.
 *
 * The source address a network key is stamped with depends on the kind of
 * network. A centralised network stamps this device's own extended address --
 * it is sending the key, so it is the trust centre -- while a distributed
 * one stamps the trust-centre address held in the security base.
 */
void ss_apsmeTransportKeyReq(void *arg)
{
	ss_apsmeTransportKeyReq_t *pReq = arg;
	aps_cmd_req_t                 req;
	u8                           *pPayload;
	u8                           *pCursor;
	u8                            apsSecurity;
	u8                            kind;

	if (!memcmp(pReq->dstAddr, g_zero_addr, EXT_ADDR_LEN)
	    && pReq->keyType != SS_KEY_TYPE_NWK) {
		zb_buf_free(pReq);

		return;
	}

	memset(&req, 0, sizeof(aps_cmd_req_t));

	pPayload = tl_bufInitalloc(pReq, APS_TRANSPORT_KEY_MAX_LEN);

	pPayload[0] = APS_CMD_TRANSPORT_KEY;
	pPayload[1] = pReq->keyType;

	memcpy(pPayload + 2, pReq->key, SEC_KEY_LEN);

	pCursor = pPayload + 2 + SEC_KEY_LEN;

	req.nwkSecurity = 1;

	if (!memcmp(pReq->dstAddr, g_zero_addr, EXT_ADDR_LEN)) {
		req.dstAddrMode         = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
		req.dstAddr.shortAddr   = 0xffff;
	} else {
		req.dstAddrMode = ZB_ADDR_64BIT_DEV;

		if (pReq->relayByParent) {
			memcpy(pPayload - APS_TUNNEL_DST_BACKOFF,
			       pReq->dstAddr, EXT_ADDR_LEN);
			memcpy(req.dstAddr.extAddr, pReq->partnerAddr,
			       EXT_ADDR_LEN);
		} else {
			memcpy(req.dstAddr.extAddr, pReq->dstAddr,
			       EXT_ADDR_LEN);
		}
	}

	if (memcmp(pReq->dstAddr, g_zero_addr, EXT_ADDR_LEN)
	    && !pReq->relayByParent) {
		kind        = APS_CMD_SEND_TRANSPORT_KEY;
		apsSecurity = 1;
	} else if (memcmp(pReq->dstAddr, g_zero_addr, EXT_ADDR_LEN)) {
		kind        = APS_CMD_SEND_TRANSPORT_KEY_TUNNEL;
		apsSecurity = 0;
	} else {
		kind        = APS_CMD_SEND_TRANSPORT_KEY;
		apsSecurity = 0;
	}

	if (!pReq->nwkSecurity && !pReq->relayByParent) {
		req.nwkSecurity = 0;
	}

	if (pReq->keyType == SS_KEY_TYPE_NWK) {
		kind = (kind == APS_CMD_SEND_TRANSPORT_KEY_TUNNEL)
		       ? APS_CMD_SEND_TRANSPORT_KEY_TUNNEL
		       : APS_CMD_SEND_TRANSPORT_KEY_NWK;

		pPayload[18] = pReq->keySeqNum;

		memcpy(pCursor + 1, pReq->dstAddr, EXT_ADDR_LEN);

		pCursor += 1 + EXT_ADDR_LEN;

		if (ss_securityModeIsDistributed()) {
			memcpy(pCursor, ss_ib.trust_center_address,
			       EXT_ADDR_LEN);
		} else {
			memcpy(pCursor, g_zbInfo.macPib.extAddress,
			       EXT_ADDR_LEN);
		}

		pCursor += EXT_ADDR_LEN;
	} else if (pReq->keyType == SS_KEY_TYPE_TC_LINK) {
		memcpy(pCursor, pReq->dstAddr, EXT_ADDR_LEN);
		pCursor += EXT_ADDR_LEN;

		memcpy(pCursor, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);
		pCursor += EXT_ADDR_LEN;
	} else if (pReq->keyType == SS_KEY_TYPE_APP_LINK) {
		memcpy(pCursor, pReq->partnerAddr, EXT_ADDR_LEN);

		pCursor[EXT_ADDR_LEN] = pReq->initatorFlag;

		pCursor += 1 + EXT_ADDR_LEN;
	}

	req.asdu         = pPayload;
	req.asduLen      = (u8)(pCursor - pPayload);
	req.pBuf         = pReq;
	req.apsSecurity  = apsSecurity;

	aps_cmd_send(&req, kind);
}

/*
 * Handle an APS Transport Key command (spec 4.4.10.2).
 *
 * Only network and trust-centre link keys are accepted; application link keys
 * and other types are dropped by this router build. Once this device is
 * authenticated, a link key that did not arrive APS-secured is also dropped.
 *
 * A key addressed to another device is relayed when that device is this
 * node's child (authenticated or not): the command is re-sent unchanged to
 * the child's short address under handle 0x41. A key for anyone else is
 * dropped. A network key whose destination is all zeros is for this device.
 *
 * A network key received while not yet authenticated must come from this
 * device's parent; the security mode is then set from who sent it -- if the
 * parent is a router naming itself as the source, the network uses
 * distributed security, otherwise centralised. A trust-centre link key from a
 * short address records that address against the source in the address map.
 *
 * The rejoin-on-key-switch flag (ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN) is
 * cleared, and set again for a network key received after authentication
 * without APS security when the policy wants trust-centre security on key
 * rotation. Finally the buffer is rewritten in place as an
 * ss_apsme_transport_key_ind_t and posted to ss_zdoTransportKeyIndHandle.
 * The authentication flag is read from aps_ib at each test, so a change made
 * by the policy getter is seen.
 */
void ss_apsTransportKeyCmdHandle(void *arg)
{
	aps_data_ind_t *ind = arg;
	ss_apsme_transport_key_ind_t *out = arg;
	u8 *body = ind->asdu + 1;
	u8 keyType = body[0];
	u8 *key, *destination, *source;
	u8 networkKey, tcLinkKey;
	u8 sequence = 0;
	tl_zb_normal_neighbor_entry_t *neighbor;
	u8 parentExt[8];
	u16 idx;
	aps_cmd_req_t request;
	u16 childAddr;

	if (aps_ib.aps_authenticated && !ind->security_status) {
		if (keyType == SS_KEY_TYPE_TC_LINK || keyType == SS_KEY_TYPE_APP_LINK) {
			goto DROP;
		}
	}
	key = body + 1;
	destination = key + SEC_KEY_LEN;
	if (keyType == SS_KEY_TYPE_TC_LINK) {
		source = body + 25;
		networkKey = 0;
		tcLinkKey = 1;
	} else if (keyType == SS_KEY_TYPE_NWK) {
		sequence = body[17];
		destination = body + 18;
		source = body + 26;
		if (!memcmp(destination, g_zero_addr, EXT_ADDR_LEN)) {
			destination = g_zbInfo.macPib.extAddress;
		}
		networkKey = 1;
		tcLinkKey = 0;
	} else {
		goto DROP;
	}

	if (memcmp(destination, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN)) {
		neighbor = nwk_neTblGetByExtAddr(destination);
		if (!neighbor || (neighbor->relationship != NEIGHBOR_IS_CHILD
						&& neighbor->relationship != NEIGHBOR_IS_UNAUTH_CHILD)) {
			goto DROP;
		}
		childAddr = tl_zbshortAddrByIdx(neighbor->addrmapIdx);
		memset(&request, 0, sizeof(request));
		request.asdu = ind->asdu;
		request.asduLen = aps_indication_length_low(ind);
		request.dstAddr.shortAddr = childAddr;
		request.dstAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
		request.pBuf = ind;
		aps_cmd_send(&request, APS_TX_HANDLE_TUNNEL);
		return;
	}

	if (networkKey) {
		if (!aps_ib.aps_authenticated) {
			if (ind->src_addr_mode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
				neighbor = nwk_neTblGetByShortAddr(ind->src_short_addr);
			} else {
				neighbor = nwk_neTblGetByExtAddr(ind->src_ext_addr);
			}
			if (!neighbor || neighbor->relationship != NEIGHBOR_IS_PARENT) {
				goto DROP;
			}
			tl_zbExtAddrByIdx(neighbor->addrmapIdx, parentExt);
			if (neighbor->deviceType != NWK_DEVICE_TYPE_COORDINATOR
			    && !memcmp(source, parentExt, EXT_ADDR_LEN)) {
				ss_securityModeSet(SS_SEMODE_DISTRIBUTED);
			} else {
				ss_securityModeSet(SS_SEMODE_CENTRALIZED);
			}
		}
	} else if (tcLinkKey && ind->src_addr_mode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		tl_zbNwkAddrMapAdd(ind->src_short_addr, source, &idx);
	}

	zdo_mgmt_nwk_flag &= ~ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN;
	if (zdo_af_get_use_tc_sec_on_nwk_key_rotation() && networkKey
	    && aps_ib.aps_authenticated && !(ind->security_status & APS_IND_SEC_APS)) {
		zdo_mgmt_nwk_flag |= ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN;
	}
	out->keyType = keyType;
	memcpy(out->srcAddr, source, EXT_ADDR_LEN);
	if (networkKey) {
		out->keySeqNum = sequence;
	}
	memcpy(out->key, key, SEC_KEY_LEN);
	tl_zbTaskPost(ss_zdoTransportKeyIndHandle, ind);
	return;
DROP:
	zb_buf_free(ind);
}

/*
 * APSME-REMOVE-DEVICE.request (security_service.h, spec 4.4.5), posted as a
 * task with the request at the front of its buffer: send an APS-secured
 * Remove Device command naming the target to the target's parent. A parent
 * the address map does not know cannot be addressed, and the buffer is
 * dropped.
 */
void ss_apsmeRemoveDeviceReq(void *arg)
{
	ss_apsmeRemoveDeviceReq_t *p = arg;
	aps_cmd_req_t cmdSendReq;
	u8 *pAddr;
	u16 parentShortAddr;
	u16 idx;

	if (tl_zbShortAddrByExtAddr(&parentShortAddr, p->parentAddr, &idx) == TL_RETURN_INVALID) {
		zb_buf_free(arg);
		return;
	}

	pAddr = tl_bufInitalloc(arg, 1 + EXT_ADDR_LEN);
	pAddr[0] = APS_CMD_REMOVE_DEVICE;
	memcpy(pAddr + 1, p->targetExtAddr, EXT_ADDR_LEN);

	memset(&cmdSendReq, 0, sizeof(aps_cmd_req_t));
	cmdSendReq.asdu = pAddr;
	cmdSendReq.asduLen = 1 + EXT_ADDR_LEN;
	cmdSendReq.dstAddr.shortAddr = parentShortAddr;
	cmdSendReq.pBuf = arg;
	cmdSendReq.dstAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
	cmdSendReq.apsSecurity = 1;
	cmdSendReq.nwkSecurity = 1;

	aps_cmd_send(&cmdSendReq, APS_CMD_SEND_REMOVE_DEVICE);
}

/*
 * APSME-SWITCH-KEY.request (security_service.h, spec 4.4.7), posted as a
 * task: tell one device -- or, for an all-ones address, every device -- to
 * switch to the network key `keySeqNum'. Only a unicast is APS-secured.
 */
void ss_apsmeSwitchKeyReq(void *arg)
{
	ss_apsmeSwitchKeyReq_t *p = arg;
	aps_cmd_req_t cmdSendReq;
	u8 *payLoad;

	payLoad = tl_bufInitalloc(arg, 2);
	payLoad[0] = APS_CMD_SWITCH_KEY;
	payLoad[1] = p->keySeqNum;

	memset(&cmdSendReq, 0, sizeof(aps_cmd_req_t));
	cmdSendReq.asdu = payLoad;
	cmdSendReq.asduLen = 2;

	if (!memcmp(p->dstAddr, g_invalid_addr, EXT_ADDR_LEN)) {
		cmdSendReq.dstAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
		cmdSendReq.dstAddr.shortAddr = 0xffff;
	} else {
		cmdSendReq.dstAddrMode = ZB_ADDR_64BIT_DEV;
		memcpy(cmdSendReq.dstAddr.extAddr, p->dstAddr, EXT_ADDR_LEN);
	}

	cmdSendReq.pBuf = arg;
	cmdSendReq.apsSecurity = !ZB_NWK_IS_ADDRESS_BROADCAST(cmdSendReq.dstAddr.shortAddr);
	cmdSendReq.nwkSecurity = 1;

	aps_cmd_send(&cmdSendReq, APS_CMD_SEND_SWITCH_KEY);
}

/* Declared 4-aligned here, so its word fields are read with word loads. */
extern aps_pib_attributes_t aps_ib __attribute__((aligned(4)));

/*
 * Timer callback: send an update-device notification again, this time
 * APS-encrypted.
 *
 * ss_apsmeUpdateDevReq arms it for a network with a global trust-centre link
 * key: the notification goes out unencrypted immediately and encrypted twenty
 * milliseconds later, because the trust centre may be expecting either.
 * Returning -1 cancels the timer, so the encrypted copy is sent exactly once.
 */
s32 updateDeviceSendAgain(void *pReq)
{
	ss_apsmeUpdateDevReqSend(pReq, 1);

	return -1;
}

/*
 * Write a device key-pair record (36 bytes, ss_dev_pair_set_t) to NV as a
 * new item and count it in ss_ib.devKeyPairNum.
 *
 * The counter is only bumped when the write succeeded: a count that includes
 * a record that did not reach flash would survive the reboot as a promise the
 * NV cannot keep.
 */
void ss_devKeyPairSave(u8 *pKeyPair)
{
	if (nv_flashWriteNew(0, NV_MODULE_KEYPAIR, NV_ITEM_SS_KEY_PAIR,
	                     SS_KEY_PAIR_SET_SIZE, pKeyPair) == 0) {
		ss_ib.devKeyPairNum++;
	}
}

/*
 * The body of ss_nwkKeyStore, which ss_nwkKeyGenerate shares: the key into
 * material set 0, set 0 made active, both sequence numbers zeroed.
 */
static inline __attribute__((always_inline)) void
ss_nwkKeyInstall(const u8 *key)
{
	memcpy(ss_ib.nwkSecurMaterialSet[0].key, key, CCM_KEY_SIZE);

	ss_ib.activeSecureMaterialIndex = 0;
	ss_ib.activeKeySeqNum = 0;
	ss_ib.nwkSecurMaterialSet[0].keySeqNum = 0;
}

/*
 * Install a network key and make it the live one.
 *
 * The key always goes into set 0 and set 0 is always made active, so this is
 * not "add a key" -- it is "this is the key now". Both sequence numbers go to
 * zero with it: the material set's own, and the IB's record of which sequence
 * number is active. A key installed this way starts a fresh numbering rather
 * than inheriting the previous key's. The other material set is left
 * untouched.
 */
void ss_nwkKeyStore(u8 *key)
{
	ss_nwkKeyInstall(key);
}

/*
 * Make a fresh network key in pKey and install it as ss_nwkKeyStore does.
 *
 * Sixteen bytes, one call to the hardware random generator each, each byte
 * taken from bits 4..11 of its word: the low nibble of the generator's word
 * is discarded rather than used.
 */
void ss_nwkKeyGenerate(u8 *pKey)
{
	u8 i;

	for (i = 0; i < CCM_KEY_SIZE; i++) {
		pKey[i] = drv_u32Rand() >> SS_KEY_RAND_DISCARD_BITS;
	}

	ss_nwkKeyInstall(pKey);
}

/*
 * Handle an APS Remove Device command (spec 4.4.10.5): turn it into the
 * indication ss_zdoRemoveDeviceIndHandle (ss_zdoSecurityME.c) expects, an
 * aps_removeDeviceInd_t (ss_zdo_types.h), and post it.
 *
 * The indication is built over the aps_data_ind_t that carried the command,
 * and the order is forced by the overlap. `asdu' lives at +12 and
 * `src_short_addr' at +20; the target address is written to +8..15, which
 * destroys the asdu pointer, and the sender's address to +0..7. So both
 * fields are read out before either is overwritten.
 *
 * The payload is skipped by one byte, the command identifier; what follows is
 * the eight-byte address of the device the trust centre wants removed.
 *
 * The sender is named by its short address in the frame and by its extended
 * one in the indication, so it has to be looked up. A sender that is not in
 * the address map is a device this node has never spoken to; the frame is
 * dropped (ss_zdoRemoveDeviceIndHandle would reject it anyway when it
 * compares the address against the trust centre's).
 */
void ss_apsRemoveDeviceCmdHandle(void *pBuf)
{
	aps_data_ind_t *pInd = pBuf;
	aps_removeDeviceInd_t *pReq = pBuf;
	u16 srcShortAddr = pInd->src_short_addr;
	u8 *pAsdu = pInd->asdu;
	u16 idx;

	memcpy(pReq->targetAddr, pAsdu + 1, EXT_ADDR_LEN);

	if (tl_zbExtAddrByShortAddr(srcShortAddr, pReq->srcAddr, &idx)
	    == TL_RETURN_INVALID) {
		zb_buf_free(pBuf);

		return;
	}

	tl_zbTaskPost(ss_zdoRemoveDeviceIndHandle, pBuf);
}

/* ss_apsmeUpdateDeviceReq_t (security_service.h) is in ss_zdo_types.h. */

/*
 * The Update Device command as it goes on the air (spec 4.4.10.4): the
 * identifier (APS_CMD_UPDATE_DEVICE, aps_cmd.h), then the three fields of the
 * request that describe the device. The short address is two bytes rather
 * than a u16 and is copied a byte at a time.
 */
typedef struct {
	u8  cmdId;                  /* +0  */
	u8  devAddr[8];             /* +1  */
	u8  devShortAddr[2];        /* +9  little-endian, as the air format has it */
	u8  status;                 /* +11 */
} aps_updateDeviceCmd_t;       /* 12 */

/*
 * Send an APS Update Device command to the trust centre (APSME-UPDATE-DEVICE,
 * spec 4.4.4): a device below this one joined, rejoined or left.
 *
 * The request arrives with both addresses already in it and the frame is
 * built inside the same buffer -- tl_bufInitalloc carves the twelve bytes out
 * of it -- so nothing is allocated here and nothing can fail for want of a
 * buffer.
 *
 * `apsSecurity' is passed straight through to the descriptor: 1 sends the
 * notification APS-encrypted (ss_apsmeUpdateDevReq for a unique trust-centre
 * link key, and updateDeviceSendAgain's delayed copy), 0 with NWK security
 * only.
 */
void ss_apsmeUpdateDevReqSend(void *pReq, u32 apsSecurity)
{
	ss_apsmeUpdateDeviceReq_t *pUpd = pReq;
	aps_updateDeviceCmd_t *pCmd =
	    (aps_updateDeviceCmd_t *)tl_bufInitalloc(pReq, sizeof(*pCmd));
	aps_cmd_req_t req;

	pCmd->cmdId = APS_CMD_UPDATE_DEVICE;
	memcpy(pCmd->devAddr, pUpd->devAddr, sizeof(pCmd->devAddr));
	/*
	 * The short address goes across a byte at a time: the frame carries it
	 * little-endian.
	 */
	pCmd->devShortAddr[0] = ((const u8 *)&pUpd->devShortAddr)[0];
	pCmd->devShortAddr[1] = ((const u8 *)&pUpd->devShortAddr)[1];
	pCmd->status = pUpd->status;

	memset(&req, 0, sizeof(req));

	req.asdu = (u8 *)pCmd;
	req.asduLen = sizeof(*pCmd);
	req.dstAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
	req.pBuf = pReq;
	req.nwkSecurity = 1;
	req.apsSecurity = apsSecurity;

	aps_cmd_send(&req, APS_CMD_SEND_UPDATE_DEVICE);
}

typedef struct {
	union {
		u16 shortAddr;
		u8  extAddr[8];
	} dstAddr;
	u8 partnerAddr[8];
	u8 dstAddrMode;
	u8 keyType;
} ss_apsmeRequestKeyReq_t;

/*
 * APSME-REQUEST-KEY.request (spec 4.4.6): ask for a key with an APS Request
 * Key command, built in the request's own buffer. Dropped (the buffer freed)
 * unless the trust-centre policy says the TC link key must be updated, and
 * unless the destination is a short (2) or extended (3) address. The command
 * is the id, the key type and, for an application link key, the partner's
 * extended address; it goes out with NWK and APS security through
 * aps_cmd_send.
 */
void ss_apsmeRequestKeyReq(void *pReq)
{
	ss_apsmeRequestKeyReq_t *pKeyReq = pReq;
	aps_cmd_req_t req;
	u8 *pCmd;
	u8 asduLen;

	if (ss_ib.tcPolicy.updateTCLKrequired == 0) {
		zb_buf_free(pReq);

		return;
	}

	if ((u8)(pKeyReq->dstAddrMode - ZB_ADDR_16BIT_DEV_OR_BROADCAST) > 1) {
		zb_buf_free(pReq);

		return;
	}

	if (pKeyReq->keyType == SS_KEYREQ_TYPE_APPLK) {
		asduLen = APS_REQUEST_KEY_LEN_APPLK;
	} else {
		asduLen = APS_REQUEST_KEY_LEN_TCLK;
	}

	pCmd = tl_bufInitalloc(pReq, asduLen);

	{
		u8 *pPayload = pCmd;

		*pPayload++ = APS_CMD_REQUEST_KEY;
		*pPayload = pKeyReq->keyType;

		if (pKeyReq->keyType == SS_KEYREQ_TYPE_APPLK) {
			memcpy(pPayload + 1, pKeyReq->partnerAddr,
			       sizeof(pKeyReq->partnerAddr));
		}
	}

	memset(&req, 0, sizeof(req));

	req.asdu = pCmd;
	req.asduLen = asduLen;
	req.dstAddrMode = pKeyReq->dstAddrMode;

	if (req.dstAddrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		req.dstAddr.shortAddr = pKeyReq->dstAddr.shortAddr;
	} else if (req.dstAddrMode == ZB_ADDR_64BIT_DEV) {
		memcpy(req.dstAddr.extAddr, pKeyReq->dstAddr.extAddr,
		       sizeof(req.dstAddr.extAddr));
	}

	req.pBuf = pReq;
	req.nwkSecurity = 1;
	req.apsSecurity = 1;

	aps_cmd_send(&req, APS_CMD_SEND_REQUEST_KEY);
}

/*
 * APSME-UPDATE-DEVICE.request: decide how an update-device notification
 * should be secured, then send it.
 *
 * With a unique trust-centre link key the notification is APS-encrypted: the
 * trust centre shares a key with this device alone.
 *
 * With a global key the answer depends on aps_updateDevice_holdApsSecurity.
 * If it is set, the notification goes unencrypted and only unencrypted. If it
 * is not, the notification goes out twice -- once unencrypted now and once
 * encrypted twenty milliseconds later (updateDeviceSendAgain) -- because a
 * trust centre may accept either and this device cannot tell which.
 *
 * The second copy needs its own buffer, a copy of the 19-byte request, since
 * the first send consumes the one that arrived. If none can be had the
 * unencrypted send still happens.
 *
 * Any other key type frees the buffer.
 */
void ss_apsmeUpdateDevReq(void *pReq)
{
	if (ss_ib.tcLinkKeyType == SS_UNIQUE_LINK_KEY) {
		ss_apsmeUpdateDevReqSend(pReq, 1);

		return;
	}

	if (ss_ib.tcLinkKeyType == SS_GLOBAL_LINK_KEY) {
		if (aps_ib.aps_updateDevice_holdApsSecurity == 0) {
			void *pCopy = zb_buf_allocate();

			if (pCopy) {
				memcpy(pCopy, pReq,
				       sizeof(ss_apsmeUpdateDeviceReq_t));

				ev_timer_taskPost(updateDeviceSendAgain, pCopy,
				                  SS_UPDATE_DEV_RESEND_MS);
			}
		}

		ss_apsmeUpdateDevReqSend(pReq, 0);
	} else {
		zb_buf_free(pReq);
	}
}

/*
 * Handle an APS Switch Key command (spec 4.4.10.6): the trust centre has told
 * the network to start using a different network key.
 *
 * If the sequence number is already the active one there is nothing to do. A
 * switch-key command is broadcast, so a router both acts on it and relays it,
 * and hearing it twice has to be harmless.
 *
 * If the key with that sequence number is held, and no rejoin is pending
 * (ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN, bit 2 of zdo_mgmt_nwk_flag, which
 * ss_apsTransportKeyCmdHandle manages), the switch happens. Otherwise this
 * device has missed the transport-key that carried the key, or the key
 * arrived in a way that calls for a rejoin, and it posts an insecure rejoin,
 * which asks the trust centre for the current key.
 *
 * The rejoin flag is cleared on every path, including the one where nothing
 * happened, and the buffer is freed.
 */
void ss_apsSwitchKeyCmdHandle(void *pBuf)
{
	aps_data_ind_t *pInd = pBuf;
	u8 keySeqNum = pInd->asdu[1];

	if (keySeqNum != ss_ib.activeKeySeqNum) {
		if (ss_zdoGetNwkKeyBySeqNum(keySeqNum) != 0 &&
		    (zdo_mgmt_nwk_flag & ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN) == 0) {
			ss_zdoNwkKeySwitch(keySeqNum);
		} else {
			tl_zbTaskPost(ss_zdoInsecureRejoin, 0);
		}
	}

	zdo_mgmt_nwk_flag &= ~ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN;

	zb_buf_free(pBuf);
}

/*
 * Count the device key-pair records in NV, store the count in
 * ss_ib.devKeyPairNum and return it.
 *
 * The count is rebuilt by reading rather than stored: a stored count can
 * disagree with what is actually in flash after a write that did not finish.
 * What nv_flashReadNew fills in when `single' is zero is an itemIfno_t
 * (nv_item_info.h): the call does not read the item but reports where it
 * lives, so opIndex comes back as the highest index in use, not a count, and
 * the loop is inclusive. Each index is then read back and only the records
 * that read cleanly are counted -- a slot whose read fails is a record that
 * was being written when power went.
 */
u16 ss_devKeyPairInfoGet(void)
{
	ss_dev_pair_set_t rec;
	itemIfno_t info;
	/*
	 * Signed: against the u16 opIndex the comparison is then a signed one.
	 */
	s32 i;

	info.opIndex = 0;
	info.opSect = 0;

	ss_ib.devKeyPairNum = 0;

	if (nv_flashReadNew(0, NV_MODULE_KEYPAIR, ITEM_FIELD_IDLE,
	                    sizeof(rec), (u8 *)&info) != NV_SUCC) {
		return ss_ib.devKeyPairNum;
	}

	for (i = 0; i <= info.opIndex; i++) {
		if (nv_itemReadAt(NV_MODULE_KEYPAIR, NV_ITEM_SS_KEY_PAIR, &info,
		                  i, sizeof(rec), &rec) == NV_SUCC) {
			ss_ib.devKeyPairNum++;
		}
	}

	return ss_ib.devKeyPairNum;
}

/*
 * Delete the key-pair record of the device with IEEE address pExtAddr.
 *
 * The record is found by walking the NV index; a slot that will not read is
 * skipped rather than treated as a mismatch. There is one record per device,
 * so the search stops at the first match, and the count is decremented only
 * on the path that deleted something.
 *
 * Returns NV_SUCC when a record was deleted (the status of the earlier
 * lookup, which must have been NV_SUCC to get there), the lookup's error, or
 * NV_ITEM_NOT_FOUND when no record names the device -- which the caller can
 * tell apart from a flash error.
 */
nv_sts_t ss_devKeyPairDelete(u8 *pExtAddr)
{
	ss_dev_pair_set_t rec;
	itemIfno_t info;
	nv_sts_t sts;
	s32 i;

	sts = nv_itemInfoGet(NV_MODULE_KEYPAIR, sizeof(rec), &info);
	if (sts != NV_SUCC) {
		return sts;
	}

	for (i = 0; i <= info.opIndex; i++) {
		if (nv_itemReadAt(NV_MODULE_KEYPAIR, NV_ITEM_SS_KEY_PAIR, &info,
		                  i, sizeof(rec), &rec) == NV_SUCC
		    && !memcmp(pExtAddr, rec.device_address,
		               sizeof(rec.device_address))) {
			nv_itemDeleteAt(NV_MODULE_KEYPAIR, NV_ITEM_SS_KEY_PAIR,
			                &info, i);

			ss_ib.devKeyPairNum--;

			return sts;
		}
	}

	return NV_ITEM_NOT_FOUND;
}

/*
 * Find the key-pair record to use for the device pExtAddr, copying it into
 * pRec. Returns NV_SUCC when one was found, NV_ITEM_NOT_FOUND when none was,
 * or the error of the initial NV lookup.
 *
 * There can be more than one candidate and they are not equal, so the scan
 * does not stop at the first hit. In order of preference:
 *
 *   a verified unique key for this device   -- taken at once, scan stops
 *   an unverified unique key for this device -- remembered, scan continues
 *   the first record holding a global key   -- remembered, scan continues
 *
 * A verified key is the only one that ends the search, because nothing found
 * later could be better. The global-key record is remembered without
 * comparing addresses, which is the point of a global key: it is not tied to
 * a device. Only the first global record is kept, and once a record is held,
 * later records are only looked at if they hold a unique key. An unverified
 * match does replace a remembered global key, and is not replaced by one.
 *
 * pRec doubles as the scan buffer, which is why the winner is copied out of
 * `best' at the end rather than tracked by pointer. When nothing was found,
 * pRec is cleared, so the caller never sees a half-scanned record.
 *
 * Only records that read back cleanly are examined: a slot whose read fails
 * for any reason (absent, or a record that was being written when power
 * went) is skipped.
 */
nv_sts_t ss_devKeyPairFind(u8 *pExtAddr, ss_dev_pair_set_t *pRec)
{
	ss_dev_pair_set_t best;
	itemIfno_t info;
	nv_sts_t sts;
	nv_sts_t found = NV_ITEM_NOT_FOUND;
	u8 *pBest = 0;
	u8 keyType;
	s32 i;

	sts = nv_itemInfoGet(NV_MODULE_KEYPAIR, sizeof(*pRec), &info);
	if (sts != NV_SUCC) {
		return sts;
	}

	for (i = 0; i <= info.opIndex; i++) {
		if (nv_itemReadAt(NV_MODULE_KEYPAIR, NV_ITEM_SS_KEY_PAIR, &info,
		                  i, sizeof(*pRec), pRec) != NV_SUCC) {
			continue;
		}

		keyType = pRec->apsLinkKeyType;

		if (pBest == 0 && keyType == SS_GLOBAL_LINK_KEY) {
			best = *pRec;
			pBest = (u8 *)pRec;
			found = NV_SUCC;

			continue;
		}

		if (keyType != SS_UNIQUE_LINK_KEY) {
			continue;
		}

		if (pRec->keyAttr == SS_UNVERIFIED_KEY) {
			if (memcmp(pExtAddr, pRec->device_address,
			           sizeof(pRec->device_address)) != 0) {
				continue;
			}

			best = *pRec;
			pBest = (u8 *)pRec;
			found = NV_SUCC;
		}

		/* keyAttr (+24), read again through the record's bytes. */
		if (((u8 *)pRec)[24] != SS_VERIFIED_KEY) {
			continue;
		}

		if (memcmp(pExtAddr, pRec->device_address,
		           sizeof(pRec->device_address)) != 0) {
			continue;
		}

		return sts;
	}

	if (found == NV_SUCC) {
		*pRec = best;
	} else {
		memset(pRec, 0, sizeof(*pRec));
	}

	return found;
}

/* The APSME-VERIFY-KEY.request, security_service.h. */
typedef struct {
	u8 dstAddr[8];              /* +0 */
	u8 keyType;                 /* +8 */
} ss_apsmeVerifyKeyReq_t;      /* 9 */

/*
 * APSME-VERIFY-KEY.request (spec 4.4.8): prove to the trust centre that this
 * device holds the trust-centre link key it was sent, with an APS Verify Key
 * command.
 *
 * Three things have to be true and each is refused the same way (the buffer
 * freed): the destination must be the trust centre; this device must not
 * itself be the trust centre; and the key type must be the trust-centre link
 * key.
 *
 * What goes on the air is a hash, not the key: the link key hashed over the
 * single byte 3 (spec 4.5.3), which the trust centre computes from its own
 * copy and compares. The hash is taken over keyPairSetNew -- the key that has
 * just been established and not yet confirmed -- and if that record is not in
 * use there is nothing to verify, so the request is dropped as well, as it
 * is when the hash cannot be computed. The command goes out with NWK
 * security only, to the trust centre's extended address.
 */
void ss_apsmeVerifyKeyReq(void *pReq)
{
	ss_apsmeVerifyKeyReq_t *pVerify = pReq;
	aps_cmd_req_t req;
	u8 *pCmd;
	u8 keyType;
	u8 hashInput;
	u8 hash[SS_KEY_HASH_SIZE];

	if (memcmp(pVerify->dstAddr, ss_ib.trust_center_address,
	           sizeof(pVerify->dstAddr)) != 0 ||
	    g_zbNwkCtx.is_tc ||
	    pVerify->keyType != SS_TC_LINK_KEY) {
		zb_buf_free(pReq);

		return;
	}

	keyType = pVerify->keyType;

	memset(&req, 0, sizeof(req));

	req.asduLen = APS_VERIFY_KEY_LEN;

	pCmd = tl_bufInitalloc(pReq, APS_VERIFY_KEY_LEN);

	req.asdu = pCmd;
	req.dstAddrMode = ZB_ADDR_64BIT_DEV;
	req.nwkSecurity = 1;

	memcpy(req.dstAddr.extAddr, pVerify->dstAddr,
	       sizeof(req.dstAddr.extAddr));

	req.pBuf = pReq;

	pCmd[0] = APS_CMD_VERIFY_KEY;
	pCmd[1] = keyType;

	memcpy(pCmd + 2, g_zbInfo.macPib.extAddress,
	       sizeof(g_zbInfo.macPib.extAddress));

	if (((ss_dev_pair_set_t *)ss_ib.keyPairSetNew)->used == 0) {
		zb_buf_free(pReq);

		return;
	}

	hashInput = SS_KEY_HASH_INPUT_VERIFY;

	if (ss_keyHash(&hashInput, ((ss_dev_pair_set_t *)ss_ib.keyPairSetNew)->linkKey,
	               hash) != 0) {
		zb_buf_free(pReq);

		return;
	}

	memcpy(pCmd + 10, hash, sizeof(hash));

	aps_cmd_send(&req, APS_CMD_SEND_VERIFY_KEY);
}

/* Return the NWK frame counter this device sends with next. */
u32 ss_outgoingFrameCntGet(void)
{
	return ss_ib.outgoingFrameCounter;
}

/*
 * List the IEEE addresses of the devices this node holds link keys for: skip
 * the first `start_idx' stored key pairs, copy up to `num' addresses into
 * `nodeMacAddrList' and say in `validNum' how many were copied. Returns the
 * number of key pairs held (ss_ib.devKeyPairNum), or 0 when the key-pair
 * module has never been written.
 */
u16 ss_nodeMacAddrFromdevKeyPair(u16 start_idx, u8 num, u8 *validNum,
                                 u8 (*nodeMacAddrList)[8])
{
	ss_dev_pair_set_t keyPair;
	itemIfno_t itemInfo;
	s32 k = 0;
	u8 j = 0;
	s32 i;

	if (nv_itemInfoGet(NV_MODULE_KEYPAIR, sizeof(keyPair),
	                   &itemInfo) != NV_SUCC) {
		return 0;
	}

	*validNum = 0;

	for (i = 0; (i <= itemInfo.opIndex) && (j < num); i++) {
		if (nv_itemReadAt(NV_MODULE_KEYPAIR, NV_ITEM_SS_KEY_PAIR, &itemInfo,
		                  i, sizeof(keyPair), &keyPair) == NV_SUCC) {
			if (k >= start_idx) {
				memcpy(nodeMacAddrList, keyPair.device_address, EXT_ADDR_LEN);
				nodeMacAddrList++;
				j++;
				*validNum = j;
			}
			k++;
		}
	}

	return ss_ib.devKeyPairNum;
}
