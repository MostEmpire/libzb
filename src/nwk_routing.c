/*
 * nwk_routing.c -- the routing table: ageing it, searching it, handing out
 * rows, and reporting the routes that fail.
 *
 * The routing table (Zigbee spec, "Routing Tables") holds one row per
 * destination this router has discovered a mesh route to: the destination,
 * the next hop, the route status (sdk_nwk.h NWK_ROUTE_STATE_*), the
 * many-to-one, route-record-required and no-route-cache flags, and a forget
 * counter that ages the row. Its size, ROUTING_TABLE_SIZE, and the table
 * itself, g_routingTab, are the application's (sdk_zb_config.h); the entry
 * layout is nwk_forward_types.h's.
 *
 * Besides the table itself this file chooses the next hop for a relayed
 * frame, including frames that carry a source route, and reports a failed
 * route back with a network status command (route maintenance).
 *
 * Interface: nwk_routing.h, nwk_routing_entry.h and nwk_routing_find.h.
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
#include "zb_info.h"
#include "nwk_hdr.h"
#include "nwk_routing.h"
#include "nwk_routing_entry.h"
#include "nwk_routing_find.h"
#include "ss_zdo_security.h"

#include "nwk_ctx.h"

/* The routing-table entry. */
#include "nwk_forward_types.h"
#include "sdk_zb_config.h"
#include "ss_info_base.h"
#include "sdk_nwk.h"
#include "nwk_neighbor.h"
#include "nwk_handles.h"
#include "zb_buffer_model.h"

/*
 * The counter saturates rather than wrapping. A route that has gone this long
 * unused is already past any threshold anyone tests, and letting it roll back to
 * zero would make it look freshly used.
 */
#define NWK_ROUTE_FORGET_CNT_MAX    255

/* Network status code: a source route failed (the SDK's nwk.h). */
#define NWK_COMMAND_STATUS_SOURCE_ROUTE_FAILURE     0x0b


/*
 * Age the routing table; second_clock.c calls this once a second.
 *
 * Every active route's forget counter goes up, and something else decides when
 * a count is high enough to drop the route. Splitting it that way is what lets
 * the ageing be this cheap: no route is examined for usefulness here, only
 * counted.
 *
 * Many-to-one routes are exempt. They point at a concentrator that advertises
 * itself on its own schedule, so ageing one out between advertisements would
 * drop the path to the collector for no reason -- the absence of traffic on it
 * says nothing.
 *
 * The table is walked twice: once to find out whether any route is active
 * at all, and again to age them. That looks wasteful and is not, because the
 * common case on a leaf router is an empty table -- the first pass is a scan of
 * one byte per entry and it skips the second pass entirely. Neither pass can
 * exit early: the count has to be complete before the decision, and the ageing
 * has to reach every entry.
 */
void nwkRoutingTabPeriodic(void)
{
	u16 i;
	u16 activeCnt = 0;

	if (!ROUTING_TABLE_SIZE) {
		return;
	}

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].status == NWK_ROUTE_STATE_ACTIVE) {
			activeCnt++;
		}
	}

	if (!activeCnt) {
		return;
	}

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].status != NWK_ROUTE_STATE_ACTIVE) {
			continue;
		}

		if (g_routingTab[i].manyToOne) {
			continue;
		}

		if (g_routingTab[i].forgetCnt == NWK_ROUTE_FORGET_CNT_MAX) {
			continue;
		}

		g_routingTab[i].forgetCnt++;
	}
}

/*
 * Empty the routing table.
 *
 * Every entry goes through nwkRoutingTabEntryClear rather than one memset over
 * the array, which costs a call per entry and is worth it: clearing an entry is
 * more than zeroing it, and having exactly one place that knows what "cleared"
 * means is what keeps this function correct when that definition changes.
 */
void nwkRoutingTabInit(void)
{
	u16 i;

	if (!ROUTING_TABLE_SIZE) {
		return;
	}

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		nwkRoutingTabEntryClear(&g_routingTab[i]);
	}
}

/*
 * Find the entry that mentions an address, in either direction. Returns it,
 * or null.
 *
 * Matching the next hop as well as the destination is what makes this
 * usable for link failure: when a neighbour goes away, every route that goes
 * through it is affected, and they are found by the same call that finds a
 * route to it.
 *
 * Three statuses count: ACTIVE, DISCOVERY_UNDERWAY and VALIDATION_UNDERWAY
 * (`status <= DISCOVERY_UNDERWAY || status == VALIDATION_UNDERWAY').
 * DISCOVERY_FAILED and INACTIVE do not.
 *
 * A retired entry is skipped even when its address matches, so a stale record
 * never shadows a live one -- the table is not compacted, and an inactive or
 * failed entry keeps its old addresses until something overwrites them.
 */
nwk_routingTabEntry_t *nwkRoutingTabEntryFind(u16 addr)
{
	u16 i;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].dstAddr != addr
		   && g_routingTab[i].nextHopAddr != addr) {
			continue;
		}

		if (g_routingTab[i].status <= NWK_ROUTE_STATE_DISCOVERY_UNDERWAY
		   || g_routingTab[i].status == NWK_ROUTE_STATE_VALIDATION_UNDERWAY) {
			return &g_routingTab[i];
		}
	}

	return 0;
}

/*
 * Should this device relay a frame it has just heard? Returns
 * NWK_STATUS_SUCCESS (0) to accept it or NWK_STATUS_INVALID_PARAMETER (0xc1)
 * to refuse; the one caller only compares the result against zero.
 *
 * Four answers, and the order they are asked in is the order they can be
 * decided:
 *
 *   a frame this device sent is one that has come back round. Nothing good
 *   follows from relaying it, so it is refused before anything else is looked
 *   at.
 *
 *   a frame addressed to this device is not relayed either, but that is a
 *   different thing and it is accepted here rather than refused: the caller goes
 *   on to deliver it.
 *
 *   a frame with no source route is accepted, because ordinary routing
 *   decides its next hop and that decision is not made here.
 *
 *   and a frame that does carry a source route is accepted only if this device
 *   is the relay the route currently names. A source route is an explicit list
 *   of hops with an index into it, and every device that hears the frame checks
 *   the same index; exactly one of them finds itself there.
 *
 * The relay entry is two bytes read one at a time out of a list this device does
 * not own -- the list points into the received frame, where nothing is aligned.
 *
 */
u8 nwkSourceRoutePacketRelayFilter(nwk_hdr_t *pNwkHdr)
{
	u8 *pRelay;
	u32 relayOff;
	u8  status = NWK_STATUS_INVALID_PARAMETER;

	if (pNwkHdr->srcAddr != g_zbInfo.nwkNib.nwkAddr) {
		status = NWK_STATUS_SUCCESS;

		if (pNwkHdr->dstAddr != g_zbInfo.nwkNib.nwkAddr
		   && pNwkHdr->srcRouteSubframe.relayCnt) {
			pRelay = pNwkHdr->srcRouteSubframe.relayList;
			relayOff = pNwkHdr->srcRouteSubframe.relayIdx * 2;

			if ((u16)(pRelay[relayOff] + (pRelay[relayOff + 1] << 8))
			   != g_zbInfo.nwkNib.nwkAddr) {
				status = NWK_STATUS_INVALID_PARAMETER;
			}
		}
	}

	return status;
}

/*
 * The routing table row that gives a frame its next hop, or null.
 *
 * Three things have to hold, and each is a different kind of "no route". The
 * destination has to be in the table at all. The row has to carry a next hop
 * rather than the unknown marker, which is what a row looks like between being
 * created and being answered. And the route has to be in a state a frame can be
 * sent on.
 *
 * Two states qualify and they are not the same. Active is the ordinary case.
 * Validation underway is a route that already has a usable next hop and has
 * had a route record asked for on it; a frame may go out on it, and doing so is
 * what settles it -- which is why the row is promoted to active here rather than
 * left as it was. Discovery underway, discovery failed and inactive are all
 * refused: the first two have no next hop worth the name and the third has been
 * retired.
 */
nwk_routingTabEntry_t *nwkRoutingTabGetNextHop(nwk_hdr_t *pNwkHdr)
{
	u32 dstAddr = pNwkHdr->dstAddr;
	u16 i;
	nwk_routingTabEntry_t *pEntry = 0;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].dstAddr == dstAddr) {
			pEntry = &g_routingTab[i];
			break;
		}
	}

	if (pEntry && pEntry->nextHopAddr != NWK_ADDR_UNKNOWN) {
		if (pEntry->status == NWK_ROUTE_STATE_VALIDATION_UNDERWAY
		   || likely(pEntry->status == NWK_ROUTE_STATE_ACTIVE)) {
			pEntry->status = NWK_ROUTE_STATE_ACTIVE;

			return pEntry;
		}
	}

	return 0;
}


/*
 * The next hop for a frame that is following a source route, or
 * NWK_ADDR_UNKNOWN when the frame is not.
 *
 * A source route is a list of relays and an index into it, written by whoever
 * sent the frame. The frame walks that list backwards: the index is
 * stepped down and the relay it now names is where the frame goes next. That is the
 * whole of the ordinary case, and it is why the header is modified here rather
 * than only read -- the index in the frame is the state of the walk.
 *
 * Two things stop it before that. A frame whose source is this device has
 * nowhere to reply to, and a frame with no source route has nothing to
 * retrace; both answer with the unknown address, which is what tells the caller
 * to route the reply the ordinary way.
 *
 * Two things end it early instead, and both mean the frame is one hop from
 * its destination. An index
 * of zero is the end of the list, so the destination is the next hop. And a
 * destination that is this device's own end-device child is reachable
 * directly whatever the list says -- the list was built by a device that could
 * not see the last hop, because a sleeping child is not on anybody's route.
 *
 * Every path that produces a real next hop first clears the source-route
 * requirement for the frame's originator (nwkSrcRouteRequiredClear): a frame
 * from it has just arrived with a source route, so the flag that would have
 * asked it for a route record has done its job.
 */
u16 nwkSrcRouteReplayNextHop(nwk_hdr_t *pNwkHdr)
{
	tl_zb_normal_neighbor_entry_t *pEntry;
	u8 *pRelayList;
	u32 relayOff;
	u16 nextHop;

	if (pNwkHdr->srcAddr == g_zbInfo.nwkNib.nwkAddr
	   || !pNwkHdr->frameControl.srcRoute) {
		return NWK_ADDR_UNKNOWN;
	}

	if (pNwkHdr->srcRouteSubframe.relayIdx) {
		pEntry = nwk_neTblGetByShortAddr(pNwkHdr->dstAddr);

		if (pEntry && pEntry->deviceType == NWK_DEVICE_TYPE_ED
		   && pEntry->relationship == NEIGHBOR_IS_CHILD) {
			nextHop = pNwkHdr->dstAddr;
		} else {
			pNwkHdr->srcRouteSubframe.relayIdx--;

			pRelayList = pNwkHdr->srcRouteSubframe.relayList;
			relayOff = pNwkHdr->srcRouteSubframe.relayIdx * 2;

			nextHop = (u16)(pRelayList[relayOff]
			                + (pRelayList[relayOff + 1] << 8));
		}
	} else {
		nextHop = pNwkHdr->dstAddr;
	}

	nwkSrcRouteRequiredClear(pNwkHdr->srcAddr);

	return nextHop;
}

/*
 * Tell the originator of a frame that the route it used has failed.
 *
 * A network status command names the address that could not be reached and why,
 * and it goes back to whoever sent the frame -- which is why the destination is
 * a parameter rather than anything in the header this builds.
 *
 * The radius is twice the maximum depth, because the reply has to climb the
 * tree to the root and back down in the worst case, and the sender has no route
 * of its own to bound it with.
 *
 * The frame carries this device's extended address and not the destination's.
 * A route failure is news about the sender, and the receiver may have to reach
 * it again by a path that does not depend on the short address that just
 * stopped working.
 *
 * Security is asked for only when the network is running secured -- a non-zero
 * security level with all-fresh set -- and even then only if a key is actually
 * preconfigured, which is the same test nwkLeaveReqSend makes for the same
 * reason: asking for security with no key drops the frame in the encrypt step,
 * and a route failure that never arrives is worse than one sent in the clear.
 *
 * The status code is one byte (the SDK's nwk_statusCode_t enum under
 * -fshort-enums). The command goes out with
 * NWK_INTERNAL_NETWORK_STATUS_CMD_HANDLE.
 */
void nwkRouteRepair(void *pBuf, u16 dstAddr, u16 failedAddr, u8 statusCode)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	cmd.cmdId = NWK_CMD_NETWORK_STATUS;
	cmd.nwkStatus.statusCode = statusCode;
	cmd.nwkStatus.dstAddr = failedAddr;

	nwk_cmdFrameCtrlSet(&nwkHdr, nwk_cmdSecurity());
	NWK_CMD_HDR_FILL(&nwkHdr, dstAddr, g_zbInfo.nwkNib.nwkAddr,
	                 g_zbInfo.nwkNib.maxDepth * 2);

	tl_zbNwkSendNwkStatusCmd(pBuf, &nwkHdr, &cmd,
	                         NWK_INTERNAL_NETWORK_STATUS_CMD_HANDLE);
}


/*
 * A frame this device was relaying was not acknowledged. Work out what kind of
 * failure that is and report it.
 *
 * Three kinds, and each is reported to a different device with a different
 * reason:
 *
 *   a source-routed frame failed on a route somebody else chose. The
 *   originator is the only one who can fix that, so it is told, and it is told
 *   that the source route failed rather than that a link did.
 *
 *   a many-to-one route failed. That route points at a concentrator, and the
 *   concentrator is the one that needs to know -- so the report goes to the
 *   *destination* rather than to the sender, which is the reverse of every other
 *   case here. The pair that identifies the failure is also recorded in the
 *   network context on the way past.
 *
 *   anything else is an ordinary link failure on a route this device chose,
 *   reported back to whoever handed it the frame.
 *
 * In the last two cases the route is first marked inactive -- not deleted. An
 * inactive row still remembers the destination and can be revived by a
 * rediscovery without costing a table slot in the meantime. A frame with a
 * source route is reported without looking at the table, because a source
 * route is not a row in this table at all: the hops came in the frame. A
 * frame with no active route to its destination is not reported.
 *
 * All three reports go out through one buffer allocation and one call to
 * nwkRouteRepair; without a free buffer nothing is reported.
 */
void nwkRouteMaintenance(nwk_hdr_t *pNwkHdr, u16 failedNextHop)
{
	nwk_routingTabEntry_t *pEntry;
	void *pBuf;
	u16 i;
	u16 replyTo;
	u16 failedAddr;
	u32 dstAddr;
	u8  statusCode;

	if (pNwkHdr->frameControl.srcRoute) {
		replyTo = pNwkHdr->srcAddr;
		failedAddr = pNwkHdr->dstAddr;
		statusCode = NWK_COMMAND_STATUS_SOURCE_ROUTE_FAILURE;
	} else {
		dstAddr = pNwkHdr->dstAddr;

		pEntry = 0;

		for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
			if (g_routingTab[i].status == NWK_ROUTE_STATE_ACTIVE
			   && g_routingTab[i].dstAddr == dstAddr) {
				pEntry = &g_routingTab[i];

				break;
			}
		}

		if (!pEntry) {
			return;
		}

		pEntry->status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;

		if (pEntry->manyToOne) {
			replyTo = pNwkHdr->dstAddr;
			failedAddr = pNwkHdr->srcAddr;
			statusCode = NWK_COMMAND_STATUS_MANY_TO_ONE_ROUTE_FAILURE;

			g_zbNwkCtx.manyToOneRepair.senderAddr = failedAddr;
			g_zbNwkCtx.manyToOneRepair.lastSendFailAddr = failedNextHop;
		} else {
			replyTo = pNwkHdr->srcAddr;
			failedAddr = pNwkHdr->dstAddr;
			statusCode = NWK_COMMAND_STATUS_NONE_TREE_LINK_FAILURE;
		}
	}

	pBuf = zb_buf_allocate();

	if (pBuf) {
		nwkRouteRepair(pBuf, replyTo, failedAddr, statusCode);
	}
}

/*
 * Get a routing table row for a destination that does not have one yet.
 *
 * The table is fixed size and this never fails while it has any rows at all, so
 * the question is not whether to give one out but which one to take. Three
 * sources are tried in order, cheapest and least destructive first.
 *
 * A row nobody is using. A row whose discovery failed, or one that has been
 * marked inactive by a route failure, is holding a destination nothing can reach
 * -- taking it costs nothing.
 *
 * A row whose destination is a good neighbour. If the destination of an
 * existing route is in the neighbour table with a non-zero outgoing cost below
 * the send threshold, that device is reachable in one hop and the routing row is
 * redundant: the frame would go straight there whatever the row says. A
 * zero outgoing cost is not the same as a cheap one -- it means the cost is not
 * known yet, and a row is not evicted on the strength of a link nobody has
 * measured.
 *
 * The least recently used row. Failing both, the row with the highest forget
 * counter goes, which is the one nwkRoutingTabPeriodic has been counting up
 * longest without traffic. Note this walks the whole table rather than stopping
 * at the first row over some threshold: the point is to take the *worst* row,
 * and a first-fit would take a merely-old one while a dead one sat further down.
 *
 * Whichever row it is, it goes through nwkRoutingTabEntryClear before being
 * handed back -- the previous route is fully forgotten and not merely
 * overwritten, which matters because the caller sets only the destination and
 * the status and every other field would otherwise be inherited from a route to
 * somewhere else.
 *
 * The row comes back in discovery underway, not active. It names the
 * destination and has no next hop yet, and that is exactly the state a route
 * request has to be sent from.
 */
nwk_routingTabEntry_t *nwkRoutingTabEntryCreate(u16 dstAddr)
{
	tl_zb_normal_neighbor_entry_t *pNbrEntry;
	nwk_routingTabEntry_t *pEntry;
	u16 i;
	u16 lruIdx;

	if (!ROUTING_TABLE_SIZE) {
		return 0;
	}

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		pEntry = &g_routingTab[i];

		if (pEntry->status == NWK_ROUTE_STATE_DISCOVERY_FAILED
		   || pEntry->status == NWK_ROUTE_STATE_DISCOVERY_INACTIVE) {

			nwkRoutingTabEntryClear(pEntry);

			pEntry->dstAddr = dstAddr;
			pEntry->status = NWK_ROUTE_STATE_DISCOVERY_UNDERWAY;

			return pEntry;
		}
	}

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		pNbrEntry = nwk_neTblGetByShortAddr(g_routingTab[i].dstAddr);

		if (pNbrEntry && pNbrEntry->outgoingCost
		   && pNbrEntry->outgoingCost < NWK_NEIGHBOR_SEND_OUTGOING_THRESHOLD) {
			pEntry = &g_routingTab[i];

			nwkRoutingTabEntryClear(pEntry);

			pEntry->dstAddr = dstAddr;
			pEntry->status = NWK_ROUTE_STATE_DISCOVERY_UNDERWAY;

			return pEntry;
		}
	}

	lruIdx = 0;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].forgetCnt > g_routingTab[lruIdx].forgetCnt) {
			lruIdx = i;
		}
	}

	pEntry = &g_routingTab[lruIdx];

	nwkRoutingTabEntryClear(pEntry);

	pEntry->dstAddr = dstAddr;
	pEntry->status = NWK_ROUTE_STATE_DISCOVERY_UNDERWAY;

	return pEntry;
}

/* How many routes are active. */
u16 nwkRoutingTabActiveNumGet(void)
{
	u16 i;
	u16 cnt = 0;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].status == NWK_ROUTE_STATE_ACTIVE) {
			cnt++;
		}
	}

	return cnt;
}

/* The first active route whose next hop is `shortAddr', or none. */
nwk_routingTabEntry_t *nwkRoutingTabEntryNextHopActiveGet(u16 shortAddr)
{
	u16 i;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].status == NWK_ROUTE_STATE_ACTIVE
		   && g_routingTab[i].nextHopAddr == shortAddr) {
			return &g_routingTab[i];
		}
	}

	return 0;
}

/* Empty the routing table (the same as nwkRoutingTabInit). */
void nwkRoutingTabRst(void)
{
	nwkRoutingTabInit();
}

/*
 * Reset one routing table entry to its empty state.
 *
 * The whole entry is zeroed -- the route flags (no route cache, many-to-one,
 * route record required, group id, transmit failures), the residual cost and
 * the forget count with it -- and then both addresses go to 0xfffe and the
 * status to NWK_ROUTE_STATE_DISCOVERY_INACTIVE (3, INACTIVE in the routing
 * table's status enumeration: 0 ACTIVE, 1 DISCOVERY_UNDERWAY,
 * 2 DISCOVERY_FAILED, 3 INACTIVE).
 *
 * The addresses go to 0xfffe rather than zero, the same distinction
 * nwkRouteDiscTabEntryRst makes: zero is the coordinator's short address, so an
 * all-zero entry would claim a route to a real device through a real device.
 * 0xfffe is the "unknown address" marker and cannot be mistaken for one.
 *
 * The argument is untyped so that nwk_routing_entry.h can declare this
 * without the routing table's types.
 */
void nwkRoutingTabEntryClear(void *pEntry)
{
	nwk_routingTabEntry_t *e = pEntry;

	memset(e, 0, sizeof(nwk_routingTabEntry_t));

	e->dstAddr = NWK_ADDR_UNKNOWN;
	e->nextHopAddr = NWK_ADDR_UNKNOWN;
	e->status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;
}

/*
 * The active route to a destination, or nothing.
 *
 * Both the status and the address have to match. Entries that are
 * mid-discovery or failed keep their destination address, so matching the
 * address alone would find a route that exists as a table entry but not as a
 * path.
 *
 * Only ACTIVE counts. DISCOVERY_UNDERWAY means a request is out and no reply
 * has come back; DISCOVERY_FAILED and INACTIVE mean there is no path at all.
 * A caller that got one of those back would send a frame into a route that
 * cannot carry it.
 */
nwk_routingTabEntry_t *nwkRoutingTabEntryDstActiveGet(u16 dstAddr)
{
	u16 i;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].status == NWK_ROUTE_STATE_ACTIVE &&
		   g_routingTab[i].dstAddr == dstAddr) {
			return &g_routingTab[i];
		}
	}

	return 0;
}

/*
 * The entry for a destination, whatever state it is in.
 *
 * The companion to nwkRoutingTabEntryDstActiveGet above, and the difference is
 * the whole point of having both: this one returns entries that are
 * mid-discovery or failed as well as active ones. A caller that wants somewhere
 * to *send* uses the active form; a caller that wants to know whether the table
 * already has a row for this destination -- before adding another -- uses this
 * one.
 */
nwk_routingTabEntry_t *nwkRoutingTabEntryDstFind(u16 dstAddr)
{
	u16 i;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].dstAddr == dstAddr) {
			return &g_routingTab[i];
		}
	}

	return 0;
}

/*
 * Forget every route that involved this address.
 *
 * Both ends are tested, and that is the point. A destination match retires the
 * route to a device that has gone; a next hop match retires every route
 * that went *through* it, which is the larger set and the one that matters when
 * a neighbour is lost. Leaving those behind would keep handing frames to a
 * device that is no longer listening, and nothing else in the table would
 * notice -- the entries look perfectly valid, they simply point at a hop that
 * is gone.
 *
 * The loop does not stop at the first match. There is no uniqueness anywhere in
 * this table: several destinations can share a next hop, and after a rejoin the
 * same address can appear as both.
 */
void nwkRoutingTabEntryDstDel(u16 addr)
{
	u16 i;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		if (g_routingTab[i].dstAddr == addr ||
		   g_routingTab[i].nextHopAddr == addr) {
			nwkRoutingTabEntryClear(&g_routingTab[i]);
		}
	}
}

/*
 * Stop asking a destination for route records: clear routeRecordRequired
 * in its routing table entry.
 *
 * The first matching entry wins and the function returns -- unlike
 * nwkRoutingTabEntryDstDel above, which visits them all. The difference is
 * deliberate: that one is retiring routes and has to catch every entry the
 * address appears in, this one is turning off a request flag and only the route
 * actually in use matters.
 *
 * An entry with `noRouteCache' set is left alone. That bit says the destination
 * asked not to be cached, so the route records it sends are the only way this
 * node can reach it -- clearing the request would lose the path on the next
 * many-to-one refresh.
 */
void nwkSrcRouteRequiredClear(u16 dstAddr)
{
	u16 i;
	nwk_routingTabEntry_t *pEntry = 0;

	for (i = 0; i < ROUTING_TABLE_SIZE; i++) {
		u16 d = g_routingTab[i].dstAddr;

		if (dstAddr == d) {
			pEntry = &g_routingTab[i];
			break;
		}
	}

	if (!pEntry) {
		return;
	}

	if (!pEntry->noRouteCache) {
		pEntry->routeRecordRequired = 0;
	}
}
