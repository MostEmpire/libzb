/*
 * nwk_panid_conflict.c -- PAN identifier conflict detection, reporting and
 * the network update.
 *
 * Two networks on one channel with the same 16-bit PAN id but different
 * extended PAN ids are in conflict (Zigbee spec, "PAN ID Conflict
 * Resolution"). A device that sees the conflict in a beacon either resolves
 * it itself, if it is the network manager, or sends the manager a network
 * report command (3.4.9) listing the PAN ids it can hear. The manager picks a
 * new PAN id no one is using and broadcasts it in a network update command
 * (3.4.10); every device that accepts the update moves to the new PAN id
 * after nwkBroadcastDeliveryTime, by restarting its MAC on it.
 *
 *   tl_zbNwkPanidConflictDetect          is a beacon a conflict?
 *   tl_zbNwkPanidConflictProcess         act on one: report it, or resolve it
 *   tl_zbNwkReportForPanidConflict       send the network report
 *   nwkReportCmdHandler                  the manager receiving a report
 *   tl_zbNwkUpdateForPanidConflict       send the network update
 *   tl_zbNwkNetworkUpdateCmdHandler, nwkUpdateCmdHandler
 *                                        a device receiving the update
 *   tl_zbNwkPanidConflictSetPanidStart, tl_zbNwkPanidConflictSetPanidCb
 *                                        the delayed move to the new PAN id
 *
 * Interface: nwk_panid_conflict.h.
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
#include "zb_storage.h"       /* g_zero_addr */
#include "sdk_af.h"
#include "sdk_drv_hw.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "mac_primitives.h"
#include "nwk_cmd.h"
#include "mac_data_primitives.h"
#include "nwk_frame.h"
#include "sys_diags.h"
#include "nwk_addr_map.h"
#include "nwk_brc.h"
#include "nwk_forward.h"
#include "nwk_hdr.h"
#include "nwk_panid_conflict.h"
#include "ss_zdo_security.h"
#include "zdo_cb_register.h"
#include "sdk_zb_mac.h"

#include "zb_mac_ctx.h"
#include "nwk_ctx.h"
#include "nwk_handles.h"
#include "sdk_nwk.h"

extern tl_zb_mac_ctx_t g_zbMacCtx __attribute__((aligned(4)));	/* this unit sees it 4-aligned */

#include "zb_info.h"

/* The broadcast transaction record, nwk_brcTransEntry_t. */
#include "nwk_broadcast.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "sdk_zb_config.h"
#include "ss_info_base.h"
#include "zdo_callbacks.h"

/*
 * Network report command: the fixed part (the id, the option byte and the
 * extended PAN id), then two bytes per reported PAN id. A network update
 * command is always thirteen bytes: the fixed part, the update id and one
 * new PAN id.
 */
#define NWK_REPORT_CMD_FIXED_LEN        10
#define NWK_REPORT_INFO_SIZE            2
#define NWK_UPDATE_CMD_LEN              13

/* The SDK's zb_af.h. Device type zero is the coordinator. */
#define AF_NODE_DEVICE_TYPE_COORDINATOR         0

/*
 * The application's say in whether a PAN id change is accepted (the ZDO's
 * zdo_af_get_accept_nwk_update_pan_id): zero means it does not care, 0xffff
 * means any id is welcome, and anything else is the one id it will move to.
 */
#define NWK_PANID_ACCEPT_ANY        0xffff

/*
 * The top three bits of a network update's option byte are the update
 * command id; only zero is a PAN id update (the SDK's nwk.h).
 */
#define NWK_UPDATE_CMD_ID_PANID     0

/*
 * The top three bits of a network report's option byte are the report
 * command id; only zero is a PAN id conflict report (the SDK's nwk.h).
 */
#define NWK_REPORT_CMD_ID_PANID_CONFLICT    0

/* Command ids and frame-control values (the SDK's nwk.h). */
#define NWK_CMD_NETWORK_REPORT          0x09
#define NWK_ROUTE_DISCOVERY_ENABLE      1
#define NWK_CMD_NETWORK_UPDATE          0x0a
#define NWK_UPDATE_INFO_CNT             1

/*
 * The largest PAN id a network may move to: Zigbee PAN ids are 0x0000 to
 * 0x3fff (Zigbee specification 3.2.2.3.3), so 0xffff and the rest of the top
 * range are never chosen.
 */
#define NWK_PANID_MAX                   0x3fff

/*
 * The application registers a block of callbacks (zdo_appIndCb_t,
 * zdo_callbacks.h); its network update indication hook allows a PAN id change
 * by answering exactly one.
 */
#define ZDO_NWK_UPDATE_ACCEPTED         1

/* The PAN id change timer, none at boot. */
ev_timer_event_t *panidConflictTimerEvt;ev_timer_event_t *panidConflictTimerEvt;

extern ss_info_base_t ss_ib __attribute__((aligned(4)));   /* this unit sees it 4-aligned */
extern sys_diagnostics_t g_sysDiags __attribute__((aligned(4)));   /* this unit sees it 4-aligned */


/*
 * A network update command arrived. Suppress the duplicates, then act on it.
 *
 * A network update announces a new PAN id to everybody on the old one, so it is
 * sent as a broadcast and every router rebroadcasts it -- which means every
 * router also hears it several times over. This function is the filter, and
 * `nwkUpdateCmdHandler' below it is the part that does the work.
 *
 * The split is worth having because the filter only applies to one of the two
 * ways the command arrives. A broadcast with radius left is a copy that may
 * have been seen before, so it goes through the broadcast timer: a non-zero
 * answer means this one is a repeat, the transaction record that says so is
 * cleared because this copy is finished with, and the buffer is dropped
 * without the update being applied twice.
 *
 * Everything else goes straight through. A unicast update was addressed
 * here deliberately and there is nothing to deduplicate against; a broadcast
 * with no radius left is not going to be rebroadcast either, so it cannot
 * generate the copies the filter exists to catch. In both cases the command is
 * handled on the spot.
 *
 * `arg' is the MCPS-DATA.indication the command arrived in, which is where
 * the payload and its length come from.
 */
void tl_zbNwkNetworkUpdateCmdHandler(void *arg, nwk_hdr_t *pNwkHdr, void *pCmd)
{
	zb_mscp_data_ind_t *pInd = arg;
	nwk_brcTransEntry_t *pBrcEntry;
	u8 *pMsdu;
	u8  hdrLen;
	u8  msduLen;

	pMsdu = pInd->msdu;
	hdrLen = pNwkHdr->frameHdrLen;
	msduLen = pInd->msduLength;

	if ((pNwkHdr->dstAddr & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK
	   && pNwkHdr->radius
	   && nwkBrcTimerStart(pInd, pNwkHdr, pMsdu + hdrLen, msduLen - hdrLen)) {
		pBrcEntry = nwkBrcTransEntryFind(pNwkHdr->srcAddr, pNwkHdr->seqNum);

		if (pBrcEntry) {
			nwkBrcTransTabEntryClear(pBrcEntry);
		}

		zb_buf_free(pInd);

		return;
	}

	nwkUpdateCmdHandler(pInd, pNwkHdr, pCmd);
}


/*
 * A PAN id conflict has been confirmed. Do something about it.
 *
 * Which of the two things depends on who this device is. Only the network
 * manager may change the PAN id; every other device can only say that it saw
 * the conflict, and does so by sending a network report. Comparing the manager
 * address in the NIB against this device's own is the whole of that test, and
 * it is the first thing here because the two paths share nothing else.
 *
 * The manager picks a new PAN id at random from the specification's range,
 * 0x0000-0x3fff, and rejects every id it already knows about. The known list
 * is what the beacons heard on this channel filled in, so choosing one of
 * those would move the network straight into a second conflict. The current
 * PAN id (the one in conflict) and zero are rejected too, and because the
 * draw is a retry loop rather than a search, an unlucky pick simply costs
 * another go round.
 *
 * The loop has no bound: the known list holds at most eight entries out of
 * sixteen thousand, so the draw all but always succeeds first time. A
 * known id jumps straight back to the draw.
 *
 * The NIB's update id (nwkUpdateId) is incremented before the update goes
 * out, so that the update carries the new value. Receivers record the
 * manager's update id (nwkUpdateCmdHandler) but do not compare it with their
 * own before acting.
 */
void tl_zbNwkPanidConflictProcess(void *pBuf)
{
	u16 newPanId;
	u8  i;

	if (likely(g_zbInfo.nwkNib.managerAddr != g_zbInfo.nwkNib.nwkAddr)) {
		tl_zbNwkReportForPanidConflict(pBuf);

		return;
	}

DRAW:
	newPanId = (u16)drv_u32Rand() & NWK_PANID_MAX;

	for (i = 0; i < g_zbNwkCtx.known_panids_cnt; i++) {
		if (g_zbNwkCtx.known_panids[i] == newPanId) {
			goto DRAW;
		}
	}

	if (!newPanId || newPanId == g_zbInfo.nwkNib.panId) {
		goto DRAW;
	}

	g_zbInfo.nwkNib.updateId++;

	tl_zbNwkUpdateForPanidConflict(pBuf, newPanId);
}

/*
 * Put a network report on the wire.
 *
 * A report says "I am seeing this extended PAN id on this PAN id" and carries a
 * list of the conflicting PAN ids after it. The count of that list lives in the
 * low five bits of the option byte, which is why the length is worked out
 * from the option byte rather than passed in: two bytes per id on top of the
 * fixed ten.
 *
 * The option byte goes out whole. Its top three bits are the report command id
 * -- the report frame is itself a family of commands -- so rebuilding it field
 * by field would have to put those back anyway.
 */
void nwkReportCmdSend(void *pBuf, nwk_hdr_t *pNwkHdr, void *arg, u8 handle)
{
	nwkCmd_t *pCmd = arg;
	u8 *pPayload;
	u8  len;

	len = NWK_REPORT_CMD_FIXED_LEN
	      + pCmd->nwkReport.bf.reportInfoCnt * NWK_REPORT_INFO_SIZE;

	pPayload = tl_bufInitalloc(pBuf, len);

	pPayload[0] = pCmd->cmdId;
	pPayload[1] = *(u8 *)&pCmd->nwkReport.options;

	memcpy(pPayload + 2, pCmd->nwkReport.epid, EXT_PANID_LEN);

	memcpy(pPayload + NWK_REPORT_CMD_FIXED_LEN, pCmd->nwkReport.panIds,
	       pCmd->nwkReport.bf.reportInfoCnt * NWK_REPORT_INFO_SIZE);

	((zb_buf_t *)pBuf)->hdr.handle = handle;

	nwk_fwdPacket(pBuf, pNwkHdr, pPayload, len);
}

/*
 * Put a network update on the wire.
 *
 * The mirror of the report, and fixed length where the report is variable:
 * an update carries exactly one new PAN id, so the option byte's count field is
 * not consulted at all and the thirteen bytes are a constant.
 *
 * The update id goes out between the extended PAN id and the new one.
 * Receivers here do not order updates by it: nwkUpdateCmdHandler acts on the
 * first acceptable update and ignores the rest until the change completes.
 */
void nwkUpdateCmdSend(void *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                      u8 handle)
{
	u8 *pPayload;
	u8 *p;

	pPayload = tl_bufInitalloc(pBuf, NWK_UPDATE_CMD_LEN);

	p = pPayload;

	*p++ = pCmd->cmdId;
	*p++ = *(u8 *)&pCmd->nwkUpdate.options;

	memcpy(p, pCmd->nwkUpdate.epid, EXT_PANID_LEN);

	p += EXT_PANID_LEN;

	*p++ = pCmd->nwkUpdate.updateId;

	memcpy(p, &pCmd->nwkUpdate.newPanId, 2);

	((zb_buf_t *)pBuf)->hdr.handle = handle;

	nwk_fwdPacket(pBuf, pNwkHdr, pPayload, NWK_UPDATE_CMD_LEN);
}


/*
 * The wait is over: adopt the new PAN id.
 *
 * This is a timer callback and it always cancels its own timer -- the
 * change happens once, and the handle is cleared on every path including the
 * one where no buffer could be had. Leaving it armed after a failed allocation
 * would retry a change the rest of the network has already been told about.
 *
 * The PAN id is changed by asking the MAC to start again on it. That is the
 * only way to change it: the MAC owns the PAN id, and an MLME-START request
 * with the new one is what makes the radio filter on it and the beacons
 * advertise it. Everything else in the request restates what the device is
 * already doing -- the same channel, no beacons, coordinator or not according
 * to the node type -- so that starting again changes exactly one thing.
 *
 * The network state goes to PAN id conflict resolution before the request
 * goes out, which is what tells tl_zbMacMlmeStartConfirmHandler to copy only
 * the PAN id out of the confirm and to report a network status rather than a
 * formation confirm.
 *
 * The diagnostics counter is bumped last. It counts PAN id changes actually
 * made, not conflicts seen -- `panIdConflict' next to it counts those -- so it
 * belongs after the request rather than before it.
 */
s32 tl_zbNwkPanidConflictSetPanidCb(void *arg)
{
	zb_mac_mlme_start_req_t *pReq;

	pReq = zb_buf_allocate();

	if (pReq) {
		pReq->panId = g_zbNwkCtx.new_panid;
		pReq->logicalChannel = g_zbMacCtx.curChannel;
		pReq->beaconOrder = ZB_TURN_OFF_ORDER;
		pReq->panCoordinator =
			(af_nodeDevTypeGet() == AF_NODE_DEVICE_TYPE_COORDINATOR);
		pReq->superframeOrder = ZB_TURN_OFF_ORDER;
		pReq->batteryLifeExt = 0;
		pReq->coordRealignment = 0;

		g_zbNwkCtx.state = NLME_STATE_PANID_CONFLICT_RESOLUTION;

		tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_START_REQ, pReq);

		g_sysDiags.panIdModified++;
	}

	panidConflictTimerEvt = 0;

	return -1;
}

/*
 * Arm the timer that will adopt the new PAN id.
 *
 * The delay is the broadcast delivery time (nwkBroadcastDeliveryTime), and that is the whole design:
 * the update announcing the new id has just been broadcast, and this device
 * must not move to it until that broadcast has had time to reach everybody.
 * Changing early would leave the network split between the two ids for as long
 * as the stragglers took to hear.
 *
 * An already-armed timer is left alone rather than restarted. A second
 * update arriving inside the window is the same change being re-announced, and
 * restarting the timer on it would push the adoption further out every time a
 * repeat arrived.
 */
void tl_zbNwkPanidConflictSetPanidStart(void)
{
	if (panidConflictTimerEvt) {
		return;
	}

	panidConflictTimerEvt =
		ev_timer_taskPost(tl_zbNwkPanidConflictSetPanidCb, 0,
		                  g_zbInfo.nwkNib.nwkBroadcastDeliveryTime);
}


/*
 * Is this beacon a PAN id conflict? Returns non-zero if it is.
 *
 * A conflict is another network using our PAN id with a different extended
 * PAN id. The short PAN id is sixteen bits and chosen at random, so two
 * networks colliding on one is expected; the extended id is the eight-byte
 * identity that actually distinguishes them.
 *
 * Three answers, in the order the tests are cheapest. A different PAN id is not
 * a conflict at all and is the common case, so it goes first. An all-zero
 * extended PAN id is reported as a conflict: a beacon that does not say who
 * it is cannot be shown to be us, and treating unknown as harmless is how two
 * networks stay collided. Otherwise it comes down to whether the extended id is
 * ours.
 */
u8 tl_zbNwkPanidConflictDetect(u16 panId, u8 *pExtPanId)
{
	if (g_zbInfo.nwkNib.panId != panId) {
		return 0;
	}

	if (memcmp(pExtPanId, g_zero_addr, EXT_PANID_LEN) == 0) {
		return 1;
	}

	return memcmp(pExtPanId, g_zbInfo.nwkNib.extPANId, EXT_PANID_LEN) != 0;
}

/*
 * A network update says the PAN id is changing. Decide whether to follow it.
 *
 * Four tests, and a frame that fails any of them is dropped without a trace --
 * there is no error path because there is no error: an update meant for
 * somebody else is not a fault.
 *
 * Already following one. The received flag is set the moment an update is
 * accepted and stays set until the change completes, so a second update inside
 * the window is ignored. That is what stops the adoption timer being restarted
 * by every repeat of the same broadcast.
 *
 * Not a PAN id update. The top three bits of the option byte are an update
 * command id and only zero means the PAN id; the rest of the family is not
 * handled here.
 *
 * Not our network. The update names the extended PAN id it applies to, and
 * a device on a different network must not follow it -- which is the whole
 * point of carrying the extended id: the short one is about to change and
 * cannot identify anybody.
 *
 * Not the id the application will accept. The application gets a veto,
 * three-valued: no opinion, any id, or one specific id. The accessor is
 * called once per test rather than once and kept.
 *
 * Accepting sets two flags and remembers the new id: the received flag above,
 * and the conflict flag that stops this device raising a conflict of its own
 * about a collision it is already resolving. Then the adoption timer is armed.
 *
 * The update id is only taken from the network manager. Anybody may relay
 * an update -- that is how a broadcast works -- but only the manager's copy is
 * authoritative about the sequence number, and taking it from a relay would let
 * a stale rebroadcast raise this device's idea of how current it is.
 */
void nwkUpdateCmdHandler(void *arg, nwk_hdr_t *pNwkHdr, void *cmd)
{
	nwkCmd_t *pCmd = cmd;

	if (g_zbNwkCtx.panidUpdateRecv
	   || pCmd->nwkUpdate.bf.updateCmdId != NWK_UPDATE_CMD_ID_PANID
	   || memcmp(pCmd->nwkUpdate.epid, g_zbInfo.nwkNib.extPANId,
	             EXT_PANID_LEN) != 0) {
		zb_buf_free(arg);

		return;
	}

	if (zdo_af_get_accept_nwk_update_pan_id()
	   && zdo_af_get_accept_nwk_update_pan_id() != NWK_PANID_ACCEPT_ANY
	   && zdo_af_get_accept_nwk_update_pan_id() != pCmd->nwkUpdate.newPanId) {
		zb_buf_free(arg);

		return;
	}

	g_zbNwkCtx.panidUpdateRecv = 1;
	g_zbNwkCtx.panIdConflict = 1;
	g_zbNwkCtx.new_panid = pCmd->nwkUpdate.newPanId;

	tl_zbNwkPanidConflictSetPanidStart();

	if (pNwkHdr->srcAddr == g_zbInfo.nwkNib.managerAddr) {
		g_zbInfo.nwkNib.updateId = pCmd->nwkUpdate.updateId;
	}

	zb_buf_free(arg);
}

/*
 * Somebody has reported a PAN id conflict to us. Pick the new id and announce
 * it.
 *
 * This is the network manager's side of the report that
 * tl_zbNwkReportForPanidConflict sends, and it does the same draw
 * tl_zbNwkPanidConflictProcess does -- with one more list to avoid.
 *
 * The draw is from 0x0000-0x3fff. The reporter sends the ids it can see, and
 * those are rejected as well as the ones this device knows about. That is the reason a report carries a list
 * at all: the manager cannot hear what the reporter hears, so without the list
 * it could pick an id that is free here and already taken over there, and the
 * conflict would simply move.
 *
 * The list is read as pairs of bytes out of the frame rather than as halfwords,
 * because it is still in the receive buffer at whatever offset the payload
 * landed on and there is no alignment to promise.
 *
 * The conflict flag is set before the draw, not after, so a second report
 * arriving while this one is being answered is dropped at the top rather than
 * starting a second draw. A report that arrives when the flag is already set is
 * a duplicate of the conflict being dealt with.
 *
 * The update id goes up here rather than in the sender: this is the point at
 * which the network's PAN id is decided, and the id has to be current before
 * the announcement carrying it is built.
 */
void nwkReportCmdHandler(void *pBuf, void *cmd)
{
	nwkCmd_t *pCmd = cmd;
	u16 newPanId;
	u8  i;

	if (g_zbNwkCtx.panIdConflict
	   || pCmd->nwkReport.bf.reportCmdId
	      != NWK_REPORT_CMD_ID_PANID_CONFLICT) {
		goto DROP;
	}

	g_zbNwkCtx.panIdConflict = 1;

DRAW:
	newPanId = (u16)drv_u32Rand() & NWK_PANID_MAX;

	for (i = 0; i < g_zbNwkCtx.known_panids_cnt; i++) {
		if (g_zbNwkCtx.known_panids[i] == newPanId) {
			goto DRAW;
		}
	}

	for (i = 0; i < pCmd->nwkReport.bf.reportInfoCnt; i++) {
		if (newPanId == pCmd->nwkReport.panIds[i * 2]
		               + (pCmd->nwkReport.panIds[i * 2 + 1] << 8)) {
			goto DRAW;
		}
	}

	if (!newPanId || newPanId == g_zbInfo.nwkNib.panId) {
		goto DRAW;
	}

	g_zbInfo.nwkNib.updateId++;

	tl_zbNwkUpdateForPanidConflict(pBuf, newPanId);

	return;

DROP:
	zb_buf_free(pBuf);
}

/*
 * The frame control of the two PAN id conflict commands: nwk_cmdFrameCtrlSet's
 * (nwk_hdr.h) with route discovery enabled, and the source IEEE address
 * carried.
 */
static inline __attribute__((always_inline)) void
nwk_panidCmdFrameCtrlSet(nwk_hdr_t *pNwkHdr)
{
	u8 security = nwk_cmdSecurity();

	pNwkHdr->frameControl.frameType = FRAME_TYPE_COMMAND;
	pNwkHdr->frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	pNwkHdr->frameControl.discRoute = NWK_ROUTE_DISCOVERY_ENABLE;
	pNwkHdr->frameControl.srcIEEEAddr = 1;
	pNwkHdr->frameControl.dstIEEEAddr = 0;
	pNwkHdr->frameControl.security = security;
}

/*
 * Tell the network manager that we can see a PAN id conflict.
 *
 * A device that is not the manager cannot change the PAN id, so all it can do
 * is say what it sees -- and what it sends is the list of PAN ids it knows
 * about, taken straight out of the network context. That list is what the
 * manager needs and cannot get for itself: it will pick an id that is free at
 * both ends, and it can only do that if it is told what is taken here.
 *
 * The list is passed as a pointer into the context rather than copied. The
 * command is consumed by nwkReportCmdSend before this function returns, so a
 * copy would be the same thirty-two bytes somewhere else and would need the
 * stack to hold them.
 *
 * The report goes to the manager address from the NIB and is sent with
 * route discovery enabled, because a device raising a conflict may well have no
 * route to the manager -- the network it is arguing about is the one it would
 * have to route across.
 *
 * The manager's extended address goes in the header when the address map knows
 * it, and the flag is set only then. This is the same lookup-and-flag pair
 * nwkRouteRecordInitiation makes, and for the same reason: a frame claiming an
 * all-zero IEEE address is worse than one claiming none.
 *
 * The report command id in the option byte is set to zero explicitly, after
 * the count, although the clear has already made it zero. The radius is twice
 * nwkMaxDepth.
 */
void tl_zbNwkReportForPanidConflict(void *pBuf)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	u16 idx;

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	nwk_panidCmdFrameCtrlSet(&nwkHdr);

	nwkHdr.dstAddr = g_zbInfo.nwkNib.managerAddr;
	nwkHdr.srcAddr = g_zbInfo.nwkNib.nwkAddr;

	if (tl_zbExtAddrByShortAddr(nwkHdr.dstAddr, nwkHdr.dstIeeeAddr, &idx) == 0) {
		nwkHdr.frameControl.dstIEEEAddr = 1;
	}

	memcpy(nwkHdr.srcIeeeAddr, g_zbInfo.macPib.extAddress, EXT_PANID_LEN);

	nwkHdr.radius = g_zbInfo.nwkNib.maxDepth * 2;
	nwkHdr.seqNum = g_zbInfo.nwkNib.seqNum++;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	cmd.cmdId = NWK_CMD_NETWORK_REPORT;
	cmd.nwkReport.bf.reportInfoCnt = g_zbNwkCtx.known_panids_cnt;
	cmd.nwkReport.bf.reportCmdId = NWK_REPORT_CMD_ID_PANID_CONFLICT;

	memcpy(cmd.nwkReport.epid, g_zbInfo.nwkNib.extPANId, EXT_PANID_LEN);

	cmd.nwkReport.panIds = (u8 *)g_zbNwkCtx.known_panids;

	nwkReportCmdSend(pBuf, &nwkHdr, &cmd, NWK_INTERNAL_NETWORK_REPORT_CMD_HANDLE);
}

/*
 * Announce the new PAN id to the whole network.
 *
 * The manager's side of the change, and the counterpart of
 * nwkUpdateCmdHandler, which is what every other device does with this frame.
 *
 * The new id is written into the network context first, before the frame is
 * even built. This device has to adopt it too, and doing that here rather than
 * on the way out means the value is recorded whatever happens to the frame --
 * including the case below where the application refuses and no frame is sent
 * at all.
 *
 * It goes to all devices, not to routers only, because an end device on the
 * old id has to follow it as much as a router does -- it is the id its parent
 * will be filtering on. Route discovery is enabled for the same reason the
 * report enables it: the network is about to change identity underneath any
 * route that exists.
 *
 * The application gets a veto, and the shape of the test is worth reading
 * carefully: no callback list, or no hook in it, both mean send. Only a
 * registered hook answering something other than accepted stops the frame, and
 * then the buffer is freed rather than being left to leak. An application that
 * has not asked to be consulted is not treated as having refused.
 *
 * The update carries the update id from the NIB, which nwkReportCmdHandler
 * incremented before calling here. The count field is one because exactly one
 * new id is being announced -- the field exists for the report, which carries a
 * list, and an update always carries a single value.
 */
void tl_zbNwkUpdateForPanidConflict(void *pBuf, u16 newPanId)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	u8 accepted = ZDO_NWK_UPDATE_ACCEPTED;

	g_zbNwkCtx.new_panid = newPanId;

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	nwk_panidCmdFrameCtrlSet(&nwkHdr);

	NWK_CMD_HDR_FILL(&nwkHdr, NWK_BROADCAST_ALL_DEVICES,
	                 g_zbInfo.nwkNib.nwkAddr, g_zbInfo.nwkNib.maxDepth * 2);

	cmd.cmdId = NWK_CMD_NETWORK_UPDATE;
	cmd.nwkUpdate.bf.updateCmdId = NWK_UPDATE_CMD_ID_PANID;
	cmd.nwkUpdate.bf.updateInfoCnt = NWK_UPDATE_INFO_CNT;

	memcpy(cmd.nwkUpdate.epid, g_zbInfo.nwkNib.extPANId, EXT_PANID_LEN);

	cmd.nwkUpdate.updateId = g_zbInfo.nwkNib.updateId;
	cmd.nwkUpdate.newPanId = newPanId;

	if (zdoAppIndCbLst && zdoAppIndCbLst->zdpNwkUpdateIndCb) {
		accepted = zdoAppIndCbLst->zdpNwkUpdateIndCb(cmd.nwkUpdate.epid);
	}
	if (accepted != ZDO_NWK_UPDATE_ACCEPTED) {
		zb_buf_free(pBuf);
	} else {
		nwkUpdateCmdSend(pBuf, &nwkHdr, &cmd, NWK_INTERNAL_NETWORK_UPDATE_CMD_PAN_ID_UPDATE_HANDLE);
	}
}
