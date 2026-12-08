/*
 * zb_initialize.h -- the exported functions of zb_initialize.c.
 *
 * Prototypes for stack start-up and reset: the event layer (os_init,
 * os_reset), the stack (zb_init, zb_reset), saving the persistent network
 * information, installing the network key, and the busy check the
 * application makes before sleeping.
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

#ifndef ZB_INITIALIZE_H
#define ZB_INITIALIZE_H

#include "fw.h"

/*
 * Takes no argument. aps_data.c and zdo_nwk_manager.c declare it as
 * `void (u8)' instead, and their call sites load an unused argument
 * register. aps_data.c does not include this header; zdo_nwk_manager.c
 * defines ZB_INFO_SAVE_OWN_DECL to skip this declaration.
 */
#ifndef ZB_INFO_SAVE_OWN_DECL
void zb_info_save(void);
#endif
void zb_reset(void);
void zb_init(void);
void zb_nwkKeySet(void);
bool tl_stackBusy(void);
/* Bring the event layer up; a wake from retention keeps its state. */
void os_init(u8 isRetention);
void os_reset(u8 isRetention);

#endif /* ZB_INITIALIZE_H */
