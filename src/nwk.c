/*
 * nwk.c -- the network layer's task and core.
 *
 * The Zigbee network (NWK) layer sits between the IEEE 802.15.4 MAC and the
 * APS/ZDO layers above it. This file holds its centre:
 *
 *   - the network layer's state (the context g_zbNwkCtx, the upper layer's
 *     callbacks, the link-status timer) and its task, tl_zbNwkTaskProc, which
 *     dispatches the primitives queued from above (NLDE/NLME requests), from
 *     the MAC (MCPS/MLME confirms and indications) and back up to ZDO through
 *     three handler tables;
 *   - what the network layer does with the MLME-SCAN and MLME-START confirms
 *     the MAC hands up;
 *   - the NWK header: its size, parsing and building, and the network status
 *     command that is sent straight from it;
 *   - the network status command handler, link status commands and their
 *     periodic timer, neighbour table ageing and the network report command;
 *   - initialisation of the layer and of its information base (the NIB).
 *
 * Interface: nwk_main.h, nwk_init.h, nwk_nib_init.h, nwk_hdr.h,
 * nwk_link_status.h, nwk_aging.h, nwk_accessors.h and nwk_report.h; the
 * context is nwk_ctx.h's.
 *
 * The NLME state that most of these functions turn on is the high nibble of
 * the byte at +51 of g_zbNwkCtx (nwk_ctx_t.state); the low nibble is the
 * user state.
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
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "mac_scan.h"
#include "zb_info.h"
#include "nwk_addr_map.h"
#include "nwk_beacon_receive.h"
#include "nwk_brc.h"
#include "nwk_data.h"
#include "nwk_discovery.h"
#include "nwk_formation.h"
#include "nwk_hdr.h"
#include "nwk_join.h"
#include "nwk_leave.h"
#include "nwk_main.h"
#include "nwk_neighbor.h"
#include "nwk_nlme.h"
#include "nwk_permit_joining.h"
#include "nwk_receive.h"
#include "nwk_route_disc.h"
#include "nwk_routing_find.h"
#include "zdo_nwk_manager.h"
#include "sdk_zb_mac.h"

#include "nwk_ctx.h"
#include "sdk_nwk.h"

extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));	/* this unit sees it 4-aligned */

#include "nwk_primitives.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "nwk_accessors.h"
#include "nwk_nlme_types.h"
#include "nwk_forward_types.h"
#include "nwk_handles.h"
#include "nwk_broadcast.h"
#include "sys_diags.h"
#include "nwk_aging.h"
#include "sdk_zb_config.h"
#include "nwk_forward.h"
#include "zb_storage.h"
#include "ss_info_base.h"        /* ss_ib */
#include "ss_zdo_security.h"     /* ss_keyPreconfigured */
#include "sdk_drv_hw.h"
#include "nwk_init.h"
#include "nwk_nib_init.h"
#include "nwk_pend.h"
#include "nwk_routing.h"
#include "sdk_ev.h"
#include "sdk_ev_buffer.h"
#include "sdk_ev_timer.h"
#include "mac_data_primitives.h"
#include "nwk_link_status.h"
#include "sdk_af.h"
#include "nwk_panid_conflict.h"
#include "nwk_report.h"

/*
 * The NLME state a ZLL (touchlink) commissioning scan runs in: the SDK's
 * nlme_state_t value after NLME_STATE_PANID_CONFLICT_RESOLUTION. The other
 * NLME_STATE_* values are nwk_ctx.h's.
 */
#define NLME_STATE_ZLL_COMMISSION       12

/*
 * The link cost a received signal is worth, from the strongest to the
 * weakest: an LQI of at least 119 is cost 1, 95 cost 2, 70 cost 3, 46 cost 5,
 * anything lower cost 7, the worst a usable link can be. The thresholds are
 * Telink's and are not evenly spaced, because link quality is not linear in
 * usefulness. (The Zigbee specification leaves the LQI-to-cost mapping to the
 * implementation.)
 */
#define NWK_LINK_COST_1_LQI_MIN                     119
#define NWK_LINK_COST_2_LQI_MIN                     95
#define NWK_LINK_COST_3_LQI_MIN                     70
#define NWK_LINK_COST_5_LQI_MIN                     46

/* The SDK's nwk_statusCode_t value for a tree link failure (nwk.h). */
#define NWK_COMMAND_STATUS_TREE_LINK_FAILURE        0x01

/*
 * The MLME-SYNC-LOSS.indication primitive id (the SDK's tl_zb_mac.h; the
 * other MAC_MCPS/MLME ids are sdk_zb_mac.h's).
 */
#define MAC_MLME_SYNC_LOSS_IND          0x5c

/* The number of entries in each of the three dispatch tables below. */
#define NWK_EVENT_FROM_HIGH_NUM         14
#define NWK_EVENT_FROM_MAC_NUM          13
#define HIGH_EVENT_FROM_NWK_NUM         2

/*
 * The NWK header (Zigbee specification 3.3.1). The fixed part is the frame
 * control, both short addresses, the radius and the sequence number: 8 bytes,
 * 16 with the destination IEEE address. Everything after it is optional and
 * announced by a frame control bit.
 */
#define NWK_HDR_FIXED_LEN           8
#define NWK_HDR_FIXED_WITH_DST_IEEE 16

/* The multicast control octet. */
#define NWK_MCAST_CTRL_LEN          1

/*
 * The source route subframe: relay count and relay index, then the relay
 * list itself at two bytes per hop.
 */
#define NWK_SRC_ROUTE_FIXED_LEN     2
#define NWK_SRC_ROUTE_RELAY_SIZE    2

/*
 * The auxiliary security header: one control octet, a four-byte frame
 * counter, the eight-byte source address and a key sequence number.
 */
#define NWK_AUX_SEC_HDR_LEN         14

/* The network status command: command id, status code, the address it names. */
#define NWK_STATUS_CMD_LEN          4

/*
 * One unit backoff period is 20 symbols, and at 250 kbit/s that is 320
 * microseconds. The longest a single CSMA attempt can spend backing off is the
 * sum over exponents 0..maxBe-1, which is 320 * (2^maxBe - 1); multiplied by
 * the retry count that is the worst case for getting one frame onto the air.
 *
 * That is what a passive acknowledgement timeout has to be: how long to wait
 * before concluding that a neighbour is not going to relay a broadcast.
 * Derived rather than configured, so it tracks the MAC settings.
 */
#define MAC_UNIT_BACKOFF_PERIOD_US  320

/*
 * The random delay before a link status is sent, in milliseconds:
 * 5 + (rand & 0x7f), so 5 to 132.
 */
#define NWK_LINK_STATUS_JITTER_MASK 0x7f
#define NWK_LINK_STATUS_JITTER_MIN  5

/* What a timer callback returns to stop the timer rather than re-arm it. */
#define EV_TIMER_DONE               (-1)

/*
 * The link status command (Zigbee specification 3.4.8): the command id and
 * the options octet, then three bytes per entry (short address, then the
 * incoming cost in bits 0-2 and the outgoing cost in bits 4-6). The options
 * octet holds the entry count in bits 0-4 and the first-frame and last-frame
 * bits above it.
 */
#define NWK_LINK_STATUS_COUNT_MASK  0x1f
#define NWK_LINK_STATUS_ENTRY_SIZE  3
#define NWK_LINK_STATUS_HDR_SIZE    2

/* The link status command id (the SDK's nwk.h). */
#define NWK_CMD_LINK_STATUS                     0x08

/* The exception code posted when the link status list cannot be allocated. */
#define SYS_EXCEPTTION_ZB_NWK_LINK_STA_MEM_ALLOC_FAIL   0x35

/*
 * The line number posted with that exception, as sys_exceptionPost's first
 * argument always is. Telink's library reports the line of its own nwk.c, so
 * the same number is posted here.
 */
#define NWK_LINK_STATUS_ALLOC_FAIL_LINE         353

/*
 * The most entries one link status frame can carry, a frame-size limit
 * rather than a table size. Twenty-six entries make an 80-byte payload; add
 * the network header with the source IEEE address (16), the network security
 * auxiliary header and MIC (18) and the MAC header and FCS (11) and the frame
 * is 125 bytes. A twenty-seventh entry would take it to 128, one past the
 * 127-byte PHY limit.
 */
#define NWK_LINK_STATUS_MAX_ENTRIES             26

/* Link status is for neighbours only and is never relayed. */
#define NWK_LINK_STATUS_RADIUS                  1

/*
 * The network layer's state, zero-filled at boot: the network context, the
 * upper layer's callbacks, and the link-status timer, its debug counter and
 * the countdown (in seconds) to the next link status.
 */
nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));
nwk_upLayerCb_t g_nwkUpLayerCb __attribute__((aligned(4)));
ev_timer_event_t *linkStTimer;
volatile u8 T_DBG_linkStatus;
u8 nwkLinkStatusCounter;

extern nwk_upLayerCb_t g_nwkUpLayerCb __attribute__((aligned(4)));   /* this unit sees it 4-aligned */

/*
 * MLME-SCAN.confirm: a scan finished; give the result to whoever asked for
 * it.
 *
 * The MAC has one scan confirm and the network layer has half a dozen reasons
 * to have started a scan, so the confirm alone does not say where it should go.
 * What decides is the pair -- the type of scan the MAC performed and the
 * NLME state -- and every branch here is one cell of that table.
 *
 * The scan type is the outer test because a state can outlive a scan: a device
 * in the rejoin state runs an active scan and then, later, an orphan scan, and
 * only the type tells the two confirms apart.
 *
 * Whether the buffer is freed here is decided by whether it was handed on. A
 * confirm that reaches a handler belongs to that handler, which frees it when
 * it is done; a confirm that matches no state has nowhere to go and is freed
 * here. That is why every matched arm returns rather than breaking -- and why
 * the ZLL arm does not: the up-layer hook is a callback, not an owner, so the
 * buffer comes back here afterwards.
 *
 * The plain energy-detect case is the only one that also clears the state.
 * It is the only scan started by an application request (NLME-ED-SCAN) rather
 * than by the network layer's own machinery, so nothing else is going to move
 * the state on afterwards; the others hand over to a handler that is itself a
 * step in a longer sequence and will set the next state itself.
 */
void tl_zbMacMlmeScanConfirmHandler(void *arg)
{
	zb_mac_mlme_scan_conf_t *pCnf = arg;

	switch (pCnf->scanType) {
	case ED_SCAN:
		if (g_zbNwkCtx.state == NLME_STATE_FORMATION_ED_SCAN) {
			tl_zbNwkFormationEdScanConfirm(pCnf);

			return;
		}

		if (unlikely(g_zbNwkCtx.state == NLME_STATE_ED_SCAN)) {
			tl_zbTaskPost(zdo_nlme_ed_scan_confirm, pCnf);

			g_zbNwkCtx.state = NLME_STATE_IDLE;

			return;
		}

		break;

	case ACTIVE_SCAN:
		if (g_zbNwkCtx.state == NLME_STATE_FORMATION_ACTIVE_SCAN) {
			tl_zbNwkFormationActiveScanConfirm(pCnf);

			return;
		}

		if (g_zbNwkCtx.state == NLME_STATE_DISC) {
			tl_zbNwkNlmeNwkDiscConfirm(pCnf);

			return;
		}

		if (g_zbNwkCtx.state == NLME_STATE_REJOIN) {
			tl_zbNwkAdditionPotentialParentSet();
			tl_zbNwkRejoinScanConfirm(pCnf);

			return;
		}

		if (g_zbNwkCtx.state == NLME_STATE_ZLL_COMMISSION
		   && g_nwkUpLayerCb.scanConfCb) {
			g_nwkUpLayerCb.scanConfCb(pCnf);
		}

		break;

	case ORPHAN_SCAN:
		if (g_zbNwkCtx.state == NLME_STATE_ORPHAN_SCAN) {
			tl_zbNwkNlmeOrphanScanConfirm(pCnf);

			return;
		}

		break;

	default:
		break;
	}

	zb_buf_free(pCnf);
}


/*
 * MLME-START.confirm: the MAC has finished starting; finish starting the
 * network layer.
 *
 * Two things happen before the state is even looked at, because they are true
 * whatever the device was starting for. The addition neighbour table is
 * cleared -- it holds candidate parents gathered during the scan that led
 * here, and none of them is a candidate any more once this device has a network
 * of its own. And this device's own short address is entered in the address
 * map against its extended address, so that anything later asking either way
 * round gets an answer rather than having to special-case itself.
 *
 * After that, three states can have started a MAC start and each wants
 * something different from the confirm.
 *
 * Formation and router start want the same thing and do it twice over rather
 * than sharing: copy the address, PAN id and extended address the MAC settled
 * on into the NIB, rebuild the beacon payload so it advertises them, and -- if
 * the start succeeded -- record that this device is now a router. Only the
 * last step differs, and it is who the confirm goes to: formation answers the
 * network layer's own queue to ZDO (NLME-NETWORK-FORMATION.confirm), a router
 * start posts NLME-START-ROUTER.confirm to ZDO directly.
 *
 * PAN id conflict resolution wants only the PAN id, because that is the one
 * thing that changed. It rebuilds the beacon for the new id and then reports
 * an NLME-NWK-STATUS.indication (PAN identifier update) rather than a confirm,
 * naming the network manager, because a PAN id update is news the manager
 * asked for rather than the answer to a request this device made.
 *
 * Anything else has no owner for the buffer and frees it.
 *
 * The two confirms (nwk_nlme_types.h) are views of the front of the same
 * buffer the MAC confirm arrived in, so the status is copied from one view to
 * the other even though the two offsets coincide.
 *
 * The state is cleared on every path including the free, which is what makes
 * this safe to reach twice: a second confirm with no matching state falls
 * through to the free rather than repeating the work.
 */
void tl_zbMacMlmeStartConfirmHandler(void *arg)
{
	zb_mac_mlme_scan_conf_t *pCnf = arg;
	nlme_nwkFormation_cnf_t *pFormCnf = arg;
	nlme_startRouter_cnf_t *pRouterCnf = arg;
	u16 idx;

	tl_zbAdditionNeighborReset();

	tl_zbNwkAddrMapAdd(g_zbInfo.macPib.shortAddress,
	                   g_zbInfo.macPib.extAddress, &idx);

	switch (g_zbNwkCtx.state) {
	case NLME_STATE_FORMATION:
		g_zbInfo.nwkNib.nwkAddr = g_zbInfo.macPib.shortAddress;
		g_zbInfo.nwkNib.panId = g_zbInfo.macPib.panId;

		memcpy(g_zbInfo.nwkNib.ieeeAddr, g_zbInfo.macPib.extAddress, 8);

		tl_zbNwkBeaconPayloadUpdate();

		pFormCnf->status = pCnf->status;

		if (pFormCnf->status == MAC_SUCCESS) {
			g_zbInfo.nwkNib.capabilityInfo.devType = 1;
		}

		tl_zbPrimitivePost(TL_Q_NWK2HIGH, NWK_NLME_NWK_FORMATION_CNF, pCnf);

		break;

	case NLME_STATE_ROUTER:
		g_zbInfo.nwkNib.nwkAddr = g_zbInfo.macPib.shortAddress;
		g_zbInfo.nwkNib.panId = g_zbInfo.macPib.panId;

		memcpy(g_zbInfo.nwkNib.ieeeAddr, g_zbInfo.macPib.extAddress, 8);

		tl_zbNwkBeaconPayloadUpdate();

		pRouterCnf->status = pCnf->status;

		if (pRouterCnf->status == MAC_SUCCESS) {
			g_zbInfo.nwkNib.capabilityInfo.devType = 1;
		}

		tl_zbTaskPost(zdo_nlme_start_router_confirm, pCnf);

		break;

	case NLME_STATE_PANID_CONFLICT_RESOLUTION:
		g_zbInfo.nwkNib.panId = g_zbInfo.macPib.panId;

		tl_zbNwkBeaconPayloadUpdate();

		tl_zbNwkNlmeNwkStatusInd(pCnf, g_zbInfo.nwkNib.managerAddr,
		                         NWK_COMMAND_STATUS_PAN_IDENTIFIER_UPDATE);

		break;

	default:
		zb_buf_free(pCnf);

		break;
	}

	g_zbNwkCtx.state = NLME_STATE_IDLE;
}


/*
 * Fill in the entries of a link status command and return how many there are.
 *
 * A link status tells every neighbouring router what this device thinks the
 * links to them cost, so only routers and the coordinator go in it. An end
 * device is skipped: it has no routing role, nobody needs to know the cost of
 * reaching it this way, and the command has a limited number of slots. A
 * neighbour with no measured link quality is skipped for the same reason -- the
 * cost would be invented.
 *
 * The incoming cost is derived from the link quality here and now, and the
 * outgoing cost is whatever the neighbour last told us, carried through
 * unchanged. That asymmetry is the point of the command: each end measures one
 * direction and reports it, and the two halves meet in the other device's
 * table.
 *
 * The entries come out sorted by address, ascending, so that a reader can
 * tell a missing neighbour from a reordered one when a command is split
 * across several frames. The sort is a selection sort over at most a handful
 * of three-byte entries, in place -- at this size the simplest sort is also
 * the fastest one.
 *
 * The caller says how many entries will fit and the walk stops there, so a
 * neighbour table longer than one command yields the first entries it finds
 * rather than the best ones. The table is far smaller than the limit on this
 * device.
 *
 * Costs: an LQI above 118 is 1, above 94 is 2, above 69 is 3, above 45 is 5,
 * anything else 7 (the NWK_LINK_COST_*_LQI_MIN thresholds).
 */
u8 nwk_linkStEntryBuild(nwk_linkStatusEntry_t *pDst, u8 maxEntries)
{
	tl_zb_normal_neighbor_entry_t *pNbr;
	u8                            *pEntry;
	nwk_linkStatusEntry_t          tmp;
	u16                            shortAddr;
	u8                             nbrIdx;
	u8                             cnt;
	u8                             cost;
	u8                             i;
	u8                             j;
	u8                             minIdx;

	pEntry = (u8 *)pDst;
	cnt    = 0;

	for (nbrIdx = 0; nbrIdx < tl_zbNeighborTableNumGet(); nbrIdx++) {
		pNbr = tl_zbNeighborEntryGetFromIdx(nbrIdx);

		if (!pNbr) {
			continue;
		}

		if (!pNbr->lqi) {
			continue;
		}

		if (pNbr->deviceType != NWK_DEVICE_TYPE_ROUTER
		   && pNbr->deviceType != NWK_DEVICE_TYPE_COORDINATOR) {
			continue;
		}

		shortAddr = tl_zbshortAddrByIdx(pNbr->addrmapIdx);

		if (pNbr->lqi >= NWK_LINK_COST_1_LQI_MIN) {
			cost = 1;
		} else if (pNbr->lqi >= NWK_LINK_COST_2_LQI_MIN) {
			cost = 2;
		} else if (pNbr->lqi >= NWK_LINK_COST_3_LQI_MIN) {
			cost = 3;
		} else if (pNbr->lqi >= NWK_LINK_COST_5_LQI_MIN) {
			cost = 5;
		} else {
			cost = 7;
		}

		/*
		 * The entry a byte at a time: the address low byte first, then the
		 * cost byte cleared and stored whole -- incoming cost in bits 0-2,
		 * outgoing cost in bits 4-6, the two reserved bits zero
		 * (nwk_linkStatusEntry_t's layout).
		 */
		*pEntry++ = shortAddr;
		*pEntry++ = shortAddr >> 8;
		*pEntry   = 0;
		*pEntry   = cost + ((pNbr->outgoingCost & 7) << 4);

		cnt++;

		if (cnt >= maxEntries) {
			break;
		}

		pEntry++;
	}

	if (cnt <= 1) {
		return cnt;
	}

	/*
	 * Selection sort by address. The addresses are compared a byte at a
	 * time, high byte first; `pLow' is the lowest seen so far and `pMin'
	 * stays null unless something below entry i was found at all.
	 */
	for (i = 0; i < cnt; i++) {
		nwk_linkStatusEntry_t *pMin = 0;
		u8 *pLow = (u8 *)&pDst[i];

		minIdx = i;

		for (j = i + 1; j < cnt; j++) {
			u8 *pCand = (u8 *)&pDst[j];

			if (pCand[1] < pLow[1]
			   || (pCand[1] == pLow[1] && pCand[0] < pLow[0])) {
				pLow   = pCand;
				pMin   = &pDst[j];
				minIdx = j;
			}
		}

		if (pMin && minIdx != i) {
			tmp     = pDst[i];
			pDst[i] = *pMin;
			*pMin   = tmp;
		}
	}

	return cnt;
}

/*
 * A network status command (Zigbee specification 3.4.3) arrived. Act on it,
 * then pass it on.
 *
 * Two jobs, and they are independent: what this device should do about the
 * failure being reported, and where the frame goes next. A status command is
 * routed like any other frame, so the second half runs whether or not the first
 * half found anything to do.
 *
 * A link failure, tree or non-tree, names a device that could not be
 * reached. It is only acted on when the failure is one this device can do
 * something about: either the unreachable device is this device itself --
 * somebody upstream cannot reach us, so the route they were using is stale at
 * our end too -- or it is one of our end-device children, which nobody else
 * can reach except through us. Any active route to that device is then marked
 * inactive. A failure naming a device that is neither is somebody else's route
 * to fix.
 *
 * A many-to-one route failure is recorded rather than acted on: the
 * MAC-level sender of the frame goes into the network context, so that
 * tl_zbNwkSendNwkStatusCmd knows not to send the next many-to-one report back
 * the way this one came. It is recorded only when the frame is passing through
 * -- a report addressed to this device, or one with no radius left, is not
 * going to be forwarded, so there is no next hop to avoid.
 *
 * Then the frame is routed. A broadcast goes through the broadcast timer,
 * which is also what suppresses duplicates: a non-zero answer means this
 * broadcast has been seen before, and the transaction record that says so is
 * cleared on the way out because this copy is finished with. A broadcast is
 * also delivered locally (NLME-NWK-STATUS.indication), which is why the
 * destination test after it accepts both the broadcast range and this
 * device's own address.
 *
 * Anything else is forwarded, unless the radius has run out -- in which case
 * the frame has gone as far as it was allowed and the buffer is freed.
 */
void tl_zbNwkStatusCmdHandler(void *arg, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd)
{
	zb_mscp_data_ind_t *pInd = arg;
	tl_zb_normal_neighbor_entry_t *pNbr;
	nwk_routingTabEntry_t *pRoute;
	nwk_brcTransEntry_t *pBrcEntry;
	u8 *pMsdu;
	u8  hdrLen;
	u8  msduLen;

	switch (pCmd->nwkStatus.statusCode) {
	case NWK_COMMAND_STATUS_TREE_LINK_FAILURE:
	case NWK_COMMAND_STATUS_NONE_TREE_LINK_FAILURE:{
		pNbr = nwk_neTblGetByShortAddr(pCmd->nwkStatus.dstAddr);

		if (pCmd->nwkStatus.dstAddr == g_zbInfo.nwkNib.nwkAddr
		   || (pNbr && pNbr->deviceType == NWK_DEVICE_TYPE_ED
		       && pNbr->relationship == NEIGHBOR_IS_CHILD)) {
			pRoute = nwkRoutingTabEntryDstActiveGet(pCmd->nwkStatus.dstAddr);

			if (pRoute) {
				pRoute->status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;
			}
		}
		break;
	}
	case NWK_COMMAND_STATUS_MANY_TO_ONE_ROUTE_FAILURE:
		if (pNwkHdr->dstAddr != g_zbInfo.nwkNib.nwkAddr && pNwkHdr->radius) {
			g_zbNwkCtx.manyToOneRepair.senderAddr = pInd->srcAddr.addr.shortAddr;
		}

		break;

	default:
		break;
	}

	pMsdu = pInd->msdu;
	hdrLen = pNwkHdr->frameHdrLen;
	msduLen = pInd->msduLength;

	if ((pNwkHdr->dstAddr & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK
	   && pNwkHdr->radius) {
		if (nwkBrcTimerStart(pInd, pNwkHdr, pMsdu + hdrLen, msduLen - hdrLen)) {
			pBrcEntry = nwkBrcTransEntryFind(pNwkHdr->srcAddr, pNwkHdr->seqNum);

			if (pBrcEntry) {
				nwkBrcTransTabEntryClear(pBrcEntry);
			}

			zb_buf_free(pInd);

			return;
		}
	}

	if ((pNwkHdr->dstAddr & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK
	   || pNwkHdr->dstAddr == g_zbInfo.nwkNib.nwkAddr) {
		tl_zbNwkNlmeNwkStatusInd(pInd, pCmd->nwkStatus.dstAddr,
		                         pCmd->nwkStatus.statusCode);

		return;
	}

	if (pNwkHdr->radius) {
		tl_zbNwkSendNwkStatusCmd(pInd, pNwkHdr, pCmd,
		                         NWK_INTERNAL_NETWORK_STATUS_CMD_HANDLE);

		return;
	}

	zb_buf_free(pInd);
}

/*
 * The three dispatch tables the network layer's task runs on: requests from
 * the layer above, confirms and indications from the MAC, and the confirms
 * the network layer posts back up to ZDO. Two entries in the first table have
 * no handler at all -- the NLME-GET and NLME-SET requests are numbered but not
 * answered by this library -- and the null is why the walk tests the handler
 * as well as the identifier.
 */

/* A primitive's handler, called with the buffer that carries it. */
typedef void (*nwk_eventHandler_t)(void *arg);

/* One table row: a primitive id and its handler. 5 bytes, packed. */
typedef struct {
	u8 primitive;               /* +0 */
	nwk_eventHandler_t handler; /* +1, unaligned */
} nwk_event_handler_t;         /* 5 */

const nwk_event_handler_t g_zbNwkEventFromHighTbl[NWK_EVENT_FROM_HIGH_NUM] = {
	{NWK_NLDE_DATA_REQ,            tl_zbNwkNldeDataRequestHandler},
	{NWK_NLME_NWK_DISCOVERY_REQ,   tl_zbNwkNlmeNwkDiscRequestHandler},
	{NWK_NLME_JOIN_REQ,            tl_zbNwkNlmeJoinRequestHandler},
	{NWK_NLME_NWK_FORMATION_REQ,   tl_zbNwkNlmeNetworkFormationRequestHandler},
	{NWK_NLME_ROUTE_DISCOVERY_REQ, tl_zbNwkNlmeRouteDiscRequestHandler},
	{NWK_NLME_PERMIT_JOINING_REQ,  tl_zbNwkNlmePermitJoiningRequestHandler},
	{NWK_NLME_START_ROUTER_REQ,    tl_zbNwkNlmeStartRouterRequestHandler},
	{NWK_NLME_DIRECT_JOIN_REQ,     tl_zbNwkNlmeDirectJoinRequestHandler},
	{NWK_NLME_ED_SCAN_REQ,         tl_zbNwkNlmeEDScanRequestHandler},
	{NWK_NLME_LEAVE_REQ,           tl_zbNwkNlmeLeaveRequestHandler},
	{NWK_NLME_RESET_REQ,           tl_zbNwkNlmeResetRequestHandler},
	{NWK_NLME_SYNC_REQ,            tl_zbNwkNlmeSyncRequestHandler},
	{NWK_NLME_GET_REQ,             0},
	{NWK_NLME_SET_REQ,             0},
};

const nwk_event_handler_t g_zbNwkEventFromMacTbl[NWK_EVENT_FROM_MAC_NUM] = {
	{MAC_MCPS_DATA_IND,          tl_zbMacMcpsDataIndicationHandler},
	{MAC_MCPS_DATA_CNF,          tl_zbMacMcpsDataConfirmHandler},
	{MAC_MLME_POLL_CNF,          tl_zbMacMlmePollConfirmHandler},
	{MAC_MLME_START_CNF,         tl_zbMacMlmeStartConfirmHandler},
	{MAC_MLME_BEACON_NOTIFY_IND, tl_zbMacMlmeBeaconNotifyIndicationHandler},
	{MAC_MLME_ORPHAN_IND,        tl_zbMacMlmeOrphanIndicationHandler},
	{MAC_MLME_COMM_STATUS_IND,   tl_zbMacMlmeCommStatusIndicationHandler},
	{MAC_MLME_ASSOCIATE_IND,     tl_zbMacMlmeAssociateIndicationHandler},
	{MAC_MLME_SCAN_CNF,          tl_zbMacMlmeScanConfirmHandler},
	{MAC_MLME_ASSOCIATE_CNF,     tl_zbMacMlmeAssociateConfirmHandler},
	{MAC_MLME_RESET_CNF,         tl_zbMacMlmeResetConfirmHandler},
	{MAC_MLME_SYNC_LOSS_IND,     tl_zbMacMlmeSyncLossIndicationHandler},
	{MAC_MLME_POLL_IND,          tl_zbMacMlmePollIndicationHandler},
};

const nwk_event_handler_t g_zbHighEventFromNwkTbl[HIGH_EVENT_FROM_NWK_NUM] = {
	{NWK_NLME_NWK_FORMATION_CNF, zdo_network_formation_confirm},
	{NWK_NLME_NWK_DISCOVERY_CNF, zdo_nlme_network_discovery_confirm_cb},
};

/*
 * Run the network layer's queues, one item from each.
 *
 * Three queues in a fixed order: what the layer above asked for, what the MAC
 * reported, and what the network layer has finished and is handing upward. The
 * order is the direction of travel through the stack, and it means a request
 * that arrives, is acted on and completes can traverse all three in one pass
 * rather than waiting a scheduling round at each step.
 *
 * One item per queue, not a loop. The whole stack is cooperatively
 * scheduled, so draining a queue here would let one busy direction starve the
 * other two -- the same argument tl_zbMacTaskProc makes for its single
 * request.
 *
 * A table entry with a null handler is skipped and the walk carries on,
 * which is not the same as stopping: a primitive can appear twice, once with no
 * handler for a build without the feature, and the entry that does have one
 * still gets found. The two null entries in the from-high table are the NLME
 * get and set requests, numbered by the spec and not answered here.
 *
 * A primitive no entry handles (an NLME-GET or NLME-SET request, or an
 * MLME-DISASSOCIATE indication or confirm, none of which this layer
 * answers) is freed, since nothing else will ever take the buffer back.
 */
void tl_zbNwkTaskProc(void)
{
	tl_zb_task_t task;
	u8 id;
	u8 i;

	if (tl_zbTaskQPop(TL_Q_HIGH2NWK, &task) && task.data) {
		id = ((zb_buf_t *)task.data)->hdr.id;

		i = 0;

		while (i < NWK_EVENT_FROM_HIGH_NUM) {
			if (g_zbNwkEventFromHighTbl[i].primitive == id
			   && g_zbNwkEventFromHighTbl[i].handler) {
				g_zbNwkEventFromHighTbl[i].handler(task.data);

				break;
			}

			i++;
		}

		if (i == NWK_EVENT_FROM_HIGH_NUM) {
			zb_buf_free(task.data);
		}
	}

	if (tl_zbTaskQPop(TL_Q_MAC2NWK, &task) && task.data) {
		id = ((zb_buf_t *)task.data)->hdr.id;

		i = 0;

		while (i < NWK_EVENT_FROM_MAC_NUM) {
			if (g_zbNwkEventFromMacTbl[i].primitive == id
			   && g_zbNwkEventFromMacTbl[i].handler) {
				g_zbNwkEventFromMacTbl[i].handler(task.data);

				break;
			}

			i++;
		}

		if (i == NWK_EVENT_FROM_MAC_NUM) {
			zb_buf_free(task.data);
		}
	}

	if (tl_zbTaskQPop(TL_Q_NWK2HIGH, &task) && task.data) {
		id = ((zb_buf_t *)task.data)->hdr.id;

		i = 0;

		while (i < HIGH_EVENT_FROM_NWK_NUM) {
			if (g_zbHighEventFromNwkTbl[i].primitive == id
			   && g_zbHighEventFromNwkTbl[i].handler) {
				g_zbHighEventFromNwkTbl[i].handler(task.data);

				break;
			}

			i++;
		}

		if (i == HIGH_EVENT_FROM_NWK_NUM) {
			zb_buf_free(task.data);
		}
	}
}

/*
 * The network layer's smallest exported surface: one question the upper
 * layers ask about the node, and two ways of telling the network layer where
 * to call back.
 */

/*
 * The touchlink callbacks, registered as a pair (the SDK's
 * nwkForTouchlinkCb_t, nwk.h); the discovery callback is registered on its
 * own.
 */
typedef struct {
	void (*scanConfCb)(void *arg);  /* +0 */
	void (*attrClrCb)(void);        /* +4 */
} nwkForTouchlinkCb_t;

/*
 * Has this node never been commissioned?
 *
 * One bit, but it decides the shape of everything the application does at
 * start-up: a factory-new node looks for a network to join, one that is not
 * resumes the network it already has.
 */
u8 is_device_factory_new(void)
{
	return g_zbNwkCtx.is_factory_new;
}

/*
 * Register touchlink's two callbacks: the scan-confirm hook used while in
 * the ZLL commissioning state and the attribute-clear hook. They are copied
 * field by field, the second first; nothing depends on the order.
 */
void tl_nwkTouchLinkCbRegister(nwkForTouchlinkCb_t *cb)
{
	g_nwkUpLayerCb.attrClrCb = cb->attrClrCb;
	g_nwkUpLayerCb.scanConfCb = cb->scanConfCb;
}

/* Register the hook called when a network discovery completes. */
void tl_nwkDiscoveryCbRegister(void (*cb)(void))
{
	g_nwkUpLayerCb.discoveryCb = cb;
}

/*
 * Age the neighbour table: retire the link metrics of routers that have gone
 * quiet for the NIB's nwkRouterAgeLimit.
 *
 * Called once per link status period. It walks the neighbour table by index
 * and, when the NIB says addresses are allocated, counts up the age of every
 * router entry; when one has gone unheard for routerAgeLimit periods its link
 * metrics are wiped and the neighborStale diagnostic counter goes up. That is
 * what makes the routing layer stop preferring a neighbour that is no longer
 * there.
 *
 * The entry is not removed. Its address map index, addresses and
 * relationship all survive; only the fields that say how good the link is
 * are cleared. The device may well still be a neighbour and simply have been
 * quiet, so the next frame heard from it re-establishes the metrics without a
 * re-join.
 *
 * End devices are exempt. A sleeping child is expected to be silent for long
 * stretches; it is tracked instead by the devTimeout / timeoutCnt pair in its
 * entry, which the keepalive machinery maintains.
 */
void tl_zbNwkNeighborTabAging(void)
{
	u8 num = tl_zbNeighborTableNumGet();
	u8 i;

	for (i = 0; i < num; i++) {
		tl_zb_normal_neighbor_entry_t *pEntry = tl_zbNeighborEntryGetFromIdx(i);

		if (!pEntry) {
			continue;
		}

		if (pEntry->deviceType == NWK_DEVICE_TYPE_ED) {
			continue;
		}

		if (!g_zbInfo.nwkNib.addrAlloc) {
			continue;
		}

		pEntry->age++;

		if (pEntry->age < g_zbInfo.nwkNib.routerAgeLimit) {
			continue;
		}

		/*
		 * The outgoing cost goes first: it is the field the routing layer
		 * consults.
		 */
		pEntry->outgoingCost = 0;
		pEntry->lqi = 0;
		pEntry->age = 0;
		pEntry->transFailure = 0;

		g_sysDiags.neighborStale++;
	}
}

/*
 * The network header (nwk_frame.h's nwk_hdr_t, the parsed form of the
 * Zigbee specification's NWK frame header, 3.3.1): how long it is, how it is
 * read and written, and the network status command sent straight out of it.
 */

/*
 * Return the length on the air of the header `pNwkHdr' describes: the fixed
 * part plus each optional field whose frame control bit is set --
 * destination IEEE address, source IEEE address, multicast control, source
 * route subframe and the auxiliary security header.
 */
u8 getNwkHdrSize(nwk_hdr_t *pNwkHdr)
{
	u8 size = NWK_HDR_FIXED_LEN;

	if (pNwkHdr->frameControl.dstIEEEAddr) {
		size = NWK_HDR_FIXED_WITH_DST_IEEE;
	}

	if (pNwkHdr->frameControl.srcIEEEAddr) {
		size += EXT_ADDR_LEN;
	}

	if (pNwkHdr->frameControl.multicastFlg) {
		size += NWK_MCAST_CTRL_LEN;
	}

	if (pNwkHdr->frameControl.srcRoute) {
		/* Relay count and index, then two bytes per relay. */
		size += (pNwkHdr->srcRouteSubframe.relayCnt << 1)
		        + NWK_SRC_ROUTE_FIXED_LEN;
	}

	if (pNwkHdr->frameControl.security) {
		size += NWK_AUX_SEC_HDR_LEN;
	}

	return size;
}

/*
 * Send a network status command (Zigbee specification 3.4.3) in `arg', with
 * the header `pNwkHdr' and the buffer handle `handle'.
 *
 * The payload is four bytes -- the command id, the status code and the address
 * the status is about -- and for almost every status that is the whole of it:
 * the frame is forwarded with the header it was built with, back down the path
 * it came by.
 *
 * A many-to-one route failure is the exception, and it is the reason this
 * function is more than a payload builder. That status says the route to a
 * concentrator has broken, and the ordinary answer -- send it back the way the
 * frame came -- is exactly what cannot work when the device reporting it is the
 * one that noticed the break, or when there is no longer a routing entry for
 * where it was going. In either case the report is instead unicast to a
 * router neighbour, chosen as the first in the active list that is neither
 * the address the failed frame came from nor the next hop that failed. Both are
 * remembered in the network context for precisely this, by nwkRouteMaintenance.
 *
 * A neighbour is identified by its address map index rather than by a short
 * address of its own, so each candidate costs a lookup; the concentrator will
 * hear about the failure through whichever router answers first.
 *
 * If no router neighbour qualifies there is nobody to tell and the buffer is
 * freed: the only paths out are the two that failed.
 *
 * The two payload builders are written out rather than shared, because the two
 * ends differ -- one originates (nwk_tx, to the chosen neighbour) and one
 * forwards (nwk_fwdPacket, along the header's own destination).
 */
void tl_zbNwkSendNwkStatusCmd(void *arg, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                              u8 handle)
{
	zb_buf_t *pBuf = arg;
	tl_zb_normal_neighbor_entry_t *pNbr;
	u8 *pPayload;
	u16 dstAddr;

	if (pCmd->nwkStatus.statusCode == NWK_COMMAND_STATUS_MANY_TO_ONE_ROUTE_FAILURE) {
		if (pNwkHdr->srcAddr == g_zbInfo.nwkNib.nwkAddr
		   || !nwkRoutingTabEntryDstFind(pNwkHdr->dstAddr)) {
			pNbr = 0;

			for (;;) {
				pNbr = tl_zbNeighborTabSearchForRouter(pNbr);

				if (!pNbr) {
					zb_buf_free(pBuf);

					return;
				}

				dstAddr = tl_zbshortAddrByIdx(pNbr->addrmapIdx);

				if (g_zbNwkCtx.manyToOneRepair.senderAddr == dstAddr
				   || g_zbNwkCtx.manyToOneRepair.lastSendFailAddr == dstAddr) {
					continue;
				}

				break;
			}

			pPayload = tl_bufInitalloc(pBuf, NWK_STATUS_CMD_LEN);

			pPayload[0] = pCmd->cmdId;
			pPayload[1] = pCmd->nwkStatus.statusCode;

			memcpy(pPayload + 2, &pCmd->nwkStatus.dstAddr, 2);

			pBuf->hdr.handle = handle;

			nwk_tx(pBuf, pNwkHdr, dstAddr, 0, pPayload, NWK_STATUS_CMD_LEN);

			return;
		}
	}

	pPayload = tl_bufInitalloc(pBuf, NWK_STATUS_CMD_LEN);

	pPayload[0] = pCmd->cmdId;
	pPayload[1] = pCmd->nwkStatus.statusCode;

	memcpy(pPayload + 2, &pCmd->nwkStatus.dstAddr, 2);

	pBuf->hdr.handle = handle;

	nwk_fwdPacket(pBuf, pNwkHdr, pPayload, NWK_STATUS_CMD_LEN);
}

/*
 * Write a network header out to the wire.
 *
 * The mirror of getNwkHdrSize above, and the reason that function can be a
 * sum of constants: the optional parts go out in a fixed order -- destination
 * extended address, source extended address, multicast control, source route --
 * and each is present exactly when its frame control bit says so. Nothing here
 * decides anything; the header decides and this copies.
 *
 * The frame control goes out as two raw bytes rather than field by field,
 * because it is already in wire order in the structure. The addresses are
 * written a byte at a time, little-endian, because the destination is a wire
 * buffer at whatever offset the caller reached, with no alignment to promise.
 *
 * The return value is the end, not the length. The caller carries on
 * writing the payload from there.
 *
 * The three single-flag fields (the two IEEE addresses and multicast
 * control) are marked unlikely(): most frames carry none of them.
 */
u8 *nwkHdrBuilder(u8 *pBuf, nwk_hdr_t *pNwkHdr)
{
	u8 *p;

	memcpy(pBuf, &pNwkHdr->frameControl, 2);

	p = pBuf + 2;

	p[0] = (u8)pNwkHdr->dstAddr;
	p[1] = (u8)(pNwkHdr->dstAddr >> 8);

	{
		u8 *q = p + 2;

		q[0] = (u8)pNwkHdr->srcAddr;
		q[1] = (u8)(pNwkHdr->srcAddr >> 8);
		q[2] = pNwkHdr->radius;
		q[3] = pNwkHdr->seqNum;
	}

	p += 6;

	if (unlikely(pNwkHdr->frameControl.dstIEEEAddr != 0)) {
		memcpy(p, pNwkHdr->dstIeeeAddr, EXT_ADDR_LEN);

		p += EXT_ADDR_LEN;
	}

	if (unlikely(pNwkHdr->frameControl.srcIEEEAddr != 0)) {
		memcpy(p, pNwkHdr->srcIeeeAddr, EXT_ADDR_LEN);

		p += EXT_ADDR_LEN;
	}

	if (unlikely(pNwkHdr->frameControl.multicastFlg != 0)) {
		*p++ = *(u8 *)&pNwkHdr->mcastControl;
	}

	if (pNwkHdr->frameControl.srcRoute) {
		*p++ = pNwkHdr->srcRouteSubframe.relayCnt;
		*p++ = pNwkHdr->srcRouteSubframe.relayIdx;

		memcpy(p, pNwkHdr->srcRouteSubframe.relayList,
		       pNwkHdr->srcRouteSubframe.relayCnt * NWK_SRC_ROUTE_RELAY_SIZE);

		p += pNwkHdr->srcRouteSubframe.relayCnt * NWK_SRC_ROUTE_RELAY_SIZE;
	}

	return p;
}

/*
 * Read a network header off the wire.
 *
 * The exact inverse of nwkHdrBuilder, and it answers the same question
 * getNwkHdrSize does -- how long the header is -- except that here the answer
 * falls out of the walk rather than being computed from the flags.
 *
 * Returns the header length in bytes.
 *
 * An inter-PAN frame stops after the frame control, and the two bytes
 * consumed are the whole answer. There is nothing after it to parse: an
 * inter-PAN frame carries no network addressing at all, which is the point of
 * it, and reading on would interpret the payload as a destination address.
 *
 * The relay list is not copied. What goes into the header is a pointer into
 * the receive buffer, so the parsed header is only valid for as long as the
 * frame it was read from -- which is true of every use of it, since a frame is
 * parsed, handled and freed without ever being stored. Copying up to sixteen
 * bytes of relays into the header would cost that space in every header whether
 * a source route was present or not.
 *
 * The security header is skipped, not parsed. Its fourteen bytes are read
 * by the security layer from the frame itself; all this needs from it is that
 * it is there and how long it is, so the payload offset comes out right.
 */
u8 nwkHdrParse(nwk_hdr_t *pNwkHdr, u8 *pMsdu)
{
	u8 *p;

	memcpy(&pNwkHdr->frameControl, pMsdu, 2);

	if (pNwkHdr->frameControl.frameType == FRAME_TYPE_INTERPAN) {
		return 2;
	}

	p = pMsdu + 2;

	pNwkHdr->dstAddr = p[0] + (p[1] << 8);

	p += 2;

	pNwkHdr->srcAddr = p[0] + (p[1] << 8);

	p += 2;

	pNwkHdr->radius = *p++;
	pNwkHdr->seqNum = *p++;

	if (pNwkHdr->frameControl.dstIEEEAddr) {
		memcpy(pNwkHdr->dstIeeeAddr, p, EXT_ADDR_LEN);

		p += EXT_ADDR_LEN;
	}

	if (pNwkHdr->frameControl.srcIEEEAddr) {
		memcpy(pNwkHdr->srcIeeeAddr, p, EXT_ADDR_LEN);

		p += EXT_ADDR_LEN;
	}

	if (pNwkHdr->frameControl.multicastFlg) {
		*(u8 *)&pNwkHdr->mcastControl = *p++;
	}

	if (pNwkHdr->frameControl.srcRoute) {
		pNwkHdr->srcRouteSubframe.relayCnt = p[0];
		pNwkHdr->srcRouteSubframe.relayIdx = p[1];

		p += 2;

		pNwkHdr->srcRouteSubframe.relayList = p;

		p += pNwkHdr->srcRouteSubframe.relayCnt * NWK_SRC_ROUTE_RELAY_SIZE;
	}

	if (pNwkHdr->frameControl.security) {
		p += NWK_AUX_SEC_HDR_LEN;
	}

	return (u8)(p - pMsdu);
}

/*
 * Send a network status command built from a request at the front of `arg'
 * (nwk_statusCmdReq_t): the command id, status code and payload go into the
 * buffer's payload, and a fresh command header -- secured when the network
 * key is in use, with the IEEE addresses the request asks for -- addresses it
 * to the request's destination, with a radius of twice the NIB's maximum
 * depth.
 */
void my_tl_zbNwkSendNwkStatusCmd(void *arg)
{
	nwk_statusCmdReq_t *pReq = (nwk_statusCmdReq_t *)arg;
	nwk_hdr_t nwkHdr;
	u8 nwkPayloadLen = pReq->payloadLen + 2;
	u8 *ptr;

	ptr = tl_bufInitalloc(arg, nwkPayloadLen);
	ptr[0] = pReq->cmdId;
	ptr[1] = pReq->statusCode;
	memcpy(ptr + 2, pReq->payload, pReq->payloadLen);

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));

	nwkHdr.frameControl.security    = nwk_cmdSecurity();
	nwkHdr.frameControl.frameType   = FRAME_TYPE_COMMAND;
	nwkHdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	nwkHdr.frameControl.srcIEEEAddr = pReq->srcIeeeAddrEn;
	nwkHdr.frameControl.dstIEEEAddr = pReq->dstIeeeAddrEn;

	if (nwkHdr.frameControl.srcIEEEAddr) {
		memcpy(nwkHdr.srcIeeeAddr, g_zbInfo.macPib.extAddress, 8);
	}

	if (nwkHdr.frameControl.dstIEEEAddr) {
		memcpy(nwkHdr.dstIeeeAddr, pReq->dstIeeeAddr, 8);
	}

	nwkHdr.dstAddr = pReq->dstAddr;
	nwkHdr.srcAddr = g_zbInfo.macPib.shortAddress;
	nwkHdr.radius  = g_zbInfo.nwkNib.maxDepth * 2;
	nwkHdr.seqNum  = g_zbInfo.nwkNib.seqNum++;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	((zb_buf_t *)arg)->hdr.handle = pReq->handle;

	nwk_fwdPacket(arg, &nwkHdr, ptr, nwkPayloadLen);
}

/*
 * Bringing the network layer up. The MAC PIB and the NIB it reads are
 * zb_info.h's.
 */

/*
 * Bring the network layer up: clear the network context, initialise every
 * table the layer owns, start the NWK sequence number at a random value and
 * set the passive acknowledgement timeout -- from the MAC backoff settings
 * when maxBe is set (see MAC_UNIT_BACKOFF_PERIOD_US above), else the NIB's
 * own value is kept. `coldReset' (set for a factory-new start) is passed to
 * tl_zbNwkNibInit: set, the NIB is reloaded from its defaults; clear, the NIB
 * just restored from NV is kept.
 */
void tl_zbNwkInit(u8 coldReset)
{
	u32 passiveAckTimeout;

	memset(&g_zbNwkCtx, 0, sizeof(nwk_ctx_t));

	/*
	 * The discover-route flag for NLDE-DATA requests, which the SDK
	 * documents as always set.
	 */
	g_zbNwkCtx.discoverRoute = 1;

	/*
	 * Every table the layer owns, in dependency order: the address map first
	 * because the neighbour table indexes into it, then the NIB, then the four
	 * routing and forwarding tables that the NIB's sizes govern.
	 */
	tl_zbNwkAddrMapInit();
	tl_zbNwkNibInit(coldReset);
	tl_zbNeighborTableInit();
	nwkTxDataPendTabInit();
	nwkBrcTransTabInit();
	nwkRouteDiscTabInit();
	nwkRoutingTabInit();

	/*
	 * A random starting sequence number, so two nodes that reboot together do
	 * not both start at zero and have their frames mistaken for retries of one
	 * another.
	 */
	g_zbInfo.nwkNib.seqNum = drv_u32Rand();

	if (!g_zbInfo.macPib.maxBe) {
		passiveAckTimeout = g_zbInfo.nwkNib.passiveAckTimeout;
	} else {
		passiveAckTimeout =
		    ((MAC_UNIT_BACKOFF_PERIOD_US << g_zbInfo.macPib.maxBe)
		     - MAC_UNIT_BACKOFF_PERIOD_US)
		    * g_zbInfo.macPib.frameRetryNum;
	}

	g_zbInfo.nwkNib.passiveAckTimeout = passiveAckTimeout;
}

/*
 * The periodic link status broadcast (the link status command, Zigbee
 * specification 3.4.8) and its clock.
 *
 * A router tells its neighbours what it can hear by broadcasting a link status
 * command every `linkStatusPeriod' seconds. The clock that makes that happen
 * is a one-second tick that counts down, a timer that fires once when it
 * reaches zero, and a start/stop pair.
 *
 * The counter and the timer are two different things and the split is the
 * design. `nwkLinkStatusCounter' is decremented by the one-second periodic and
 * says when; `linkStTimer' is a one-shot posted at that moment and says
 * exactly when within that second. Collapsing them into one timer would make
 * every router on the network transmit on the same second boundary.
 */
extern ss_info_base_t ss_ib __attribute__((aligned(4)));   /* this unit sees it 4-aligned */

/*
 * Stop broadcasting. Both halves are guarded, and the guards are not
 * redundant: this is called on paths where the link status machinery was never
 * running, and cancelling a timer that was never posted is what
 * ev_timer_taskCancel is being protected from.
 */
void tl_zbNwkLinkStatusStop(void)
{
	if (nwkLinkStatusCounter) {
		nwkLinkStatusCounter = 0;
	}

	if (linkStTimer) {
		ev_timer_taskCancel(&linkStTimer);
	}
}

/*
 * Send one now and arm the countdown for the next.
 *
 * The reload is conditional: a `linkStatusPeriod' of zero means the feature is
 * off, and the counter is left at zero so `nwk_linkStPeriodic' never fires
 * again. The send has already happened by then, which is deliberate -- start
 * always sends once even when the periodic is disabled.
 */
void tl_zbNwkLinkStatusStart(void)
{
	tl_zbNwkSendLinkStatus();

	if (g_zbInfo.nwkNib.linkStatusPeriod) {
		nwkLinkStatusCounter = g_zbInfo.nwkNib.linkStatusPeriod;
	}
}

/*
 * The one-shot timer callback. Ages the neighbour table and starts the next
 * round, but only
 * while joined -- a device that has left the network has neither neighbours
 * worth ageing nor anyone to tell about them.
 *
 * The timer handle is cleared before returning and the return value is -1,
 * which is this event system's "do not reschedule". Both are needed: the -1
 * stops the timer, the clear stops `tl_zbNwkLinkStatusStop' from later
 * cancelling a handle that is no longer live.
 */
s32 tl_zbNwkLinkStatusTimerEvtCb(void *arg)
{
	if (g_zbNwkCtx.joined) {
		T_DBG_linkStatus++;

		tl_zbNwkNeighborTabAging();
		tl_zbNwkLinkStatusStart();
	}

	linkStTimer = 0;

	return EV_TIMER_DONE;
}

/*
 * The one-second tick: count the link status period down.
 *
 * When the countdown reaches zero the send is not made here -- a one-shot is
 * posted 5 to 132 milliseconds out, and the delay is random. That jitter is the
 * whole point of this function existing rather than the periodic sending
 * directly: every router on the network runs the same one-second tick, so
 * without it they would all broadcast link status on the same boundary and
 * collide with each other every period.
 */
void nwk_linkStPeriodic(void)
{
	if (!nwkLinkStatusCounter || --nwkLinkStatusCounter) {
		return;
	}

	linkStTimer = ev_timer_taskPost(tl_zbNwkLinkStatusTimerEvtCb, 0,
	                                (u8)(drv_u32Rand()
	                                     & NWK_LINK_STATUS_JITTER_MASK)
	                                + NWK_LINK_STATUS_JITTER_MIN);
}

/*
 * Turn one link status command into a frame and hand it to the forwarder.
 *
 * The command (nwkCmd_t's linkStatus arm) points at its entries rather than
 * carrying them, which is what lets nwk_linkStEntryBuild fill a table once
 * and the sender send slices of it. Of the options octet only the entry
 * count is read here; the first-frame and last-frame bits travel untouched.
 *
 * The payload is laid out from the end of the buffer slot backwards -- that is
 * what tl_bufInitalloc does -- so the length has to be known before anything is
 * written, which is why the entry count is read first and the size computed
 * from it rather than accumulated as fields are appended.
 *
 * The memcpy is guarded on a non-zero count. A link status with no entries is
 * a legitimate frame: it says "I have nothing to report" and still refreshes
 * the neighbours' view of this node, so the two header bytes go out on their
 * own rather than the send being skipped.
 */
void nwkLinkStatusCmdSend(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                          u8 handle)
{
	u8 len = pCmd->linkStatus.bf.entryCount * NWK_LINK_STATUS_ENTRY_SIZE
	         + NWK_LINK_STATUS_HDR_SIZE;
	u8 *pPayload = tl_bufInitalloc(pBuf, len);

	u8 *p = pPayload;

	*p++ = pCmd->cmdId;
	*p++ = pCmd->linkStatus.options;

	if (pCmd->linkStatus.bf.entryCount) {
		memcpy(p, pCmd->linkStatus.entries,
		       pCmd->linkStatus.bf.entryCount * NWK_LINK_STATUS_ENTRY_SIZE);
	}

	pBuf->hdr.handle = handle;

	nwk_fwdPacket(pBuf, pNwkHdr, pPayload, len);
}

/*
 * Broadcast this router's link status: one entry per neighbouring router,
 * giving the cost of the link to it in each direction.
 *
 * The entries are built once into a scratch buffer and then sent in as many
 * frames as it takes, at most NWK_LINK_STATUS_MAX_ENTRIES each. The first and
 * last frame are flagged so a receiver knows when it has the whole list.
 *
 * The scratch buffer is sized to what the event-buffer pool can actually
 * supply. If there are more neighbours than fit in the largest free buffer the
 * list is truncated rather than the send abandoned -- a partial link status
 * still keeps most links alive. Only a failed allocation of the (possibly
 * truncated) size is treated as an error.
 *
 * With no router neighbours at all, or none with a usable link, one frame is
 * still sent with no entries, flagged both first and last. That is not a
 * degenerate case: an empty link status is how a router announces itself to
 * routers that cannot yet hear it.
 *
 * If a network buffer runs out part-way the remaining frames are simply not
 * sent; the next period sends the whole list again.
 *
 * Each frame is originated here, so the header carries this node's own short
 * and extended addresses, a fresh sequence number and a radius of one -- link
 * status is for neighbours only and is never relayed. Security follows the
 * same rule as every command this layer originates: on only when the network is
 * running secured and a key is actually available (nwk_cmdSecurity).
 */
void tl_zbNwkSendLinkStatus(void)
{
	nwk_linkStatusEntry_t *pList = 0;
	nwk_linkStatusEntry_t *pEntry;
	nwk_hdr_t              nwkHdr;
	nwkCmd_t               cmd;
	zb_buf_t              *pBuf;
	u32                    maxSize;
	u8                     numNbr;
	u8                     remain;
	u8                     frames;
	u8                     cnt;
	u8                     i;

	numNbr = tl_zbNeighborTableRouterValidNumGet();

	remain = 0;
	frames = 1;

	if (numNbr) {
		maxSize = ev_buf_getFreeMaxSize();
		if (numNbr * NWK_LINK_STATUS_ENTRY_SIZE > maxSize) {
			numNbr = maxSize / NWK_LINK_STATUS_ENTRY_SIZE;
		}

		pList = ev_buf_allocate(numNbr * NWK_LINK_STATUS_ENTRY_SIZE);
		if (!pList) {
			sys_exceptionPost(NWK_LINK_STATUS_ALLOC_FAIL_LINE,
			                  SYS_EXCEPTTION_ZB_NWK_LINK_STA_MEM_ALLOC_FAIL);
			return;
		}

		remain = nwk_linkStEntryBuild(pList, numNbr);
	}

	if (remain) {
		frames = remain / NWK_LINK_STATUS_MAX_ENTRIES;
		frames += (remain % NWK_LINK_STATUS_MAX_ENTRIES) ? 1 : 0;
	}

	pEntry = pList;

	for (i = 0; i < frames; i++) {
		pBuf = zb_buf_allocate();
		if (!pBuf) {
			break;
		}

		memset(&nwkHdr, 0, sizeof(nwk_hdr_t));

		nwk_cmdFrameCtrlSet(&nwkHdr, nwk_cmdSecurity());

		/* Link status goes to every router, and only to routers. */
		NWK_CMD_HDR_FILL(&nwkHdr, NWK_BROADCAST_ROUTER_COORDINATOR,
		                 g_zbInfo.nwkNib.nwkAddr,
		                 NWK_LINK_STATUS_RADIUS);

		cnt = (remain > NWK_LINK_STATUS_MAX_ENTRIES)
		      ? NWK_LINK_STATUS_MAX_ENTRIES : remain;

		memset(&cmd, 0, sizeof(nwkCmd_t));

		cmd.cmdId = NWK_CMD_LINK_STATUS;
		cmd.linkStatus.bf.entryCount = cnt;
		cmd.linkStatus.bf.firstFrame = (i == 0);
		cmd.linkStatus.bf.lastFrame = (i == frames - 1);
		cmd.linkStatus.entries = pEntry;

		if (pEntry) {
			pEntry += cnt;
		}

		nwkLinkStatusCmdSend(pBuf, &nwkHdr, &cmd,
		                     NWK_INTERNAL_LINK_STATUS_CMD_HANDLE);

		remain -= cnt;
	}

	if (pList) {
		ev_buf_free(pList);
	}
}


/*
 * A neighbouring router's link status has arrived: refresh or add the sender
 * in the neighbour table and take this device's outgoing cost from it.
 *
 * The frame is checked first: its length after the network header must be
 * exactly the two header bytes plus three per entry the options octet claims.
 * Anything else is dropped without touching the neighbour table.
 *
 * A known sender has its link refreshed -- age back to zero, and its LQI
 * averaged with the one this frame was heard at, so one bad frame moves it
 * only halfway. Its device type is re-derived from its address on every
 * frame: only the coordinator is 0x0000, and only routers send link status.
 *
 * An unknown sender is added as a sibling router that is always listening.
 * Its extended address is recorded first when the frame carries one, because
 * the neighbour entry names its device by address-map index and not by
 * address. If no index can be had the frame is dropped. Whether it may evict
 * another entry to get in depends on whether it already lists this device:
 * a link both sides can hear is worth making room for, one only this side can
 * hear is not.
 *
 * Then the outgoing cost. The sender's list says how well it hears each of its
 * neighbours -- its incoming cost -- and the entry naming this device is
 * therefore the cost of this device's link to it. If this device is not
 * listed, the cost is cleared, but only when the frame is both first and
 * last: absence from one frame of a multi-frame list means nothing, absence
 * from a complete list means the sender cannot hear this device at all.
 */
void tl_zbNwkLinkStatusCmdHandler(void *pBuf, nwk_hdr_t *pNwkHdr,
                                  nwkCmd_t *pCmd)
{
	zb_mscp_data_ind_t            *pInd = (zb_mscp_data_ind_t *)pBuf;
	tl_zb_normal_neighbor_entry_t *pNbr;
	tl_zb_normal_neighbor_entry_t  nbr;
	u16                            addrmapIdx;
	u8                             lqi;
	u8                             listed;
	u8                             i;

	if ((u8)(pInd->msduLength - pNwkHdr->frameHdrLen)
	   != pCmd->linkStatus.bf.entryCount * NWK_LINK_STATUS_ENTRY_SIZE
	      + NWK_LINK_STATUS_HDR_SIZE) {
		zb_buf_free(pBuf);
		return;
	}

	lqi = pInd->mpduLinkQuality;

	pNbr = nwk_neTblGetByShortAddr(pNwkHdr->srcAddr);

	if (pNbr) {
		pNbr->age = 0;
		pNbr->lqi = (pNbr->lqi + lqi) >> 1;
		pNbr->deviceType = pNwkHdr->srcAddr ? NWK_DEVICE_TYPE_ROUTER
		                                    : NWK_DEVICE_TYPE_COORDINATOR;
	} else {
		if (pNwkHdr->frameControl.srcIEEEAddr) {
			tl_zbNwkAddrMapAdd(pNwkHdr->srcAddr, pNwkHdr->srcIeeeAddr,
			                   &addrmapIdx);
		}

		if (tl_idxByShortAddr(&addrmapIdx, pNwkHdr->srcAddr)) {
			zb_buf_free(pBuf);
			return;
		}

		memset(&nbr, 0, sizeof(tl_zb_normal_neighbor_entry_t));

		nbr.addrmapIdx = addrmapIdx;
		nbr.deviceType = pNwkHdr->srcAddr ? NWK_DEVICE_TYPE_ROUTER
		                                  : NWK_DEVICE_TYPE_COORDINATOR;
		nbr.rxOnWhileIdle = 1;
		nbr.relationship = NEIGHBOR_IS_SIBLING;
		nbr.lqi = lqi;

		listed = 0;
		for (i = 0; i < pCmd->linkStatus.bf.entryCount; i++) {
			if (pCmd->linkStatus.entries[i].shortAddr
			   == g_zbInfo.nwkNib.nwkAddr) {
				listed = 1;
				break;
			}
		}

		pNbr = tl_zbNeighborTableUpdate(&nbr, listed);
		if (!pNbr) {
			zb_buf_free(pBuf);
			return;
		}
	}

	for (i = 0; i < pCmd->linkStatus.bf.entryCount; i++) {
		if (pCmd->linkStatus.entries[i].shortAddr == g_zbInfo.nwkNib.nwkAddr) {
			pNbr->outgoingCost = pCmd->linkStatus.entries[i].incomingCost;
			break;
		}
	}

	if (i == pCmd->linkStatus.bf.entryCount
	   && pCmd->linkStatus.bf.firstFrame && pCmd->linkStatus.bf.lastFrame) {
		pNbr->outgoingCost = 0;
	}

	zb_buf_free(pBuf);
}

/*
 * The network information base (NIB) at start of day, and two NIB accessors.
 * nwkNibDefault (sdk_zb_config.h) holds the values a factory-new node starts
 * from.
 */

/*
 * Initialise the NIB. Two entirely different jobs behind one flag:
 * `coldReset', passed straight through from tl_zbNwkInit, and a cold reset is
 * exactly the factory-new case.
 *
 * Resuming (`coldReset' false) touches the NIB not at all -- it has just
 * been restored from NV and overwriting it with defaults is precisely what must
 * not happen. All that is set is the pair of state bits: no longer factory new,
 * and trust centre if this node is the coordinator. The second follows from the
 * first being false: a coordinator that is not factory new is the network's
 * trust centre, and there is nothing else to ask.
 *
 * Starting fresh copies the whole default NIB in and then clears the
 * extended PAN id, which is the one default that must not survive. Everything
 * else in `nwkNibDefault' is a sane starting value; an extended PAN id is an
 * identity, and a node that came up with the same one as every other node
 * running this firmware would be claiming a network it has not formed. Zero
 * means "none yet", and forming or joining fills it in.
 *
 * The order matters in the obvious way -- the clear has to follow the copy --
 * and the factory-new bit is set last, after the NIB it describes is actually
 * in that state.
 */
void tl_zbNwkNibInit(u8 coldReset)
{
	if (!coldReset) {
		g_zbNwkCtx.is_factory_new = 0;

		if (af_nodeDevTypeGet() == NWK_DEVICE_TYPE_COORDINATOR) {
			g_zbNwkCtx.is_tc = 1;
		}

		return;
	}

	memcpy(&g_zbInfo.nwkNib, &nwkNibDefault, sizeof(nwk_nib_t));

	memset(g_zbInfo.nwkNib.extPANId, 0, EXT_PANID_LEN);

	g_zbNwkCtx.is_factory_new = 1;
}

/*
 * Set one NIB attribute (sdk_nwk.h NIB_ATTRIBUTE_*) from `value'. Only the
 * attributes below are settable, tested one by one
 * rather than through a switch; the PAN id and network address are written
 * into the MAC PIB and the NIB's copy follows it. `len' is not consulted.
 */
void tl_zbNwkNibSet(u8 attrId, u8 len, u8 *value)
{
	if (attrId == NIB_ATTRIBUTE_EXTENDED_PANID) {
		memcpy(g_zbInfo.nwkNib.extPANId, value, 8);
	} else if (attrId == NIB_ATTRIBUTE_IS_CONCENTRATOR) {
		g_zbInfo.nwkNib.isConcentrator = *value;
	} else if (attrId == NIB_ATTRIBUTE_SYM_LINK) {
		g_zbInfo.nwkNib.symLink = *value;
	} else if (attrId == NIB_ATTRIBUTE_USE_MULTICAST) {
		g_zbInfo.nwkNib.useMulticast = *value;
	} else if (attrId == NIB_ATTRIBUTE_LEAVEREQALLOWED) {
		g_zbInfo.nwkNib.leaveReqAllowed = *value;
	} else if (attrId == NIB_ATTRIBUTE_PAN_ID) {
		memcpy(&g_zbInfo.macPib.panId, value, 2);
		g_zbInfo.nwkNib.panId = g_zbInfo.macPib.panId;
	} else if (attrId == NIB_ATTRIBUTE_NETWORK_ADDRESS) {
		memcpy(&g_zbInfo.macPib.shortAddress, value, 2);
		g_zbInfo.nwkNib.nwkAddr = g_zbInfo.macPib.shortAddress;
	} else if (attrId == NIB_ATTRIBUTE_END_DEVICE_TIMEOUT_DEFAULT) {
		g_zbInfo.nwkNib.endDevTimeoutDefault = *value;
	}
}

/*
 * How long to wait for passive acknowledgements of a relayed broadcast. With
 * a CSMA backoff exponent configured it is derived from the MAC's retry
 * budget; otherwise it is the NIB's own passiveAckTimeout.
 */
u32 getPassiveAckTimeout(void)
{
	if (!g_zbInfo.macPib.maxBe) {
		return g_zbInfo.nwkNib.passiveAckTimeout;
	}

	return g_zbInfo.macPib.frameRetryNum * ((320 << g_zbInfo.macPib.maxBe) - 320);
}

/*
 * Receiving a network report command (Zigbee specification 3.4.9), which is
 * how a device tells the network manager it has seen a PAN id conflict.
 */

/*
 * A network report command arrived: handle it, pass it on, or drop it,
 * decided entirely from the network header. `pCmd' is the parsed command,
 * not the wire payload (nwk_panid_conflict.h).
 *
 * Addressed to this node, so deal with it. Otherwise it is somebody else's
 * report passing through, and the radius decides whether it goes any further --
 * zero hops left and the buffer is freed rather than forwarded, which is the
 * only place in this function a buffer is released. Both other paths hand
 * ownership on.
 *
 * The test is against the NIB's own short address rather than a broadcast
 * check, so a report broadcast to 0xfffc is not handled here by every router
 * that hears it: it is relayed until it reaches the node it names. That is what
 * makes a conflict report converge on the one device that has to act.
 */
void tl_zbNwkReportCmdHandler(void *pBuf, nwk_hdr_t *pNwkHdr, void *pCmd)
{
	if (pNwkHdr->dstAddr == g_zbInfo.nwkNib.nwkAddr) {
		nwkReportCmdHandler(pBuf, pCmd);

		return;
	}

	if (pNwkHdr->radius) {
		nwkReportCmdSend(pBuf, pNwkHdr, pCmd, NWK_INTERNAL_NETWORK_REPORT_CMD_HANDLE);

		return;
	}

	zb_buf_free(pBuf);
}
