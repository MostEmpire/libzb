/*
 * second_clock.c -- the stack's one-second housekeeping clock.
 *
 * A static software timer (secondTimer) fires once a second and runs every
 * routine on the timeoutsCb list: duplicate rejection and unacknowledged
 * frames in APS, the MAC indirect queue, route discovery, frames parked in
 * the network layer's pending table, the routing table, broadcast
 * transaction records, link status, neighbour ageing, and the parent
 * announcement. Each keeps its own per-second countdown. The
 * clock also advances g_secondCnt, the stack's uptime in seconds.
 * Interface: second_clock.h.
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
#include "sdk_ev_timer.h"
#include "aps_rx.h"
#include "aps_tx.h"
#include "second_clock.h"
#include "nwk_brc.h"
#include "nwk_link_status.h"
#include "nwk_neighbor.h"
#include "nwk_pend.h"
#include "nwk_route_disc.h"
#include "nwk_routing.h"
#include "zdp_services.h"
#include "mac_indirect_data.h"
#include "ev_timer_model.h"

#define SECOND_CLOCK_INTERVAL 1000      /* milliseconds */

/*
 * The clock's timer, statically allocated apart from the SDK's dynamic
 * timer pool, and the seconds count.
 */
ev_timer_event_t secondTimer __attribute__((aligned(4)));
u32 g_secondCnt;

/*
 * The per-second maintenance list, null-terminated. Everything on it is stack
 * housekeeping: duplicate rejection, unacknowledged APS frames, the MAC
 * indirect queue, route discovery, the network layer's pending frames, the
 * routing table, broadcast, link status, neighbours, and the parent
 * announcement. The pending frames are aged right after route discovery, so
 * a discovery that ends this second releases its frames before they expire.
 */
void (*const timeoutsCb[])(void) = {
	apsDuplicatePeriodic,
	apsAckPeriodic,
	macIndirPeriodic,
	nwkRouteDiscPeriodic,
	nwkDataPendPeriodic,
	nwkRoutingTabPeriodic,
	nwkBrcPeriodic,
	nwk_linkStPeriodic,
	nwkNebManagePeriodic,
	apsParentAnncePeriodic,
	0,
};

/*
 * The timer callback: once a second, advance the seconds count and run every
 * routine on the maintenance list. Returns 0, which keeps the timer's period.
 *
 * The count saturates rather than wrapping: cnt + 1 is stored only if it is
 * not zero, so at 0xffffffff it stays there. At one tick a second that is
 * about 136 years away. The list's first entry is never null, so the loop
 * tests for the terminator at the bottom.
 */
s32 secondClockPeriodic(void *arg)
{
	u32 cnt = g_secondCnt;
	u8  i;

	if (cnt + 1 != 0) {
		g_secondCnt = cnt + 1;
	}

	i = 0;
	do {
		timeoutsCb[i]();
		i++;
	} while (timeoutsCb[i]);

	return 0;
}

/*
 * Start the one-second clock. The callback is written into the timer
 * structure directly, which is where ev_on_timer expects to find it.
 */
void secondClockInit(void)
{
	secondTimer.cb = secondClockPeriodic;

	ev_on_timer(&secondTimer, SECOND_CLOCK_INTERVAL);
}

/*
 * Stop the one-second clock. apsCleanToStopSecondClock calls this once
 * nothing needs it.
 */
void secondClockStop(void)
{
	ev_unon_timer(&secondTimer);
}

/*
 * Restart the one-second clock if it has stopped. This is a repair rather
 * than an initialiser: os_reset calls it on every start, and it does nothing
 * unless the timer has gone. A timer disappears when its callback returns
 * -1, which is how this event layer cancels a repeat.
 */
void secondClockRun(void)
{
	if (!ev_timer_exist(&secondTimer)) {
		secondClockInit();
	}
}
