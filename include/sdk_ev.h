/*
 * sdk_ev.h -- the SDK's exception hook.
 *
 * Restates the exception codes and functions of proj/os/ev.h, defined in
 * proj/os/ev.c. The SDK's ZB_EXCEPTION_POST(evt) is
 * sys_exceptionPost(__LINE__, evt); the library passes the line of the SDK
 * source that posts the same exception as a literal, so the report the
 * application's exception handler sees is the one the SDK would give.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/os/ev.h, whose declarations this file
 *   restates)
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

#ifndef SDK_EV_H
#define SDK_EV_H
#include "fw.h"

/*
 * ev.h's exception codes that more than one unit posts. A code posted from
 * one unit only is defined beside its post.
 */
#define SYS_EXCEPTTION_ZB_BUFFER_OVERFLOWN      0x10
#define SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION      0x13
#define SYS_EXCEPTTION_ZB_NWK_NEIGHBOR_TABLE    0x33
#define SYS_EXCEPTTION_ZB_NWK_ROUTE_TABLE       0x34

u8 sys_exceptionPost(u16 line, u8 evt);

typedef void (*sys_exception_cb_t)(void);
void sys_exceptHandlerRegister(sys_exception_cb_t cb);

#endif /* SDK_EV_H */
