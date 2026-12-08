/*
 * ev_timer_model.h -- the software timer event of the SDK's OS layer.
 *
 * The complete layout of proj/os/ev_timer.h's ev_timer_event_t, 28 bytes
 * packed. Statically allocated timers (the one-second clock, for one) are
 * objects of this type handed to ev_on_timer. Any alignment an object needs
 * is stated on its own definition and declarations, not on this type.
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

#ifndef EV_TIMER_MODEL_H
#define EV_TIMER_MODEL_H
#include "fw.h"

/*
 * A timer callback. Its return value decides what happens next: 0 keeps the
 * period, a positive value becomes the new period and -1 cancels the timer.
 */
typedef s32 (*ev_timer_callback_t)(void *data);

typedef struct ev_timer_event_t {
	struct ev_timer_event_t *next; /* +0 */
	ev_timer_callback_t cb;        /* +4 */
	void *data;                    /* +8 */
	u32 timeout;                   /* +12, milliseconds */
	u32 period;                    /* +16 */
	u32 curSysTick;                /* +20, registration tick */
	u8 reserved[2];                /* +24 */
	u8 isRunning;                  /* +26 */
	u8 used;                       /* +27 */
} ev_timer_event_t;

#endif /* EV_TIMER_MODEL_H */
