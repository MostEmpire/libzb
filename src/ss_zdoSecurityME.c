/*
 * ss_zdoSecurityME.c -- the ZDO's side of the security machinery.
 *
 * The ZDO security manager (Zigbee spec chapter 4): bringing a
 * child into the network (authenticating it, recording it, and either
 * telling the trust centre with APSME-UPDATE-DEVICE or, in a distributed
 * network, transporting the network key to it), taking delivery of
 * transported network and trust-centre link keys, switching and installing
 * network keys, choosing between centralized and distributed security,
 * loading the security information base (ss_ib, ss_info_base.h) at start-up,
 * persisting the outgoing NWK frame counter, and handling the
 * APSME-REMOVE-DEVICE and APSME-UPDATE-DEVICE indications.
 *
 * The APS half of the security service (the APSME primitives themselves and
 * the device key-pair table) is ss_apsSecurityME.c. Interface:
 * ss_zdoSecurityME.h and ss_zdo_security.h.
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
#include "zb_storage.h"       /* g_zero_addr, g_invalid_addr, g_null_securityKey */
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_drv_nv.h"
#include "sdk_ev.h"
#include "sdk_ev_buffer.h"
#include "sdk_ev_timer.h"
#include "sdk_ss.h"
#include "sdk_string.h"
#include "aps_ib.h"
#include "nwk_addr_map.h"
#include "nwk_join.h"
#include "ss_apsSecurityME.h"
#include "ss_aps_security.h"
#include "ss_zdoSecurityME.h"
#include "ss_zdo_security.h"
#include "ss_sec_ctrl.h"

/* This unit reads aps_ib with word accesses, so it sees it 4-aligned. */
extern aps_pib_attributes_t aps_ib __attribute__((aligned(4)));
#include "nwk_ctx.h"

#include "nwk_neighbor.h"
#include "sdk_nwk.h"
#include "ss_info_base.h"
#include "zdo_nwk_manager.h"
#include "ss_zdo_types.h"
#include "zb_buffer_model.h"
#include "ss_transport_key.h"
#include "ss_dev_pair.h"
#include "nwk_primitives.h"
#include "sdk_zdo.h"
#include "zb_info.h"
#include "sdk_bdb.h"
#include "nwk_nlme_types.h"
#include "sdk_zb_common.h"     /* TL_RETURN_INVALID */
#include "nwk_routing_find.h"
#include "aps_binding.h"
#include "zdo_callbacks.h"     /* zdoAppIndCbLst */

/*
 * The outgoing frame counter is a 32-bit value and the stack does not let it
 * run to the top. Past the halfway mark it is restarted from zero at a key
 * switch, which is safe because the pair (key, counter) is what must never
 * repeat, and the key has just changed.
 */
#define SS_FRAME_COUNTER_LIMIT      0x80000000

/*
 * The source lines reported with this file's exceptions. sys_exceptionPost
 * takes (line, event), and the SDK's ZB_EXCEPTION_POST macro fills the first
 * from __LINE__, so these are the lines of the posts in Telink's own
 * ss_zdoSecurityME.c; they are kept so that an exception report reads the
 * same as the SDK library's.
 */
#define SS_SECURITY_MODE_SET_LINE       594
#define SS_USE_KEY_SRC_LINE             499
#define SS_NWK_KEY_CFG_SRC_LINE         475

/* The exception posted for a network-key index out of range. */
#define SYS_EXCEPTTION_ZB_SS_KEY_INDEX  0x40

/*
 * The exception posted when a caller asks for something it may not (ev.h's
 * SYS_EXCEPTTION_COMMON_PARAM_ERROR): here, a security-mode change on a
 * running network.
 */
#define SYS_EXCEPTTION_COMMON_PARAM_ERROR   4

/*
 * security_service.h. The security timeout period: how long a pending key
 * exchange may take (ss_devKeyPairTimeoutCb). The same for every device and
 * never reconfigured.
 */
#define SS_TIMEOUT_PERIOD_MS        5000

/*
 * The status an APSME-UPDATE-DEVICE carries (security_service.h), exactly the
 * spec's enumeration. There is no code for a secured join, because
 * there is no such thing -- a device joining for the first time has no key
 * to secure itself with -- so that combination gets the out-of-range value.
 */
#define SS_UPDATE_DEV_SECURED_REJOIN    0
#define SS_UPDATE_DEV_UNSECURED_JOIN    1
#define SS_UPDATE_DEV_DEVICE_LEFT       2
#define SS_UPDATE_DEV_UNSECURED_REJOIN  3
#define SS_UPDATE_DEV_STATUS_UNKNOWN    0xff

/*
 * ss_ib.preConfiguredKeyType. Key types from four up are trust-centre link
 * keys, which is bit 2 of the field; a device that joins under one of those
 * is not given the network key in the clear.
 */
#define SS_KEY_TYPE_IS_TC_LINK_KEY(t)   ((t) & 0x04)

/* The key type of a transported trust-centre link key. */
#define SS_TRANSPORT_TC_LINK_KEY 4

/* A key-pair record's keyAttr: received but not yet verified. */
#define SS_KEY_ATTR_UNVERIFIED 1

/* A key-pair record's apsLinkKeyType: a unique (not global) link key. */
#define SS_APS_LINK_KEY_UNIQUE 0

/* The number of network-key material sets in ss_ib. */
#define SS_NWK_MATERIAL_SLOTS 2

/* The size of a network-key material set and the offset of the first in ss_ib. */
#define SS_MATERIAL_SET_SIZE        18
#define SS_MATERIAL_SET_BASE        16

/* The highest network-key index (and sequence number) this stack accepts. */
#define SS_KEY_INDEX_MAX            1

/*
 * How often the outgoing frame counter reaches flash: once every 1024 frames.
 * Writing it on every frame would wear the sector out in days; writing it
 * never would let the counter go backwards across a reset, which makes every
 * neighbour reject this device's frames as replays.
 */
#define SS_FRAME_CNT_SAVE_INTERVAL      1024

/*
 * What the network layer keeps about a node in non-volatile storage
 * (nwk_addr_map.h): who it is, where it sits in the tree, and the same three
 * flags the neighbour entry carries, in the same bit positions. Twelve bytes.
 * The neighbour entry's `used' bit has no counterpart here: it says whether a
 * neighbour slot is occupied, a property of the table and not of the node.
 */
typedef struct {
	u16 shortAddr;                  /* +0  */
	u8  extAddr[EXT_ADDR_LEN];      /* +2  */
	u8  depth;                      /* +10 */
	u8  rxOnWhileIdle : 1;          /* +11 */
	u8  deviceType    : 3;
	u8  relationship  : 3;
	u8  reserved      : 1;
} nwk_nodeAddrInfo_t;               /* 12 */

/*
 * Record a child in non-volatile storage.
 *
 * The neighbour entry is the authority on what the child is -- its depth in
 * the tree, whether its receiver stays on, what kind of device it is and how
 * it is related to this one -- but not on its addresses. Those live in the
 * address map, and the entry only holds an index into it, which is why both
 * addresses are fetched rather than copied across.
 *
 * The write does not happen here. The record is built into a freshly
 * allocated buffer and posted to nwk_nodeAddrInfoStore, because flash writes
 * block and this is called from the middle of the join. Posting hands the
 * buffer to the task loop, which owns it from that moment.
 *
 * A failed allocation returns silently. The child is in the network either
 * way -- the neighbour table already has it -- and all that is lost is the
 * record surviving a reset, which the next join will write again.
 */
void ss_zdoChildTableStore(tl_zb_normal_neighbor_entry_t *pNbr)
{
	nwk_nodeAddrInfo_t *pInfo;

	pInfo = ev_buf_allocate(sizeof(nwk_nodeAddrInfo_t));

	if (!pInfo) {
		return;
	}

	pInfo->shortAddr = tl_zbshortAddrByIdx(pNbr->addrmapIdx);

	tl_zbExtAddrByIdx(pNbr->addrmapIdx, pInfo->extAddr);

	pInfo->relationship = pNbr->relationship;
	pInfo->rxOnWhileIdle = pNbr->rxOnWhileIdle;
	pInfo->deviceType = pNbr->deviceType;

	pInfo->depth = pNbr->depth;

	tl_zbTaskPost(nwk_nodeAddrInfoStore, pInfo);
}

/*
 * Switch the network key to the one carried under this sequence number
 * (APSME-SWITCH-KEY).
 *
 * A switch-key command names a key by its sequence number, not by its value,
 * so the first thing to do is find which of the two material sets holds it.
 * An unknown sequence number is a switch to a key this device was never
 * given, and the command is ignored. A switch to the key already active
 * returns just as quietly: the command is broadcast, so a repeat is the
 * common case, and everything below it writes to flash.
 *
 * Two things then change together: the index that says which material set is
 * live, and the sequence number that names it.
 *
 * The frame counter is restarted if it has passed the halfway mark. That is
 * the one moment it can safely be done: security depends on never reusing a
 * (key, counter) pair, and the key has just changed. Below the mark it is
 * left alone.
 *
 * The neighbours' incoming counters are reset for the same reason from the
 * other direction: a neighbour's frames under the new key may carry counters
 * below the high-water mark remembered from the old one, and would otherwise
 * be rejected as replays.
 *
 * Both saves are to flash: the frame counter has its own NV item because it
 * changes far more often than the rest, and the security information block
 * carries the index and sequence number just written.
 */
void ss_zdoNwkKeySwitch(u8 seqNum)
{
	u8  idx;

	for (idx = 0; idx < 2; idx++) {
		if (ss_ib.nwkSecurMaterialSet[idx].keySeqNum == seqNum) {
			break;
		}
	}

	if (idx == 2) {
		return;
	}

	if (ss_ib.activeKeySeqNum == seqNum) {
		return;
	}

	ss_ib.activeSecureMaterialIndex = idx;
	ss_ib.activeKeySeqNum = seqNum;

	if (ss_ib.outgoingFrameCounter > SS_FRAME_COUNTER_LIMIT) {
		ss_ib.outgoingFrameCounter = 0;
	}

	tl_neighborFrameCntReset();

	nv_nwkFrameCountSaveToFlash(ss_ib.outgoingFrameCounter);

	zdo_ssInfoSaveToFlash();
}

/*
 * Choose whether this network has a trust centre: SS_SEMODE_CENTRALIZED or
 * SS_SEMODE_DISTRIBUTED (sdk_ss.h).
 *
 * The mode is not stored as a mode. It is carried entirely by the trust
 * centre address: all ones means there is no trust centre and the network is
 * distributed, and anything else means there is one
 * (ss_securityModeIsDistributed compares that address with the all-ones
 * constant and nothing else).
 *
 * So centralized clears the address rather than setting it. The real trust
 * centre address is not known yet at this point; it is learned when the
 * device joins, and zero is the "not learned" value the rest of the stack
 * tests for. Distributed writes the all-ones address.
 *
 * The trust-centre policy's updateTCLKrequired is set at the same time: a
 * centralized network requires a joining device to go on to update its
 * trust-centre link key, and a distributed one cannot. ss_apsmeRequestKeyReq
 * reads it and returns immediately when it is clear.
 *
 * Once this device is authenticated with a trust centre whose address it
 * has learned (neither zero nor all ones), the mode cannot change: that
 * would wipe or replace the address of the trust centre the network is
 * running under. Such a call is refused -- nothing is changed -- and
 * reported as a parameter error (SYS_EXCEPTTION_COMMON_PARAM_ERROR).
 *
 * A mode that is neither returns without touching anything.
 */
void ss_securityModeSet(u8 mode)
{
	if (aps_ib.aps_authenticated) {
		if (memcmp(ss_ib.trust_center_address, g_zero_addr, EXT_ADDR_LEN)
		    && memcmp(ss_ib.trust_center_address, g_invalid_addr, EXT_ADDR_LEN)) {
			sys_exceptionPost(SS_SECURITY_MODE_SET_LINE,
			                  SYS_EXCEPTTION_COMMON_PARAM_ERROR);

			return;
		}
	}

	if (mode == SS_SEMODE_CENTRALIZED) {
		ss_ib.tcPolicy.updateTCLKrequired = 1;

		memset(ss_ib.trust_center_address, 0, EXT_ADDR_LEN);

		return;
	}

	if (mode == SS_SEMODE_DISTRIBUTED) {
		ss_ib.tcPolicy.updateTCLKrequired = 0;

		memcpy(ss_ib.trust_center_address, g_invalid_addr, EXT_ADDR_LEN);
	}
}

/*
 * Bring the security information block up at start-up.
 *
 * Two ways in, and which one is taken says whether this device has a past.
 *
 * It has one if it is not factory-new and the stored block loads: then keys,
 * counters and the trust centre come back from flash. The authenticated flag
 * is set because a device that was in a network is still in it across a
 * reset; the neighbours' incoming counters are cleared because they are the
 * one thing that must not be restored; and the device key pairs are read back
 * separately, because they live in their own NV item.
 *
 * It has none if it is factory-new, or if the stored block fails to load --
 * the two are deliberately the same path. On that path the argument decides
 * the security level: level 5 (ENC-MIC-32) with fresh-only enforcement when
 * security is wanted, level 0 when it is not. The pre-configured key type and
 * the device key-pair count are cleared in the secured branch only, since an
 * unsecured device never consults them.
 *
 * The timeout period and the frame counter are set on both paths. The
 * counter has its own NV item precisely because it changes far more often
 * than the rest of the block, so the flash copy is authoritative even when
 * the block itself has just been restored. A counter that will not load
 * starts from zero.
 */
void ss_zdoInit(u8 secureEnable)
{
	u32 frameCounter;

	if (!g_zbNwkCtx.is_factory_new && zdo_ssInfoInit() == NV_SUCC) {
		aps_ib.aps_authenticated = 1;

		tl_neighborFrameCntReset();

		ss_devKeyPairInfoGet();
	} else if (secureEnable) {
		ss_ib.securityLevel = SS_SEC_LEVEL_ENC_MIC32;
		ss_ib.secureAllFresh = 1;

		ss_ib.preConfiguredKeyType = 0;

		ss_ib.devKeyPairNum = 0;
	} else {
		ss_ib.securityLevel = 0;
	}

	ss_ib.ssTimeoutPeriod = SS_TIMEOUT_PERIOD_MS;

	frameCounter = 0;

	if (nv_nwkFrameCountFromFlash(&frameCounter) == NV_SUCC) {
		ss_ib.outgoingFrameCounter = frameCounter;
	} else {
		ss_ib.outgoingFrameCounter = 0;
	}
}

/*
 * A child has joined below us. Get it authenticated (the parent's side
 * of authentication, spec 4.6.3). arg is an ss_zdoChildAuthReq_t in a pool
 * buffer, which is consumed: reused for the request posted on, or freed.
 *
 * The buffer is rebuilt in place, so the first thing done is to take a copy.
 * Everything after that reads the copy and writes the caller's buffer, and
 * the two request types are laid out so that the addresses do not have to
 * move: the incoming type is the outgoing update-device request with two
 * extra bytes on the end.
 *
 * Those two bytes -- whether the child rejoined and whether that was secured
 * -- turn into the update-device status. They are combined into one two-bit
 * value, secureRejoin | (rejoin << 1), and mapped as the spec has it: a
 * first-time join is unsecured, a rejoin is either secured or not, and the
 * fourth combination (a secured first join) gets the out-of-range value and
 * is carried through rather than rejected here.
 *
 * An unsecured network stops here. With the security level at zero there is
 * no key to transport and no trust centre to notify, so all that is left is
 * the neighbour table: a child that was waiting on authentication gets it. An
 * end device becomes a child and is written to non-volatile storage, because
 * this device is its parent and has to find it again after a reset. A router
 * becomes a sibling.
 *
 * With security on, a secured rejoin by a device that is already our child
 * is the moment its stored record is rewritten, because the rejoin proved the
 * record is still true.
 *
 * Then the fork: a centralized network has a trust centre somewhere else, so
 * the buffer becomes an APSME-UPDATE-DEVICE.request addressed to it and the
 * decision is passed up. A distributed network has none, so this router
 * transports the network key itself (APSME-TRANSPORT-KEY).
 *
 * Transporting the key only makes sense to a device that does not have it:
 * a secured or unsecured rejoin gets no fresh copy and the buffer is freed.
 * That leaves the first-time join and the unknown combination, which both get
 * the key. The key is withheld when the pre-configured key type is a
 * trust-centre link key: those networks do not hand the network key out in
 * the clear, so the request goes with a zeroed key and sequence number 0.
 *
 * The transport-key request is written through a second pointer to the same
 * buffer; the two request types share only their first eight bytes, the
 * destination address.
 */
void ss_zdoChildAuthStart(void *arg)
{
	ss_zdoChildAuthReq_t *pReq = arg;
	ss_zdoChildAuthReq_t ind;
	tl_zb_normal_neighbor_entry_t *pNbr;
	ss_apsmeTransportKeyReq_t *pKeyReq;
	u8 status;
	u8 joinKind;

	memcpy(&ind, pReq, sizeof(ss_zdoChildAuthReq_t));

	joinKind = ind.secureRejoin | ((ind.rejoinNwk != 0) << 1);

	if (joinKind == 0) {
		status = SS_UPDATE_DEV_UNSECURED_JOIN;
	} else if (joinKind == 3) {
		status = SS_UPDATE_DEV_SECURED_REJOIN;
	} else if (joinKind == 2) {
		status = SS_UPDATE_DEV_UNSECURED_REJOIN;
	} else {
		status = SS_UPDATE_DEV_STATUS_UNKNOWN;
	}

	pNbr = nwk_neTblGetByExtAddr(ind.devAddr);

	if (ss_ib.securityLevel == 0) {
		if (pNbr && pNbr->relationship == NEIGHBOR_IS_UNAUTH_CHILD) {
			if (pNbr->deviceType == NWK_DEVICE_TYPE_ED) {
				pNbr->relationship = NEIGHBOR_IS_CHILD;

				ss_zdoChildTableStore(pNbr);
			} else {
				pNbr->relationship = NEIGHBOR_IS_SIBLING;
			}
		}

		zb_buf_free(pReq);

		return;
	}

	if (status == SS_UPDATE_DEV_SECURED_REJOIN) {
		if (pNbr && pNbr->relationship == NEIGHBOR_IS_CHILD) {
			ss_zdoChildTableStore(pNbr);
		}
	}

	if (memcmp(ss_ib.trust_center_address, g_invalid_addr, EXT_ADDR_LEN)) {
		pReq->status = status;

		memcpy(pReq->dstAddr, ss_ib.trust_center_address, EXT_ADDR_LEN);

		pReq->devShortAddr = ind.devShortAddr;

		memcpy(pReq->devAddr, ind.devAddr, EXT_ADDR_LEN);

		tl_zbTaskPost(ss_apsmeUpdateDevReq, pReq);

		return;
	}

	if (status == SS_UPDATE_DEV_UNSECURED_REJOIN
	    || status == SS_UPDATE_DEV_SECURED_REJOIN) {
		zb_buf_free(pReq);

		return;
	}

	pKeyReq = arg;

	memcpy(pKeyReq->dstAddr, ind.devAddr, EXT_ADDR_LEN);

	pKeyReq->keyType = SS_STANDARD_NETWORK_KEY;

	if (SS_KEY_TYPE_IS_TC_LINK_KEY(ss_ib.preConfiguredKeyType)) {
		memset(pKeyReq->key, 0, SEC_KEY_LEN);

		pKeyReq->keySeqNum = 0;
	} else {
		memcpy(pKeyReq->key,
		       ss_ib.nwkSecurMaterialSet[
		               ss_ib.activeSecureMaterialIndex].key,
		       SEC_KEY_LEN);

		pKeyReq->keySeqNum = ss_ib.activeKeySeqNum;
	}

	pKeyReq->relayByParent = 0;
	pKeyReq->nwkSecurity = 0;

	tl_zbTaskPost(ss_apsmeTransportKeyReq, pKeyReq);
}

/*
 * Find the network key a frame was encrypted under, by the key sequence
 * number in its auxiliary header. Returns the sixteen key bytes, or a null
 * pointer when neither material set carries that sequence number.
 *
 * The active key is tried first and the other one second. Almost every frame
 * arrives under the key currently in use; the second slot exists for the
 * window around a key switch, when devices that have not yet heard the switch
 * are still sending under the previous sequence number and their frames have
 * to stay decryptable. There are exactly two slots, so "the other one" is the
 * active index plus one, modulo two.
 *
 * The key sits at the start of the material set, so the entry address is the
 * key address.
 */
u8 *ss_zdoGetNwkKeyBySeqNum(u8 keySeqNum)
{
	u32 idx = ss_ib.activeSecureMaterialIndex;

	/*
	 * Step to the other slot only if the active one does not match; the one
	 * test after it then serves both.
	 */
	if (ss_ib.nwkSecurMaterialSet[idx].keySeqNum != keySeqNum) {
		idx = (idx + 1) & 1;
	}

	if (ss_ib.nwkSecurMaterialSet[idx].keySeqNum == keySeqNum) {
		return ss_ib.nwkSecurMaterialSet[idx].key;
	}

	return 0;
}

/*
 * Handle an APSME-TRANSPORT-KEY.indication: install the
 * delivered key and continue the exchange it belongs to. arg is an
 * ss_apsme_transport_key_ind_t in a pool buffer, which is consumed.
 *
 * A standard network key:
 *
 *   * The sender is adopted as the trust centre if none is known yet.
 *   * Unless the network uses a trust-centre link key as its pre-configured
 *     key, or the key is all zeros, the key goes into a material set: if one
 *     already holds this key, sequence number and type, nothing changes;
 *     otherwise the first set that is empty, or is not the active one, is
 *     overwritten.
 *   * If this device is waiting to be authenticated (the authentication
 *     timer of the join is running and it is not yet authenticated), the
 *     wait ends: the timer and any held confirm are dropped, the buffer is
 *     rebuilt into an NLME-JOIN.confirm with success, the device marks itself
 *     authenticated and makes the delivered key active, and the confirm goes
 *     to zdo_nlme_join_confirm. Building the confirm overwrites the first
 *     three key bytes, so the key-type and null-key test is made again
 *     afterwards rather than reused. Otherwise the buffer is freed.
 *
 * A trust-centre link key goes into the pending key-pair record
 * (ss_ib.keyPairSetNew) as an unverified unique link key, with fresh frame
 * counters, and the indication becomes an APSME-VERIFY-KEY.request. A timer
 * of ssTimeoutPeriod discards the pending pair if verification does not
 * complete (ss_devKeyPairTimeoutCb).
 *
 * Any other key type is dropped.
 */
void ss_zdoTransportKeyIndHandle(void *arg)
{
	ss_apsme_transport_key_ind_t *ind = arg;
	ss_pending_key_pair_t *pending;
	ss_material_set_t *material;
	u8 index = 0;

	if (ind->keyType == SS_STANDARD_NETWORK_KEY) {
		if (!memcmp(ss_ib.trust_center_address, g_zero_addr, EXT_ADDR_LEN)) {
			memcpy(ss_ib.trust_center_address, ind->srcAddr, EXT_ADDR_LEN);
		}
		if (!SS_KEY_TYPE_IS_TC_LINK_KEY(ss_ib.preConfiguredKeyType)
		    && memcmp(ind->key, g_null_securityKey, SEC_KEY_LEN)) {
			for (index = 0; index < SS_NWK_MATERIAL_SLOTS; index++) {
				material = &ss_ib.nwkSecurMaterialSet[index];
				if (!memcmp(ss_ib.nwkSecurMaterialSet[index].key, ind->key, SEC_KEY_LEN)
				    && material->keySeqNum == ind->keySeqNum
				    && material->keyType == ind->keyType) {
					break;
				}
				if (!memcmp(ss_ib.nwkSecurMaterialSet[index].key, g_null_securityKey, SEC_KEY_LEN)
				    || material->keySeqNum != ss_ib.activeKeySeqNum
				    || index != ss_ib.activeSecureMaterialIndex) {
					memcpy(ss_ib.nwkSecurMaterialSet[index].key, ind->key, SEC_KEY_LEN);
					material->keySeqNum = ind->keySeqNum;
					material->keyType = ind->keyType;
					break;
				}
			}
		}
		if (aps_ib.aps_authenticated || !g_zdo_nwk_manager.authCheckTimerEvt) {
			goto DROP;
		}
		if (g_zdo_nwk_manager.authCheckCnfBuf) {
			zb_buf_free(g_zdo_nwk_manager.authCheckCnfBuf);
			g_zdo_nwk_manager.authCheckCnfBuf = 0;
		}
		ev_timer_taskCancel(&g_zdo_nwk_manager.authCheckTimerEvt);
		tl_nwkBuildJoinCnfPrimitive(arg, 0);
		aps_ib.aps_authenticated = 1;

		/*
		 * The join-confirm write overlaps the first three key bytes, so the
		 * key is tested again here.
		 */
		if (!SS_KEY_TYPE_IS_TC_LINK_KEY(ss_ib.preConfiguredKeyType)
		    && memcmp(ind->key, g_null_securityKey, SEC_KEY_LEN)) {
			ss_ib.activeKeySeqNum = ind->keySeqNum;
			ss_ib.activeSecureMaterialIndex = index;
		}
		tl_zbTaskPost(zdo_nlme_join_confirm, ind);
		return;
	}
	if (ind->keyType == SS_TRANSPORT_TC_LINK_KEY) {
		pending = (void *)ss_ib.keyPairSetNew;
		if (pending->timer) {
			ev_timer_taskCancel(&pending->timer);
		}
		memset(&pending->keyPairSet, 0, sizeof(pending->keyPairSet));
		memcpy(pending->keyPairSet.device_address, ind->srcAddr, EXT_ADDR_LEN);
		memcpy(pending->keyPairSet.linkKey, ind->key, SEC_KEY_LEN);
		pending->keyPairSet.apsLinkKeyType = SS_APS_LINK_KEY_UNIQUE;
		pending->keyPairSet.keyAttr = SS_KEY_ATTR_UNVERIFIED;
		pending->keyPairSet.incomingFrameCounter = 0;
		pending->keyPairSet.outgoingFrameCounter = 0;
		pending->keyPairSet.used = 1;
		ss_ib.tcLinkKeyType = 0;
		tl_zbTaskPost(ss_apsmeVerifyKeyReq, ind);
		pending->timer = ev_timer_taskPost(ss_devKeyPairTimeoutCb, 0,
		                                   ss_ib.ssTimeoutPeriod);
		return;
	}
DROP:
	zb_buf_free(ind);
}

/*
 * Is the network running distributed security? A distributed network is one
 * with no trust centre, so the test is exactly that: the trust centre address
 * equals the all-ones invalid address. Returns 1 or 0.
 */
u8 ss_securityModeIsDistributed(void)
{
	return memcmp(ss_ib.trust_center_address, g_invalid_addr, 8) == 0;
}

/*
 * Is a network key configured? Returns 1 when the active material set's key
 * is not sixteen zero bytes. There is no separate "key present" flag: a key
 * of all zeros is the absence of a key.
 */
u8 ss_keyPreconfigured(void)
{
	const u8 *pKey =
	    ss_ib.nwkSecurMaterialSet[ss_ib.activeSecureMaterialIndex].key;
	u8 i;

	for (i = 0; i < SEC_KEY_LEN; i++) {
		if (pKey[i] != 0) {
			break;
		}
	}

	return i != SEC_KEY_LEN;
}

/*
 * Select which of the two network keys is live.
 *
 * Both the active sequence number and the material index are set from the
 * same argument: in this stack slot 0 holds sequence number 0 and slot 1
 * sequence number 1 (see ss_zdoNwkKeyConfigure). An index above 1 is
 * reported as an exception and nothing is changed.
 */
void ss_zdoUseKey(u8 keyIdx)
{
	if (keyIdx > SS_KEY_INDEX_MAX) {
		sys_exceptionPost(SS_USE_KEY_SRC_LINE,
		                  SYS_EXCEPTTION_ZB_SS_KEY_INDEX);

		return;
	}

	ss_ib.activeKeySeqNum = keyIdx;
	ss_ib.activeSecureMaterialIndex = keyIdx;
}

/*
 * Timer callback: the key pair being negotiated (a transported trust-centre
 * link key awaiting verification) has taken too long; throw it away.
 *
 * The whole pending record goes, including the timer handle after it, so a
 * later verification cannot match against a half-finished pair. Returning -1
 * stops the timer: this is a deadline, not a period.
 */
s32 ss_devKeyPairTimeoutCb(void *arg)
{
	ss_pending_key_pair_t *pPending = (void *)ss_ib.keyPairSetNew;

	memset(&pPending->keyPairSet, 0, SS_KEY_PAIR_SET_SIZE);

	pPending->timerBytes[0] = 0;
	pPending->timerBytes[1] = 0;
	pPending->timerBytes[2] = 0;
	pPending->timerBytes[3] = 0;

	return -1;
}

/*
 * Task: rejoin the network this device is already on, without security
 * (a trust-centre rejoin).
 *
 * The extended PAN id is copied out of the NIB into the APS IB first, because
 * the rejoin request reads it from there, and a rejoin is to the same network.
 *
 * If the request fails with ZDO_INSUFFICIENT_SPACE -- what
 * zdo_nwk_rejoin_req returns when no buffer can be allocated -- the function
 * posts itself and tries again on the next pass of the task loop, without
 * counting attempts.
 */
void ss_zdoInsecureRejoin(void *arg)
{
	memcpy(aps_ib.aps_use_ext_panid, g_zbInfo.nwkNib.extPANId, 8);

	aps_ib.aps_use_insecure_join = 1;
	aps_ib.aps_authenticated = 0;

	if (zdo_nwk_rejoin_req(NLME_REJOIN_METHOD_REJOIN, 0) == ZDO_INSUFFICIENT_SPACE) {
		tl_zbTaskPost(ss_zdoInsecureRejoin, 0);
	}
}

/*
 * Persist the outgoing frame counter, occasionally.
 *
 * Three conditions, and each rules out a different kind of pointless write.
 * The counter has to have reached a multiple of the interval; the device has
 * to be on a network; and BDB commissioning has to be idle, because a write
 * during commissioning competes with the ones commissioning is already
 * making.
 *
 * The counter is incremented by one before it is saved, which stops this
 * from firing repeatedly: the saved value is no longer a multiple of the
 * interval. The saved value is also ahead of anything transmitted.
 */
void zdo_ssInfoUpdate(void)
{
	u32 cnt = ss_ib.outgoingFrameCounter;

	if (cnt & (SS_FRAME_CNT_SAVE_INTERVAL - 1)) {
		return;
	}

	if (!g_zbInfo.bdbAttr.nodeIsOnANetwork) {
		return;
	}

	if (g_bdbCtx.state) {
		return;
	}

	ss_ib.outgoingFrameCounter = cnt + 1;

	nv_nwkFrameCountSaveToFlash(cnt + 1);
}

/*
 * Handle an APSME-REMOVE-DEVICE.indication: the trust centre
 * has asked for a device to be removed.
 *
 * The buffer arrives as an aps_removeDeviceInd_t (ss_zdo_types.h) and leaves
 * as an nlme_leave_req_t (nwk_nlme_types.h). The target address overlaps the
 * leave request's two flag bytes, which is why it is compared before either
 * of them is written.
 *
 * The source must be the trust centre -- a remove-device command from anyone
 * else is not authorised, and the buffer is simply freed, without an answer.
 *
 * If the device to remove is this device, the address in the outgoing leave
 * request is cleared, because an all-zero address there means "the device
 * itself". Otherwise the request names the child as it arrived. Both flags go
 * to zero: no removal of children and no rejoin. The request is posted to the
 * NWK layer as an NLME-LEAVE.request.
 */
void ss_zdoRemoveDeviceIndHandle(void *arg)
{
	aps_removeDeviceInd_t *pInd = arg;
	nlme_leave_req_t *pReq = arg;

	if (memcmp(pInd->srcAddr, ss_ib.trust_center_address, EXT_ADDR_LEN)) {
		zb_buf_free(pReq);

		return;
	}

	if (memcmp(pInd->targetAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN) == 0) {
		memset(pReq->deviceAddr, 0, EXT_ADDR_LEN);
	}

	pReq->removeChildren = 0;
	pReq->rejoin = 0;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_LEAVE_REQ, pReq);
}

/*
 * Install a network key into one of the two material sets.
 *
 * The sequence number is also the index: this stack keeps exactly two sets
 * and numbers them 0 and 1, which is what lets ss_zdoGetNwkKeyBySeqNum find
 * a key by matching the number stored here. Anything above 1 is reported as
 * an exception and otherwise ignored.
 */
void ss_zdoNwkKeyConfigure(const u8 *pKey, u8 keySeqNum, u8 keyType)
{
	if (keySeqNum > SS_KEY_INDEX_MAX) {
		sys_exceptionPost(SS_NWK_KEY_CFG_SRC_LINE,
		                  SYS_EXCEPTTION_ZB_SS_KEY_INDEX);

		return;
	}

	memcpy(ss_ib.nwkSecurMaterialSet[keySeqNum].key, pKey, SEC_KEY_LEN);

	ss_ib.nwkSecurMaterialSet[keySeqNum].keySeqNum = keySeqNum;
	ss_ib.nwkSecurMaterialSet[keySeqNum].keyType = keyType;
}

/* Is this sixteen-byte key all zeros? */
bool ss_keyIsEmpty(u8 *key)
{
	u8 i;

	for (i = 0; i < SEC_KEY_LEN; i++) {
		if (key[i]) {
			break;
		}
	}

	return (i == SEC_KEY_LEN);
}

/*
 * Store a link key for the device `addr' as a key-pair record, with fresh
 * frame counters, through ss_devKeyPairSave.
 */
void ss_zdoLinkKeyConfigure(u8 *addr, u8 *key, u8 keyAttr, u8 keyType)
{
	ss_dev_pair_set_t tmp;

	memcpy(tmp.linkKey, key, SEC_KEY_LEN);
	tmp.apsLinkKeyType = keyType;
	tmp.keyAttr = keyAttr;
	tmp.incomingFrameCounter = 0;
	tmp.outgoingFrameCounter = 0;
	memcpy(tmp.device_address, addr, EXT_ADDR_LEN);

	ss_devKeyPairSave((u8 *)&tmp);
}

/*
 * Handle an APSME-UPDATE-DEVICE.indication. Only "device left" is acted on:
 * the device is found in the address map (by IEEE address, else by short
 * address), the application hears of it as a leave indication, and its
 * routes, bindings, neighbour entry and address-map entry are dropped. The
 * buffer is freed in every case.
 */
void ss_zdoUpdateDeviceIndHandle(void *arg)
{
	ss_apsmeUpdateDeviceInd_t *p = arg;
	nlme_leave_ind_t nlmeLeaveInd;
	u16 addrRef;

	if (p->status == SS_DEV_LEFT) {
		if (tl_idxByExtAddr(&addrRef, p->devAddr) != TL_RETURN_INVALID
		    || tl_idxByShortAddr(&addrRef, p->devShortAddr) != TL_RETURN_INVALID) {
			nlmeLeaveInd.rejoin = 0;
			tl_zbExtAddrByIdx(addrRef, nlmeLeaveInd.deviceAddr);

			if (zdoAppIndCbLst && zdoAppIndCbLst->zdpLeaveIndCb) {
				zdoAppIndCbLst->zdpLeaveIndCb(&nlmeLeaveInd);
			}

			nwkRoutingTabEntryDstDel(tl_zbshortAddrByIdx(addrRef));
			aps_delete_bind_by_dst(addrRef);
			tl_nwkNeighborDeleteByAddrmapIdx(addrRef);
			tl_zbNwkAddrMapDelete(addrRef);
		}
	}

	zb_buf_free(arg);
}
