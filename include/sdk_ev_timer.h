/*
 * sdk_ev_timer.h -- the SDK's software event timers.
 *
 * Restates the functions of proj/os/ev_timer.h, defined in proj/os/ev_timer.c
 * (compiled from the SDK sources), and the timer control block that
 * lib/ev_init.c clears. The event record itself is modelled in
 * ev_timer_model.h.
 *
 * ev_timer_taskCancel takes the address of the caller's handle and clears it,
 * which is why it wants an ev_timer_event_t ** and not the handle.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/os/ev_timer.h, whose declarations this
 *   file restates)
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

#ifndef SDK_EV_TIMER_H
#define SDK_EV_TIMER_H
#include "fw.h"
#include "ev_timer_model.h"

/* The timers count in milliseconds; the radio's durations are microseconds. */
#define US_PER_MS           1000

/* The size of the timer pool (ev_timer.h). */
#define TIMER_EVENT_NUM     24

bool ev_timer_enough(void);
bool ev_timer_exist(ev_timer_event_t *evt);
void ev_on_timer(ev_timer_event_t *evt, u32 timeout);
void ev_unon_timer(ev_timer_event_t *evt);
ev_timer_event_t *ev_timer_taskPost(ev_timer_callback_t func, void *arg,
                                    u32 t_ms);
u8   ev_timer_taskCancel(ev_timer_event_t **evt);

/*
 * The timer control block of ev_timer.c (the type is private to ev_timer.c;
 * the pool type is ev_timer.h's). 8 + 24 * 28 + 4 = 684 bytes, the 171 words
 * lib/ev_init.c clears.
 */
typedef struct {
	ev_timer_event_t evt[TIMER_EVENT_NUM];
	u32 used_num;
} ev_timer_event_pool_t;

typedef struct {
	ev_timer_event_t *timer_head;       /* sorted, singly linked */
	ev_timer_event_t *timer_nearest;    /* the next to fire */
	ev_timer_event_pool_t timerEventPool;
} ev_timer_ctrl_t;

extern ev_timer_ctrl_t ev_timer;

#endif /* SDK_EV_TIMER_H */
