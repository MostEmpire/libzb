/*
 * second_clock.h -- the stack's one-second housekeeping clock.
 *
 * Declares what libzb/second_clock.c provides: the timer that runs the
 * stack's periodic maintenance once a second, the seconds count it
 * advances, and the functions that start it, stop it and restart it if it
 * has stopped.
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

#ifndef SECOND_CLOCK_H
#define SECOND_CLOCK_H
#include "fw.h"
#include "ev_timer_model.h"     /* ev_timer_event_t */

/*
 * The one-second timer. It is word-aligned in every unit that touches it,
 * so its callback is assigned with a word store.
 */
extern ev_timer_event_t secondTimer __attribute__((aligned(4)));

/*
 * The seconds count, advanced by the one-second clock and read by the
 * beacon payload code (nwk_formation.c).
 */
extern u32 g_secondCnt;

void secondClockInit(void);
void secondClockStop(void);                 /* zb_task_queue.h */
void secondClockRun(void);

#endif /* SECOND_CLOCK_H */
