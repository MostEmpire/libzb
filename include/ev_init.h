/*
 * ev_init.h -- the OS event layer's start-of-day initialisers.
 *
 * ev_buf_init prepares the packet-buffer pool and ev_timer_init the software
 * timer list. Both belong to the SDK's OS layer (proj/os/ev_buffer.c and
 * ev_timer.c, or the firmware's own versions of them) and are called once at
 * start-up, before the stack is initialised.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/os/ev_buffer.h and ev_timer.h, whose
 *   declarations this file restates)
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

#ifndef EV_INIT_H
#define EV_INIT_H
#include "fw.h"

void ev_buf_init(void);
void ev_timer_init(void);

#endif /* EV_INIT_H */
