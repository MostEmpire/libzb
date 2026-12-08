/*
 * nwk_join.c -- joining a network, and admitting devices that join.
 *
 * Both sides of the Zigbee joining procedures (Zigbee specification 3.6.1):
 *
 *   - joining: NLME-JOIN (tl_zbNwkNlmeJoinRequestHandler) by MAC association
 *     through a parent chosen from the discovery results, by orphan scan, or
 *     by NWK rejoin (an active scan, then a rejoin request command to the
 *     chosen candidate and a wait for the rejoin response, polling for it
 *     when this device sleeps); the confirms that finish each one and the
 *     NLME-JOIN.confirm to ZDO;
 *   - admitting: as a parent, the MLME-ASSOCIATE and MLME-ORPHAN indications
 *     and the rejoin request command are answered through one admission
 *     check (tl_zbNwkJoinAccept__clone0), which allocates an address and adds
 *     the device to the neighbour table; the NLME-JOIN.indication to ZDO
 *     follows once the response has gone out. NLME-DIRECT-JOIN adds a device
 *     the application already knows about.
 *
 * Interface: nwk_join.h.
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
 * This unit declares tl_zbNeighborTableSearchFromExtAddr itself (below), with
 * an untyped return; defining this makes nwk_neighbor.h skip its prototype.
 * It must precede every #include.
 */
#define NWK_NEIGHBOR_EXT_SEARCH_OWN_DECL
#include "fw.h"
#include "zb_storage.h"       /* g_zero_addr, g_invalid_addr */
#include "sdk_drv_hw.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "mac_data_primitives.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "mac_scan.h"
#include "nwk_primitives.h"
#include "sys_diags.h"
#include "ss_info_base.h"
#include "nwk_addr_map.h"
#include "nwk_address_assign.h"
#include "nwk_data.h"
#include "nwk_formation.h"
#include "nwk_hdr.h"
#include "nwk_join.h"
#include "nwk_ctx.h"
#include "sdk_nwk.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "nwk_neighbor.h"
#include "ss_zdo_security.h"
#include "zdo_nwk_manager.h"

#include "zb_mac_ctx.h"

extern tl_zb_mac_ctx_t g_zbMacCtx __attribute__((aligned(4)));	/* this unit sees it 4-aligned */

#include "zb_info.h"

#include "mac.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "nwk_accessors.h"
#include "sdk_zb_config.h"
#include "mac_primitives.h"
#include "mac_request.h"
#include "nwk_rejoin_resp.h"
#include "nwk_nlme_types.h"
#include "mac_receive.h"
#include "mac_indirect.h"
#include "nwk_handles.h"
#include "aps_ib.h"

/*
 * What a rejoin waits per unit of macResponseWaitTime, in microseconds.
 *
 * 802.15.4 defines macResponseWaitTime in multiples of aBaseSuperframeDuration,
 * which is 960 symbols -- 15360 microseconds at 16 microseconds a symbol. That
 * is what tl_zbMacAssociateRequestStatusCheck and the orphan branch of
 * tl_zbMacScanRequestHandler both multiply by. This path uses a third of it.
 */
#define NWK_REJOIN_RESP_WAIT_UNIT_US    5120

/* The rejoin request payload: command id and capability information. */
#define NWK_REJOIN_REQ_CMD_SIZE     2

/* The MLME-ORPHAN.response primitive id. */
#define MAC_MLME_ORPHAN_RESP        0x50

/*
 * The relationship field of a neighbour entry, as found in its byte 30
 * (bits 4-6), and NEIGHBOR_IS_CHILD in that position.
 */
#define NEIGHBOR_RELATIONSHIP_MASK  0x70
#define NEIGHBOR_IS_CHILD_SHIFTED   0x10

/* The rejoin response payload: command id, network address, status. */
#define NWK_REJOIN_RESP_CMD_SIZE    4

/* The MLME-ASSOCIATE.response primitive id. */
#define MAC_MLME_ASSOCIATE_RESP         0x48

/*
 * How the device joined, in the NLME-JOIN.indication: 0 association,
 * 1 orphaning, 2 NWK rejoin (the SDK's nwk.h).
 */
#define NWK_REJOIN_NETWORK_NWK_REJOIN   2
#define NWK_REJOIN_NETWORK_ASSOCIATION  0

/*
 * The LQI credited to an entry created for a device this radio has never heard
 * from. An orphan scan's coordinator realignment carries no link quality, and a
 * direct join never involved the device at all, so both write a fixed 222 --
 * high enough that the entry is not aged out before a real measurement replaces
 * it.
 */
#define NWK_UNMEASURED_LINK_LQI         222

/* The NWK status for a direct join of a device that is already a neighbour. */
#define NWK_STATUS_ALREADY_PRESENT      0xc5

/*
 * How many times the rejoin response is waited for before the candidate is
 * abandoned. The counter is incremented on entry, so the fourth expiry is the
 * one that gives up.
 */
#define NWK_REJOIN_RESP_MAX_RETRIES     3

/* The admission check's refusal status. */
#define NWK_JOIN_REFUSED                   1

/* The rejoin request command id, and the NIB's stochastic address method. */
#define NWK_CMD_REJOIN_REQUEST                  0x06
#define NWK_ADDRESS_ALLOC_METHOD_STOCHASTIC     2

/* Addresses 0xfff8 and up are broadcasts. */
#define NWK_BROADCAST_ADDRESS_MASK 0xfff8

/*
 * The rejoin response timer, and the number of times it has expired for the
 * current rejoin attempt; zero at boot.
 */
ev_timer_event_t *rejoinRespTimeoutEvt;
u8 nwkRejoinRespWaiting;

/*
 * A rejoin response has arrived (tl_zbNwkRejoinRespCmdHandler): clear the
 * retry count and cancel the response timeout if it is running. The null
 * check makes this safe to call whether or not the timer was ever armed.
 */
void tl_zbNwkRejoinRespTimeoutStop(void)
{
	nwkRejoinRespWaiting = 0;

	if (rejoinRespTimeoutEvt) {
		ev_timer_taskCancel(&rejoinRespTimeoutEvt);
	}
}

/*
 * Arm the wait for a rejoin response, unless one is already running.
 *
 * The guard is on the handle rather than on any state flag, and that is the
 * right test: a second rejoin request while the first is outstanding must not
 * replace the timer, or the first request would lose its timeout and the device
 * could sit waiting for a response that is never coming.
 *
 * The delay comes from macResponseWaitTime, the same PIB byte the association
 * and orphan scan paths use -- so how long this device tolerates silence is one
 * number, set once, rather than three constants that could drift apart.
 */
void tl_zbNwkRejoinRespTimeoutStart(void)
{
	if (rejoinRespTimeoutEvt) {
		return;
	}

	rejoinRespTimeoutEvt = ev_timer_taskPost(tl_zbNlmeRejoinRespTimeoutCb, 0,
	                                         g_zbInfo.macPib.respWaitTime
	                                         * NWK_REJOIN_RESP_WAIT_UNIT_US
	                                         / US_PER_MS);
}

/*
 * Send a rejoin request command (Zigbee specification 3.4.6), built in `pBuf'
 * with header `pNwkHdr', stamped with buffer handle `handle'.
 *
 * Two bytes: the command id and this device's capability octet; they are not
 * adjacent in the caller's nwk_rejoinReqCmd_t (nwk_cmd.h), so they are copied
 * out one at a time. The capability has to go out again even though the parent
 * saw it at association, because a rejoin can be to a different parent -- and because what the device can do
 * may have changed since, which is the whole reason an end device rejoins
 * rather than staying put.
 *
 * The destination is read out of the header and passed alongside it. nwk_tx
 * takes both because the header is the frame's and the address argument is the
 * next hop's; here they are the same, since a rejoin request goes to the
 * prospective parent directly.
 */
void tl_zbNwkSendRejoinReqCmd(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr,
                              nwk_rejoinReqCmd_t *pCmd, u8 handle)
{
	u8 *pPayload = tl_bufInitalloc(pBuf, NWK_REJOIN_REQ_CMD_SIZE);

	pPayload[0] = pCmd->cmdId;
	pPayload[1] = pCmd->rejoinReq.capability;

	pBuf->hdr.handle = handle;

	nwk_tx(pBuf, pNwkHdr, pNwkHdr->dstAddr, 0, pPayload,
	       NWK_REJOIN_REQ_CMD_SIZE);
}

/*
 * The success fields of a join confirm: this device's network address,
 * extended PAN id and channel. tl_nwkBuildJoinCnfPrimitive and
 * tl_zbNwkJoinCnfSend both fill them when the status is success.
 */
static inline __attribute__((always_inline)) void
tl_nwkJoinCnfFill(nlme_join_cnf_t *pCnf)
{
	pCnf->nwkAddr = g_zbInfo.nwkNib.nwkAddr;

	memcpy(pCnf->extPANId, g_zbInfo.nwkNib.extPANId, 8);

	pCnf->activeChannel = g_zbMacCtx.curChannel;
}

/*
 * tl_zbNwkAddrMapAdd, also reporting in *pCreated whether the add took a new
 * entry off the free list -- the only case in which it raises the map's valid
 * count -- so that a join which fails afterwards can undo exactly that with
 * tl_zbNwkAddrMapDelete. An add that completed or updated an existing entry
 * is left in place: that entry describes a device known before the join.
 */
static u8 nwkJoinAddrMapAdd(u16 shortAddr, u8 *pExtAddr, u16 *pIdx,
                            u8 *pCreated)
{
	u32 validNum = g_nwkAddrMap.validNum;
	u8 status;

	status = tl_zbNwkAddrMapAdd(shortAddr, pExtAddr, pIdx);

	*pCreated = !status && g_nwkAddrMap.validNum > validNum;

	return status;
}

/*
 * Build a join confirm in place: the status, and on success the fields
 * tl_nwkJoinCnfFill sets. ss_zdoTransportKeyIndHandle uses it when the
 * network key arrives and this device counts as authenticated.
 */
void tl_nwkBuildJoinCnfPrimitive(nlme_join_cnf_t *pCnf, u8 status)
{
	pCnf->status = status;

	if (status) {
		return;
	}

	tl_nwkJoinCnfFill(pCnf);
}

/*
 * MLME-ORPHAN.indication (the SDK's tl_zb_mac.h). It carries only the
 * orphan's IEEE address; the response (mac_primitives.h) adds the short
 * address it was given and whether it is ours at all.
 */
typedef struct {
	u8 orphanAddr[8];           /* +0 */
} mac_mlme_orphan_ind_t;

/*
 * The neighbour entry of the device with extended address `pExtAddr', or
 * null; its short address and address map index are returned through the
 * pointers. Declared here with an untyped return.
 */
void *tl_zbNeighborTableSearchFromExtAddr(u16 *pShortAddr, u8 *pExtAddr,
                                          u16 *pIdx);

/*
 * MLME-ORPHAN.indication: a device says it has lost its parent. Answer only
 * if it is ours.
 *
 * The relationship test is the whole function. A neighbour entry exists for
 * every device this node has heard from, so finding one proves nothing -- an
 * orphan that was somebody else's child is in the table too, and answering it
 * would claim a child this node never had and hand out an address it never
 * allocated. Only NEIGHBOR_IS_CHILD gets a response; everything else is
 * silence, and the orphan tries the next router.
 *
 * The address is copied to the stack first because the buffer is rewritten as
 * the response: the orphan's address goes back into the same eight bytes it
 * came from, after the short address has been written past it. The
 * relationship is read from the neighbour entry's raw byte 30.
 */
void tl_zbMacMlmeOrphanIndicationHandler(void *arg)
{
	mac_mlme_orphan_resp_t *pResp = arg;
	u8 orphanAddr[8];
	u16 shortAddr;
	u16 idx;
	u8 *pEntry;

	memcpy(orphanAddr, arg, 8);

	pEntry = tl_zbNeighborTableSearchFromExtAddr(&shortAddr, orphanAddr, &idx);

	if (!pEntry ||
	   (pEntry[30] & NEIGHBOR_RELATIONSHIP_MASK) != NEIGHBOR_IS_CHILD_SHIFTED) {
		zb_buf_free(arg);

		return;
	}

	pResp->shortAddr = shortAddr;

	memcpy(pResp->orphanAddr, orphanAddr, 8);

	pResp->associated = 1;

	tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_ORPHAN_RESP, pResp);
}

/*
 * Build the NLME-JOIN.confirm in place -- the status, and on success this
 * device's network address, extended PAN id and channel -- and post it to ZDO.
 * The status is taken word-wide, unlike tl_nwkBuildJoinCnfPrimitive's.
 */
void tl_zbNwkJoinCnfSend(nlme_join_cnf_t *pCnf, u32 status)
{
	pCnf->status = status;

	if (!status) {
		tl_nwkJoinCnfFill(pCnf);
	}

	tl_zbTaskPost(zdo_nlme_join_confirm, pCnf);
}

/*
 * Mark the candidate entry that is this device's current parent.
 *
 * A rejoin re-scans and refills the candidate table from scratch, so the parent
 * this device is already attached to comes back as just another candidate. This
 * flags it, so the parent choice below can prefer -- or avoid -- the incumbent
 * rather than treating it as a stranger.
 *
 * tl_zbNeighborParentShortAddrGet returns NWK_ADDR_UNKNOWN when no parent is
 * known, and then nothing is marked.
 */
void tl_zbNwkAdditionPotentialParentSet(void)
{
	tl_zb_addition_neighbor_entry_t *pEntry;
	u16 parentAddr;
	u8  num;
	u8  i;

	parentAddr = tl_zbNeighborParentShortAddrGet();

	num = tl_zbAdditionNeighborTableNumGet();

	for (i = 0; i < num; i++) {
		pEntry = tl_zbAdditionNeighborEntryGetFromIdx(i);

		if (parentAddr == NWK_ADDR_UNKNOWN
		   || pEntry->shortAddr != parentAddr) {
			continue;
		}

		pEntry->potentialParent = 1;
	}
}

/*
 * Send a rejoin response command (Zigbee specification 3.4.7), built in
 * buffer `arg' with header `pNwkHdr', stamped with buffer handle `handle'.
 *
 * The mirror of tl_zbNwkSendRejoinReqCmd above, and this is the parent's side
 * of it: the joiner asked, and this carries back the short address it has been
 * allocated together with the status saying whether it was allocated at all.
 *
 * Four bytes on the air; the three fields are not adjacent in the caller's
 * nwkCmd_t, so the address is copied (with memcpy, unaligned) out of the
 * middle rather than the whole thing being copied.
 *
 * `indirect' says the frame has to be held for a sleeping child rather than
 * sent now. nwk_addr_conflict.c passes `!pNbr->rxOnWhileIdle' for it, which is
 * what names it; the request path above passes 0, because a rejoin request goes
 * to a parent that is by definition awake and listening.
 */
void tl_zbNwkSendRejoinRespCmd(void *arg, nwk_hdr_t *pNwkHdr,
                               nwkCmd_t *pCmd, u8 indirect, u8 handle)
{
	zb_buf_t *pBuf = arg;
	u8 *pPayload = tl_bufInitalloc(pBuf, NWK_REJOIN_RESP_CMD_SIZE);
	u8 *pBody;

	pPayload[0] = pCmd->cmdId;

	pBody = &pPayload[1];

	memcpy(pBody, &pCmd->rejoinResp.nwkAddr, 2);

	pBody[2] = pCmd->rejoinResp.status;

	pBuf->hdr.handle = handle;

	nwk_tx(pBuf, pNwkHdr, pNwkHdr->dstAddr, indirect, pPayload,
	       NWK_REJOIN_RESP_CMD_SIZE);
}

/*
 * MLME-ASSOCIATE.indication and .response (the SDK's tl_zb_mac.h). The
 * indication in and the response out share one
 * buffer, which is why they are two views of the same pointer rather than two
 * objects: the MAC hands up an indication and gets the same allocation back
 * filled in as a response.
 */
typedef struct {
	u8  extAddress[8];              /* +0 */
	u8  capability;                 /* +8 */
} mac_mlme_associate_ind_t;

typedef struct {
	/*
	 * -fpack-struct makes every member alignment 1; this one's alignment is
	 * put back so it is stored as one halfword: the buffer this overlays is
	 * a MAC allocation and is word-aligned in fact, whatever the packing says.
	 */
	u16 shortAddress __attribute__((aligned(2)));   /* +0  */
	u8  extAddress[8];              /* +2  */
	u8  status;                     /* +10 */
} mac_mlme_associate_resp_t;

/*
 * MAC_STA_FRAME_PENDING (0x20, tl_zb_mac.h; sdk_zb_mac.h) is not an
 * 802.15.4 status: those are 0x00 and 0xe0..0xf7 (a poll with no data posts
 * 0xeb, NO_DATA). 0x20 is Telink's own "pending": the transaction has not
 * failed, it is waiting to be delivered indirectly. The comm status handler
 * below treats it exactly like success. The association and rejoin callers
 * of tl_zbNwkJoinAccept__clone0 keep an arm for it, though that function
 * returns only success or refusal.
 */

/*
 * MLME-ASSOCIATE.indication: a device has asked to associate. Decide, then
 * answer in the same buffer with MLME-ASSOCIATE.response.
 *
 * The indication and the response overlay one allocation and the extended
 * address has to move from +0 to +2 to make room for the allocated short
 * address in front of it. The two ranges overlap, so it goes out to a local and
 * back, since memcpy on overlapping ranges is undefined.
 *
 * Three outcomes, not two. Accepted increments the joinIndication counter and
 * answers; refused answers with the refusal; and MAC_STA_FRAME_PENDING
 * answers nothing at all, because the accept path has taken ownership and will
 * respond once it knows. Only that third case frees the buffer -- the other two
 * hand it to the MAC, which frees it when the response has gone out.
 */
void tl_zbMacMlmeAssociateIndicationHandler(void *arg)
{
	mac_mlme_associate_ind_t  *pInd  = arg;
	mac_mlme_associate_resp_t *pResp = arg;
	u8  extAddress[EXT_ADDR_LEN];
	u16 shortAddress;
	u8  status;

	shortAddress = NWK_ADDR_NONE;

	status = tl_zbNwkJoinAccept__clone0(pInd->extAddress, pInd->capability,
	                                    &shortAddress, 0, 0);

	if (!status) {
		g_sysDiags.joinIndication++;
	} else if (status == MAC_STA_FRAME_PENDING) {
		zb_buf_free(pInd);

		return;
	}

	memcpy(extAddress, pInd->extAddress, EXT_ADDR_LEN);
	memcpy(pResp->extAddress, extAddress, EXT_ADDR_LEN);

	pResp->shortAddress = shortAddress;
	pResp->status = status;

	tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_ASSOCIATE_RESP, pResp);
}

/*
 * The MAC confirm of a rejoin response we sent (`status', to
 * `shortAddress'): tell the ZDO a device joined (NLME-JOIN.indication).
 *
 * Only now is the join real. The response carries the address that was
 * allocated, so until the MAC confirms it went out there is nothing to
 * announce -- and if it did not go out, there is nothing to announce ever, so
 * a failed confirm just releases the buffer.
 *
 * The indication is built over the response buffer, and `secured' (which
 * tl_zbNwkRejoinReqCmdHandler stored in it, nwk_rejoin_resp.h) is read out
 * first, before anything is written to it. The capability octet is rebuilt
 * from the neighbour entry rather than remembered, because the entry is the
 * authority on what the device said it could do and the buffer never carried
 * it.
 *
 * The beacon payload is updated before the indication goes up: a new child
 * changes this device's advertised end-device capacity, and the beacon has to
 * be right before anything the ZDO does in response can be seen.
 */
void tl_zbMcpsRejoinRespCnfHandler(void *arg, u8 status, u16 shortAddress)
{
	nwk_rejoinRespBuf_t *pBuf = arg;
	nlme_join_ind_t *pInd = arg;
	tl_zb_normal_neighbor_entry_t *pEntry;
	u8  extAddress[EXT_ADDR_LEN];
	u16 addrmapIdx;
	u8  secured;

	secured = pBuf->secured;

	if (status) {
		zb_buf_free(pBuf);

		return;
	}

	pEntry = tl_zbNeighborTableSearchFromShortAddr(shortAddress, extAddress,
	                                               &addrmapIdx);

	if (!pEntry) {
		zb_buf_free(pBuf);

		return;
	}

	pInd->capabilityInfo.devType = (pEntry->deviceType == NWK_DEVICE_TYPE_ROUTER);
	pInd->capabilityInfo.rcvOnWhenIdle = pEntry->rxOnWhileIdle;

	pInd->nwkAddr = shortAddress;

	memcpy(pInd->extAddr, extAddress, EXT_ADDR_LEN);

	pInd->rejoinNwk = NWK_REJOIN_NETWORK_NWK_REJOIN;
	pInd->secureRejoin = secured;

	tl_zbNwkBeaconPayloadUpdate();

	tl_zbTaskPost(zdo_nlme_join_indication, pInd);
}

/*
 * MLME-COMM-STATUS.indication: the MAC finished sending an association
 * response. Tell the ZDO if it worked.
 *
 * This is the association counterpart of tl_zbMcpsRejoinRespCnfHandler above,
 * and it builds the same NLME-JOIN.indication over the same buffer -- the
 * difference being that the device got here by associating, so rejoinNetwork
 * says association and there is no secure rejoin to report.
 *
 * MAC_STA_FRAME_PENDING counts as success. The response to a sleeping child is left
 * for it to collect, so "queued for indirect delivery" is as final an answer as
 * this layer is going to get; waiting for the child to actually poll would mean
 * holding the buffer indefinitely for a device that may never come back.
 *
 * The addresses are re-read from the address map by index rather than taken
 * from the indication. The indication carries whichever form the MAC happened
 * to be using, and the join indication needs both -- the map is the one place
 * that has them together.
 *
 * The extended-address lookup and the success test carry unlikely()/likely()
 * for block placement only.
 */
void tl_zbMacMlmeCommStatusIndicationHandler(void *arg)
{
	zb_mlme_comm_status_ind_t *pInd = arg;
	nlme_join_ind_t *pJoinInd = arg;
	tl_zb_normal_neighbor_entry_t *pEntry;
	u8  extAddress[EXT_ADDR_LEN];
	u16 shortAddress;
	u16 addrmapIdx;

	if (unlikely(pInd->dstAddr.addrMode == ZB_ADDR_64BIT_DEV)) {
		pEntry = tl_zbNeighborTableSearchFromExtAddr(&shortAddress,
		                                             pInd->dstAddr.addr.extAddr,
		                                             &addrmapIdx);
	} else {
		pEntry = tl_zbNeighborTableSearchFromShortAddr(
				pInd->dstAddr.addr.shortAddr, extAddress, &addrmapIdx);
	}

	if (!pEntry) {
		zb_buf_free(pInd);

		return;
	}

	if (pInd->status == MAC_STA_FRAME_PENDING || likely(pInd->status == MAC_SUCCESS)) {
		tl_zbExtAddrByIdx(pEntry->addrmapIdx, pJoinInd->extAddr);

		pJoinInd->nwkAddr = tl_zbshortAddrByIdx(pEntry->addrmapIdx);

		pJoinInd->capabilityInfo.devType =
			(pEntry->deviceType == NWK_DEVICE_TYPE_ROUTER);
		pJoinInd->capabilityInfo.rcvOnWhenIdle = pEntry->rxOnWhileIdle;

		pJoinInd->rejoinNwk = NWK_REJOIN_NETWORK_ASSOCIATION;
		pJoinInd->secureRejoin = 0;

		tl_zbNwkBeaconPayloadUpdate();

		tl_zbTaskPost(zdo_nlme_join_indication, pJoinInd);

		return;
	}

	zb_buf_free(pInd);
}

/*
 * The orphan scan finished (MLME-SCAN.confirm in the orphan scan state).
 * Re-attach to whoever answered, and confirm the join.
 *
 * An orphan scan is what a device does when it has a network but has lost its
 * place in it. A coordinator realignment came back, so the MAC PIB now holds
 * the coordinator this device is realigning to -- and that is the authority
 * here, not whatever the neighbour table still believes.
 *
 * So the old parent entry is checked against it and deleted if it does not
 * match, on either the extended or the short address. Keeping a stale parent
 * would leave two entries claiming the relationship, and the routing code picks
 * the first it finds. `parentIsChanged' records that this happened, because a
 * device whose parent moved has to redo things a device that merely re-synced
 * does not.
 *
 * Then the coordinator is put in the address map and a fresh neighbour entry is
 * built for it. The entry is assembled zeroed and filled in rather than patched,
 * which is what makes every field it does not set explicitly a deliberate zero
 * -- relationship 0 is parent, and that is the point of the whole function.
 *
 * A failed scan, or no room in the address map, confirms the failure.
 */
void tl_zbNwkNlmeOrphanScanConfirm(void *arg)
{
	zb_mac_mlme_scan_conf_t *pScanCnf = arg;
	nlme_join_cnf_t *pCnf = arg;
	tl_zb_normal_neighbor_entry_t *pParent;
	u16 addrmapIdx;
	u32 status;

	if (pScanCnf->status) {
		status = pScanCnf->status;
	} else {
		pParent = tl_zbNeighborTableSearchForParent();

		if (pParent) {
			/*
			 * Block-scoped, so that they can share stack space with the
			 * entry built below.
			 */
			u8  extAddress[EXT_ADDR_LEN];
			u16 shortAddress;

			tl_zbExtAddrByIdx(pParent->addrmapIdx, extAddress);

			shortAddress = tl_zbshortAddrByIdx(pParent->addrmapIdx);

			if (memcmp(extAddress, g_zbInfo.macPib.coordExtAddress,
			          EXT_ADDR_LEN)
			   || shortAddress != g_zbInfo.macPib.coordShortAddress) {
				tl_zbNeighborTableDelete(pParent);

				g_zbNwkCtx.parentIsChanged = 1;
			}
		}

		addrmapIdx = 0;

		if (tl_zbNwkAddrMapAdd(g_zbInfo.macPib.coordShortAddress,
		                      g_zbInfo.macPib.coordExtAddress,
		                      &addrmapIdx)) {
			status = NWK_STATUS_STARTUP_FAILURE;
		} else {
			tl_zb_normal_neighbor_entry_t entry;

			memset(&entry, 0, sizeof(tl_zb_normal_neighbor_entry_t));

			entry.addrmapIdx = addrmapIdx;
			entry.rxOnWhileIdle = 1;
			entry.deviceType = NWK_DEVICE_TYPE_ROUTER;
			entry.lqi = NWK_UNMEASURED_LINK_LQI;
			entry.outgoingCost = 1;

			tl_zbNeighborTableUpdate(&entry, 1);

			status = 0;
		}
	}

	tl_zbNwkJoinCnfSend(pCnf, status);
}

/*
 * NLME-DIRECT-JOIN.confirm. The request in (nwk_nlme_types.h's
 * nlme_directJoin_req_t) and the confirm out share one buffer.
 */
typedef struct {
	u8  deviceAddress[EXT_ADDR_LEN];    /* +0 */
	u8  status;                         /* +8 */
} nlme_directJoin_cnf_t;

/*
 * NLME-DIRECT-JOIN.request: the application has asked to admit a device it
 * already knows about.
 *
 * A direct join puts a device into the neighbour table without it ever having
 * asked -- no association, no rejoin, no frame from the device at all. The
 * application supplies the addresses and the capability octet, and this builds
 * the entry the device would have earned by joining.
 *
 * Two things disqualify the request outright: this device being busy with
 * something else, and the address being its own. The second is not a
 * theoretical guard; a node that direct-joins itself ends up as its own
 * neighbour, and every walk of the table then has a cycle in it.
 *
 * A router is admitted as a sibling and an end device as a child, which is the
 * distinction that matters afterwards: a child is this device's responsibility
 * to keep and to age out, a sibling is a peer that looks after itself.
 *
 * The confirm is built over the request. The address is copied out to a local
 * and straight back in around the status write -- the request's address and the
 * confirm's occupy the same eight bytes, so the round trip changes nothing.
 *
 * Statuses: NWK_STATUS_INVALID_REQUEST (busy, or our own address),
 * NWK_STATUS_NEIGHBOR_TABLE_FULL (no room in the address map or the
 * neighbour table), NWK_STATUS_ALREADY_PRESENT, or success (0).
 */
void tl_zbNwkNlmeDirectJoinRequestHandler(void *arg)
{
	nlme_directJoin_req_t *pReq = arg;
	nlme_directJoin_cnf_t *pCnf = arg;
	u8  extAddress[EXT_ADDR_LEN];
	u16 addrmapIdx;
	u8  status;

	status = NWK_STATUS_INVALID_REQUEST;

	if (g_zbNwkCtx.state == NLME_STATE_IDLE
	   && memcmp(pReq->deviceAddr, g_zbInfo.macPib.extAddress,
	             EXT_ADDR_LEN)) {
		addrmapIdx = 0;

		/*
		 * The result becomes the status. On success that is a zero which
		 * carries all the way through to the confirm.
		 */
		status = tl_zbNwkAddrMapAdd(pReq->nwkAddr, pReq->deviceAddr,
		                           &addrmapIdx);

		if (status) {
			status = NWK_STATUS_NEIGHBOR_TABLE_FULL;
		} else if (nwk_neTblGetByExtAddr(pReq->deviceAddr)) {
			status = NWK_STATUS_ALREADY_PRESENT;
		} else {
			tl_zb_normal_neighbor_entry_t entry;

			memset(&entry, 0, sizeof(tl_zb_normal_neighbor_entry_t));

			entry.addrmapIdx = addrmapIdx;
			entry.rxOnWhileIdle = pReq->capabilityInfo.rcvOnWhenIdle;

			if (pReq->capabilityInfo.devType) {
				entry.deviceType = NWK_DEVICE_TYPE_ROUTER;
				entry.relationship = NEIGHBOR_IS_SIBLING;
			} else {
				entry.deviceType = NWK_DEVICE_TYPE_ED;
				entry.relationship = NEIGHBOR_IS_CHILD;
			}

			entry.lqi = NWK_UNMEASURED_LINK_LQI;
			entry.outgoingCost = 1;

			if (!tl_zbNeighborTableUpdate(&entry, 1)) {
				status = NWK_STATUS_NEIGHBOR_TABLE_FULL;
			}
		}
	}

	memcpy(extAddress, pReq->deviceAddr, EXT_ADDR_LEN);

	pCnf->status = status;

	memcpy(pCnf->deviceAddress, extAddress, EXT_ADDR_LEN);

	tl_zbTaskPost(zdo_nlme_direct_join_confirm, pCnf);
}

/*
 * Timer callback: the rejoin response did not arrive in time.
 *
 * Three outcomes, and which one depends on whether this device sleeps.
 *
 * A device that keeps its receiver on has already had its chance -- if the
 * response had been sent it would have heard it -- so an expiry that is still
 * within the retry budget is simply waited out again, and the timer is left
 * running.
 *
 * A sleeping device may well have been sent the response and not been awake for
 * it, because a parent holds frames for sleeping children rather than
 * transmitting them blind. So it polls (MLME-POLL.request to the candidate): the expiry is the prompt to go and
 * ask. That is why the poll is built here rather than at the point the rejoin
 * request went out.
 *
 * Out of retries either way, the candidate is struck off -- clearing
 * potentialParent is what stops the scan offering it again -- and the rejoin
 * scan is restarted to look for another. With no candidate left at all, the
 * whole rejoin fails with NO_NETWORKS.
 *
 * Both globals are read back out of memory after every call rather than cached:
 * zb_buf_allocate and tl_zbPrimitivePost can both run code that touches this
 * state.
 *
 * Returning -1 cancels the timer; returning 0 leaves it armed for another pass
 * (also when no buffer could be had).
 */
s32 tl_zbNlmeRejoinRespTimeoutCb(void *arg)
{
	mac_mlme_poll_req_t *pPoll;
	void *pBuf;

	nwkRejoinRespWaiting++;

	if (g_zbNwkCtx.join.assocJoin.pParent) {
		if (!g_zbInfo.macPib.rxOnWhenIdle
		   && nwkRejoinRespWaiting <= NWK_REJOIN_RESP_MAX_RETRIES) {
			pPoll = zb_buf_allocate();

			if (!pPoll) {
				return 0;
			}

			pPoll->coordAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
			pPoll->coordAddr.shortAddr = ((tl_zb_addition_neighbor_entry_t *)g_zbNwkCtx.join.assocJoin.pParent)->shortAddr;
			pPoll->coordPanId = g_zbInfo.macPib.panId;

			tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_POLL_REQ, pPoll);
		} else {
			if (nwkRejoinRespWaiting <= NWK_REJOIN_RESP_MAX_RETRIES) {
				return 0;
			}

			((tl_zb_addition_neighbor_entry_t *)g_zbNwkCtx.join.assocJoin.pParent)->potentialParent = 0;

			pBuf = zb_buf_allocate();

			if (unlikely(!pBuf)) {
				return 0;
			}

			tl_zbTaskPost(tl_zbNwkRejoinScanConfirm, pBuf);

			goto STOP;
		}
	}

	if (nwkRejoinRespWaiting <= NWK_REJOIN_RESP_MAX_RETRIES) {
		return 0;
	}

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		return 0;
	}

	tl_zbNwkJoinCnfSend(pBuf, NWK_STATUS_NO_NETWORKS);

STOP:
	rejoinRespTimeoutEvt = 0;
	nwkRejoinRespWaiting = 0;

	return -1;
}

/*
 * Pick the candidate to try joining through, from the addition neighbour
 * table: the one on extended PAN id `pExtPanId' (all zeros for any) with
 * the best LQI, or for a rejoin (`rejoin' set) the current parent if it is
 * there. Returns null when there is none.
 *
 * Everything a scan heard is in the addition neighbour table; this reduces it
 * to one entry, or to nothing. A candidate is only considered if it was heard
 * at all -- an LQI of zero means the entry exists but no frame from it has been
 * measured -- and if its extended PAN id is the one asked for. A caller that
 * does not care passes the all-zero address, which is why the requested id is
 * compared against `g_zero_addr' first: that is the "any network" case, not an
 * address to match.
 *
 * A rejoin and a fresh join look for different things. A fresh join needs the
 * candidate to be advertising `permitJoining', because association will be
 * refused otherwise. A rejoin does not: rejoining is precisely the path that
 * bypasses the permit-join window, which is what makes it work on a network
 * that has long since closed. What a rejoin does instead is look for the parent
 * this device already had -- same short address and same PAN id -- and take it
 * immediately, without finishing the sweep. Nothing later in the table can
 * beat going back to where you were.
 *
 * Everything else is decided on LQI alone, keeping the strongest.
 *
 * The winner has `potentialParent' cleared before it is returned. That is not
 * bookkeeping: it is what stops the same candidate being handed back again
 * after it fails, and it is why tl_zbNlmeRejoinRespTimeoutCb clears the same
 * bit when it gives up on one.
 *
 * The choice also settles g_zbNwkCtx.joined_pro (the SDK's name, kept
 * because nwk_ctx_t is an SDK type). It means "joined across stack profiles":
 * this Zigbee PRO device (stack profile 2) has chosen a parent on a network
 * of another profile, such as plain Zigbee (profile 1), on which a PRO
 * device may only take part as an end device. It is set when the chosen
 * parent's stack profile differs from the NIB's, and then the device type
 * bit of the NIB capability is cleared so this device joins as an end device
 * and its MAC does not act as a router (beacons, association responses,
 * MLME-START). It is cleared when the parent is on a network of this
 * device's own profile -- a PRO network -- so a PRO join keeps the router
 * role even after an earlier cross-profile join. Candidates of another
 * profile are not potential parents (nwk_discovery.c), so in practice the
 * flag stays clear.
 */
tl_zb_addition_neighbor_entry_t *tl_zbNwkParentChoose(u8 *pExtPanId, u32 rejoin)
{
	tl_zb_addition_neighbor_entry_t *pEntry;
	tl_zb_addition_neighbor_entry_t *pBest;
	u8 num;
	u8 i;
	u8 lqi;

	num = tl_zbAdditionNeighborTableNumGet();

	pBest = 0;

	if (!num) {
		return pBest;
	}

	for (i = 0; i < num; i++) {
		pEntry = tl_zbAdditionNeighborEntryGetFromIdx(i);

		if (!pEntry) {
			continue;
		}

		lqi = pEntry->lqi;

		if (!lqi) {
			continue;
		}

		if (memcmp(pExtPanId, g_zero_addr, EXT_ADDR_LEN)
		   && memcmp(pExtPanId, pEntry->extPanId, EXT_ADDR_LEN)) {
			continue;
		}

		if (!rejoin) {
			if (!pEntry->permitJoining) {
				continue;
			}

			if (!pEntry->potentialParent) {
				continue;
			}
		} else {
			if (!pEntry->potentialParent) {
				continue;
			}

			if (pEntry->shortAddr == g_zbInfo.macPib.coordShortAddress
			   && pEntry->panId == g_zbInfo.macPib.panId) {
				pBest = pEntry;

				break;
			}
		}

		if (!pBest || pBest->lqi < lqi) {
			pBest = pEntry;
		}
	}

	if (!pBest) {
		return pBest;
	}

	g_zbNwkCtx.joined_pro =
		pBest->stackProfile != g_zbInfo.nwkNib.stackProfile;

	if (g_zbNwkCtx.joined_pro) {
		g_zbInfo.nwkNib.capabilityInfo.devType = 0;
	}

	pBest->potentialParent = 0;

	return pBest;
}

/*
 * A rejoin request command arrived: a device already on this network has asked
 * to come back.
 *
 * A rejoin request must carry the sender's extended address -- the whole point
 * is that the short address may be wrong or stale, so the long one is the only
 * reliable identity. A request without it is not answerable and the buffer goes
 * straight back.
 *
 * The accept path is shared with association: the same tl_zbNwkJoinAccept
 * decides whether there is room and what address to hand out. It is told this
 * is a rejoin, and it is told whether the request arrived secured, because
 * an unsecured rejoin is how a device that has lost its keys comes back and it
 * is not treated the same as one that still has them. The response goes out
 * with the same security the request came in with, which is why `security' is
 * read out of the incoming header and carried all the way to the buffer flag.
 *
 * The response header is built here rather than derived from the request, and
 * both IEEE address flags are set: the destination because the joiner's short
 * address is exactly what is in question, and the source so the joiner can tell
 * who answered without a lookup it may not be able to do yet.
 *
 * `indirect' is the joiner's own capability inverted -- a device that does not
 * keep its receiver on cannot be sent to directly, so the response is held for
 * it to poll. That is the same rule nwk_addr_conflict.c applies, from the
 * neighbour entry rather than from the request.
 *
 * The rejoin response goes back with a radius of one; its MAC confirm reaches
 * tl_zbMcpsRejoinRespCnfHandler.
 */
void tl_zbNwkRejoinReqCmdHandler(void *arg, nwk_hdr_t *pNwkHdr,
                                 nwk_rejoinReqCmd_t *pCmd)
{
	zb_buf_t *pBuf = arg;
	u8  security;
	u32 status;
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	u8  extAddr[EXT_ADDR_LEN];
	u16 shortAddr;

	if (!pNwkHdr->frameControl.srcIEEEAddr) {
		zb_buf_free(pBuf);

		return;
	}

	zb_buf_clear(pBuf);

	security = pNwkHdr->frameControl.security;

	shortAddr = pNwkHdr->srcAddr;

	memcpy(extAddr, pNwkHdr->srcIeeeAddr, EXT_ADDR_LEN);

	status = tl_zbNwkJoinAccept__clone0(extAddr, pCmd->rejoinReq.capability, &shortAddr,
	                                    1, security);

	if (unlikely(!status)) {
		g_sysDiags.joinIndication++;
	} else if (status == MAC_STA_FRAME_PENDING) {
		zb_buf_free(pBuf);

		return;
	}

	memset(&cmd, 0, sizeof(nwkCmd_t));
	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));

	nwkHdr.frameControl.security = security;
	nwkHdr.frameControl.frameType = FRAME_TYPE_COMMAND;
	nwkHdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	nwkHdr.frameControl.srcIEEEAddr = 1;
	nwkHdr.frameControl.dstIEEEAddr = 1;

	memcpy(nwkHdr.srcIeeeAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);
	memcpy(nwkHdr.dstIeeeAddr, extAddr, EXT_ADDR_LEN);

	nwkHdr.dstAddr = pNwkHdr->srcAddr;
	nwkHdr.srcAddr = g_zbInfo.macPib.shortAddress;
	nwkHdr.radius = 1;
	nwkHdr.seqNum = g_zbInfo.nwkNib.seqNum++;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	cmd.cmdId = NWK_CMD_REJOIN_RESPONSE;
	cmd.rejoinResp.nwkAddr = shortAddr;
	cmd.rejoinResp.status = status;

	((nwk_rejoinRespBuf_t *)pBuf)->secured = security;

	tl_zbNwkSendRejoinRespCmd(pBuf, &nwkHdr, &cmd,
	                          !pCmd->rejoinReq.capabilityInfo.rcvOnWhenIdle,
	                          NWK_INTERNAL_REJOIN_RESP_CMD_HANDLE);
}

/*
 * The admission check shared by association and rejoin: may the device with
 * extended address `pExtAddress' and capability octet `capability' join
 * through this device? On success it has a neighbour entry and its network
 * address is written to *pShortAddress; returns NWK_STATUS_SUCCESS, or
 * NWK_JOIN_REFUSED. `rejoin' says this is a rejoin, `secured' that the
 * request arrived secured. (The name keeps the clone suffix of Telink's
 * compiler.)
 *
 * An unsecured rejoin requires a trust centre, and an existing neighbour may
 * not change its receiver-on or router capability on that path. New entries
 * are refused only when this device's depth is above maxDepth (equality is
 * allowed). An address is chosen stochastically only when the capability asks
 * for allocation and the supplied address is NWK_ADDR_NONE; otherwise the
 * supplied address goes straight into the address map.
 *
 * Secured end devices become children and secured routers become siblings;
 * on an unsecured admission both are unauthenticated children, with
 * NWK_UNAUTH_CHILD_TABLE_LIFE_TIME to authenticate. An end device's timeout
 * is the NIB's default (10 s for 0, else 60 s << n). An existing neighbour's
 * depth is retained; a new entry gets min(depth + 1, maxDepth). The caller's
 * address is written only after the neighbour update succeeds. When the
 * neighbour update fails, an address map entry this admission created is
 * deleted again, so a refused joiner leaves nothing behind.
 */
u8 tl_zbNwkJoinAccept__clone0(u8 *pExtAddress, u32 capability,
                              u16 *pShortAddress, u32 rejoin, u8 secured)
{
	u8 secure = secured;
	capability_info_t capInfo;
	u8 rxOnWhenIdle;
	u16 addrmapIdx = 0;
	u16 shortAddress = NWK_ADDR_UNKNOWN;   /* none allocated yet */
	u8 unsecuredRejoin = rejoin && !secure;
	u8 mapCreated = 0;
	tl_zb_normal_neighbor_entry_t *pOld;
	tl_zb_normal_neighbor_entry_t entry;
	capInfo.raw = capability;
	rxOnWhenIdle = capInfo.rcvOnWhenIdle;

	if (unsecuredRejoin
	   && !memcmp(ss_ib.trust_center_address, g_invalid_addr, EXT_ADDR_LEN)) {
		return NWK_JOIN_REFUSED;
	}

	pOld = tl_zbNeighborTableSearchFromExtAddr(&shortAddress, pExtAddress,
	                                           &addrmapIdx);
	if (pOld) {
		if (unsecuredRejoin) {
			if (pOld->rxOnWhileIdle != rxOnWhenIdle
			   || (pOld->deviceType == NWK_DEVICE_TYPE_ROUTER)
			      != capInfo.devType) {
				return NWK_JOIN_REFUSED;
			}
		}
	} else {
		if (g_zbInfo.nwkNib.depth > g_zbInfo.nwkNib.maxDepth) {
			return NWK_JOIN_REFUSED;
		}
		if (capInfo.allocAddr
		   && *pShortAddress == NWK_ADDR_NONE) {
			shortAddress = tl_zbNwkStochasticAddrCal();
		} else {
			shortAddress = *pShortAddress;
		}
		if (nwkJoinAddrMapAdd(shortAddress, pExtAddress, &addrmapIdx,
		                      &mapCreated)) {
			return NWK_JOIN_REFUSED;
		}
	}

	memset(&entry, 0, sizeof(entry));
	entry.addrmapIdx = addrmapIdx;
	entry.rxOnWhileIdle = rxOnWhenIdle;
	entry.deviceType = capInfo.devType == 0
	                 ? NWK_DEVICE_TYPE_ED : NWK_DEVICE_TYPE_ROUTER;
	if (entry.deviceType == NWK_DEVICE_TYPE_ED) {
		entry.relationship = secure ? NEIGHBOR_IS_CHILD
		                            : NEIGHBOR_IS_UNAUTH_CHILD;
		entry.devTimeout = g_zbInfo.nwkNib.endDevTimeoutDefault
		                 ? 60u << g_zbInfo.nwkNib.endDevTimeoutDefault : 10;
		entry.timeoutCnt = entry.devTimeout;
	} else if (entry.deviceType == NWK_DEVICE_TYPE_ROUTER) {
		entry.relationship = secure ? NEIGHBOR_IS_SIBLING
		                            : NEIGHBOR_IS_UNAUTH_CHILD;
	}
	if (entry.relationship == NEIGHBOR_IS_UNAUTH_CHILD) {
		entry.authTimeout = NWK_UNAUTH_CHILD_TABLE_LIFE_TIME / US_PER_MS;
	}
	entry.incomingFrameCnt = 0;
	entry.depth = pOld ? pOld->depth
	                  : g_zbInfo.nwkNib.depth
	                    + (g_zbInfo.nwkNib.depth < g_zbInfo.nwkNib.maxDepth);
	entry.age = 0;
	entry.lqi = NWK_UNMEASURED_LINK_LQI;
	entry.outgoingCost = 1;
	if (!tl_zbNeighborTableUpdate(&entry, 1)) {
		if (mapCreated) {
			tl_zbNwkAddrMapDelete(addrmapIdx);
		}
		return NWK_JOIN_REFUSED;
	}
	*pShortAddress = shortAddress;
	return NWK_STATUS_SUCCESS;
}

/*
 * The rejoin's active scan has confirmed (or a candidate failed): select the
 * next rejoin candidate and send it a one-hop rejoin request command carrying
 * our IEEE address. With no candidate, clear the saved parent and confirm
 * NWK_STATUS_NOT_PERMITTED using the supplied buffer.
 *
 * The request is secured only when all four gates hold: secureAllFresh, a
 * nonzero security level, a preconfigured key, and aps_use_insecure_join
 * clear. A valid network address is reused; otherwise one is drawn until it is
 * neither 0, 0xfffe nor 0xffff, updating both PIB and NIB after each draw. On a
 * stochastically addressed network the request's allocate-address capability
 * bit is cleared (in the request only, not in the NIB). The PAN id and channel
 * are switched to the candidate's.
 */
void tl_zbNwkRejoinScanConfirm(void *arg)
{
	tl_zb_addition_neighbor_entry_t *pParent;
	u32 security = 0;
	nwkCmd_t cmd;
	nwk_hdr_t nwkHdr;

	pParent = tl_zbNwkParentChoose(g_zbInfo.nwkNib.extPANId, 1);
	if (!pParent) {
		g_zbNwkCtx.join.rejoin.pParent = 0;
		tl_zbNwkJoinCnfSend(arg, NWK_STATUS_NOT_PERMITTED);
		return;
	}

	g_zbInfo.nwkNib.parentInfo = 0;
	if (ss_ib.secureAllFresh && ss_ib.securityLevel && ss_keyPreconfigured()) {
		security = !aps_ib.aps_use_insecure_join;
	}

	memset(&cmd, 0, sizeof(cmd));
	memset(&nwkHdr, 0, sizeof(nwkHdr));
	zb_buf_clear(arg);
	cmd.rejoinReq.capabilityInfo = g_zbInfo.nwkNib.capabilityInfo;

	while (g_zbInfo.nwkNib.nwkAddr == 0
	      || g_zbInfo.nwkNib.nwkAddr == 0xfffe
	      || g_zbInfo.nwkNib.nwkAddr == 0xffff) {
		g_zbInfo.macPib.shortAddress = (u16)drv_u32Rand();
		g_zbInfo.nwkNib.nwkAddr = g_zbInfo.macPib.shortAddress;
	}

	g_zbInfo.macPib.panId = pParent->panId;
	g_zbInfo.nwkNib.panId = pParent->panId;
	memcpy(g_zbInfo.nwkNib.ieeeAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);
	if (g_zbInfo.nwkNib.addrAlloc == NWK_ADDRESS_ALLOC_METHOD_STOCHASTIC) {
		cmd.rejoinReq.capabilityInfo.allocAddr = 0;
	}
	tl_zbMacChannelSet(pParent->logicChannel);

	cmd.cmdId = NWK_CMD_REJOIN_REQUEST;
	nwkHdr.frameControl.frameType = FRAME_TYPE_COMMAND;
	nwkHdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	nwkHdr.frameControl.discRoute = 0;
	nwkHdr.frameControl.multicastFlg = 0;
	nwkHdr.frameControl.security = security;
	nwkHdr.frameControl.srcRoute = 0;
	nwkHdr.frameControl.srcIEEEAddr = 1;
	nwkHdr.frameControl.dstIEEEAddr = 0;
	nwkHdr.dstAddr = pParent->shortAddr;
	nwkHdr.srcAddr = g_zbInfo.nwkNib.nwkAddr;
	nwkHdr.radius = 1;
	nwkHdr.seqNum = g_zbInfo.nwkNib.seqNum++;
	memcpy(nwkHdr.srcIeeeAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);
	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);
	g_zbNwkCtx.join.rejoin.pParent = pParent;

	/* nwk_rejoinReqCmd_t is the same nwkCmd_t. */
	tl_zbNwkSendRejoinReqCmd(arg, &nwkHdr, (nwk_rejoinReqCmd_t *)&cmd,
	                         NWK_INTERNAL_REJOIN_REQ_CMD_HANDLE);
}

/*
 * MLME-ASSOCIATE.confirm. It is consumed only while there is no established
 * parent; otherwise the buffer is just freed.
 *
 * Success takes the address the parent gave us, adds our own address map
 * entry, then installs the chosen parent (address map, neighbour entry,
 * ctx.parent, our depth as the parent's plus one, capped at maxDepth). Both
 * are needed for the join to stand, so the join status is
 * NWK_STATUS_NEIGHBOR_TABLE_FULL if either address map add or the neighbour
 * update fails, and then the address map entries this confirm created are
 * deleted again. The touchlink attribute-clear hook, if registered, runs
 * first.
 *
 * A failed association retries with the next candidate from the saved
 * discovery confirm while candidates remain. Otherwise that buffer is freed
 * and NWK_STATUS_STARTUP_FAILURE is confirmed. The saved pointer is cleared
 * after freeing it, on the success path too.
 */
void tl_zbMacMlmeAssociateConfirmHandler(void *arg)
{
	mac_associateCnf_t *pCnf = arg;
	nlme_nwkDisc_cnf_t *pDisc;
	u8  status;

	if (tl_zbNeighborTableSearchForParent()) {
		zb_buf_free(arg);
		return;
	}

	if (!pCnf->status) {
		tl_zb_addition_neighbor_entry_t *pParent;
		tl_zb_normal_neighbor_entry_t entry;
		u16 addrmapIdx;
		u16 ownIdx;
		u8  parentCreated = 0;
		u8  ownCreated = 0;

		if (g_nwkUpLayerCb.attrClrCb) {
			g_nwkUpLayerCb.attrClrCb();
		}
		g_zbInfo.macPib.shortAddress = pCnf->shortAddress;
		g_zbInfo.nwkNib.nwkAddr = pCnf->shortAddress;
		memcpy(g_zbInfo.nwkNib.ieeeAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);
		memcpy(g_zbInfo.macPib.coordExtAddress, pCnf->parentAddress, EXT_ADDR_LEN);
		pParent = g_zbNwkCtx.join.assocJoin.pParent;
		g_zbInfo.nwkNib.updateId = pParent->nwkUpdateId;

		memset(&entry, 0, sizeof(entry));
		entry.lqi = pParent->lqi;
		entry.deviceType = pParent->deviceType;
		entry.rxOnWhileIdle = 1;
		entry.outgoingCost = 1;
		entry.depth = pParent->depth;

		status = nwkJoinAddrMapAdd(pCnf->shortAddress, g_zbInfo.macPib.extAddress,
		                           &ownIdx, &ownCreated);
		if (!status) {
			status = nwkJoinAddrMapAdd(pParent->shortAddr, pCnf->parentAddress,
			                           &addrmapIdx, &parentCreated);
		}
		if (!status) {
			entry.addrmapIdx = addrmapIdx;
			status = NWK_STATUS_NEIGHBOR_TABLE_FULL;
			if (tl_zbNeighborTableUpdate(&entry, 1)) {
				g_zbNwkCtx.parent = entry.addrmapIdx;
				g_zbInfo.nwkNib.depth = entry.depth
				                        + (entry.depth < g_zbInfo.nwkNib.maxDepth);
				status = 0;
			} else if (parentCreated) {
				tl_zbNwkAddrMapDelete(addrmapIdx);
			}
		}
		if (status && ownCreated) {
			tl_zbNwkAddrMapDelete(ownIdx);
		}

		if (g_zbNwkCtx.joinCandidateList) {
			zb_buf_free(g_zbNwkCtx.joinCandidateList);
			g_zbNwkCtx.joinCandidateList = 0;
		}
		tl_zbNwkJoinCnfSend(arg, status);
		return;
	}

	pDisc = (nlme_nwkDisc_cnf_t *)g_zbNwkCtx.joinCandidateList;
	if (pDisc) {
		if (pDisc->nwkCount) {
			zb_buf_free(arg);
			/* Re-read after the free. */
			zdo_nwk_candidateAssociateJoinStart(g_zbNwkCtx.joinCandidateList);
			return;
		}
		zb_buf_free(pDisc);
		g_zbNwkCtx.joinCandidateList = 0;
		tl_zbNwkJoinCnfSend(arg, NWK_STATUS_STARTUP_FAILURE);
		return;
	}
	tl_zbNwkJoinCnfSend(arg, NWK_STATUS_STARTUP_FAILURE);
}

/*
 * NLME-JOIN.request: convert the request in place into an association
 * request, an orphan scan (rejoin method "direct"), or an active scan (NWK
 * rejoin, or change channel). Invalid methods simply free the buffer.
 *
 * The association path rejects an already joined device before it selects
 * a candidate, so a rejected request leaves every candidate's
 * potentialParent bit as it was. When the chosen parent is on a network of a
 * different stack profile (g_zbNwkCtx.joined_pro, see tl_zbNwkParentChoose)
 * the device type bit is cleared in the capability taken from the request,
 * so this device associates as an end device.
 *
 * The scan fields are saved before the buffer is overwritten. The rejoin
 * path reads the capabilities after posting the scan and sets the state
 * last. The orphan scan leaves the capability and receiver settings alone.
 */
void tl_zbNwkNlmeJoinRequestHandler(void *arg)
{
	nlme_join_req_t *pReq = arg;
	zb_mac_mlme_scan_req_t *pScan = arg;   /* the same buffer, as MLME-SCAN.request */

	switch (pReq->rejoinNwk) {
	case NLME_REJOIN_METHOD_DIRECT:{
		u8 duration;
		u32 channels;
		if (g_zbNwkCtx.state != NLME_STATE_IDLE) {
			tl_zbNwkJoinCnfSend(arg, NWK_STATUS_NOT_PERMITTED);
			return;
		}
		duration = pReq->scanDuration;
		channels = pReq->scanChannels;
		pScan->scanChannels = channels;
		pScan->scanDuration = duration;
		pScan->scanType = ORPHAN_SCAN;
		tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_SCAN_REQ, arg);
		g_zbNwkCtx.state = NLME_STATE_ORPHAN_SCAN;
		break;
	}
	case NLME_REJOIN_METHOD_REJOIN:
	case NLME_REJOIN_METHOD_CHANGE_CHANNEL:{
		u32 channels = pReq->scanChannels;
		u8 duration = pReq->scanDuration;
		if (unlikely(g_zbNwkCtx.state != NLME_STATE_IDLE)) {
			tl_zbNwkJoinCnfSend(arg, NWK_STATUS_NOT_PERMITTED);
			return;
		}
		tl_zbAdditionNeighborReset();
		pScan->scanChannels = channels;
		pScan->scanDuration = duration;
		pScan->scanType = ACTIVE_SCAN;
		tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_SCAN_REQ, arg);
		g_zbInfo.nwkNib.capabilityInfo.raw = pReq->capabilityInfo;
		g_zbInfo.macPib.rxOnWhenIdle = (pReq->capabilityInfo >> 3) & 1;
		g_zbNwkCtx.state = NLME_STATE_REJOIN;
		break;
	}
	case NLME_REJOIN_METHOD_ASSOCIATION:{
		tl_zb_addition_neighbor_entry_t *pParent;
		mac_associateReq_t *pAssoc = arg;
		if (g_zbNwkCtx.joined) {
			tl_zbNwkJoinCnfSend(arg, NWK_STATUS_INVALID_REQUEST);
			return;
		}
		pParent = tl_zbNwkParentChoose(pReq->extPANId, 0);
		if (!pParent) {
			tl_zbNwkJoinCnfSend(arg, NWK_STATUS_NOT_PERMITTED);
			return;
		}
		g_zbInfo.nwkNib.parentInfo = 0;
		g_zbInfo.nwkNib.panId = pParent->panId;
		memcpy(g_zbInfo.nwkNib.extPANId, pParent->extPanId, EXT_ADDR_LEN);
		g_zbInfo.macPib.panId = pParent->panId;
		if (pParent->addrMode == ZB_ADDR_64BIT_DEV) {
			memcpy(g_zbInfo.macPib.coordExtAddress, pParent->extAddr, EXT_ADDR_LEN);
		} else if (pParent->addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
			g_zbInfo.macPib.coordShortAddress = pParent->shortAddr;
		}
		g_zbInfo.nwkNib.capabilityInfo.raw = pReq->capabilityInfo;
		g_zbInfo.macPib.rxOnWhenIdle = (pReq->capabilityInfo >> 3) & 1;
		if (g_zbNwkCtx.joined_pro) {
			g_zbInfo.nwkNib.capabilityInfo.devType = 0;
		}
		g_zbNwkCtx.join.assocJoin.pParent = pParent;

		memset(pAssoc, 0, sizeof(*pAssoc));
		pAssoc->logicalChannel = pParent->logicChannel;
		pAssoc->coordPanId = pParent->panId;
		pAssoc->capability = g_zbInfo.nwkNib.capabilityInfo.raw;
		if (pParent->shortAddr == 0xffff) {
			pAssoc->coordAddrMode = ZB_ADDR_64BIT_DEV;
			memcpy(pAssoc->coordAddress, pParent->extAddr, EXT_ADDR_LEN);
		} else {
			pAssoc->coordAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
			memcpy(pAssoc->coordAddress, &pParent->shortAddr, sizeof(pParent->shortAddr));
		}
		tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_ASSOCIATE_REQ, arg);
		break;
	}
	default:
		zb_buf_free(arg);
		break;
	}
}

/*
 * A rejoin response command arrived. Validate it against the selected
 * candidate's short address during a rejoin, or against the established
 * parent's IEEE address otherwise. A rejoin accepts responses only while its
 * timer exists, and stops that timer before checking the response contents.
 *
 * The assigned address must not be a broadcast, and the destination IEEE
 * address must be present and ours. A failed rejoin attempt marks its
 * candidate unusable and posts another scan confirm using the same buffer.
 * Outside a rejoin, refusal goes directly to the join confirmation
 * (NWK_STATUS_NOT_PERMITTED).
 *
 * On success this device's own address map entry is added for the new
 * address, and during a rejoin the candidate becomes the parent (replacing an
 * old parent entry that does not match it): its address map entry and
 * neighbour entry are added and ctx.parent is set, as the association
 * confirm does. Only then is the new address taken into the PIB and NIB. If
 * an address map add or the neighbour update fails, the address map entries
 * this response created are deleted again and the response is treated as a
 * refusal: a rejoin moves on to its next candidate, and otherwise the join
 * confirmation reports NWK_STATUS_NOT_PERMITTED.
 */
void tl_zbNwkRejoinRespCmdHandler(void *arg, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd)
{
	u8 parentExtAddr[EXT_ADDR_LEN] = {0};
	u32 status;
	u16 shortAddr;
	u16 addrmapIdx;
	u16 ownIdx;
	u8  ownCreated = 0;
	u8  parentCreated = 0;
	tl_zb_normal_neighbor_entry_t *pOldParent;
	tl_zb_addition_neighbor_entry_t *pParent;

	if (g_zbNwkCtx.state == NLME_STATE_REJOIN) {
		if (!rejoinRespTimeoutEvt) {
			zb_buf_free(arg);
			return;
		}
		tl_zbNwkRejoinRespTimeoutStop();
		pParent = g_zbNwkCtx.join.rejoin.pParent;
		status = pNwkHdr->srcAddr == pParent->shortAddr ? 0 : NWK_STATUS_NOT_PERMITTED;
	} else {
		pOldParent = tl_zbNeighborTableSearchForParent();
		if (pOldParent) {
			tl_zbExtAddrByIdx(pOldParent->addrmapIdx, parentExtAddr);
		}
		status = !memcmp(parentExtAddr, pNwkHdr->srcIeeeAddr, EXT_ADDR_LEN)
		         ? 0 : NWK_STATUS_NOT_PERMITTED;
	}
	if (status | pCmd->rejoinResp.status) {
		goto REJECTED;
	}
	shortAddr = pCmd->rejoinResp.nwkAddr;
	if ((shortAddr & NWK_BROADCAST_ADDRESS_MASK) == NWK_BROADCAST_ADDRESS_MASK
	   || !pNwkHdr->frameControl.dstIEEEAddr
	   || memcmp(g_zbInfo.macPib.extAddress, pNwkHdr->dstIeeeAddr, EXT_ADDR_LEN)) {
		goto REJECTED;
	}

	if (nwkJoinAddrMapAdd(shortAddr, g_zbInfo.macPib.extAddress, &ownIdx,
	                      &ownCreated)) {
		goto REJECTED;
	}
	if (g_zbNwkCtx.state == NLME_STATE_REJOIN) {
		tl_zb_normal_neighbor_entry_t entry;
		pParent = g_zbNwkCtx.join.rejoin.pParent;
		memcpy(g_zbInfo.nwkNib.extPANId, pParent->extPanId, EXT_ADDR_LEN);
		if (pParent->addrMode == ZB_ADDR_64BIT_DEV) {
			memcpy(g_zbInfo.macPib.coordExtAddress, pParent->extAddr, EXT_ADDR_LEN);
		} else if (pParent->addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
			g_zbInfo.macPib.coordShortAddress = pParent->shortAddr;
		}

		pOldParent = tl_zbNeighborTableSearchForParent();
		if (pOldParent) {
			u8 oldExtAddr[EXT_ADDR_LEN];
			u16 oldShortAddr;
			tl_zbExtAddrByIdx(pOldParent->addrmapIdx, oldExtAddr);
			oldShortAddr = tl_zbshortAddrByIdx(pOldParent->addrmapIdx);
			if (memcmp(oldExtAddr, pNwkHdr->srcIeeeAddr, EXT_ADDR_LEN)
			   || pNwkHdr->srcAddr != oldShortAddr) {
				tl_zbNeighborTableDelete(pOldParent);
				g_zbNwkCtx.parentIsChanged = 1;
			}
		}
		if (nwkJoinAddrMapAdd(pParent->shortAddr, pNwkHdr->srcIeeeAddr,
		                      &addrmapIdx, &parentCreated)) {
			goto UNDO;
		}
		memset(&entry, 0, sizeof(entry));
		entry.addrmapIdx = addrmapIdx;
		entry.deviceType = pParent->deviceType;
		entry.depth = pParent->depth;
		entry.rxOnWhileIdle = 1;
		entry.lqi = pParent->lqi;
		entry.outgoingCost = 1;
		if (!tl_zbNeighborTableUpdate(&entry, 1)) {
			if (parentCreated) {
				tl_zbNwkAddrMapDelete(addrmapIdx);
			}
			goto UNDO;
		}
		g_zbNwkCtx.parent = entry.addrmapIdx;
		g_zbInfo.nwkNib.depth = entry.depth + (entry.depth < g_zbInfo.nwkNib.maxDepth);
		tl_zbAdditionNeighborReset();
	}
	g_zbInfo.macPib.shortAddress = shortAddr;
	g_zbInfo.nwkNib.nwkAddr = shortAddr;
	status = 0;
	goto CONFIRM;

UNDO:
	if (ownCreated) {
		tl_zbNwkAddrMapDelete(ownIdx);
	}

REJECTED:
	if (g_zbNwkCtx.state == NLME_STATE_REJOIN) {
		pParent = g_zbNwkCtx.join.rejoin.pParent;
		if (pParent) {
			pParent->potentialParent = 0;
		}
		tl_zbTaskPost(tl_zbNwkRejoinScanConfirm, arg);
		return;
	}
	status = NWK_STATUS_NOT_PERMITTED;

CONFIRM:
	tl_zbNwkJoinCnfSend(arg, status);
}

/*
 * Stop considering a beacon-table entry as a parent, after a join through it
 * failed. A null entry is allowed and ignored.
 */
void tl_zbNwkRemoveParentFromPotentialParents(tl_zb_addition_neighbor_entry_t *parent)
{
	if (parent) {
		parent->potentialParent = 0;
	}
}
