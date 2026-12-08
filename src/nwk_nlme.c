/*
 * nwk_nlme.c -- the network layer side of the MAC management primitives,
 * and the NLME get, set, reset, sync and router-start requests.
 *
 * NLME requests from the ZDO (Zigbee spec 3.2.2) arrive here and, where the
 * MAC has to act, leave as MLME requests; MLME confirms and indications
 * (reset, poll, sync loss) come back here and leave as NLME confirms and
 * indications. Most of these functions rewrite the buffer they were handed
 * from one layer's primitive into another's and pass it on, which is why the
 * same byte can be a request field, a MAC field and a status in the course of
 * one function.
 *
 * As a parent, this file also handles data polls from children: a poll
 * refreshes the child's timeout, and a poll from a device that is not a child
 * is answered with a leave-and-rejoin (nwkUnknownEndDevRejoin).
 *
 * Interface: nwk_nlme.h.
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
#include "sdk_af.h"
#include "sdk_string.h"
#include "mac_primitives.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "mac_scan.h"
#include "nwk_addr_map.h"
#include "zb_mac_ctx.h"
#include "nwk_leave.h"
#include "nwk_neighbor.h"
#include "nwk_nib_init.h"
#include "nwk_nlme.h"
#include "zdo_nwk_manager.h"
#include "nwk_ctx.h"
#include "sdk_nwk.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"

extern tl_zb_mac_ctx_t g_zbMacCtx __attribute__((aligned(4)));	/* this unit sees it 4-aligned */

#include "zb_info.h"

#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "nwk_nlme_types.h"
#include "mac_indirect.h"            /* mac_mlme_poll_req_t, mac_mlme_poll_ind_t */
#include "nwk_handles.h"

/*
 * The NLME state of a cold reset in progress, after the states nwk_ctx.h
 * lists (NLME_STATE_ORPHAN_SCAN is 8).
 */
#define NLME_STATE_RESET                9

/* Network status code: the parent link failed (the SDK's nwk.h). */
#define NWK_COMMAND_STATUS_PARENT_LINK_FAILURE  0x09

/*
 * The keepalive methods a parent supports, bits of nwkParentInformation
 * (the SDK's nwk.h), as an end device timeout response reports them.
 */
#define MAC_DATA_POLL_KEEPALIVE_BIT         1
#define END_DEV_TIMEOUT_REQ_KEEPALIVE_BIT   2

/*
 * The one unknown end device currently being told to rejoin (see
 * tl_zbMacMlmePollIndicationHandler). Telink keeps it as a function-local
 * static, unknowEndDevAddr. It starts as 0xfffe, NWK_ADDR_UNKNOWN.
 */
u16 nwkUnknownEndDevAddr = 0xfffe;

extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));	/* this unit sees it 4-aligned */


/*
 * The MAC has finished resetting; now tear the network layer down to match.
 *
 * A cold NIB init and a neighbour table init, then the whole network context
 * goes to zero -- this is the point at which the device stops being a member of
 * anything. `discoverRoute', the default route-discovery option that APS data
 * requests take from the context, is the one field put back to its power-on
 * value (1) afterwards, as tl_zbNwkInit in nwk.c does at start-up.
 *
 * The status byte is read out of the buffer before all that and put back
 * afterwards: the byte is read as the MLME-RESET.confirm status and written
 * back as the NLME-RESET.confirm one, and the buffer becomes a different
 * primitive in between. The confirm is posted to zdo_reset_confirm_cb.
 */
void tl_zbMacMlmeResetConfirmHandler(void *pBuf)
{
	u8 status = *(u8 *)pBuf;

	tl_zbNwkNibInit(1);
	tl_zbNeighborTableInit();

	memset(&g_zbNwkCtx, 0, sizeof(nwk_ctx_t));

	g_zbNwkCtx.discoverRoute = 1;

	*(u8 *)pBuf = status;

	tl_zbTaskPost(zdo_reset_confirm_cb, pBuf);
}

/*
 * NLME-ED-SCAN.request: turn the energy scan request into a MAC scan, in place -- the same conversion
 * tl_zbNwkNlmeNwkDiscRequestHandler makes in nwk_discovery.c, and for the same
 * reason: the two primitives share the channel mask at +0 and the duration has
 * to move from +4 to +5 to make room for the scan type. Reading the duration
 * before writing the type is required, not stylistic; the store lands on the
 * byte the read comes from.
 *
 * The scan type is zero here where the discovery handler writes one. That is
 * the whole difference between the two functions: an energy scan measures the
 * channels and a network discovery listens for beacons on them.
 *
 * The state field is set after the request is posted rather than before.
 * The post only queues, so nothing can observe the state in between -- and
 * setting it afterwards means a post that is rejected leaves the state alone.
 */
void tl_zbNwkNlmeEDScanRequestHandler(void *arg)
{
	nlme_edScan_req_t *pReq = arg;
	zb_mac_mlme_scan_req_t *pScan = arg;

	u32 scanChannels = pReq->scanChannels;
	u8  scanDuration = pReq->scanDuration;

	pScan->scanChannels = scanChannels;
	pScan->scanDuration = scanDuration;
	pScan->scanType = ED_SCAN;

	tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_SCAN_REQ, pScan);

	g_zbNwkCtx.state = NLME_STATE_ED_SCAN;
}

/*
 * NLME-SYNC.request (the SDK's nwk.h). One buffer, three primitives: an
 * NLME-SYNC.request arrives in it, and it leaves as either a MAC poll request
 * or an NLME-SYNC.confirm. Reading `track' before anything is written is
 * therefore required -- the poll request's PAN id lands on the same byte.
 */
typedef struct {
	u8 track;                   /* +0 */
} nlme_sync_req_t;


/*
 * NLME-SYNC.request: poll the parent, on request from the layer above. A
 * request that is honoured becomes an
 * MLME-POLL.request, and the answer comes back through
 * tl_zbMacMlmePollConfirmHandler; a refusal is confirmed at once.
 *
 * Only `track = 0' is supported. Tracking means following the parent's beacons,
 * which a non-beacon network does not have -- so a request to track is refused
 * rather than silently treated as a one-shot poll, and the caller finds out
 * through the confirmation instead of by waiting for data that never comes.
 *
 * No parent is the other refusal. Both produce NWK_STATUS_INVALID_PARAMETER,
 * which is the same answer to two different questions: on this stack "there is
 * no parent to poll" and "you asked for something this network cannot do" are
 * both the caller having asked for the impossible.
 *
 * The parent's short address is looked up through its address map index rather
 * than stored in the neighbour entry -- the entry keeps the index, and the map
 * is what holds the address that a rejoin can change.
 */
void tl_zbNwkNlmeSyncRequestHandler(void *arg)
{
	nlme_sync_req_t *pSync = arg;
	mac_mlme_poll_req_t *pPoll = arg;
	nlme_sync_cnf_t *pCnf = arg;

	tl_zb_normal_neighbor_entry_t *pParent = tl_zbNeighborTableSearchForParent();

	if (likely(pParent && !pSync->track)) {
		pPoll->coordAddrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
		pPoll->coordAddr.shortAddr = tl_zbshortAddrByIdx(pParent->addrmapIdx);
		pPoll->coordPanId = g_zbInfo.macPib.panId;

		tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_POLL_REQ, pPoll);

		return;
	}

	pCnf->status = NWK_STATUS_INVALID_PARAMETER;

	tl_zbTaskPost(zdo_nlme_sync_confirm, pCnf);
}

/*
 * NLME-RESET.request and its confirm (the SDK's nwk.h). One byte in and one
 * byte out, and they share it.
 */
typedef struct {
	u8 warmStart;               /* +0 */
} nlme_reset_req_t;            /* 1 */

typedef struct {
	u8 status;                  /* +0 */
} nlme_reset_cnf_t;            /* 1 */

/*
 * NLME-RESET.request. Take the network layer back to nothing, if it is in a
 * position to be taken.
 *
 * Two things disqualify it, and both mean the layer is in the middle of
 * something: a state other than idle, which is a scan or a join or a rejoin
 * still running, and being joined, which is a network this request has no
 * standing to abandon -- leaving is a different primitive with different
 * consequences for the parent. Either way the confirmation goes back
 * immediately and nothing is touched -- with status SUCCESS, not a refusal
 * code, so the caller cannot tell a refused reset from a warm one.
 *
 * A warm start resets only the additions to the neighbour table and confirms
 * at once. The point of warm is that the MAC keeps its PIB: the device stays on
 * its channel with its addresses, and only the network layer's opinion of who
 * is nearby is discarded.
 *
 * A cold start goes down to the MAC instead, and the confirmation comes back
 * later through tl_zbMacMlmeResetConfirmHandler above, which is where the
 * context is actually cleared. The state is set to reset so that a second
 * request arriving in the meantime is refused by the first test.
 *
 * All three paths use the one byte at the front of the buffer, which is the
 * whole of every primitive involved: the warm-start flag on the way in, the
 * MAC setDefaultPib flag going down, and the status coming back.
 */
void tl_zbNwkNlmeResetRequestHandler(void *arg)
{
	nlme_reset_req_t *pReq = arg;

	if (g_zbNwkCtx.state == NLME_STATE_IDLE && !g_zbNwkCtx.joined) {
		if (pReq->warmStart) {
			tl_zbAdditionNeighborReset();

			((nlme_reset_cnf_t *)arg)->status = NWK_STATUS_SUCCESS;

			tl_zbTaskPost(zdo_reset_confirm_cb, arg);
		} else {
			pReq->warmStart = 1;

			/* The MAC request re-uses the same byte as setDefaultPib. */
			tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_RESET_REQ, arg);

			g_zbNwkCtx.state = NLME_STATE_RESET;
		}
	} else {
		((nlme_reset_cnf_t *)arg)->status = NWK_STATUS_SUCCESS;

		tl_zbTaskPost(zdo_reset_confirm_cb, arg);
	}
}


/*
 * NLME-START-ROUTER.request. Begin routing, by asking the MAC to start.
 *
 * Only a router can honour this. A coordinator is already started and an end
 * device has nothing to start, so anything else is refused before the buffer is
 * touched -- which matters, because honouring it means overwriting the request
 * with a MAC primitive and there would be no way back.
 *
 * The three fields the request carries are read out first for exactly that
 * reason: they live at +0, +1 and +2 and the MAC request wants them at +8, +9
 * and +11, so writing the destination would destroy the source.
 *
 * Everything else the MAC needs is already known here and not in the request:
 * the PAN this device is on and the channel it is on. A router starts on the
 * network it has already joined; this primitive is not a way to change either.
 *
 * The capability octet is refreshed from the application and the MAC's
 * receiver-on-when-idle PIB entry is derived from it rather than set
 * separately, because the two must agree -- the capability is what this device
 * tells others, and the PIB is what it actually does.
 *
 * The MLME-START.confirm comes back through nwk.c, which turns it
 * into the NLME-START-ROUTER.confirm.
 */
void tl_zbNwkNlmeStartRouterRequestHandler(void *arg)
{
	nlme_startRouter_req_t *pReq = arg;
	zb_mac_mlme_start_req_t *pStartReq = arg;
	u8 beaconOrder;
	u8 superframeOrder;
	u8 batteryLifeExt;

	if (af_nodeDevTypeGet() != NWK_DEVICE_TYPE_ROUTER) {
		((nlme_startRouter_cnf_t *)arg)->status = NWK_STATUS_INVALID_REQUEST;

		tl_zbTaskPost(zdo_nlme_start_router_confirm, arg);

		return;
	}

	beaconOrder = pReq->beaconOrder;
	superframeOrder = pReq->superframeOrder;
	batteryLifeExt = pReq->batteryLifeExt;

	pStartReq->panId = g_zbInfo.macPib.panId;
	pStartReq->logicalChannel = g_zbMacCtx.curChannel;

	pStartReq->beaconOrder = beaconOrder;
	pStartReq->panCoordinator = 0;
	pStartReq->superframeOrder = superframeOrder;
	pStartReq->batteryLifeExt = batteryLifeExt;
	pStartReq->coordRealignment = 0;

	g_zbInfo.nwkNib.capabilityInfo.raw = af_nodeMacCapabilityGet();

	g_zbInfo.macPib.rxOnWhenIdle =
		g_zbInfo.nwkNib.capabilityInfo.rcvOnWhenIdle;

	g_zbNwkCtx.state = NLME_STATE_ROUTER;

	tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_START_REQ, arg);
}

/* MLME-POLL.confirm as it arrives (the SDK's tl_zb_mac.h). */
typedef struct {
	u8 status;                  /* +0 */
} mac_mlme_poll_conf_t;        /* 1 */

/*
 * The MAC has finished a poll. Tell the layer above, and read the result as a
 * statement about the parent.
 *
 * A poll while a rejoin is running is not this device's poll any more -- the
 * rejoin owns the exchange with whatever parent it is negotiating with -- so the
 * confirmation is dropped rather than reported. Everything else is passed up.
 *
 * What the status means here is whether the parent answered at all. A poll is
 * the one thing a sleeping child does regularly, so a poll that is
 * acknowledged is proof the parent is still there and the parent's timeout
 * counter is wound back to its full value. A poll that gets no acknowledgement
 * is the opposite, and it is reported as a network status of parent link
 * failure -- which is what starts a rejoin somewhere above.
 *
 * The failure path needs a buffer of its own, because the one that carried the
 * confirmation has already been handed to the task queue and is no longer this
 * function to write into. If none can be had the report is simply not made: the
 * next poll will fail the same way.
 *
 * The buffer arrives as an MLME-POLL.confirm and leaves as an
 * NLME-SYNC.confirm: the status byte is read through the one type and
 * written back through the other.
 */
void tl_zbMacMlmePollConfirmHandler(void *arg)
{
	mac_mlme_poll_conf_t *pPollCnf = arg;
	tl_zb_normal_neighbor_entry_t *pParent;
	void *pStatusBuf;
	u8 status = pPollCnf->status;

	if (g_zbNwkCtx.state == NLME_STATE_REJOIN) {
		zb_buf_free(arg);

		return;
	}

	((nlme_sync_cnf_t *)arg)->status = status;

	tl_zbTaskPost(zdo_nlme_sync_confirm, arg);

	pParent = tl_zbNeighborTableSearchForParent();

	if (status == MAC_STA_NO_ACK) {
		if (!pParent) {
			return;
		}

		pStatusBuf = zb_buf_allocate();

		if (!pStatusBuf) {
			return;
		}

		tl_zbNwkNlmeNwkStatusInd(pStatusBuf,
		                         tl_zbshortAddrByIdx(pParent->addrmapIdx),
		                         NWK_COMMAND_STATUS_PARENT_LINK_FAILURE);

		return;
	}

	if (!pParent) {
		return;
	}

	pParent->timeoutCnt = pParent->devTimeout;
}


/*
 * Tell a device that polled this node, and is not one of its children, to leave
 * and come back properly.
 *
 * A leave with rejoin set and request set is the only thing that can be said
 * to a device in that position. It is not a child, so there is nothing here to
 * remove and remove-children is clear; but it believes it is a child, and it
 * will go on polling forever unless something tells it otherwise. Rejoin is what
 * makes that instruction constructive rather than an eviction: go away and
 * associate again.
 *
 * The handle is the indirect one. The device that needs to hear this is a
 * sleeping end device -- polling is the only thing it does -- so the frame is
 * queued for its next poll rather than transmitted into a receiver that is not
 * listening.
 *
 * The rest is the same construction nwkLeaveReqStart makes in nwk_leave.c: the
 * destination's extended address is carried when there is one to carry, and the
 * request bit is cleared on a broadcast whatever was asked for.
 */
void nwkUnknownEndDevRejoin(void *pBuf, u16 dstAddr)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t  cmd;

	nwkLeaveCmdStart(&nwkHdr, &cmd, dstAddr);

	cmd.leave.rejoin = 1;
	cmd.leave.removeChildren = 0;
	cmd.leave.request = 1;

	nwkLeaveCmdFinish(pBuf, &nwkHdr, &cmd, dstAddr,
	                  NWK_INTERNAL_LEAVE_REQ_CMD_INDIRECT_HANDLE);
}

/*
 * MLME-POLL.indication: a child has polled. Treat the poll as proof that it is still there, or work
 * out that it is not a child at all.
 *
 * A poll only means anything if this device is joined and if it is using data
 * polls as its keepalive. The parent-information attribute says which keepalive
 * this parent offers, and if it offers the end-device-timeout-request kind then
 * a data poll is just a data poll: the timeout is refreshed by an explicit
 * request instead, and treating a poll as a keepalive here would keep a child
 * alive that had stopped asking to be.
 *
 * For a device that is in the neighbour table the poll winds its timeout back
 * to full and records that a keepalive has been seen at all -- the second is not
 * the same as the first, because it is what tells the router that this child
 * uses this mechanism.
 *
 * A device that is not in the table believes it is a child of this router and
 * is wrong, probably because the router rebooted without it. It is told to leave
 * and rejoin, and the answer is sent as an indirect frame, which is the only way
 * to reach a sleeping device.
 *
 * That is what the one-address latch is for. The leave is queued for the
 * device's next poll, and that poll would otherwise arrive here and queue a
 * second one. So the first poll from an unknown device claims the latch and
 * sends; the next poll from the same device -- the one collecting the answer --
 * finds its own address there, releases the latch and sends nothing; and a poll
 * from any other unknown device while the latch is held is ignored. One device
 * at a time, one answer per device.
 *
 * Every path but the one that sends the leave frees the indication buffer;
 * that one reuses it for the leave command.
 */
void tl_zbMacMlmePollIndicationHandler(void *arg)
{
	mac_mlme_poll_ind_t *pInd = arg;
	tl_zb_normal_neighbor_entry_t *pEntry;

	if (g_zbNwkCtx.joined
	   && !(g_zbInfo.nwkNib.parentInfo & END_DEV_TIMEOUT_REQ_KEEPALIVE_BIT)
	   && pInd->addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		pEntry = nwk_neTblGetByShortAddr(pInd->devAddr.shortAddr);

		if (pEntry) {
			pEntry->timeoutCnt = pEntry->devTimeout;
			pEntry->keepaliveRcvd = 1;
		} else if (nwkUnknownEndDevAddr == NWK_ADDR_UNKNOWN) {
			nwkUnknownEndDevAddr = pInd->devAddr.shortAddr;

			nwkUnknownEndDevRejoin(arg, nwkUnknownEndDevAddr);

			return;
		} else if (nwkUnknownEndDevAddr == pInd->devAddr.shortAddr) {
			nwkUnknownEndDevAddr = NWK_ADDR_UNKNOWN;
		}
	}

	zb_buf_free(arg);
}

/* MLME-SYNC-LOSS.indication: nobody acts on it; the buffer is released. */
void tl_zbMacMlmeSyncLossIndicationHandler(void *pBuf)
{
	zb_buf_free(pBuf);
}

/*
 * A network status indication, assembled into the buffer that will carry it:
 * the address little-endian at the front, the status behind it. Posted rather
 * than called, like everything else on this path, to
 * zdo_nlme_status_indication (NLME-NWK-STATUS.indication).
 */
void tl_zbNwkNlmeNwkStatusInd(void *pBuf, u16 nwkAddr, u8 status)
{
	nlme_nwkStatus_ind_t *pInd = pBuf;

	pInd->status = status;
	pInd->nwkAddr = nwkAddr;

	tl_zbTaskPost(zdo_nlme_status_indication, pBuf);
}

/* NLME-GET is not implemented; the request is ignored and not freed. */
void tl_zbNwkNlmeGetRequestHandler(void *arg)
{
}

/* The NLME-SYNC-LOSS.indication hook; this build does nothing with it. */
void zb_nlme_sync_loss_indication(void *arg)
{
}

/*
 * NLME-SET.request. Only the concentrator flag can be set this
 * way, and the request carries its value in the value-pointer field itself:
 * any non-zero word makes this device a concentrator. The buffer is freed
 * whatever the attribute.
 */
void tl_zbNwkNlmeSetRequestHandler(void *arg)
{
	nlme_set_req_t *pReq = (nlme_set_req_t *)arg;

	if (pReq->nibAttr == NIB_ATTRIBUTE_IS_CONCENTRATOR) {
		g_zbInfo.nwkNib.isConcentrator = (pReq->nibAttrVal != 0);
	}

	zb_buf_free(arg);
}
