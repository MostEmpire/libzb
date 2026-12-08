/*
 * nwk_route_disc.c -- route discovery: the discovery table, the route
 * request, route reply and route record commands, many-to-one discovery, and
 * the frames that wait for a route.
 *
 * A router that has a frame for a destination with no route broadcasts a
 * route request (Zigbee spec 3.4.1); every router relays it, accumulating
 * the path cost, and the destination -- or its parent, for an end device --
 * answers with a route reply (3.4.2) that travels back hop by hop, setting
 * up the routing table rows as it goes. The route discovery table tracks each
 * discovery in progress: who started it, its request id, the neighbour it
 * came from, the costs so far, a retry timer and a cached copy of the request
 * for rebroadcasts.
 *
 * A concentrator instead broadcasts a many-to-one route request periodically
 * so that every router learns a route back to it; routers then send it route
 * record commands (3.4.5) listing the relays a frame took, from which it can
 * source-route its replies.
 *
 * Frames parked in nwk_pend.c's table while a discovery runs are sent or
 * failed here when it ends.
 *
 * Interface: nwk_route_disc.h.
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
 * Opt out of one shared declaration this unit makes for itself (see
 * nwkTxDataPendTabEntryRtDiscFind below); must precede every #include.
 */
#define NWK_PEND_RTDISCFIND_OWN_DECL
#include "fw.h"
#include "zb_storage.h"       /* g_zero_addr, g_invalid_addr */
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_aps_group.h"
#include "sdk_drv_hw.h"
#include "sdk_ev.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "aps_tx.h"
#include "nwk_frame.h"
#include "nwk_pending.h"
#include "nwk_discovery.h"
#include "zb_info.h"
#include "nwk_addr_map.h"
#include "nwk_brc.h"
#include "nwk_data.h"
#include "nwk_forward.h"
#include "nwk_hdr.h"
#include "sdk_nwk.h"
/*
 * This unit keeps its own declaration of nwkTxDataPendTabEntryRtDiscFind, so
 * nwk_pend.h skips that one prototype here.
 */
#include "nwk_pend.h"
#include "nwk_route_disc.h"
#include "nwk_routing.h"
#include "nwk_routing_find.h"
#include "ss_zdo_security.h"
#include "zb_api_fns.h"
#include "sdk_zb_config.h"
#include "ss_info_base.h"
#include "nwk_neighbor.h"
#include "nwk_nlme_types.h"
#include "zb_buffer_model.h"
#include "nwk_cmd.h"
#include "nwk_handles.h"
#include "nwk_forward_types.h"
#include "mac_data_primitives.h"
#include "nwk_ctx.h"
#include "sys_diags.h"

/* The route discovery table: ten 22-byte entries. */
#define NWK_ROUTE_DISC_ENTRIES          10
#define NWK_ROUTE_DISC_ENTRY_SIZE       22

/*
 * Route discovery address modes (the SDK's nwk.h). Mode 0 asks for no
 * destination at all -- a many-to-one discovery, where the route being built
 * leads to the asker rather than away from it.
 */
#define NWK_ADDR_MODE_NO_DEST           0
#define NWK_ADDR_MODE_MULTICAST     1
#define NWK_ADDR_MODE_UNICAST       2

/*
 * How much of the original buffer nwkRouteDiscCachePacketCopy carries over:
 * the whole payload slot plus the header's id, handle and rssi, stopping one
 * byte short of the flag byte. The flags belong to the new buffer -- copying
 * them would give the copy the original's `used' bit, which zb_buf_allocate
 * has already set correctly.
 */
#define NWK_BUF_CACHE_COPY_SIZE     195

/*
 * The parsed route request (the command's rreq member, nwkCmd_routeReq_t:
 * the destination extended address, the option byte, the request id, the
 * destination and the path cost), thirteen bytes, cached after the header so
 * that the request can be sent again unchanged.
 */
#define NWK_ROUTE_DISC_CACHE_REQ_SIZE   13
#define NWK_ROUTE_REQ_CACHED_PAYLOAD_LEN    13

/* The handle a cached route request carries, so its confirm is recognisable. */
#define NWK_ROUTE_DISC_CACHE_HANDLE     202

/*
 * The line number nwkRouteDiscTabEntryClear reports with its exception: the
 * SDK's ZB_EXCEPTION_POST passes __LINE__, and 67 is the line of that call in
 * Telink's own nwk_route_disc.c.
 */
#define NWK_ROUTE_DISC_CLEAR_SRC_LINE   67

/*
 * A route discovery holds for ten periodic ticks -- ten seconds, the spec's
 * nwkcRouteDiscoveryTime -- and starts out with no residual cost known. When
 * a reply changes a multicast route, the expiry of this device's own
 * discovery is cut to one tick.
 */
#define NWK_ROUTE_DISCOVERY_EXPIRY      10
#define NWK_ROUTE_COST_UNKNOWN          0xff
#define NWK_LOCAL_REPLY_EXPIRY  1

/* Command ids (the SDK's nwk.h). */
#define NWK_CMD_ROUTE_REQ                       0x01
#define NWK_CMD_ROUTE_REPLY             0x02
#define NWK_CMD_ROUTE_RECORD            0x05

/*
 * A route request is six bytes on the wire, or fourteen when it carries the
 * destination extended address as well. A route reply is eight bytes, plus
 * eight for each extended address its option byte says is present.
 */
#define NWK_ROUTE_REQ_CMD_LEN               6
#define NWK_ROUTE_REQ_CMD_LEN_WITH_IEEE     14
#define NWK_ROUTE_REPLY_CMD_LEN         8

/*
 * nwkcRREQRetryInterval, in milliseconds -- returned from the retry timer
 * callback to set the next retry. The retry allowances, NWKC_RREQ_RETRIES
 * and NWKC_INITIAL_RREQ_RETRIES (for the first burst), are configuration
 * bytes (sdk_zb_config.h).
 */
#define NWKC_RREQ_RETRY_INTERVAL                254

/* Network status codes (the SDK's nwk.h). */
#define NWK_COMMAND_STATUS_NO_ROUTING_CAPACITY          0x04
#define NWK_COMMAND_STATUS_VALIDATE_ROUTE       0x0a

/*
 * The many-to-one field of a route request is not a flag but a two-bit code:
 * 1 says the concentrator keeps a route record table, 2 says it does not and
 * the routers must not send it records.
 */
#define NWK_MANY_TO_ONE_WITH_ROUTE_RECORD       1
#define NWK_MANY_TO_ONE_NO_ROUTE_RECORD         2

/*
 * Timer callback answers (the SDK's ev_timer.h): -1 cancels the timer; any
 * other value is the next period in milliseconds, 0 keeping the current one.
 */
#define EV_TIMER_CANCEL                 (-1)
#define EV_TIMER_REARM                  0

/*
 * The route discovery table, ten 22-byte entries, its count, the next
 * request id and the concentrator timer. The table starts zero-filled;
 * nwkRouteDiscTabInit installs the unknown-address markers. Array alignment
 * does not change the packed entry stride.
 *
 * The table is defined under a second C name that carries the assembler name
 * g_routeDiscTab, so that the functions below address it through the
 * header's extern (one literal-pool word per access) rather than through a
 * section anchor. It is the same object, section and symbol.
 */
nwk_routeDiscEntry_t g_routeDiscTab_object[10] __asm__("g_routeDiscTab") __attribute__((aligned(4)));
u8 g_routeDiscTabCnt;
u8 g_routeReqId;
ev_timer_event_t *concentratorDiscoveryTimer;

/*
 * This unit sees the table 4-aligned. Under -fpack-struct every struct has
 * alignment 1, so without the promise a u16 field could only be read as two
 * bytes; with it dstAddr is read with one halfword load.
 */
extern nwk_routeDiscEntry_t g_routeDiscTab[] __attribute__((aligned(4)));   /* this unit sees it 4-aligned */
extern ss_info_base_t ss_ib __attribute__((aligned(4)));   /* this unit sees it 4-aligned */

/*
 * Reset one route discovery entry (nwk_routeDiscEntry_t, nwk_discovery.h,
 * the SDK's layout) to its empty state.
 *
 * Zero the whole 22-byte entry, then put three address fields back to 0xfffe.
 * That value is the Zigbee "unknown address", and the distinction matters: an
 * all-zero entry would claim these three are the coordinator, which is a real
 * address. Zero is not a safe empty marker for an address field. The argument
 * is untyped; callers pass the entry.
 */
void nwkRouteDiscTabEntryRst(void *pEntry)
{
	nwk_routeDiscEntry_t *e = pEntry;

	memset(e, 0, NWK_ROUTE_DISC_ENTRY_SIZE);

	e->dstAddr = NWK_ADDR_UNKNOWN;
	e->senderAddr = NWK_ADDR_UNKNOWN;
	e->srcAddr = NWK_ADDR_UNKNOWN;
}

/*
 * Is this route request asking for somewhere this node can answer for?
 * Returns 1 if it is, 0 if not.
 *
 * Two ways to say yes: the destination is this node, or it is one of this
 * node's end-device children. The second is the whole point of the
 * function. A sleeping child cannot hear a route request, let alone answer one,
 * so its parent answers on its behalf -- which is what makes a route to a
 * sleeping device discoverable at all.
 *
 * Routers and siblings are not covered, even though they are in the same
 * neighbour table: they are awake and can answer for themselves, and a parent
 * claiming a route to a router it merely knows would advertise a hop it has no
 * authority over.
 */
u8 nwkRouteReqDstChk(u16 dstAddr)
{
	tl_zb_normal_neighbor_entry_t *pEntry;

	if (g_zbInfo.nwkNib.nwkAddr == dstAddr) {
		return 1;
	}

	pEntry = nwk_neTblGetByShortAddr(dstAddr);

	if (!pEntry) {
		return 0;
	}

	return (pEntry->deviceType == NWK_DEVICE_TYPE_ED &&
	        pEntry->relationship == NEIGHBOR_IS_CHILD);
}

/*
 * Put the whole route discovery table into its empty state at start of day.
 *
 * Ten entries, each reset individually rather than by one memset over the
 * table, because an empty entry is not all zeroes -- nwkRouteDiscTabEntryRst
 * writes 0xfffe into three address fields, and a bulk clear would leave them
 * claiming the coordinator. Ten calls is the price of that distinction.
 *
 * The address passed is that of the entry's first member, which is the
 * entry's own address.
 */
void nwkRouteDiscTabInit(void)
{
	u32 i;

	for (i = 0; i < NWK_ROUTE_DISC_ENTRIES; i++) {
		nwkRouteDiscTabEntryRst(&g_routeDiscTab[i].buf);
	}
}

/*
 * Find the live discovery already running for this destination. Returns it,
 * or null.
 *
 * Both halves of the test matter: the destination first, then whether the
 * entry is in use. A stale entry keeps its old dstAddr -- the reset only rewrites
 * srcAddr, senderAddr and dstAddr to 0xfffe, and a *finished* entry is marked
 * unused without being rewritten -- so matching on the address alone would
 * hand back a discovery that has already ended.
 *
 * Returning the entry rather than a flag is what the callers need: a second
 * route request for a destination already being discovered joins the existing
 * entry instead of starting another.
 */
nwk_routeDiscEntry_t *nwkRouteDiscEntryDstFind(u16 dstAddr)
{
	u32 i;

	for (i = 0; i < NWK_ROUTE_DISC_ENTRIES; i++) {
		if (g_routeDiscTab[i].dstAddr == dstAddr && g_routeDiscTab[i].used) {
			return &g_routeDiscTab[i];
		}
	}

	return 0;
}

/*
 * A frame is ready to go and there is no route for it. Ask for one.
 *
 * The request is built on the stack and handed straight to nwkRouteDiscStart,
 * which is why nothing here is stored: the discovery either starts or it does
 * not, and the frame that prompted it waits in the pending queue either way.
 *
 * `noRouteCache' is set unconditionally. This node is asking on its own
 * behalf, so it wants the reply to reach it rather than being answered out of
 * some intermediate router's cache with a route that does not start here.
 *
 * The address mode follows the frame's multicast flag, which is the one thing
 * that cannot be assumed: a multicast destination is a group id and the
 * discovery has to be told so, or it would look for a device with that short
 * address.
 *
 * The request is cleared first, as the SDK's TL_SETSTRUCTCONTENT does with
 * every request it builds on the stack, although every field is then set.
 *
 * Returns the discovery status (nwkRouteDiscStart), which nwk_fwdPacket
 * reads.
 */
u8 nwkTxDataRouteDiscStart(nwk_hdr_t *pNwkHdr)
{
	nlme_routeDisc_req_t req;

	/* Cleared first, as TL_SETSTRUCTCONTENT does; see above. */
	memset(&req, 0, sizeof(req));
	req.dstAddrMode = pNwkHdr->frameControl.multicastFlg ? NWK_ADDR_MODE_MULTICAST
	                                                     : NWK_ADDR_MODE_UNICAST;
	req.dstAddr = pNwkHdr->dstAddr;
	req.radius = pNwkHdr->radius;
	req.noRouteCache = 1;

	return nwkRouteDiscStart(&req);
}

/*
 * Find the discovery this route request belongs to. Returns it, or null.
 *
 * A route request is identified by who started it and the id that originator
 * stamped on it, not by where it is going: the same destination can be under
 * discovery by two different nodes at once, and the same originator can retry
 * with a fresh id. Matching on both is what makes a rebroadcast recognisable as
 * a duplicate rather than a new discovery.
 *
 * The `used' test comes last, as in nwkRouteDiscEntryDstFind: a finished entry
 * keeps its old srcAddr and id, so the pair alone would match a discovery that
 * has already ended.
 */
nwk_routeDiscEntry_t *nwkRouteDiscEntryFind(u16 srcAddr, u8 routeReqId)
{
	u32 i;

	for (i = 0; i < NWK_ROUTE_DISC_ENTRIES; i++) {
		if (g_routeDiscTab[i].srcAddr == srcAddr &&
		   g_routeDiscTab[i].routeReqId == routeReqId &&
		   g_routeDiscTab[i].used) {
			return &g_routeDiscTab[i];
		}
	}

	return 0;
}


/*
 * Put a route request aside so that it can be sent again: a copy of the
 * frame buffer with the parsed header and request laid over its front.
 * Returns the copy, or null when no buffer is free.
 *
 * A copy is taken rather than the original held, because the original belongs
 * to whoever is transmitting and will be freed as soon as this call returns.
 *
 * The three copies overlap on purpose and the order matters. The whole original
 * goes down first, then the parsed header and the request parameters are laid
 * over the *front* of the payload slot -- which is free space: tl_bufInitalloc
 * places a payload of length L at 192 - (L + 8) rounded down, so anything short
 * enough to be worth caching starts well past the forty-five bytes used here.
 * Writing the bookkeeping into that gap is what lets one buffer hold both the
 * frame and everything needed to send it again.
 *
 * A null return is not an error to report: it means the pool is empty, and a
 * frame that cannot be cached is simply dropped while the discovery runs.
 */
void *nwkRouteDiscCachePacketCopy(void *pSrcBuf, nwk_hdr_t *pNwkHdr,
                                  u8 *pDataReq)
{
	zb_buf_t *pBuf = zb_buf_allocate();

	if (pBuf) {
		memcpy(pBuf, pSrcBuf, NWK_BUF_CACHE_COPY_SIZE);
		memcpy(pBuf, pNwkHdr, sizeof(nwk_hdr_t));
		memcpy(pBuf->buf + sizeof(nwk_hdr_t), pDataReq,
		       NWK_ROUTE_DISC_CACHE_REQ_SIZE);

		pBuf->hdr.handle = NWK_ROUTE_DISC_CACHE_HANDLE;
	}

	return pBuf;
}

/*
 * Find this node's own many-to-one discovery, if one is running. Returns it,
 * or null.
 *
 * Two tests and both are about ownership rather than about the route. The
 * destination is 0xfffc, the all-routers broadcast, which is what marks an
 * entry as a many-to-one discovery rather than an ordinary one; and the source
 * is this node's own short address, which is what marks it as *ours*. A
 * concentrator elsewhere in the network floods the same destination, and its
 * entry sits in this table too -- matching on the destination alone would find
 * that one and let this node think its own discovery was already under way.
 *
 * The address is read from the NIB each time rather than cached, because a
 * device that has just rejoined has a different one and the entry it created
 * before the rejoin is no longer its own.
 */
nwk_routeDiscEntry_t *nwkManyToOneRouteDiscEntryInitFind(void)
{
	u32 i;

	for (i = 0; i < NWK_ROUTE_DISC_ENTRIES; i++) {
		if (g_routeDiscTab[i].dstAddr == NWK_BROADCAST_ROUTER_COORDINATOR &&
		   g_routeDiscTab[i].srcAddr == g_zbInfo.nwkNib.nwkAddr) {
			return &g_routeDiscTab[i];
		}
	}

	return 0;
}

/*
 * Retire a route discovery.
 *
 * The retry timer is cancelled before anything else, because it is the one
 * thing that could still run: everything below merely rewrites memory the timer
 * would have read. Cancelling through the address of the handle rather than its
 * value is what lets ev_timer_taskCancel clear it as well.
 *
 * A discovery that still holds a buffer when it is cleared has leaked one --
 * the buffer should have been handed on or freed when the discovery
 * finished -- so an exception is posted (event 52,
 * SYS_EXCEPTTION_ZB_NWK_ROUTE_TABLE) and the clear goes ahead anyway: the
 * slot has to be freed either way, and a stuck entry would stop every later
 * discovery.
 *
 * The count is decremented here rather than in nwkRouteDiscTabEntryRst, which
 * is also called at start of day when there is no count to adjust -- the same
 * split as nwkBrcTransTabEntryClear in nwk_brc.c. A null or unused entry is
 * left alone.
 */
void nwkRouteDiscTabEntryClear(nwk_routeDiscEntry_t *pEntry)
{
	if (!pEntry || !pEntry->used) {
		return;
	}

	if (pEntry->retryTimer) {
		ev_timer_taskCancel(&pEntry->retryTimer);
	}

	if (pEntry->buf) {
		sys_exceptionPost(NWK_ROUTE_DISC_CLEAR_SRC_LINE,
		                  SYS_EXCEPTTION_ZB_NWK_ROUTE_TABLE);
	}

	nwkRouteDiscTabEntryRst(pEntry);

	g_routeDiscTabCnt--;
}

/*
 * Start tracking a route discovery: fill in the first free entry, with no
 * cached request, no retry timer, an unknown residual cost and the full
 * expiry. Returns the entry, or null when the table is full.
 */
nwk_routeDiscEntry_t *nwkRouteDiscEntryCreate(u16 srcAddr, u16 dstAddr, u16 senderAddr,
                                              u8 forwardCost, u8 lastCost, u8 routeReqId)
{
	nwk_routeDiscEntry_t *pEntry;
	u8 i;

	for (i = 0; i < NWK_ROUTE_DISC_ENTRIES; i++) {
		pEntry = &g_routeDiscTab[i];

		if (!pEntry->used) {
			pEntry->buf = 0;
			pEntry->retryTimer = 0;

			pEntry->srcAddr = srcAddr;
			pEntry->dstAddr = dstAddr;
			pEntry->senderAddr = senderAddr;

			pEntry->routeReqId = routeReqId;
			pEntry->forwardCost = forwardCost;
			pEntry->residCost = NWK_ROUTE_COST_UNKNOWN;
			pEntry->lastCost = lastCost;

			pEntry->expiry = NWK_ROUTE_DISCOVERY_EXPIRY;
			pEntry->retries = 0;
			pEntry->used = 1;

			g_routeDiscTabCnt++;

			return pEntry;
		}
	}

	return 0;
}

/*
 * nwk_pend.c defines this with (u16, u8) parameters; this unit declares it
 * with word-wide ones, which carry the same values.
 */
nwk_txDataPendEntry_t *nwkTxDataPendTabEntryRtDiscFind(u32 dstAddr, u32 routeReqId);

/*
 * A route discovery has failed. Throw away every frame that was parked waiting
 * for it.
 *
 * The frames are found by destination and by route request id, so a
 * discovery that failed only retires the frames that were waiting on that
 * discovery -- a later attempt at the same destination carries a different id
 * and its frames stay parked.
 *
 * Each parked frame is disposed of according to who asked for it. A handle
 * below the internal base belongs to an application request and gets an
 * NLDE-DATA.confirm saying the route discovery failed; a handle at or above it
 * is the stack's own and nobody is waiting on a confirm, so the buffer is simply
 * freed. Skipping the confirm is not an optimisation -- posting one for an
 * internal handle would hand the APS layer a confirm for a request it never
 * made.
 *
 * The table is re-searched from the start after every removal rather than
 * walked once. It has to be: clearing an entry is what makes the next search
 * find a different one, and the entry being cleared is the search's own
 * current position.
 *
 * The buffer pointer is cleared before nwkTxDataPendTabEntryClear, which
 * frees whatever buffer it finds there. It has already been disposed of here,
 * and leaving the pointer in place would free it twice.
 *
 * Returns 0, or NWK_STATUS_FRAME_NOT_BUFFERED when no frame was parked.
 */
u8 nwkDiscDataPendClear(u32 dstAddr, u32 routeReqId)
{
	nwk_txDataPendEntry_t *pEntry;

	pEntry = nwkTxDataPendTabEntryRtDiscFind(dstAddr, routeReqId);

	if (!pEntry) {
		return NWK_STATUS_FRAME_NOT_BUFFERED;
	}

	do {
		/*
		 * Below the stack's own handles: an application request, owed a
		 * confirm.
		 */
		if (pEntry->handle < NWK_INTERNAL_NSDU_HANDLE) {
			nwkNldeDataCnf(pEntry->srcBuf, NWK_STATUS_ROUTE_DISCOVERY_FAILED,
			               pEntry->handle);
		} else {
			zb_buf_free(pEntry->srcBuf);
		}

		pEntry->srcBuf = 0;

		nwkTxDataPendTabEntryClear(pEntry);

		pEntry = nwkTxDataPendTabEntryRtDiscFind(dstAddr, routeReqId);
	} while (pEntry);

	return 0;
}


/*
 * The route discovery succeeded. Send every frame that was parked waiting for
 * it.
 *
 * The mirror of nwkDiscDataPendClear and the same walk: matched on destination
 * and route request id, one entry at a time, re-searching from the start after
 * every removal because clearing an entry is what makes the next search find a
 * different one.
 *
 * Three things happen to each frame before it goes. Its handle is written into
 * the buffer, because from here on the frame travels on its own and the pending
 * entry that remembered the handle is about to be destroyed. The
 * route-discovery-pending bit is cleared, so nothing tries to park it a second
 * time. And it is posted as a task rather than sent inline -- this runs from the
 * route reply path, and sending from here would nest the whole transmit path
 * inside frame reception.
 *
 * Returns 0, or NWK_STATUS_FRAME_NOT_BUFFERED when no frame was parked.
 */
u8 nwkDiscDataPendSend(u32 dstAddr, u32 routeReqId)
{
	nwk_txDataPendEntry_t *pEntry;

	pEntry = nwkTxDataPendTabEntryRtDiscFind(dstAddr, routeReqId);

	if (!pEntry) {
		return NWK_STATUS_FRAME_NOT_BUFFERED;
	}

	do {
		((zb_buf_t *)pEntry->srcBuf)->hdr.handle = pEntry->handle;

		pEntry->bf.needRouteDisc = 0;

		tl_zbTaskPost(nwkMsgSendCb, pEntry->srcBuf);

		pEntry->srcBuf = 0;

		nwkTxDataPendTabEntryClear(pEntry);

		pEntry = nwkTxDataPendTabEntryRtDiscFind(dstAddr, routeReqId);
	} while (pEntry);

	return 0;
}


/*
 * Put a route record command on the wire.
 *
 * The payload is the command id, the relay count, and the relays themselves --
 * two bytes each, little-endian, and copied wholesale because the list is
 * already in wire order in the command structure. That is where the length
 * comes from: one halfword for the id and count together, then one per relay.
 *
 * The handle goes into the buffer rather than being passed on, because
 * nwk_fwdPacket takes the buffer and the confirm comes back with it -- the same
 * hand-off nwkDiscDataPendSend makes for a parked frame.
 */
void nwkRouteRecordCmdSend(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                           u8 handle)
{
	u8 *pPayload;
	u8  len;

	len = (pCmd->rrec.relayCnt + 1) * 2;

	pPayload = tl_bufInitalloc(pBuf, len);

	pPayload[0] = pCmd->cmdId;
	pPayload[1] = pCmd->rrec.relayCnt;

	memcpy(pPayload + 2, pCmd->rrec.relayList, pCmd->rrec.relayCnt * 2);

	pBuf->hdr.handle = handle;

	nwk_fwdPacket(pBuf, pNwkHdr, pPayload, len);
}

/*
 * A route record came through and this device is a relay on it.
 *
 * The job is to add this device to the list and pass it on, so that the
 * concentrator at the far end learns the whole path. Three things stop it, and
 * each drops the frame rather than forwarding a record that would be wrong.
 *
 * The record has arrived: the destination is this device. There is nothing
 * to relay and the path is complete.
 *
 * The list is full, at the NIB maximum source route length. Appending past
 * that would build a path longer than the source-route subframe can carry back,
 * so the record would be unusable at the far end.
 *
 * The radius is zero. This is the one place the radius is consulted without
 * being decremented -- the decrement happens on the forwarding path -- and a
 * frame with no radius left cannot be forwarded whatever the list looks like.
 *
 * Otherwise this device's short address goes on the end of the list, the count
 * goes up, and the record is rebuilt and sent on. Note the address is appended
 * with a two-byte copy rather than a halfword store: the end of the list is at
 * an arbitrary offset in a wire buffer and there is no alignment to promise.
 */
void nwkRouteRecordCmdHandler(void *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd)
{
	if (pNwkHdr->dstAddr == g_zbInfo.nwkNib.nwkAddr
	   || g_zbInfo.nwkNib.maxSourceRoute <= pCmd->rrec.relayCnt
	   || !pNwkHdr->radius) {
		zb_buf_free(pBuf);

		return;
	}

	memcpy(pCmd->rrec.relayList + pCmd->rrec.relayCnt * 2,
	       &g_zbInfo.nwkNib.nwkAddr, 2);

	pCmd->rrec.relayCnt++;

	nwkRouteRecordCmdSend(pBuf, pNwkHdr, pCmd,
	                      NWK_INTERNAL_ROUTE_RECORD_CMD_HANDLE);
}

/*
 * Answer a route request.
 *
 * The reply names both ends of the route -- the device that asked
 * (`originatorAddr`) and the device the route leads to (`responderAddr`) -- and
 * carries the request id so the originator can tell which of its outstanding
 * discoveries this answers. The path cost is what the originator compares
 * between competing replies.
 *
 * The network destination is a separate argument from either of those. A
 * reply travels back along the path the request came by, one hop at a time, so
 * it goes to the neighbour that relayed the request rather than to the
 * originator directly.
 *
 * A zero radius is promoted to one rather than being rejected. The radius
 * here is worked out from the cost of the path the request took, and a
 * neighbour one hop away can produce zero; sending with a radius of zero would
 * have the first hop drop the frame it was meant to reach.
 *
 * Security is asked for only when the network is running secured and a key is
 * actually preconfigured -- the same test nwkRouteRepair and nwkLeaveReqSend
 * make, and for the same reason: asking for security with no key drops the
 * frame in the encrypt step.
 */
void nwkRouteReplySend(void *pBuf, u8 radius, u8 routeReqId, u16 originatorAddr,
                       u16 responderAddr, u16 dstAddr, u8 pathCost)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	u8 security;

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	security = nwk_cmdSecurity();

	nwkHdr.frameControl.frameType = FRAME_TYPE_COMMAND;
	nwkHdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	nwkHdr.frameControl.security = security;

	nwkHdr.dstAddr = dstAddr;
	nwkHdr.srcAddr = g_zbInfo.nwkNib.nwkAddr;
	nwkHdr.seqNum = g_zbInfo.nwkNib.seqNum++;

	if (!radius) {
		radius = 1;
	}

	nwkHdr.radius = radius;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	cmd.cmdId = NWK_CMD_ROUTE_REPLY;
	cmd.rrep.routeReqId = routeReqId;
	cmd.rrep.originatorAddr = originatorAddr;
	cmd.rrep.responderAddr = responderAddr;
	cmd.rrep.pathCost = pathCost;

	nwkRouteReplyCmdSend(pBuf, &nwkHdr, &cmd,
	                     NWK_INTERNAL_ROUTE_REPLY_CMD_HANDLE);
}

/*
 * Task: a route reply that was deferred, sent now.
 *
 * The parameters were written into the front of the buffer when the reply was
 * scheduled, because a posted task carries one pointer and nwkRouteReplySend
 * wants seven arguments. The block is read back with memcpy for the three
 * addresses rather than by casting a struct over it: the buffer is a wire
 * buffer with no alignment to promise, and this is the same reason nwk_pend.c
 * copies a pointer out of a cache byte by byte.
 *
 * The buffer is passed on as the frame buffer as well as being the parameter
 * block, which is what makes the deferral free -- the reply is built over the
 * bytes that described it.
 *
 * The block is: +0 radius, +1 route request id, +2 originator, +4
 * responder, +6 the network destination (the next hop back), +8 path cost.
 */
void nwkRouteReplySendDelay(void *arg)
{
	u8 *pArgs = arg;
	u8 *pTail;
	u8  radius = pArgs[0];
	u8  routeReqId = pArgs[1];
	u16 originatorAddr;
	u16 responderAddr;
	u16 dstAddr;

	memcpy(&originatorAddr, pArgs + 2, 2);
	memcpy(&responderAddr, pArgs + 4, 2);

	pTail = pArgs + 6;

	memcpy(&dstAddr, pTail, 2);

	nwkRouteReplySend(arg, radius, routeReqId, originatorAddr, responderAddr,
	                  dstAddr, pTail[2]);
}

/*
 * Put a route request on the wire.
 *
 * The payload is the command id, the option byte, the request id, the
 * destination and the path cost so far -- and, only if the option says so, the
 * destination extended address after it. That option is read twice, once to
 * size the buffer before it is allocated and once to decide whether to append,
 * which is why it cannot simply be tested at the point of the copy.
 *
 * The option byte goes out whole rather than being rebuilt bit by bit. It
 * arrived that way in the command structure and every bit in it belongs on the
 * wire, including the two the receiver of a many-to-one request reads.
 *
 * The path cost is the cost accumulated so far and is stored, not incremented,
 * here: whoever built the command already added this device's hop.
 */
void nwkRouteReqCmdSend(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                        u8 handle)
{
	u8 *pPayload;
	u8 *p;
	u8  len;

	len = pCmd->rreq.bf.dstIeeeAddrPresent ? NWK_ROUTE_REQ_CMD_LEN_WITH_IEEE
	                                       : NWK_ROUTE_REQ_CMD_LEN;

	pPayload = tl_bufInitalloc(pBuf, len);

	p = pPayload;

	*p++ = pCmd->cmdId;
	*p++ = pCmd->rreq.opts;
	*p++ = pCmd->rreq.routeReqId;

	memcpy(p, &pCmd->rreq.dstAddr, 2);
	p += 2;

	*p++ = pCmd->rreq.pathCost;

	if (pCmd->rreq.bf.dstIeeeAddrPresent) {
		memcpy(p, pCmd->rreq.dstIeeeAddr, 8);
	}

	pBuf->hdr.handle = handle;

	nwk_fwdPacket(pBuf, pNwkHdr, pPayload, len);
}

/*
 * Put a route reply on the wire.
 *
 * Eight fixed bytes -- command id, options, request id, both end addresses and
 * the path cost -- then the optional extended addresses, appended in the order
 * the option bits appear so the receiver can tell them apart by position alone.
 * Which is why this is written as a moving pointer: the second address goes
 * eight bytes further along only if the first was there at all, and an index
 * would have to carry that conditional itself.
 *
 * The length is computed before the buffer is allocated, from the same two
 * option bits that decide the appends. They are read twice for that reason,
 * once to size and once to place.
 *
 * This goes out through nwk_tx rather than nwk_fwdPacket, and that is the
 * difference between a reply and a relay: a route reply is originated here,
 * so it needs the transmit path that assigns a sequence number and takes a
 * destination of its own, rather than the forwarding path that reuses the
 * header of a frame that arrived. The destination is the header's own, because a
 * reply goes back one hop to whoever relayed the request.
 */
void nwkRouteReplyCmdSend(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                          u8 handle)
{
	u8 *pPayload;
	u8 *p;
	u32 len;

	len = NWK_ROUTE_REPLY_CMD_LEN
	      + (pCmd->rrep.bf.originatorIeeeAddrPresent ? EXT_ADDR_LEN : 0)
	      + (pCmd->rrep.bf.responderIeeeAddrPresent ? EXT_ADDR_LEN : 0);

	pPayload = tl_bufInitalloc(pBuf, len);

	p = pPayload;

	*p++ = pCmd->cmdId;
	*p++ = pCmd->rrep.opts;
	*p++ = pCmd->rrep.routeReqId;

	memcpy(p, &pCmd->rrep.originatorAddr, 2);
	p += 2;

	memcpy(p, &pCmd->rrep.responderAddr, 2);
	p += 2;

	*p++ = pCmd->rrep.pathCost;

	if (pCmd->rrep.bf.originatorIeeeAddrPresent) {
		memcpy(p, pCmd->rrep.originatorIeeeAddr, EXT_ADDR_LEN);

		p += EXT_ADDR_LEN;
	}

	if (pCmd->rrep.bf.responderIeeeAddrPresent) {
		memcpy(p, pCmd->rrep.responderIeeeAddr, EXT_ADDR_LEN);
	}

	pBuf->hdr.handle = handle;

	nwk_tx(pBuf, pNwkHdr, pNwkHdr->dstAddr, 0, pPayload, len);
}

/* NLME-ROUTE-DISCOVERY.confirm (the SDK's nwk.h), written back over the request. */
typedef struct {
	u8 status;                  /* +0 */
	u8 nwkStatusCode;           /* +1 */
} nlme_routeDisc_cnf_t;

/*
 * NLME-ROUTE-DISCOVERY.request from the application.
 *
 * The request is copied to the stack first because the confirm is written
 * back over it -- the two share one buffer and the status goes where the
 * destination address was. Everything below reads the copy.
 *
 * Four ways to answer without starting a discovery.
 *
 * This device is not a router. Route discovery is a router's job, and an end
 * device asking for one has no routing capacity to offer whatever the
 * destination is.
 *
 * The mode is no destination, which asks for a many-to-one discovery, and
 * this device is not a concentrator. The same answer for the same reason: the
 * route being asked for leads back here, and a device that is not collecting
 * has no use for one.
 *
 * The mode is unicast and the destination is a broadcast address. A
 * broadcast has no route to discover; it reaches everybody by flooding, and
 * the request is refused with INVALID_REQUEST (Zigbee specification
 * 3.2.2.33.3). The network status code is zero: it only has a meaning with
 * a ROUTE_ERROR status. A multicast destination is a group id, which may lie
 * anywhere in 0x0000-0xffff, so the test applies to unicasts only.
 *
 * The destination is already reachable without a route -- it is this device's
 * own address for a unicast, or a group this device belongs to for a multicast.
 * Both answer success with nothing to do, which is the honest answer: the
 * caller can send, which is all it wanted to know.
 *
 * Anything else starts the discovery and reports whatever it says. The
 * confirm (status and network status code) is posted to
 * aps_route_discovery_confirm.
 */
void tl_zbNwkNlmeRouteDiscRequestHandler(void *arg)
{
	nlme_routeDisc_cnf_t *pCnf = arg;
	nlme_routeDisc_req_t req;
	u8 status;
	u8 nwkStatusCode;

	memcpy(&req, arg, sizeof(nlme_routeDisc_req_t));

	if (!g_zbInfo.nwkNib.capabilityInfo.devType) {
		status = NWK_STATUS_INVALID_REQUEST;
		nwkStatusCode = NWK_COMMAND_STATUS_NO_ROUTING_CAPACITY;
	} else if (req.dstAddrMode == NWK_ADDR_MODE_NO_DEST) {
		if (likely(g_zbInfo.nwkNib.isConcentrator)) {
			status = nwkRouteDiscStart(&req);
			nwkStatusCode = 0;
		} else {
			status = NWK_STATUS_INVALID_REQUEST;
			nwkStatusCode = NWK_COMMAND_STATUS_NO_ROUTING_CAPACITY;
		}
	} else if (req.dstAddrMode == NWK_ADDR_MODE_UNICAST) {
		if (unlikely((req.dstAddr & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK)) {
			status = NWK_STATUS_INVALID_REQUEST;
			nwkStatusCode = 0;
		} else if (req.dstAddr == g_zbInfo.nwkNib.nwkAddr) {
			status = NWK_STATUS_SUCCESS;
			nwkStatusCode = 0;
		} else {
			status = nwkRouteDiscStart(&req);
			nwkStatusCode = 0;
		}
	} else {
		if (likely(req.dstAddrMode == NWK_ADDR_MODE_MULTICAST)
		   && aps_group_search_by_addr(req.dstAddr)) {
			status = NWK_STATUS_SUCCESS;
			nwkStatusCode = 0;
		} else {
			status = nwkRouteDiscStart(&req);
			nwkStatusCode = 0;
		}
	}

	pCnf->status = status;
	pCnf->nwkStatusCode = nwkStatusCode;

	tl_zbTaskPost(aps_route_discovery_confirm, arg);
}

/*
 * The concentrator discovery timer fired: advertise this device as a
 * concentrator again.
 *
 * A concentrator makes itself reachable by periodically broadcasting a
 * many-to-one route request, and every router that hears it installs a route
 * *back* here. Nothing else creates those routes, so this has to keep running
 * for as long as the device wants to collect.
 *
 * The period is the NIB concentrator discovery time, and a zero there stops
 * the timer rather than meaning zero delay. That is the one place this
 * function can end: the handle is cleared and the callback answers with the
 * cancel code, so the timer is gone and nothing is left pointing at it.
 *
 * A failed buffer allocation is not an error worth cancelling for -- the timer
 * stays armed and the next period tries again, which is right because the
 * shortage is temporary and the advertisement is periodic anyway.
 *
 * The same discovery entry is reused across advertisements when one is
 * already open, with a fresh request id and the expiry wound back. Creating a
 * second would have two entries competing to collect replies for the same
 * many-to-one route. Only when there is none does this make one, from this
 * device to the router broadcast address and back to itself -- which is what a
 * many-to-one route is: a route whose destination is the asker.
 *
 * The retry count is deliberately not reset on reuse. A new entry starts at
 * zero because nwkRouteDiscEntryCreate zeroes it, but a reused one keeps
 * counting across advertisements, so a many-to-one route that has been retried
 * to its limit stays at the limit rather than being handed a fresh allowance
 * every period.
 *
 * The radius is the NIB concentrator radius, or twice the maximum depth
 * when that is zero. The same doubling nwkRouteRepair uses, and for the same
 * reason: a request that has to climb the tree to the root and back down again
 * has no route of its own to bound it with.
 *
 * `noRouteCache` comes from the timer argument, which is how whoever armed the
 * timer chooses whether intermediate routers may answer out of their caches.
 */
s32 nwkConcentDiscTimerCb(void *arg)
{
	nwk_routeDiscEntry_t *pEntry;
	nlme_routeDisc_req_t req;
	zb_buf_t *pBuf;

	if (!g_zbInfo.nwkNib.concentratorDiscoveryTime) {
		concentratorDiscoveryTimer = 0;

		return EV_TIMER_CANCEL;
	}

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		return EV_TIMER_REARM;
	}

	pEntry = nwkManyToOneRouteDiscEntryInitFind();

	if (pEntry) {
		pEntry->routeReqId = g_routeReqId++;
		pEntry->expiry = NWK_ROUTE_DISCOVERY_EXPIRY;
	} else {
		pEntry = nwkRouteDiscEntryCreate(g_zbInfo.nwkNib.nwkAddr,
		                                 NWK_BROADCAST_ROUTER_COORDINATOR,
		                                 g_zbInfo.nwkNib.nwkAddr,
		                                 0, 0, g_routeReqId++);

		if (!pEntry) {
			zb_buf_free(pBuf);

			return EV_TIMER_REARM;
		}
	}

	req.dstAddrMode = NWK_ADDR_MODE_NO_DEST;
	req.dstAddr = pEntry->dstAddr;
	req.radius = g_zbInfo.nwkNib.concentratorRadius
	             ? g_zbInfo.nwkNib.concentratorRadius
	             : g_zbInfo.nwkNib.maxDepth * 2;
	req.noRouteCache = (u8)(u32)arg;

	nwkRouteReqConcentInitiation(pBuf, &req, pEntry);

	return EV_TIMER_REARM;
}

/*
 * Report a route discovery failure as a network status command.
 *
 * The near twin of nwkRouteRepair in nwk_routing.c, and everything that
 * function needed is true here too: the radius is twice the maximum depth
 * because a status reply may have to climb the tree to the root and back down
 * with no route of its own to bound it, the frame carries this device's
 * extended address rather than the destination's because the news is about
 * the sender and the short address may be exactly what stopped working, and
 * security is asked for only when the network is secured *and* a key is
 * preconfigured.
 *
 * What differs is the order: nwkRouteRepair fills the command in first and
 * the header after, and this one builds the whole header and fills the
 * command last.
 *
 * The destination of the frame and the address named inside the command are
 * separate arguments. They are usually different: the report goes back to
 * whoever asked, and what it names is the device that could not be found.
 */
void nwkRouteDiscStatusCodeSend(void *pBuf, u16 dstAddr, u16 failedAddr,
                                u8 statusCode)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	nwkHdr.frameControl.security = nwk_cmdSecurity();
	nwkHdr.frameControl.frameType = FRAME_TYPE_COMMAND;
	nwkHdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	nwkHdr.frameControl.srcIEEEAddr = 1;
	nwkHdr.frameControl.dstIEEEAddr = 0;

	NWK_CMD_HDR_FILL(&nwkHdr, dstAddr, g_zbInfo.nwkNib.nwkAddr,
	                 g_zbInfo.nwkNib.maxDepth * 2);

	cmd.cmdId = NWK_CMD_NETWORK_STATUS;
	cmd.nwkStatus.statusCode = statusCode;
	cmd.nwkStatus.dstAddr = failedAddr;

	tl_zbNwkSendNwkStatusCmd(pBuf, &nwkHdr, &cmd,
	                         NWK_INTERNAL_NETWORK_STATUS_CMD_HANDLE);
}

/*
 * Start a route record on its way to a concentrator.
 *
 * A route record tells a concentrator the path a frame took to reach it, and it
 * is built up hop by hop -- every relay appends itself on the way through
 * (nwkRouteRecordCmdHandler). This is the first link in that chain, and what it
 * puts in the list depends on who the record is for.
 *
 * When this device is the source, the list starts empty: the record has
 * not been relayed yet, and the concentrator learns the source from the header.
 * Otherwise this device is already the first relay -- it is starting a record on
 * somebody else's behalf, which is what a router does for a sleeping child --
 * so the count is one and the list is this device's own short address.
 *
 * That address is handed over as a pointer into the NIB rather than copied
 * into a local. The two bytes are already sitting in memory in wire order, the
 * command is consumed before this function returns, and a copy would only be
 * the same two bytes somewhere else.
 *
 * Both extended addresses are filled in only if they are known. The address
 * map is asked for each end, and the corresponding header flag is set only when
 * the lookup succeeds -- an unknown address means the field stays zero and the
 * flag stays clear, rather than a frame going out claiming an all-zero IEEE
 * address. One index variable serves both lookups because neither uses it.
 */
void nwkRouteRecordInitiation(u16 srcAddr, u16 dstAddr)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	zb_buf_t *pBuf;
	u16 idx;
	u8 security;

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		return;
	}

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	security = nwk_cmdSecurity();

	nwkHdr.frameControl.frameType = FRAME_TYPE_COMMAND;
	nwkHdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	nwkHdr.frameControl.security = security;

	if (tl_zbExtAddrByShortAddr(srcAddr, nwkHdr.srcIeeeAddr, &idx) == 0) {
		nwkHdr.frameControl.srcIEEEAddr = 1;
	}

	if (tl_zbExtAddrByShortAddr(dstAddr, nwkHdr.dstIeeeAddr, &idx) == 0) {
		nwkHdr.frameControl.dstIEEEAddr = 1;
	}

	nwkHdr.srcAddr = srcAddr;
	nwkHdr.dstAddr = dstAddr;
	nwkHdr.seqNum = g_zbInfo.nwkNib.seqNum++;
	nwkHdr.radius = g_zbInfo.nwkNib.maxDepth * 2;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	cmd.cmdId = NWK_CMD_ROUTE_RECORD;

	if (g_zbInfo.nwkNib.nwkAddr == srcAddr) {
		cmd.rrec.relayCnt = 0;
	} else {
		cmd.rrec.relayCnt = 1;
		cmd.rrec.relayList = (u8 *)&g_zbInfo.nwkNib.nwkAddr;
	}

	nwkRouteRecordCmdSend(pBuf, &nwkHdr, &cmd,
	                      NWK_INTERNAL_ROUTE_RECORD_CMD_HANDLE);
}

/*
 * The body of both route request retry timers (nwkRouteReqRetry and
 * nwkRouteReqInitialRetry): give up after `*pLimit' retries, else resend the
 * request cached in the discovery entry; `again' is what the timer answers
 * while it keeps going. The limit is a configuration byte, passed by
 * address.
 */
static inline __attribute__((always_inline)) s32
nwkRouteReqResend(void *arg, const u8 *pLimit, s32 again)
{
	nwk_routeDiscEntry_t *pEntry = arg;
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	zb_buf_t *pBuf;

	memset(&cmd, 0, sizeof(nwkCmd_t));

	if (pEntry->retries++ > *pLimit) {
		if (pEntry->buf) {
			zb_buf_free(pEntry->buf);

			pEntry->buf = 0;
		}

		pEntry->retryTimer = 0;

		return EV_TIMER_CANCEL;
	}

	if (!pEntry->buf) {
		return again;
	}

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		return again;
	}

	memcpy(pBuf, pEntry->buf, ZB_BUF_COPY_LEN);

	memcpy(&nwkHdr, pBuf, sizeof(nwk_hdr_t));
	memcpy(&cmd.rreq, (u8 *)pBuf + sizeof(nwk_hdr_t),
	       NWK_ROUTE_REQ_CACHED_PAYLOAD_LEN);

	cmd.cmdId = NWK_CMD_ROUTE_REQ;
	cmd.rreq.pathCost = pEntry->forwardCost;

	nwkRouteReqCmdSend(pBuf, &nwkHdr, &cmd, NWK_INTERNAL_ROUTE_REQ_CMD_HANDLE);

	return again;
}

/*
 * Timer callback: send a route request again.
 *
 * The request that went out is kept in the discovery entry, and this rebuilds
 * it from that cache rather than from the routing state. That matters: a retry
 * has to carry the same request id and the same path cost as the original,
 * or the routers that already saw it would treat it as a new discovery and the
 * duplicate suppression that makes flooding survivable would stop working.
 *
 * The cache is copied into a fresh buffer every time, because sending
 * consumes the buffer and the cache has to survive for the next retry. What is
 * copied back out of that fresh buffer is the header and the thirteen payload
 * bytes -- the cached frame is laid out header-then-payload by
 * nwkRouteDiscCachePacketCopy, which is what makes reading it back this simple.
 *
 * The path cost is taken from the entry and not from the cached payload,
 * and that is the one field a retry is allowed to move: the entry's cost may have
 * improved since the first attempt if a cheaper way in was heard meanwhile, and
 * advertising the better cost is what lets the far end pick the better path.
 *
 * The retry count is tested with its old value and incremented in the same
 * breath, so the allowance is the number of retries and not one more.
 * Exhausting it frees the cache and clears the timer handle before answering
 * with the cancel code -- the discovery entry itself stays, for
 * nwkRouteDiscPeriodic to retire.
 */
s32 nwkRouteReqRetry(void *arg)
{
	return nwkRouteReqResend(arg, &NWKC_RREQ_RETRIES,
	                         NWKC_RREQ_RETRY_INTERVAL);
}

/*
 * Timer callback: send a route request again, during the initial burst.
 *
 * The same body as nwkRouteReqRetry above (nwkRouteReqResend), with two
 * differences, and both are what make it the initial burst rather than the
 * later one.
 *
 * It counts against `NWKC_INITIAL_RREQ_RETRIES`, which the spec sets higher
 * than the ordinary allowance: the first attempts at a route are the ones worth
 * pressing hardest, because nothing is known yet about whether the destination
 * is reachable at all.
 *
 * And it answers zero rather than the retry interval, which leaves the
 * timer at whatever period it was armed with instead of stretching it to
 * nwkcRREQRetryInterval. The initial burst goes out at the caller's pace; only
 * once it is used up does the retry settle to the slower spec interval.
 *
 * The two exist separately rather than as one function with a limit argument
 * because they are timer callbacks, and a timer callback takes the entry and
 * nothing else.
 */
s32 nwkRouteReqInitialRetry(void *arg)
{
	return nwkRouteReqResend(arg, &NWKC_INITIAL_RREQ_RETRIES,
	                         EV_TIMER_REARM);
}

/*
 * Age the route discovery table; second_clock.c calls this once a second.
 *
 * A discovery that has run out of time is finished with, one way or the other,
 * and this is where that is decided. The whole table is skipped when the count
 * is zero, which on a leaf router is the common case.
 *
 * Three things postpone a decision. An entry that is not in use has nothing
 * to age. An entry whose expiry is still counting gets one tick off it and is
 * left alone -- note the decrement only happens while the expiry is non-zero,
 * so an entry that has already reached zero is not wrapped back round to 255.
 * And an entry still holding its cached request has a retry in flight, so
 * the retry timer owns it and this leaves it be.
 *
 * What happens then depends on the route the discovery was for.
 *
 * A broadcast destination means a many-to-one discovery, and there is
 * nothing to report to and nothing parked waiting: the entry is simply cleared.
 * That is why the broadcast test comes before everything else here.
 *
 * A route still marked discovery underway never got a reply, so it is marked
 * failed. Marked, not deleted -- nwkRoutingTabEntryCreate will hand the row out
 * again to whoever needs one next, and until then it remembers what was tried.
 *
 * A route marked validation underway is different: it already worked and
 * was being re-checked. If this device started the check and there were no
 * frames parked behind it, it tells the far end to validate the route --
 * which is the only way that end learns the check happened, since no data went
 * over the route to prove it. When frames *were* parked they went out just now
 * and are proof enough.
 *
 * Whatever the outcome, anything still parked on the discovery is cleared
 * before the entry is, because clearing the entry loses the request id those
 * frames are matched by.
 */
void nwkRouteDiscPeriodic(void)
{
	nwk_routingTabEntry_t *pRoute;
	nwk_routeDiscEntry_t *pEntry;
	zb_buf_t *pBuf;
	u32 i;

	if (!g_routeDiscTabCnt) {
		return;
	}

	for (i = 0; i < NWK_ROUTE_DISC_ENTRIES; i++) {
		if (!g_routeDiscTab[i].used) {
			continue;
		}

		/* Ticked down if still counting; an entry is done when it reads zero. */
		if (g_routeDiscTab[i].expiry) {
			g_routeDiscTab[i].expiry--;
		}

		if (g_routeDiscTab[i].expiry) {
			continue;
		}

		if (g_routeDiscTab[i].buf) {
			continue;
		}

		pEntry = &g_routeDiscTab[i];

		if ((pEntry->dstAddr & NWK_BROADCAST_MASK)
		   != NWK_BROADCAST_MASK) {
			pRoute = nwkRoutingTabEntryDstFind(pEntry->dstAddr);

			if (pRoute) {
				if (pRoute->status == NWK_ROUTE_STATE_DISCOVERY_UNDERWAY) {
					pRoute->status = NWK_ROUTE_STATE_DISCOVERY_FAILED;
				} else if (pRoute->status == NWK_ROUTE_STATE_VALIDATION_UNDERWAY
				         && pEntry->srcAddr == g_zbInfo.nwkNib.nwkAddr
				         && nwkDiscDataPendSend(pEntry->dstAddr,
				                                pEntry->routeReqId)) {
					pBuf = zb_buf_allocate();

					if (pBuf) {
						nwkRouteDiscStatusCodeSend(pBuf, pEntry->dstAddr,
						                           pEntry->dstAddr,
						                           NWK_COMMAND_STATUS_VALIDATE_ROUTE);
					}
				}
			}

			nwkDiscDataPendClear(pEntry->dstAddr, pEntry->routeReqId);
		}

		nwkRouteDiscTabEntryClear(pEntry);
	}
}

/*
 * The header of a route request this device originates, all of it but the
 * radius and the length: a secured-if-possible command from this device's
 * short and extended address to every router. nwkRouteReqConcentInitiation
 * and nwkRouteDiscStart build the same one, and choose the radius each its
 * own way.
 */
static inline __attribute__((always_inline)) void
nwkRouteReqHdrSet(nwk_hdr_t *pNwkHdr)
{
	u8 security = nwk_cmdSecurity();

	pNwkHdr->frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	pNwkHdr->frameControl.frameType = FRAME_TYPE_COMMAND;
	pNwkHdr->frameControl.security = security;
	pNwkHdr->frameControl.srcIEEEAddr = 1;

	pNwkHdr->dstAddr = NWK_BROADCAST_ROUTER_COORDINATOR;
	pNwkHdr->srcAddr = g_zbInfo.nwkNib.nwkAddr;

	memcpy(pNwkHdr->srcIeeeAddr, g_zbInfo.macPib.extAddress, 8);

	pNwkHdr->seqNum = g_zbInfo.nwkNib.seqNum++;
}

/*
 * The command id and the option bits of a route request, from the request's
 * address mode (see nwkRouteReqConcentInitiation): the many-to-one code for a
 * concentrator, the target's extended address for a unicast when the address
 * map has a real one, and the multicast bit on every path.
 */
static inline __attribute__((always_inline)) void
nwkRouteReqCmdSet(nwkCmd_t *pCmd, nlme_routeDisc_req_t *pReq)
{
	pCmd->cmdId = NWK_CMD_ROUTE_REQ;

	if (pReq->dstAddrMode == NWK_ADDR_MODE_NO_DEST) {
		pCmd->rreq.bf.manyToOne = pReq->noRouteCache
		                          ? NWK_MANY_TO_ONE_NO_ROUTE_RECORD
		                          : NWK_MANY_TO_ONE_WITH_ROUTE_RECORD;
	} else if (pReq->dstAddrMode == NWK_ADDR_MODE_UNICAST) {
		if (zb_address_ieee_by_short_u16(pReq->dstAddr,
		                                pCmd->rreq.dstIeeeAddr) == 0
		   && memcmp(pCmd->rreq.dstIeeeAddr, g_zero_addr, 8)
		   && memcmp(pCmd->rreq.dstIeeeAddr, g_invalid_addr, 8)) {
			pCmd->rreq.bf.dstIeeeAddrPresent = 1;
		}
	}

	pCmd->rreq.bf.multicast =
		(pReq->dstAddrMode == NWK_ADDR_MODE_MULTICAST);
}

/*
 * Broadcast a route request: the many-to-one request a concentrator sends
 * on its own behalf, or an ordinary one.
 *
 * One function serves both because the frame is the same frame; what the
 * address mode changes is three fields in it.
 *
 * No destination is the concentrator case. The `manyToOne` code goes in --
 * and note it is a code and not a flag, so `noRouteCache` chooses *which* of
 * the two many-to-one values it is rather than whether to set one. A
 * concentrator that keeps a route record table asks for records; one that does
 * not says so, and the routers that hear it save themselves the traffic.
 *
 * A unicast destination may carry the target's extended address, and this is
 * the only place that lookup happens. It goes in only if the address map has a
 * real one: a lookup that fails, an all-zero address and the all-ones invalid
 * marker are all refused, because a request advertising one of those would have
 * every router match it against nothing. The address is fetched straight into
 * the command rather than through a local -- the field it belongs in is where
 * it is wanted.
 *
 * A multicast destination sets the multicast bit, and that test runs on
 * every path rather than in the mode chain, because the bit has to be right
 * (and zero) for the other two modes too.
 *
 * The frame goes to the router-and-coordinator broadcast address in every case:
 * only a router can hold a route, so the other devices in the network have no
 * use for the request.
 *
 * The radius comes from the request, except for the concentrator case where the
 * request has none and the NIB concentrator radius is used instead. Either way
 * a zero falls back to twice the maximum depth -- the same tree-climb bound
 * nwkRouteRepair uses.
 *
 * The path cost starts at zero because this is the first hop; every relay adds
 * its own link cost on the way out.
 */
void nwkRouteReqConcentInitiation(zb_buf_t *pBuf, nlme_routeDisc_req_t *pReq,
                                  nwk_routeDiscEntry_t *pEntry)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	u8 radius;

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	nwkRouteReqHdrSet(&nwkHdr);

	radius = pReq->dstAddrMode == NWK_ADDR_MODE_NO_DEST
	         ? g_zbInfo.nwkNib.concentratorRadius
	         : pReq->radius;

	if (!radius) {
		radius = g_zbInfo.nwkNib.maxDepth * 2;
	}

	nwkHdr.radius = radius;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	nwkRouteReqCmdSet(&cmd, pReq);

	cmd.rreq.routeReqId = pEntry->routeReqId;
	cmd.rreq.dstAddr = pEntry->dstAddr;
	cmd.rreq.pathCost = 0;

	nwkRouteReqCmdSend(pBuf, &nwkHdr, &cmd, NWK_INTERNAL_ROUTE_REQ_CMD_HANDLE);
}


/*
 * A route reply has arrived (Zigbee spec 3.4.2).
 *
 * First the link: the sender's neighbour entry, if there is one, takes the
 * average of its LQI and this frame's. The reply is of interest only if a
 * routing table entry exists for its responder; otherwise it is dropped.
 *
 * When this device originated the discovery, the buffer is freed at once --
 * pCmd is a separately parsed copy and stays readable -- and the discovery
 * entry is looked up by originator and request id. Without one the
 * discovery has ended, and a route that is neither active nor under
 * validation is marked failed. A route still under discovery takes the
 * replying neighbour as its next hop and the reply's path cost as its
 * residual cost, and becomes active (validation underway for a multicast
 * route). An active or validating route changes its next hop only for a
 * strictly cheaper reply. Frames parked for the discovery go out once the
 * route is active.
 *
 * When this device is a relay, a reply that costs more than the best one
 * already relayed for this discovery is dropped -- an equal cost is accepted.
 * The route takes the replying neighbour as its next hop, and the reply goes
 * on towards the originator through the neighbour the request came from, its
 * path cost increased by that link's cost: the arguments are written over the
 * front of the buffer and nwkRouteReplySendDelay is posted. With nwkSymLink
 * set, a route back to the originator is created as well if there is none.
 *
 * When a reply changes a multicast route's next hop, the discovery's expiry
 * is reset: to one tick for this device's own discovery, to the full ten
 * otherwise.
 */
void nwkRouteReplyCmdHandler(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd)
{
	zb_mscp_data_ind_t *ind = (zb_mscp_data_ind_t *)pBuf;
	u16 sender = ind->srcAddr.addr.shortAddr;
	u8 lqi = ind->mpduLinkQuality;
	tl_zb_normal_neighbor_entry_t *neighbor;
	nwk_routingTabEntry_t *route;
	nwk_routeDiscEntry_t *discovery;
	u8 changed;
	u8 *args, *tail;

	neighbor = nwk_neTblGetByShortAddr(sender);
	if (neighbor) {
		neighbor->lqi = (neighbor->lqi + lqi) >> 1;
	}
	route = nwkRoutingTabEntryDstFind(pCmd->rrep.responderAddr);
	if (!route) {
		goto DROP;
	}
	if (pCmd->rrep.originatorAddr == g_zbInfo.nwkNib.nwkAddr) {
		/*
		 * The buffer is freed before the discovery lookup; the parsed
		 * command is read afterwards.
		 */
		zb_buf_free(pBuf);
		discovery = nwkRouteDiscEntryFind(pCmd->rrep.originatorAddr,
		                                   pCmd->rrep.routeReqId);
		if (!discovery) {
			if (route->status != NWK_ROUTE_STATE_VALIDATION_UNDERWAY
			   && route->status != NWK_ROUTE_STATE_ACTIVE) {
				route->status = NWK_ROUTE_STATE_DISCOVERY_FAILED;
			}
			return;
		}
		if (route->status == NWK_ROUTE_STATE_DISCOVERY_UNDERWAY) {
			route->status = route->groupIdFlag
			                ? NWK_ROUTE_STATE_VALIDATION_UNDERWAY
			                : NWK_ROUTE_STATE_ACTIVE;
			route->nextHopAddr = sender;
			route->residCost = pCmd->rrep.pathCost;
			discovery->residCost = pCmd->rrep.pathCost;
			changed = 1;
		} else if (route->status == NWK_ROUTE_STATE_VALIDATION_UNDERWAY
		         || route->status == NWK_ROUTE_STATE_ACTIVE) {
			changed = 0;
			if (discovery->residCost > pCmd->rrep.pathCost) {
				if (route->nextHopAddr != sender) {
					route->nextHopAddr = sender;
					changed = 1;
				}
				discovery->residCost = pCmd->rrep.pathCost;
				route->residCost = pCmd->rrep.pathCost;
			}
		} else {
			return;
		}
		if (route->status == NWK_ROUTE_STATE_ACTIVE) {
			nwkDiscDataPendSend(route->dstAddr, discovery->routeReqId);
		}
	} else {
		discovery = nwkRouteDiscEntryFind(pCmd->rrep.originatorAddr,
		                                   pCmd->rrep.routeReqId);
		if (!discovery || discovery->residCost < pCmd->rrep.pathCost) {
			goto DROP;
		}
		if (route->status == NWK_ROUTE_STATE_DISCOVERY_UNDERWAY) {
			route->status = route->groupIdFlag
			                ? NWK_ROUTE_STATE_VALIDATION_UNDERWAY
			                : NWK_ROUTE_STATE_ACTIVE;
		}
		changed = 0;
		if (route->nextHopAddr != sender) {
			route->nextHopAddr = sender;
			changed = 1;
		}
		discovery->residCost = pCmd->rrep.pathCost;
	}

	if (changed && route->groupIdFlag) {
		discovery->expiry = pCmd->rrep.originatorAddr == g_zbInfo.nwkNib.nwkAddr
		                    ? NWK_LOCAL_REPLY_EXPIRY : NWK_ROUTE_DISCOVERY_EXPIRY;
	}
	if (pCmd->rrep.originatorAddr != g_zbInfo.nwkNib.nwkAddr) {
		args = (u8 *)pBuf;
		args[0] = pNwkHdr->radius;
		args[1] = pCmd->rrep.routeReqId;
		memcpy(args + 2, &pCmd->rrep.originatorAddr, 2);
		memcpy(args + 4, &pCmd->rrep.responderAddr, 2);
		tail = args + 6;
		memcpy(tail, &discovery->senderAddr, 2);
		tail[2] = discovery->lastCost + discovery->residCost;
		tl_zbTaskPost(nwkRouteReplySendDelay, pBuf);
		if (g_zbInfo.nwkNib.symLink
		   && !nwkRoutingTabEntryFind(pCmd->rrep.originatorAddr)) {
			route = nwkRoutingTabEntryCreate(pCmd->rrep.originatorAddr);
			if (route) {
				route->nextHopAddr = discovery->senderAddr;
				route->status = NWK_ROUTE_STATE_ACTIVE;
			}
		}
	}
	return;
DROP:
	zb_buf_free(pBuf);
}


/*
 * A route request has arrived (Zigbee spec 3.4.1).
 *
 * The cost of the link from the sender comes from link quality: the frame's
 * LQI, averaged with the neighbour entry's when there is one (which takes the
 * average), maps to a cost of 1, 2, 3, 5 or 7 (above 118, 94, 69 and 45). A
 * cost above NWK_COST_THRESHOLD_ONEHOP drops the request. With nwkSymLink set
 * and a unicast request, the neighbour's measured outgoing cost is used when
 * it is higher; a neighbour with no measured cost gets 7, or drops a
 * many-to-one request outright. The forward cost is this link's cost plus
 * the request's path cost.
 *
 * Unless the request is many-to-one or this device answers for the
 * destination (nwkRouteReqDstChk), a routing table entry for the destination
 * is reused and put into discovery, or -- only while joinAccept is set --
 * created. With nwkSymLink set, a unicast request also needs a reverse route
 * to its originator.
 *
 * A request already seen (same originator and request id) is dropped unless
 * it came by a cheaper path, in which case the discovery entry takes the new
 * costs and sender. A new request gets a discovery entry; if the table is
 * full and this device does not answer for the destination, routes left in
 * discovery are made inactive and the request is dropped. A new request this
 * device will relay is cached and rebroadcast by nwkRouteReqRetry after a
 * random 4-254 ms delay, when it has radius left and a timer is free.
 *
 * The reverse route is then made active through the sender; a many-to-one
 * request marks it many-to-one and route-record-required, with no route cache
 * when the concentrator keeps none (code 2).
 *
 * If this device answers for the destination it replies, through
 * nwkRouteReplySendDelay, with radius 2 * nwkMaxDepth and the link cost as
 * the path cost. Otherwise the buffer is freed; the rebroadcast uses its own
 * copy.
 */
void nwkRouteReqCmdHandler(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd)
{
	zb_mscp_data_ind_t *ind = (void *)pBuf;
	u16 sender = ind->srcAddr.addr.shortAddr;
	u8 lqi = ind->mpduLinkQuality;
	tl_zb_normal_neighbor_entry_t *neighbor = nwk_neTblGetByShortAddr(sender);
	nwk_routingTabEntry_t *forward = 0, *reverse = 0;
	nwk_routeDiscEntry_t *discovery;
	u8 lastCost, forwardCost;

	if (neighbor) {
		lqi = (lqi + neighbor->lqi) >> 1;
		neighbor->lqi = lqi;
	}
	if (lqi > 118) {
		lastCost = 1;
	} else if (lqi > 94) {
		lastCost = 2;
	} else if (lqi > 69) {
		lastCost = 3;
	} else if (lqi > 45) {
		lastCost = 5;
	} else {
		lastCost = 7;
	}
	/*
	 * The threshold precedes the symmetric-link adjustment, including its
	 * forced cost of seven; there is no second threshold check.
	 */
	if (lastCost > NWK_COST_THRESHOLD_ONEHOP) {
		goto discard;
	}
	if (g_zbInfo.nwkNib.symLink && !pCmd->rreq.bf.multicast) {
		if (neighbor && neighbor->outgoingCost) {
			if (neighbor->outgoingCost > lastCost) {
				lastCost = neighbor->outgoingCost;
			}
		} else {
			if (pCmd->rreq.bf.manyToOne) {
				goto discard;
			}
			lastCost = 7;
		}
	}
	forwardCost = lastCost + pCmd->rreq.pathCost;

	if (!pCmd->rreq.bf.manyToOne && !nwkRouteReqDstChk(pCmd->rreq.dstAddr)) {
		forward = nwkRoutingTabEntryDstFind(pCmd->rreq.dstAddr);
		if (forward && forward->groupIdFlag == pCmd->rreq.bf.multicast) {
			if (forward->status != NWK_ROUTE_STATE_VALIDATION_UNDERWAY
			   && forward->status != NWK_ROUTE_STATE_ACTIVE) {
				forward->status = NWK_ROUTE_STATE_DISCOVERY_UNDERWAY;
			}
			forward->transFail = 0;
		} else {
			if (!g_zbNwkCtx.joinAccept) {
				goto discard;
			}
			forward = nwkRoutingTabEntryCreate(pCmd->rreq.dstAddr);
			if (!forward) {
				goto discard;
			}
			forward->groupIdFlag = pCmd->rreq.bf.multicast;
		}
	}
	if (g_zbInfo.nwkNib.symLink && !pCmd->rreq.bf.multicast) {
		reverse = nwkRoutingTabEntryDstFind(pNwkHdr->srcAddr);
		if (!reverse) {
			reverse = nwkRoutingTabEntryCreate(pNwkHdr->srcAddr);
			if (!reverse) {
				if (forward && forward->status == NWK_ROUTE_STATE_DISCOVERY_UNDERWAY) {
					forward->status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;
				}
				goto discard;
			}
		}
		reverse->transFail = 0;
	}

	discovery = nwkRouteDiscEntryFind(pNwkHdr->srcAddr, pCmd->rreq.routeReqId);
	if (discovery) {
		if (discovery->forwardCost <= forwardCost) {
			goto discard;
		}
		discovery->lastCost = lastCost;
		discovery->forwardCost = forwardCost;
		discovery->senderAddr = sender;
	} else {
		discovery = nwkRouteDiscEntryCreate(pNwkHdr->srcAddr, pCmd->rreq.dstAddr,
		                                   sender, forwardCost, lastCost,
		                                   pCmd->rreq.routeReqId);
		if (!discovery) {
			if (!nwkRouteReqDstChk(pCmd->rreq.dstAddr)) {
				if (forward && forward->status == NWK_ROUTE_STATE_DISCOVERY_UNDERWAY) {
					forward->status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;
				}
				if (reverse && reverse->status == NWK_ROUTE_STATE_DISCOVERY_UNDERWAY) {
					reverse->status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;
				}
				goto discard;
			}
		} else if (!nwkRouteReqDstChk(pCmd->rreq.dstAddr)
		          && pNwkHdr->radius && ev_timer_enough()) {
			void *cached = nwkRouteDiscCachePacketCopy(pBuf, pNwkHdr,
			                                           (u8 *)&pCmd->rreq);
			if (cached) {
				u16 delay = drv_u32Rand() & 127;
				discovery->buf = cached;
				if (delay < 2) {
					delay = 2;
				}
				discovery->retryTimer = ev_timer_taskPost(nwkRouteReqRetry,
				                                         discovery, delay * 2);
			}
		}
	}

	if (reverse) {
		reverse->dstAddr = pNwkHdr->srcAddr;
		reverse->nextHopAddr = sender;
		reverse->status = NWK_ROUTE_STATE_ACTIVE;
		if (pCmd->rreq.bf.manyToOne) {
			reverse->manyToOne = 1;
			reverse->routeRecordRequired = 1;
			reverse->noRouteCache = pCmd->rreq.bf.manyToOne == 2;
		}
	}
	if (nwkRouteReqDstChk(pCmd->rreq.dstAddr)) {
		u8 *args = (u8 *)pBuf;
		args[0] = g_zbInfo.nwkNib.maxDepth * 2;
		args[1] = pCmd->rreq.routeReqId;
		memcpy(args + 2, &pNwkHdr->srcAddr, 2);
		memcpy(args + 4, &pCmd->rreq.dstAddr, 2);
		memcpy(args + 6, &sender, 2);
		args[8] = lastCost;
		tl_zbTaskPost(nwkRouteReplySendDelay, pBuf);
		return;
	}
discard:
	zb_buf_free(pBuf);
}


/*
 * Start, or restart, a route discovery: the work behind
 * NLME-ROUTE-DISCOVERY.request and behind a unicast that found no route.
 * Returns 0 once a request has gone out (or when one is already being
 * retried), or 0xd1, NWK_STATUS_ROUTE_ERROR, when no buffer, routing table
 * row or discovery entry could be had. The routeDiscInitiated diagnostic
 * counts every attempt, and a request id is consumed even by an attempt
 * whose discovery entry could not be created.
 *
 * The route request is this device's own, broadcast to all routers; its
 * radius is the request's, else (for many-to-one) nwkConcentratorRadius,
 * else 2 * nwkMaxDepth.
 *
 * Many-to-one (no destination): this device's own many-to-one discovery
 * entry is reused with a new request id, or created; the request is sent
 * and the concentrator timer re-armed to repeat the advertisement every
 * nwkConcentratorDiscoveryTime seconds, its argument carrying noRouteCache.
 * No routing table row is involved -- the routes lead here.
 *
 * Otherwise the destination's routing table row is reused if it is of the
 * right kind (multicast for a group, unicast otherwise) and put into
 * discovery unless it is active or validating; else a row is created. A
 * discovery for the destination that is still retrying is left to get on
 * with it (the buffer is freed and 0 returned); one that is not is restarted
 * with a new request id, the frames parked under its old id failed. The
 * request is sent and, when NWKC_INITIAL_RREQ_RETRIES is non-zero and a
 * timer is free, cached for nwkRouteReqInitialRetry every
 * nwkcRREQRetryInterval.
 */
u8 nwkRouteDiscStart(nlme_routeDisc_req_t *pReq)
{
	zb_buf_t *pBuf;
	nwk_routeDiscEntry_t *entry;
	nwk_routingTabEntry_t *route;
	nwk_hdr_t hdr;
	nwkCmd_t cmd;
	u8 radius;

	g_sysDiags.routeDiscInitiated++;
	pBuf = zb_buf_allocate();
	if (!pBuf) {
		return 0xd1;
	}

	memset(&hdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));
	radius = pReq->radius;
	if (!radius && pReq->dstAddrMode == NWK_ADDR_MODE_NO_DEST) {
		radius = g_zbInfo.nwkNib.concentratorRadius;
	}
	nwkRouteReqHdrSet(&hdr);
	if (!radius) {
		radius = g_zbInfo.nwkNib.maxDepth * 2;
	}
	hdr.radius = radius;
	hdr.frameHdrLen = getNwkHdrSize(&hdr);

	nwkRouteReqCmdSet(&cmd, pReq);
	cmd.rreq.pathCost = 0;

	if (pReq->dstAddrMode == NWK_ADDR_MODE_NO_DEST) {
		entry = nwkManyToOneRouteDiscEntryInitFind();
		if (entry) {
			entry->routeReqId = g_routeReqId++;
			entry->expiry = NWK_ROUTE_DISCOVERY_EXPIRY;
		} else {
			entry = nwkRouteDiscEntryCreate(g_zbInfo.nwkNib.nwkAddr,
			                               NWK_BROADCAST_ROUTER_COORDINATOR,
			                               g_zbInfo.nwkNib.nwkAddr, 0, 0,
			                               g_routeReqId++);
			if (!entry) {
				goto failed;
			}
		}
		cmd.rreq.routeReqId = entry->routeReqId;
		cmd.rreq.dstAddr = entry->dstAddr;
		nwkRouteReqCmdSend(pBuf, &hdr, &cmd, NWK_INTERNAL_ROUTE_REQ_CMD_HANDLE);
		if (concentratorDiscoveryTimer) {
			ev_timer_taskCancel(&concentratorDiscoveryTimer);
		}
		if (g_zbInfo.nwkNib.concentratorDiscoveryTime) {
			concentratorDiscoveryTimer = ev_timer_taskPost(nwkConcentDiscTimerCb,
			    (void *)(u32)pReq->noRouteCache,
			    g_zbInfo.nwkNib.concentratorDiscoveryTime * 1000);
		}
		return 0;
	}

	route = nwkRoutingTabEntryDstFind(pReq->dstAddr);
	if (route && (route->groupIdFlag
	             ? pReq->dstAddrMode == NWK_ADDR_MODE_MULTICAST
	             : pReq->dstAddrMode == NWK_ADDR_MODE_UNICAST)) {
		if (route->status != NWK_ROUTE_STATE_VALIDATION_UNDERWAY
		   && route->status != NWK_ROUTE_STATE_ACTIVE) {
			route->status = NWK_ROUTE_STATE_DISCOVERY_UNDERWAY;
		}
		route->transFail = 0;
	} else {
		route = nwkRoutingTabEntryCreate(pReq->dstAddr);
		if (!route) {
			goto failed;
		}
		route->groupIdFlag = pReq->dstAddrMode == NWK_ADDR_MODE_MULTICAST;
	}

	entry = nwkRouteDiscEntryDstFind(pReq->dstAddr);
	if (entry) {
		if (entry->retryTimer) {
			zb_buf_free(pBuf);
			return 0;
		}
		nwkDiscDataPendClear(pReq->dstAddr, entry->routeReqId);
		entry->routeReqId = g_routeReqId++;
		entry->expiry = NWK_ROUTE_DISCOVERY_EXPIRY;
		entry->retries = 0;
		entry->forwardCost = 0;
		entry->residCost = NWK_ROUTE_COST_UNKNOWN;
	} else {
		entry = nwkRouteDiscEntryCreate(g_zbInfo.nwkNib.nwkAddr, pReq->dstAddr,
		                               g_zbInfo.nwkNib.nwkAddr, 0, 0,
		                               g_routeReqId++);
		if (!entry) {
			if (route->status == NWK_ROUTE_STATE_DISCOVERY_UNDERWAY) {
				route->status = NWK_ROUTE_STATE_DISCOVERY_INACTIVE;
			}
			goto failed;
		}
	}
	cmd.rreq.routeReqId = entry->routeReqId;
	cmd.rreq.dstAddr = entry->dstAddr;
	nwkRouteReqCmdSend(pBuf, &hdr, &cmd, NWK_INTERNAL_ROUTE_REQ_CMD_HANDLE);
	if (NWKC_INITIAL_RREQ_RETRIES && ev_timer_enough()) {
		void *cached = nwkRouteDiscCachePacketCopy(pBuf, &hdr, (u8 *)&cmd.rreq);
		if (cached) {
			entry->buf = cached;
			entry->retryTimer = ev_timer_taskPost(nwkRouteReqInitialRetry, entry,
			                                     NWKC_RREQ_RETRY_INTERVAL);
		}
	}
	return 0;
failed:
	zb_buf_free(pBuf);
	return 0xd1;
}
