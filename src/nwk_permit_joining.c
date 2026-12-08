/*
 * nwk_permit_joining.c -- the permit-joining window.
 *
 * A router or coordinator admits new devices only while joining is
 * permitted. NLME-PERMIT-JOINING.request opens the window for a number of
 * seconds, opens it indefinitely (255) or closes it (0); a timer closes a
 * timed window. Opening or closing sets both the MAC's
 * associationPermit and the network layer's permit_join flag, and the beacon
 * payload is refreshed so that it advertises the new state.
 *
 * Interface: nwk_permit_joining.h.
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
#include "sdk_ev_timer.h"
#include "zb_info.h"
#include "nwk_formation.h"
#include "nwk_permit_joining.h"
#include "zdo_nwk_manager.h"
#include "sdk_nwk.h"

extern zb_info_t g_zbInfo __attribute__((aligned(4)));	/* this unit sees it 4-aligned */
#include "nwk_ctx.h"

/*
 * A duration of 255 means "until told otherwise" and is the one value that
 * opens the window without arming a timer to close it.
 */
#define NLME_PERMIT_JOIN_FOREVER        255

#define MS_PER_SECOND                   1000

/* The permit-join timer, none at boot. */
ev_timer_event_t *permitJoinTimerEvt;

extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));	/* this unit sees it 4-aligned */


/*
 * Timer callback: the permit-join window closing.
 *
 * Three things stop together: the MAC stops accepting associations, the
 * network layer's permit_join bit clears, and the timer handle is dropped.
 *
 * Both flags matter because they sit in different layers.
 * `associationPermit' (macAssociationPermit in the MAC PIB) is what the MAC
 * checks when an association request arrives; `permit_join' is what the
 * network layer reports upward. Leaving either set would keep the device
 * joinable by one route after the window closed.
 *
 * Returning -1 cancels the timer -- the window closes once.
 */
s32 nwk_permitJoinTimeout(void *arg)
{
	g_zbInfo.macPib.associationPermit = 0;
	g_zbNwkCtx.permit_join = 0;

	permitJoinTimerEvt = 0;

	return -1;
}

/*
 * NLME-PERMIT-JOINING.request: open or close the joining window. `arg' is a
 * pool buffer whose first byte is PermitDuration in seconds; the same byte
 * becomes the status of the confirm, posted to zdo_permit_join_confirm.
 *
 * Three conditions have to hold before the request means anything, and they
 * are three different reasons. This device has to be a router, or there is
 * nobody for a joiner to associate with. It has to be joined, or there is no
 * network to admit anybody to. And joinAccept has to be set, which is the
 * higher layer's standing permission -- a device can be a joined router and
 * still have been told not to let anyone in. Failing any of them the request
 * comes back NWK_STATUS_INVALID_REQUEST rather than silently doing nothing.
 *
 * A running timer is cancelled first, so a second request replaces the first
 * rather than leaving an old deadline to close a window somebody has just
 * reopened.
 *
 * The duration is read from the buffer each time it is needed rather than
 * kept in a local; nothing between the reads can change it.
 *
 * The beacon payload is refreshed on every path that gets this far,
 * including the one that closes the window: the permit-joining flag rides in
 * the beacon (the MAC superframe specification's association permit bit),
 * and a stale beacon would advertise a window that is shut.
 */
void tl_zbNwkNlmePermitJoiningRequestHandler(void *arg)
{
	u8 *pDuration = arg;

	if (!g_zbInfo.nwkNib.capabilityInfo.devType || !g_zbNwkCtx.joined || !g_zbNwkCtx.joinAccept) {
		*pDuration = NWK_STATUS_INVALID_REQUEST;

		tl_zbTaskPost(zdo_permit_join_confirm, pDuration);

		return;
	}

	if (permitJoinTimerEvt) {
		ev_timer_taskCancel(&permitJoinTimerEvt);
	}

	g_zbNwkCtx.permit_join = (*pDuration != 0);

	/* Close, open indefinitely, or open for *pDuration seconds. */
	if (likely(*pDuration == 0)) {
		g_zbInfo.macPib.associationPermit = 0;
	} else if (unlikely(*pDuration == NLME_PERMIT_JOIN_FOREVER)) {
		g_zbInfo.macPib.associationPermit = 1;
	} else {
		g_zbInfo.macPib.associationPermit = 1;

		permitJoinTimerEvt =
			ev_timer_taskPost((void *)nwk_permitJoinTimeout, 0,
			                  *pDuration * MS_PER_SECOND);
	}

	tl_zbNwkBeaconPayloadUpdate();

	*pDuration = NWK_STATUS_SUCCESS;

	tl_zbTaskPost(zdo_permit_join_confirm, pDuration);
}

/*
 * Is joining currently permitted? This answers from the MAC's
 * associationPermit, which is what admits or refuses an association
 * request: true while a window is open, timed or indefinite (255, which arms
 * no timer), and false once it has been closed, has timed out, or the MAC
 * has been reset.
 */
bool nwkPermitJoinEn(void)
{
	return g_zbInfo.macPib.associationPermit != 0;
}
