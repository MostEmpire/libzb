/*
 * zdo_nwk_manager.c -- the ZDO network manager: discovery, join, rejoin,
 * leave, and the NLME confirms and indications.
 *
 * This is the part of the ZigBee Device Object that drives the network layer
 * through the NLME service primitives (Zigbee specification 3.2.2) on the
 * device's behalf:
 *
 *   - requests: NLME-NETWORK-DISCOVERY (with an automatic retry timer),
 *     NLME-JOIN for association and for rejoin, NLME-PERMIT-JOINING,
 *     NLME-SYNC (polling the parent), NLME-RESET;
 *   - confirms: discovery (which goes on to try the candidate networks one by
 *     one), join (which waits for the trust centre's transport-key before
 *     completing, or starts routing), start-router, formation, leave, sync,
 *     energy scan (answered as a Mgmt_NWK_Update notify), reset;
 *   - indications: a child joining (handed to the security service for
 *     authentication), a neighbour leaving (forwarded to the trust centre as
 *     an APSME-UPDATE-DEVICE when it was our child), network status;
 *   - the rejoin backoff schedule, the poll-rate timer and the timeout for
 *     trust-centre authentication after a join.
 *
 * Every path ends in zdo_startup_complete, which reports the result to the
 * application through the ZDO callback table (zdo_callbacks.h). The state is
 * g_zdo_nwk_manager and zdo_mgmt_nwk_flag. Interface: zdo_nwk_manager.h.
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
 * This unit declares zb_info_save itself (below), so it opts out of the
 * shared prototype in zb_initialize.h. Must precede every #include.
 */
#define ZB_INFO_SAVE_OWN_DECL
#include "fw.h"
#include "zb_storage.h"       /* g_zero_addr, g_invalid_addr */
#include "sdk_af.h"
#include "sdk_drv_hw.h"
#include "sdk_drv_nv.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "aps_binding.h"
#include "aps_ib.h"
#include "nwk_accessors.h"
#include "nwk_addr_conflict.h"
#include "nwk_link_status.h"
#include "nwk_neighbor.h"
#include "nwk_routing_find.h"
#include "ss_aps_security.h"
#include "ss_zdoSecurityME.h"
#include "nwk_ctx.h"
#include "sdk_nwk.h"
#include "sdk_zdo.h"
#include "zdo_nwk_manager.h"
#include "sdk_zb_mac.h"
#include "zb_initialize.h"
#include "zdo_cb_register.h"
#include "zdp_services.h"

extern aps_pib_attributes_t aps_ib __attribute__((aligned(4))); /* alignment view: this unit sees it 4-aligned */
#include "zb_info.h"

/*
 * The NLME primitives this unit builds and reads (nwk_nlme_types.h), the ZDO
 * and security-service ones (ss_zdo_types.h), and the address-table NV record
 * (nwk_addr_map.h).
 */
#include "nwk_nlme_types.h"
#include "ss_zdo_types.h"
#include "nwk_addr_map.h"
#include "mac.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "sdk_zb_config.h"
#include "ss_info_base.h"
#include "zdo_callbacks.h"
#include "nwk_primitives.h"
#include "sdk_ss.h"            /* SS_DEV_LEFT */
#include "sdk_ev.h"            /* sys_exceptionPost */

/* The rejoin backoff's first wait is a random 0..999 ms. */
#define ZDO_REJOIN_BACKOFF_SPREAD_MS    1000

/*
 * security_service.h. The status of the APSME-UPDATE-DEVICE request built
 * from a join indication; zero, and left zero by the memset.
 */
#define SS_STANDARD_DEV_SECURED_REJOIN      0

/*
 * The status zdo_auth_check_timer_cb reports: the device joined a network
 * and the trust centre never authenticated it. No SDK header names 0xf3.
 */
#define ZDO_STARTUP_AUTH_TIMEOUT    0xf3

/*
 * How long to wait before tearing the network state down after a leave, in
 * units of the passive-ack timeout. One more period than
 * NWK_MAX_BROADCAST_RETRIES (three), as margin for the leave broadcast to be
 * delivered.
 */
#define NWK_LEAVE_DELIVERY_PERIODS      4

#define NLME_STATE_LEAVING              3

/* zdo_api.h. */
#define ZDO_NOT_PERMITTED               0x8b

/*
 * zdo_api.h. Not a ZDP status from the specification; it is what an orphan
 * scan that found nothing reports.
 */
#define ZDO_NETWORK_LOST                0x60

/*
 * How often to poll the parent while waiting to be authenticated, in
 * milliseconds. Short, because the point of the wait is to pick up the
 * transport-key as soon as the trust centre sends it.
 */
#define ZDO_POLL_RATE_AWAIT_AUTH        500

/* The start-device confirm's success status (zdo_startDevCnf_t, its first byte). */
#define ZDO_STARTUP_SUCCESS         0

/* The rejoin intervals are kept in seconds and the timer wants milliseconds. */
#define ZDO_MS_PER_SECOND               1000

/* A timer callback returning this stops the timer rather than re-arming it. */
#define ZDO_TIMER_STOP                  (-1)

/* The rejoin backoff iteration counter saturates rather than wrapping. */
#define ZDO_BACKOFF_ITERATION_MAX       0xffff

/*
 * The line number zdo_reset_req reports with its buffer-overflow exception;
 * the SDK's ZB_EXCEPTION_POST would pass its own __LINE__ there (sdk_ev.h).
 */
#define ZDO_RESET_REQ_NO_BUF_SRC_LINE           50

/* The network manager's state, zero-filled at boot. */
zdo_nwk_manager_t g_zdo_nwk_manager __attribute__((aligned(4)));
u8 zdo_mgmt_nwk_flag;

extern zdo_nwk_manager_t g_zdo_nwk_manager __attribute__((aligned(4)));   /* alignment view: this unit sees it 4-aligned */

/*
 * The NLME-DIRECT-JOIN.confirm. The result is of no interest; the handler
 * exists so that the buffer the confirm arrived in is released.
 */
void zdo_nlme_direct_join_confirm(void *pBuf)
{
	zb_buf_free(pBuf);
}

/* The NLME-PERMIT-JOINING.confirm: likewise, only the buffer to release. */
void zdo_permit_join_confirm(void *pBuf)
{
	zb_buf_free(pBuf);
}

/*
 * The poll-rate timer: send an NLME-SYNC.request to poll the parent.
 * Returning zero keeps the timer running (a repeat is cancelled by returning
 * -1), so the poll goes out every period for as long as the timer is armed.
 */
s32 pollRateCb(void *arg)
{
	zdo_syncReq();

	return 0;
}

/*
 * Post an NLME-PERMIT-JOINING.request for `duration' seconds (0 closes the
 * network, 0xff opens it indefinitely). Returns ZDO_INSUFFICIENT_SPACE when no
 * buffer is free, since the request was never made, and ZDO_SUCCESS
 * otherwise.
 */
u8 zdo_nlme_permit_join(u8 duration)
{
	u8 *pReq = zb_buf_allocate();

	if (!pReq) {
		return ZDO_INSUFFICIENT_SPACE;
	}

	pReq[0] = duration;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_PERMIT_JOINING_REQ, pReq);

	return ZDO_SUCCESS;
}

/*
 * Stop the rejoin backoff. The timer is cancelled only if it is armed and the
 * three counters are cleared unconditionally, so calling this when no rejoin
 * is in progress is safe and returns the backoff to its starting state.
 */
void zdo_rejoin_backoff_timer_stop(void)
{
	if (g_zdo_nwk_manager.backoffTimerEvt) {
		ev_timer_taskCancel(&g_zdo_nwk_manager.backoffTimerEvt);
	}

	g_zdo_nwk_manager.rejoinTimes = 0;
	g_zdo_nwk_manager.backoffIteration = 0;
	g_zdo_nwk_manager.backoffTime = 0;
}

/*
 * Ask the network layer to poll the parent (NLME-SYNC.request, track = 0).
 * Returns ZDO_INSUFFICIENT_SPACE when no buffer is free, ZDO_SUCCESS
 * otherwise.
 */
u8 zdo_syncReq(void)
{
	u8 *pReq = zb_buf_allocate();

	if (!pReq) {
		return ZDO_INSUFFICIENT_SPACE;
	}

	pReq[0] = 0;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_SYNC_REQ, pReq);

	return ZDO_SUCCESS;
}

/*
 * The NLME-ED-SCAN.confirm, the energy scan a Mgmt_NWK_Update_req asked for.
 * The pending flag is both the guard and the record: if it is not set, the
 * confirm is dropped without freeing anything -- the buffer belongs to
 * whoever did ask. If it is set, it is cleared before the
 * Mgmt_NWK_Update_notify is posted, so a second confirm for the same request
 * cannot send a second response.
 */
void zdo_nlme_ed_scan_confirm(void *pBuf)
{
	if (zdo_mgmt_nwk_flag & ZDO_MGMT_NWK_UPDATE_PENDING) {
		zdo_mgmt_nwk_flag &= ~ZDO_MGMT_NWK_UPDATE_PENDING;

		tl_zbTaskPost(zdo_nwkUpdateNotifyRespSend, pBuf);
	}
}

/*
 * The NLME-RESET.confirm: tell the application through zdpResetCnfCb if it
 * registered one. The buffer is freed on every path, including when no
 * callback or no callback table is registered: the confirm buffer belongs to
 * the stack and the callback only gets to look at it.
 */
void zdo_reset_confirm_cb(void *pBuf)
{
	if (zdoAppIndCbLst && zdoAppIndCbLst->zdpResetCnfCb) {
		zdoAppIndCbLst->zdpResetCnfCb(pBuf);
	}

	zb_buf_free(pBuf);
}

/*
 * Post an NLME-NETWORK-DISCOVERY.request for the given channels and scan
 * duration.
 *
 * The request is copied into a buffer rather than posted by pointer, because
 * the caller's copy is on its stack: tl_zbPrimitivePost queues the pointer
 * and returns, and the network layer reads it later.
 *
 * Nothing is reported if the allocation fails; the discovery is simply not
 * started, and the commissioning state machine that asked for it relies on
 * its own timeout.
 */
void zdo_nwk_disc_req_send(nlme_nwkDisc_req_t *pReq)
{
	nlme_nwkDisc_req_t *pBuf = zb_buf_allocate();

	if (pBuf) {
		pBuf->scanChannels = pReq->scanChannels;
		pBuf->scanDuration = pReq->scanDuration;

		tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_NWK_DISCOVERY_REQ, pBuf);
	}
}

/*
 * The status byte at the head of an incoming NLME confirm. The buffer is
 * rewritten in place as an outgoing zdo_startDevCnf_t (ss_zdo_types.h), so
 * the two views are kept as distinct types.
 */
typedef struct {
	u8 status;                  /* +0 */
} nlme_cnfIn_t;

/*
 * A router has started, or a network has been formed: rewrite the confirm in
 * place as a start-device confirm and post it to zdo_startup_complete.
 * Forming a network and starting to route on an existing one reach the same
 * state and are reported to the application the same way.
 *
 * On failure only the status is passed on; the channel, PAN id and short
 * address are filled in only on success, so they never carry a previous
 * network's values as if they were current.
 */
static inline __attribute__((always_inline)) void
zdo_nwkStartedConfirm(void *arg)
{
	zdo_startDevCnf_t *pCnf = arg;
	nlme_cnfIn_t *pIn = arg;
	u8 status = pIn->status;

	pCnf->status = status;

	if (status == 0) {
		pCnf->channel = g_zbInfo.macPib.phyChannelCur;
		pCnf->panId = g_zbInfo.macPib.panId;
		pCnf->shortAddress = g_zbInfo.macPib.shortAddress;
	}

	tl_zbTaskPost(zdo_startup_complete, pCnf);
}

/* The NLME-START-ROUTER.confirm: see zdo_nwkStartedConfirm. */
void zdo_nlme_start_router_confirm(void *arg)
{
	zdo_nwkStartedConfirm(arg);
}

/* The NLME-NETWORK-FORMATION.confirm: see zdo_nwkStartedConfirm. */
void zdo_network_formation_confirm(void *arg)
{
	zdo_nwkStartedConfirm(arg);
}

/*
 * Arm the wait before the first rejoin attempt.
 *
 * An already-running timer is left alone, so a second caller does not
 * restart the wait and postpone the attempt indefinitely; and a rejoin count
 * of zero means this device is not configured to rejoin at all.
 *
 * The delay is a random spread up to a second with no fixed part: every
 * device that lost the same parent would otherwise come back at the same
 * moment, and that collision is what the backoff exists to avoid.
 *
 * The three counters are cleared first, as this is the start of a fresh
 * attempt.
 */
void zdo_rejoin_backoff_timer_start(void)
{
	if (g_zdo_nwk_manager.backoffTimerEvt) {
		return;
	}

	if (!zdo_af_get_rejoin_times()) {
		return;
	}

	g_zdo_nwk_manager.rejoinTimes = 0;
	g_zdo_nwk_manager.backoffIteration = 0;
	g_zdo_nwk_manager.backoffTime = 0;

	g_zdo_nwk_manager.backoffTimerEvt =
		ev_timer_taskPost(zdo_rejoin_backOff_cb, 0,
		                  (u16)drv_u32Rand() % ZDO_REJOIN_BACKOFF_SPREAD_MS);
}

/*
 * The NLME-SYNC.confirm (nwk_nlme_types.h, one byte): a poll of the parent
 * finished. The application's zdoNlmeSyncCnfCb gets a copy of the confirm on
 * the stack, and the buffer is freed afterwards regardless.
 *
 * Any status but MAC NO_ACK clears the byte at +25 of g_zdo_nwk_manager:
 * success, or a poll that never went out, means the parent is not known to be
 * unresponsive.
 */
void zdo_nlme_sync_confirm(void *arg)
{
	nlme_sync_cnf_t *pCnf = arg;

	if (zdoAppIndCbLst && zdoAppIndCbLst->zdoNlmeSyncCnfCb) {
		nlme_sync_cnf_t cnf;

		cnf.status = pCnf->status;

		zdoAppIndCbLst->zdoNlmeSyncCnfCb(&cnf);
	}

	if (pCnf->status != MAC_STA_NO_ACK) {
		g_zdo_nwk_manager.unusedAfterRejoinTimes = 0;
	}

	zb_buf_free(pCnf);
}

/*
 * The NLME-JOIN.indication: a device has joined through us, and the trust
 * centre has to authenticate it (Zigbee specification 4.6.3.2).
 *
 * The indication is rewritten in place into the ss_zdoChildAuthReq_t
 * (ss_zdo_types.h: an APSME-UPDATE-DEVICE.request plus the two rejoin flags)
 * that ss_zdoChildAuthStart wants. It is built on the stack first and copied
 * back over the buffer because the two layouts overlap -- the joining
 * device's IEEE address is at +0 going in and at +8 coming out.
 *
 * `dstAddr' is left all zero: the destination is the trust centre, which
 * ss_zdoChildAuthStart fills in from the security material it holds.
 * `status' is left zero too, SS_STANDARD_DEV_SECURED_REJOIN, the default the
 * authorisation path refines from the two rejoin flags. The indication's
 * capabilityInfo is dropped; the network layer has already recorded it in
 * the neighbour table.
 */
void zdo_nlme_join_indication(void *arg)
{
	nlme_join_ind_t *pInd = arg;
	ss_zdoChildAuthReq_t req;

	memset(&req, 0, sizeof(req));

	req.devShortAddr = pInd->nwkAddr;
	req.rejoinNwk = pInd->rejoinNwk;
	req.secureRejoin = pInd->secureRejoin;

	memcpy(req.devAddr, pInd->extAddr, sizeof(req.devAddr));
	memcpy(pInd, &req, sizeof(req));

	ss_zdoChildAuthStart(pInd);
}

/*
 * The NLME-NETWORK-DISCOVERY.confirm. Decide whether to act on it or wait.
 *
 * Discovery is issued more than once by design -- a beacon can be missed --
 * so a confirm is acted on only when the configured number of scan attempts
 * has been used up; until then it is discarded and the next scan left to
 * run. Zero attempts means no limit was set, and then every confirm is acted
 * on.
 *
 * On the last attempt the retry timer is cancelled before joining, or it
 * would fire during association and start a discovery underneath it, and the
 * attempt counter goes back to zero. The confirm then goes to
 * zdo_nwk_candidateAssociateJoinStart, which tries the networks it lists.
 */
void zdo_nlme_network_discovery_confirm_cb(void *arg)
{
	if (zdo_af_get_scan_attempts() != 0 &&
	    g_zdo_nwk_manager.discoveryAttempts < zdo_af_get_scan_attempts() - 1) {
		zb_buf_free(arg);

		return;
	}

	if (g_zdo_nwk_manager.discoveryTimerEvt) {
		ev_timer_taskCancel(&g_zdo_nwk_manager.discoveryTimerEvt);
	}

	g_zdo_nwk_manager.discoveryAttempts = 0;

	zdo_nwk_candidateAssociateJoinStart(arg);
}

/*
 * Set how often this end device polls its parent, in milliseconds.
 *
 * A device whose receiver stays on when idle does not poll at all, and
 * nothing is done for it.
 *
 * Asking for the rate already set is a no-op only if the poll timer is
 * running: after a rejoin the stored rate survives but the timer does not,
 * so a caller asking for "the same rate" must be able to start it again.
 *
 * A rate of zero stops polling and cancels the timer. A non-zero rate with
 * the timer already running re-arms that timer with the new period; with no
 * timer, one is created.
 */
void zdo_set_pollRate(u32 newRate)
{
	if (g_zbInfo.macPib.rxOnWhenIdle) {
		return;
	}

	if (zdo_af_get_syn_rate() == newRate && g_zdo_nwk_manager.pollTimerEvt) {
		return;
	}

	zdo_af_set_syn_rate(newRate);

	if (newRate != 0) {
		if (g_zdo_nwk_manager.pollTimerEvt) {
			ev_on_timer(g_zdo_nwk_manager.pollTimerEvt, newRate);

			return;
		}

		g_zdo_nwk_manager.pollTimerEvt =
		    ev_timer_taskPost(pollRateCb, 0, newRate);

		return;
	}

	if (g_zdo_nwk_manager.pollTimerEvt) {
		ev_timer_taskCancel(&g_zdo_nwk_manager.pollTimerEvt);
	}
}

/*
 * The trust centre never finished authenticating us after a join: give up on
 * this network and report ZDO_STARTUP_AUTH_TIMEOUT.
 *
 * The address map and the neighbour table are both emptied, so that nothing
 * learned during a join that was never authorised survives into the next
 * attempt.
 *
 * The buffer arrives holding the NLME-JOIN.confirm and leaves holding a
 * start-device confirm. The two overlap -- the short address is at +0 going
 * in and at +4 coming out -- so both fields are read before either is
 * written. The PAN id is taken from the MAC PIB, as the join confirm carries
 * none.
 *
 * Clears the parked buffer and timer handle and returns -1, so the one-shot
 * timer that called this does not fire again.
 */
s32 zdo_auth_check_timer_cb(void *arg)
{
	nlme_join_cnf_t *pIn = arg;
	zdo_startDevCnf_t *pCnf = arg;
	u16 nwkAddr = pIn->nwkAddr;
	u8  activeChannel = pIn->activeChannel;

	tl_zbNwkAddrMapInit();
	tl_zbNeighborTableInit();

	pCnf->status = ZDO_STARTUP_AUTH_TIMEOUT;
	pCnf->panId = g_zbInfo.macPib.panId;
	pCnf->channel = activeChannel;
	pCnf->shortAddress = nwkAddr;

	tl_zbTaskPost(zdo_startup_complete, pCnf);

	g_zdo_nwk_manager.authCheckCnfBuf = 0;
	g_zdo_nwk_manager.authCheckTimerEvt = 0;

	return -1;
}

/*
 * Declared here with an argument, unlike its definition. The argument is
 * dead: zb_info_save ignores it.
 */
void  zb_info_save(u8 unused);

/*
 * The NLME-NWK-STATUS.indication.
 *
 * An address conflict is handed to tl_zbNwkStatusAddrConflictInd without
 * freeing, as that handler builds its response in the buffer.
 *
 * A PAN identifier update means the network has moved and the PAN id
 * conflict this device was tracking is over: the network state goes to idle
 * and the conflict flag, the update-received flag, the count of PAN ids seen
 * and the table of them are all cleared. The buffer is freed and then the
 * network information saved to flash.
 *
 * Any other status is not acted on; the buffer is freed.
 */
void zdo_nlme_status_indication(void *pBuf)
{
	nlme_nwkStatus_ind_t *pInd = pBuf;

	if (pInd->status == NWK_COMMAND_STATUS_ADDRESS_CONFLICT) {
		tl_zbNwkStatusAddrConflictInd(pBuf);

		return;
	}

	if (pInd->status != NWK_COMMAND_STATUS_PAN_IDENTIFIER_UPDATE) {
		zb_buf_free(pBuf);

		return;
	}

	g_zbNwkCtx.state = NLME_STATE_IDLE;
	g_zbNwkCtx.panIdConflict = 0;
	g_zbNwkCtx.panidUpdateRecv = 0;
	g_zbNwkCtx.known_panids_cnt = 0;

	memset(g_zbNwkCtx.known_panids, 0, sizeof(g_zbNwkCtx.known_panids));

	zb_buf_free(pBuf);

	zb_info_save(0);
}

/*
 * The discovery retry timer: issue the next automatic network discovery, if
 * there is one left to issue. Returns -1 to stop the timer, 0 to let it fire
 * again.
 *
 * Zero configured scan attempts means automatic discovery is switched off;
 * the timer handle is cleared on that path, as the timer is about to stop.
 * Otherwise the attempt counter is incremented, and while it is below the
 * configured number a discovery goes out with the scan parameters
 * zdo_nwk_discovery_Start stored in the network context.
 */
s32 zdo_nwk_disc_req_auto(void)
{
	nlme_nwkDisc_req_t req;
	u8 attempts;

	if (!zdo_af_get_scan_attempts()) {
		g_zdo_nwk_manager.discoveryTimerEvt = 0;

		return -1;
	}

	attempts = ++g_zdo_nwk_manager.discoveryAttempts;

	if (attempts < zdo_af_get_scan_attempts()) {
		req.scanChannels = g_zbNwkCtx.scanChannels;
		req.scanDuration = g_zbNwkCtx.scanDuration;

		zdo_nwk_disc_req_send(&req);
	}

	return 0;
}

/*
 * Drop everything this device knows about another one, after it left.
 *
 * `rejoin' is the flag from the leave and decides only whether the bindings
 * go too: a device that announced it will rejoin keeps them, one leaving for
 * good has them deleted. Routes, the neighbour entry and the address-map
 * record go either way.
 *
 * The routing entry goes before the neighbour entry, and the address-map
 * record last, because both earlier deletions are looked up through the
 * address map. The NV copy of the neighbour's address record
 * (zb_addrForNeighbor_t, nwk_addr_map.h) is matched and deleted through
 * nwk_nodeAddrInfoDelete.
 *
 * A device not found in the address map is not an error; there is nothing
 * to forget.
 */
void zdo_nlmeForgetDev(u8 *pDevAddr, bool rejoin)
{
	zb_addrForNeighbor_t addrForNeighbor;
	u16 shortAddr = NWK_ADDR_NONE;
	u16 addrmapIdx = 0;
	tl_zb_normal_neighbor_entry_t *pEntry;

	if (tl_zbShortAddrByExtAddr(&shortAddr, pDevAddr, &addrmapIdx)) {
		return;
	}

	if (!rejoin) {
		aps_delete_bind_by_dst(addrmapIdx);
	}

	nwkRoutingTabEntryDstDel(shortAddr);

	pEntry = nwk_neTblGetByExtAddr(pDevAddr);

	if (!pEntry) {
		tl_zbNwkAddrMapDelete(addrmapIdx);

		return;
	}

	addrForNeighbor.shortAddr = tl_zbshortAddrByIdx(pEntry->addrmapIdx);

	tl_zbExtAddrByIdx(pEntry->addrmapIdx, addrForNeighbor.extAddr);

	addrForNeighbor.relationship = pEntry->relationship;

	nwk_nodeAddrInfoDelete(&addrForNeighbor);

	tl_zbNeighborTableDelete(pEntry);
}

/*
 * Begin a network discovery and arm the timer that repeats it.
 *
 * Nothing is done while a discovery is in progress: a live retry timer means
 * one is running, a non-zero attempt count means one ran and its result has
 * not been consumed yet. (The attempt counter is then set to zero, which it
 * already is.)
 *
 * The additional neighbour table, which holds what the previous discovery
 * heard, is reset; the network state goes to discovery; and the scan
 * parameters are copied into the network context, where the retry
 * (zdo_nwk_disc_req_auto) reads them back. `cb' is registered as the
 * discovery callback and the first NLME-NETWORK-DISCOVERY.request goes out.
 *
 * The retry timer is armed only when scan attempts are configured, at the
 * configured time between scans, and only if no timer is armed yet.
 */
void zdo_nwk_discovery_Start(nlme_nwkDisc_req_t *pReq, void *cb)
{
	if (g_zdo_nwk_manager.discoveryTimerEvt) {
		return;
	}

	if (g_zdo_nwk_manager.discoveryAttempts) {
		return;
	}

	g_zdo_nwk_manager.discoveryAttempts = 0;

	tl_zbAdditionNeighborReset();

	g_zbNwkCtx.state = NLME_STATE_DISC;

	g_zbNwkCtx.scanChannels = pReq->scanChannels;
	g_zbNwkCtx.scanDuration = pReq->scanDuration;

	tl_nwkDiscoveryCbRegister(cb);

	zdo_nwk_disc_req_send(pReq);

	if (!zdo_af_get_scan_attempts()) {
		return;
	}

	if (g_zdo_nwk_manager.discoveryTimerEvt) {
		return;
	}

	g_zdo_nwk_manager.discoveryTimerEvt =
		ev_timer_taskPost((void *)zdo_nwk_disc_req_auto, 0,
		                  zdo_af_get_nwk_time_btwn_scans());
}

/*
 * The NLME-LEAVE.confirm: the network layer has finished sending a leave.
 * Decide whether it was this device's own.
 *
 * A leave confirm arrives for every leave this device sends, including those
 * on behalf of a child. Only a leave whose subject is this device takes the
 * stack down: an all-zero device address (g_zero_addr) and this device's own
 * IEEE address both mean "me", anything else is dropped.
 *
 * A device that is not joined but is midway through another network
 * operation (a scan, a rejoin) ignores the confirm, as that operation owns
 * the state this would reset.
 *
 * The confirm is copied out of the buffer first; the buffer is freed on
 * every path.
 *
 * Link status transmission stops at once. The teardown itself is deferred to
 * zdo_selfLeaveProcess, after four passive-ack timeouts (passiveAckTimeout is
 * in microseconds) so the leave broadcast has time to be delivered, with the
 * rejoin flag as the timer argument. When not rejoining, the user state moves
 * to `leaving' now so that anything arriving meanwhile sees a device on its
 * way out.
 */
void zdo_nlme_leave_confirm_cb(void *arg)
{
	zb_buf_t *pBuf = arg;
	nlme_leave_cnf_t cnf;
	u8  rejoin = pBuf->hdr.leaveRejoin;
	u32 delay;

	memcpy(&cnf, pBuf, sizeof(cnf));

	if (!g_zbNwkCtx.joined && g_zbNwkCtx.state != NLME_STATE_IDLE) {
		zb_buf_free(pBuf);

		return;
	}

	if (memcmp(cnf.deviceAddr, g_zero_addr, 8)
	    && memcmp(cnf.deviceAddr, g_zbInfo.macPib.extAddress, 8)) {
		zb_buf_free(pBuf);

		return;
	}

	tl_zbNwkLinkStatusStop();

	delay = (g_zbInfo.nwkNib.passiveAckTimeout / 1000)
	        * NWK_LEAVE_DELIVERY_PERIODS;

	if (!rejoin) {
		g_zbNwkCtx.user_state = NLME_STATE_LEAVING;
	}

	ev_timer_taskPost((void *)zdo_selfLeaveProcess, (void *)(u32)rejoin, delay);

	zb_buf_free(pBuf);
}

/*
 * Leave the network, once the leave broadcast has had time to get out.
 * `arg' is the rejoin flag. Always returns -1: it runs from a one-shot timer.
 *
 * Both paths mark the device unjoined and stop polling.
 *
 * Rejoining keeps keys, bindings, the frame counter and the NV state. The
 * extended PAN id is copied into the APS information base so the rejoin can
 * name the network it is going back to, and a rejoin is started -- unless one
 * is already running.
 *
 * Leaving for good destroys all of it: the outgoing NWK frame counter is
 * saved to flash first (a counter that went backwards would make every later
 * frame look like a replay to neighbours that remember this device), then NV
 * is reset to factory new and the stack reset.
 *
 * The leave confirm handed to the callbacks is all zero: an all-zero IEEE
 * address means "this device", status zero is success. The touchlink hook
 * (zdoTouchLinkCb) gets first refusal and, returning non-zero, consumes the
 * event: touchlink commissioning drives leaves of its own and does not want
 * them reported to the application. Otherwise the application's
 * zdpLeaveCnfCb is called.
 */
s32 zdo_selfLeaveProcess(void *arg)
{
	u32 rejoin = (u32)arg;
	nlme_leave_cnf_t cnf;

	if (rejoin) {
		if (g_zbNwkCtx.state == NLME_STATE_REJOIN) {
			return -1;
		}

		g_zbNwkCtx.joined = 0;

		zdo_set_pollRate(0);

		g_zdo_nwk_manager.unusedAfterRejoinTimes = 0;

		memcpy(aps_ib.aps_use_ext_panid, g_zbInfo.nwkNib.extPANId, 8);

		zdo_nwk_rejoin_req(NLME_REJOIN_METHOD_REJOIN, 0);

		return -1;
	}

	g_zbNwkCtx.joined = 0;

	zdo_set_pollRate(0);

	g_zdo_nwk_manager.unusedAfterRejoinTimes = 0;

	nv_nwkFrameCountSaveToFlash(ss_ib.outgoingFrameCounter);

	nv_resetToFactoryNew();

	zb_reset();

	g_zbNwkCtx.user_state = NLME_STATE_IDLE;

	memset(cnf.deviceAddr, 0, sizeof(cnf.deviceAddr));


	cnf.status = 0;

	if (zdoTouchLinkCb && zdoTouchLinkCb->leaveCnfCb) {
		if (zdoTouchLinkCb->leaveCnfCb(&cnf)) {
			return -1;
		}
	}

	if (zdoAppIndCbLst && zdoAppIndCbLst->zdpLeaveCnfCb) {
		zdoAppIndCbLst->zdpLeaveCnfCb(&cnf);
	}

	return -1;
}

/*
 * The NLME-LEAVE.indication: a neighbour has announced that it is leaving.
 *
 * The indication is copied out of the buffer first, because on one path the
 * buffer is rebuilt in place as an APSME-UPDATE-DEVICE.request
 * (ss_zdo_types.h).
 *
 * A device not in the neighbour table: the buffer is freed and the
 * application still hears about it.
 *
 * A child leaving a router that is not the trust centre is reported to the
 * trust centre, which keeps the authoritative list of devices on the network
 * but cannot see a leave sent to a router: the buffer becomes an
 * update-device request with status SS_DEV_LEFT (Zigbee specification
 * 4.4.3). That happens only when this device is not the trust centre, the
 * leaver is not rejoining, a trust centre address is known (not the
 * all-ones g_invalid_addr placeholder ss_ib holds when none is), and the
 * leaver is our child. On that path the buffer is not freed; on every other
 * it is. Then the device is forgotten (zdo_nlmeForgetDev).
 *
 * Finally the application's zdpLeaveIndCb gets the copied indication.
 */
void zdo_nlme_leave_indication_cb(void *arg)
{
	zb_buf_t *pBuf = arg;
	ss_apsmeUpdateDeviceReq_t *pReq = arg;
	nlme_leave_ind_t ind;
	u16 shortAddr;
	u16 addrmapIdx;
	tl_zb_normal_neighbor_entry_t *pEntry;

	memcpy(&ind, pBuf, sizeof(ind));

	pEntry = tl_zbNeighborTableSearchFromExtAddr(&shortAddr, ind.deviceAddr,
	                                             &addrmapIdx);

	if (!pEntry) {
		zb_buf_free(pBuf);
	} else {
		if (!g_zbNwkCtx.is_tc && !ind.rejoin
		    && memcmp(ss_ib.trust_center_address, g_invalid_addr, 8)
		    && pEntry->relationship == NEIGHBOR_IS_CHILD) {
			pReq->status = SS_DEV_LEFT;

			memcpy(pReq->dstAddr, ss_ib.trust_center_address, 8);

			pReq->devShortAddr = shortAddr;

			memcpy(pReq->devAddr, ind.deviceAddr, 8);

			tl_zbTaskPost(ss_apsmeUpdateDevReq, pReq);
		} else {
			zb_buf_free(pBuf);
		}

		zdo_nlmeForgetDev(ind.deviceAddr, ind.rejoin);
	}

	if (zdoAppIndCbLst && zdoAppIndCbLst->zdpLeaveIndCb) {
		zdoAppIndCbLst->zdpLeaveIndCb(&ind);
	}
}

/*
 * Post an NLME-JOIN.request to rejoin a network this device already belongs
 * to, with the given rejoin method and channel mask (0 for the default).
 * Returns ZDO_NOT_PERMITTED unless the network layer is idle,
 * ZDO_INSUFFICIENT_SPACE without a buffer, ZDO_INVALID_REQUEST when no
 * extended PAN id is known, and ZDO_SUCCESS once the request is posted.
 *
 * The channel mask is the caller's, or failing that just the current
 * channel -- the common case and the fastest, as the network has usually not
 * moved. (The configured aps_channel_mask branch is never taken, since the
 * current-channel mask is never zero.)
 *
 * The extended PAN id names the network being rejoined, and the APS one
 * (aps_use_ext_panid) wins over the NIB's when both are set; it is also
 * written back into the NIB so the rest of the stack agrees which network
 * this is. With neither set the request is invalid.
 *
 * securityEnabled is the inverse of aps_use_insecure_join: a device doing a
 * trust-centre rejoin after losing its key must be allowed to send the join
 * unsecured.
 *
 * The joined flag is cleared before the request is posted, so that from here
 * on this device does not answer as a network member.
 */
u8 zdo_nwk_rejoin_req(rejoinNwk_method_t method, u32 chm)
{
	nlme_join_req_t *pReq;
	if (g_zbNwkCtx.state != NLME_STATE_IDLE) {
		return ZDO_NOT_PERMITTED;
	}

	pReq = zb_buf_allocate();

	if (!pReq) {
		return ZDO_INSUFFICIENT_SPACE;
	}

	memset(pReq, 0, sizeof(*pReq));

	if (!chm) {
		chm = 1u << g_zbInfo.macPib.phyChannelCur;
	}

	if (chm) {
		pReq->scanChannels = chm;
	} else {
		pReq->scanChannels = aps_ib.aps_channel_mask;
	}

	if (!memcmp(g_zbInfo.nwkNib.extPANId, g_zero_addr, 8)) {
		if (!memcmp(aps_ib.aps_use_ext_panid, g_zero_addr, 8)) {
			zb_buf_free(pReq);

			return ZDO_INVALID_REQUEST;
		}

		memcpy(g_zbInfo.nwkNib.extPANId, aps_ib.aps_use_ext_panid, 8);
		memcpy(pReq->extPANId, aps_ib.aps_use_ext_panid, 8);
	} else if (memcmp(aps_ib.aps_use_ext_panid, g_zero_addr, 8)) {
		memcpy(g_zbInfo.nwkNib.extPANId, aps_ib.aps_use_ext_panid, 8);
		memcpy(pReq->extPANId, aps_ib.aps_use_ext_panid, 8);
	} else {
		memcpy(pReq->extPANId, g_zbInfo.nwkNib.extPANId, 8);
	}

	pReq->rejoinNwk = method;
	pReq->scanDuration = g_zbNwkCtx.scanDuration;
	pReq->capabilityInfo = af_nodeMacCapabilityGet();
	pReq->securityEnabled = !aps_ib.aps_use_insecure_join;

	g_zbNwkCtx.joined = 0;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_JOIN_REQ, pReq);

	return ZDO_SUCCESS;
}

/*
 * The NLME-JOIN.confirm. What it means depends on what the network layer
 * was doing when the join started:
 *
 *   Rejoin. A failure restarts the rejoin backoff and is reported. Success
 *   stops the backoff and, if the device is not yet authenticated on a
 *   secured network, waits for authentication.
 *
 *   Orphan scan. A failure is reported as ZDO_NETWORK_LOST, the only
 *   conclusion an orphan scan that found nothing supports. Success is an
 *   ordinary completion.
 *
 *   Discovery (association). A failure is reported. On success the poll rate
 *   drops to ZDO_POLL_RATE_AWAIT_AUTH so the transport-key is picked up
 *   quickly; then either the device waits to be authenticated, or --
 *   already authenticated, or on an unsecured network -- a router posts
 *   NLME-START-ROUTER.request (beacon and superframe order 15, no battery
 *   life extension) and completes when that confirms, without reporting
 *   anything here.
 *
 *   Anything else. The confirm's status is reported as it is.
 *
 * Waiting for authentication: the confirm buffer is parked in
 * g_zdo_nwk_manager and zdo_auth_check_timer_cb armed for
 * TRANSPORT_NETWORK_KEY_WAIT_TIME; it reports a timeout unless the security
 * service completes first. A timer already running is not re-armed. The
 * rejoin case lowers the poll rate only once it knows it must wait.
 *
 * Every other path rewrites the buffer as a start-device confirm (status,
 * short address, channel, PAN id; failures carry only the status) and posts
 * it to zdo_startup_complete.
 */
void zdo_nlme_join_confirm(void *arg)
{
	nlme_join_cnf_t  *pCnf = arg;
	zdo_startDevCnf_t *pStartupCnf = arg;
	nlme_startRouter_req_t *pRouterReq = arg;

	u16 nwkAddr       = pCnf->nwkAddr;
	u8  status        = pCnf->status;
	u8  activeChannel = pCnf->activeChannel;
	u8  state         = g_zbNwkCtx.state;

	switch (state) {
	case NLME_STATE_REJOIN:
		if (status) {
			zdo_rejoin_backoff_timer_start();

			goto fail;
		}

		g_zdo_nwk_manager.unusedAfterRejoinTimes = 0;

		zdo_rejoin_backoff_timer_stop();

		if (!aps_ib.aps_authenticated && ss_ib.securityLevel) {
			zdo_set_pollRate(ZDO_POLL_RATE_AWAIT_AUTH);

			if (g_zdo_nwk_manager.authCheckTimerEvt) {
				return;
			}

			g_zdo_nwk_manager.authCheckCnfBuf = pStartupCnf;

			g_zdo_nwk_manager.authCheckTimerEvt =
				ev_timer_taskPost((void *)zdo_auth_check_timer_cb,
				                  pStartupCnf,
				                  TRANSPORT_NETWORK_KEY_WAIT_TIME);

			return;
		}

		break;

	case NLME_STATE_ORPHAN_SCAN:
		if (status) {
			status = ZDO_NETWORK_LOST;

			goto fail;
		}

		break;

	case NLME_STATE_DISC:
		if (status) {
			goto fail;
		}

		zdo_set_pollRate(ZDO_POLL_RATE_AWAIT_AUTH);

		if (!aps_ib.aps_authenticated && ss_ib.securityLevel) {
			if (g_zdo_nwk_manager.authCheckTimerEvt) {
				return;
			}

			g_zdo_nwk_manager.authCheckCnfBuf = pStartupCnf;

			g_zdo_nwk_manager.authCheckTimerEvt =
				ev_timer_taskPost((void *)zdo_auth_check_timer_cb,
				                  pStartupCnf,
				                  TRANSPORT_NETWORK_KEY_WAIT_TIME);

			return;
		}

		if (g_zbInfo.nwkNib.capabilityInfo.devType) {
			pRouterReq->beaconOrder = ZB_TURN_OFF_ORDER;
			pRouterReq->superframeOrder = ZB_TURN_OFF_ORDER;
			pRouterReq->batteryLifeExt = 0;

			tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_START_ROUTER_REQ,
			                   pRouterReq);

			return;
		}

		break;

	default:
		pStartupCnf->status = status;

		if (unlikely(status)) {
			goto complete;
		}

		goto fill;
	}

	/* Success in one of the three states above. */
	pStartupCnf->status = ZDO_SUCCESS;

	goto fill;

	/* The failure exits of the three states. */
fail:
	pStartupCnf->status = status;
	goto complete;

fill:

	/* The network the device is now on. */
	pStartupCnf->shortAddress = nwkAddr;
	pStartupCnf->channel = activeChannel;
	pStartupCnf->panId = g_zbInfo.macPib.panId;

complete:
	tl_zbTaskPost(zdo_startup_complete, pStartupCnf);
}

/*
 * The device's start-up has finished, one way or the other: record the
 * outcome and report it to the application's zdpStartDevCnfCb. Frees the
 * confirm buffer.
 *
 * On success the device is joined and authenticated, and a Device_annce goes
 * out for a first join (factory new) or a rejoin -- the two cases where the
 * network does not already know where this device is; an ordinary restart on
 * the same parent needs none. is_factory_new is cleared after that decision,
 * and link status reporting starts.
 *
 * On failure the joined flags are cleared only for a factory-new device. One
 * that was already on a network keeps `joined' set, because a failed rejoin
 * does not take it off the network.
 *
 * On every path the network state goes to idle and the additional neighbour
 * table (the discovery results) is reset.
 */
void zdo_startup_complete(void *arg)
{
	zdo_startDevCnf_t *pCnf = arg;

	if (pCnf->status == ZDO_STARTUP_SUCCESS) {
		g_zbNwkCtx.joined = 1;

		aps_ib.aps_authenticated = 1;
		aps_ib.aps_use_insecure_join = 0;

		if (g_zbNwkCtx.is_factory_new
		    || g_zbNwkCtx.state == NLME_STATE_REJOIN) {
			zdo_device_announce_send();
		}

		g_zbNwkCtx.is_factory_new = 0;

		tl_zbNwkLinkStatusStart();
	} else if (g_zbNwkCtx.is_factory_new) {
		g_zbNwkCtx.joined = 0;
		g_zbNwkCtx.joined_pro = 0;
	}

	g_zbNwkCtx.state = NLME_STATE_IDLE;

	tl_zbAdditionNeighborReset();

	if (zdoAppIndCbLst && zdoAppIndCbLst->zdpStartDevCnfCb) {
		zdoAppIndCbLst->zdpStartDevCnfCb(pCnf);
	}

	zb_buf_free(pCnf);
}

/*
 * The rejoin backoff timer: issue a rejoin, and return how long to wait
 * before the next one, in milliseconds, or ZDO_TIMER_STOP.
 *
 * The rejoin request goes out first; the schedule is for the next attempt.
 *
 * Two schedules, one after the other. The fast one: rejoinTimes counts
 * attempts at the fixed rejoin_duration interval (seconds), and while it is
 * below the configured rejoin_times the answer is that interval again. (A
 * rejoin duration of zero skips the fast schedule.) When the fast attempts
 * are used up the counter resets and the backoff takes over.
 *
 * The backoff is rejoin_backoff_time multiplied by an iteration that grows
 * each time, clamped at max_rejoin_backoff_time; once it has reached the
 * maximum it stays there. The iteration resets to one when it reaches the
 * configured rejoin_backoff_iteration (when one is set), and otherwise stops
 * at 0xffff rather than wrapping.
 *
 * A configured rejoin count or backoff time of zero means the application
 * does not want this: the timer handle is cleared and the timer stops.
 */
s32 zdo_rejoin_backOff_cb(void *arg)
{
	u16 interval;
	u16 nextIteration;

	if (!zdo_af_get_rejoin_times()) {
		g_zdo_nwk_manager.backoffTimerEvt = 0;

		return ZDO_TIMER_STOP;
	}

	zdo_nwk_rejoin_req(NLME_REJOIN_METHOD_REJOIN, 0);

	if (!zdo_af_get_rejoin_duration()) {
		g_zdo_nwk_manager.rejoinTimes = zdo_af_get_rejoin_times();
	}

	{
		u8 attempts = g_zdo_nwk_manager.rejoinTimes;

		if (zdo_af_get_rejoin_times() > attempts) {
			g_zdo_nwk_manager.rejoinTimes++;

			return zdo_af_get_rejoin_duration() * ZDO_MS_PER_SECOND;
		}
	}

	g_zdo_nwk_manager.rejoinTimes = 0;

	if (!zdo_af_get_rejoin_backoff_time()) {
		g_zdo_nwk_manager.backoffTimerEvt = 0;

		return ZDO_TIMER_STOP;
	}

	/* The next iteration: wrap to one at the limit, saturate at 0xffff. */
	if (zdo_af_get_rejoin_backoff_iteration()
	    && g_zdo_nwk_manager.backoffIteration
	       >= zdo_af_get_rejoin_backoff_iteration()) {
		nextIteration = 1;
	} else if (g_zdo_nwk_manager.backoffIteration
	           != ZDO_BACKOFF_ITERATION_MAX) {
		nextIteration = g_zdo_nwk_manager.backoffIteration + 1;
	} else {
		goto SATURATED;
	}

	g_zdo_nwk_manager.backoffIteration = nextIteration;

SATURATED:

	if (g_zdo_nwk_manager.backoffTime
	    >= zdo_af_get_max_rejoin_backoff_time()) {
		g_zdo_nwk_manager.backoffTime = zdo_af_get_max_rejoin_backoff_time();
	} else {
		g_zdo_nwk_manager.backoffTime =
			(u16)(zdo_af_get_rejoin_backoff_time()
			      * g_zdo_nwk_manager.backoffIteration);
	}

	interval = g_zdo_nwk_manager.backoffTime;

	return interval * ZDO_MS_PER_SECOND;
}

/*
 * Try to join the next candidate network from an NLME-NETWORK-DISCOVERY
 * confirm (Zigbee specification 3.6.1.4.1, association).
 *
 * `arg' is the discovery confirm, nlme_nwkDisc_cnf_t, which the discovery
 * also keeps as its join candidate list; both the discovery callback and the
 * association retry pass the same buffer here. Each network descriptor ends
 * with the protocol version, beacon and superframe orders and the join and
 * capacity flags; the discovery status is at +128.
 *
 * The descriptors are walked from the last one down. A candidate is skipped
 * if this device is set to join one particular extended PAN id
 * (aps_use_ext_panid non-zero; zero means "any network") and the candidate is
 * not it, if its stack profile is not ours, or if no buffer can be had for
 * the request. The first that survives is joined: the radio moves to its
 * channel, the count in the confirm is lowered by one (so a failed join comes
 * back with one fewer to try and the search resumes rather than restarting),
 * and an NLME-JOIN.request goes down to the network layer. Only one join is
 * issued per call.
 *
 * The join request carries aps_use_ext_panid, not the candidate's extended
 * PAN id.
 *
 * The walk does not visit each descriptor once: the loop step takes
 * pCand = &desc[i] before it decrements i. The first pass sees the last
 * descriptor, the second sees the same one again, and each later pass the one
 * after the index it has just left. With two or more candidates the last is
 * examined twice and desc[0] never; with exactly one, desc[0] is seen once.
 * The pass count is still nwkCount. A count of 129..255 makes the signed
 * index negative and returns without touching the array (a valid discovery
 * confirm holds at most eight candidates).
 *
 * When there were no candidates, or every pass was made without a join, the
 * buffer is reused as a start-device confirm with status NO_NETWORKS and
 * posted to zdo_startup_complete.
 */
void zdo_nwk_candidateAssociateJoinStart(void *arg)
{
	nlme_nwkDisc_cnf_t *pDisc = arg;
	nwk_descriptor_t *pCand;
	nlme_join_req_t   req;
	u8  tried;
	s8  i;

	if (unlikely(pDisc->nwkCount != 0)) {
		i = (s8)(pDisc->nwkCount - 1);
		if (i < 0) {
			return;
		}
		pCand = &pDisc->nwkDescriptor[i];
		for (tried = 0; i >= 0;
		     pCand = &pDisc->nwkDescriptor[i], i--, tried = (u8)(tried + 1)) {

			if (memcmp(aps_ib.aps_use_ext_panid, g_zero_addr, 8)
			    && memcmp(pCand->extPANId,
			              aps_ib.aps_use_ext_panid, 8)) {
				continue;
			}

			memset(&req, 0, sizeof(nlme_join_req_t));

			memcpy(req.extPANId, aps_ib.aps_use_ext_panid, 8);

			if (pCand->stackProfile != g_zbInfo.nwkNib.stackProfile) {
				continue;
			}

			{
				void *pReq = zb_buf_allocate();

				if (!pReq) {
					continue;
				}

				req.capabilityInfo = af_nodeMacCapabilityGet();

				tl_zbMacChannelSet(pCand->logicalChannel);

				memcpy(pReq, &req, sizeof(nlme_join_req_t));

				pDisc->nwkCount--;

				tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_JOIN_REQ, pReq);

				return;
			}
		}

		if (pDisc->nwkCount != tried) {
			return;
		}
	}

	((zdo_startDevCnf_t *)pDisc)->status = NWK_STATUS_NO_NETWORKS;

	tl_zbTaskPost(zdo_startup_complete, pDisc);
}

/*
 * Post an NLME-RESET.request, warm (keep the NIB) or not. Without a buffer
 * it posts the SDK's buffer-overflow exception instead
 * (ZB_EXCEPTION_POST(SYS_EXCEPTTION_ZB_BUFFER_OVERFLOWN)), reporting
 * ZDO_RESET_REQ_NO_BUF_SRC_LINE as the line.
 */
void zdo_reset_req(u8 warm_start)
{
	u8 *buf = zb_buf_allocate();

	if (!buf) {
		sys_exceptionPost(ZDO_RESET_REQ_NO_BUF_SRC_LINE, SYS_EXCEPTTION_ZB_BUFFER_OVERFLOWN);
		return;
	}

	buf[0] = warm_start;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_RESET_REQ, buf);
}
