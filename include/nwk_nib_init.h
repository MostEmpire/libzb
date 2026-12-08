/*
 * nwk_nib_init.h -- interface of nwk.c's NIB (network information base)
 * functions.
 *
 * Declares the NIB initialisation and attribute set routines and the passive
 * acknowledgement timeout used by broadcast transactions, all defined in
 * nwk.c.
 *
 * The file is not named nwk_nib.h because the SDK has one, on the include
 * path of every unit.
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

#ifndef NWK_NIB_INIT_H
#define NWK_NIB_INIT_H

#include "fw.h"

void tl_zbNwkNibInit(u8 coldReset);
void tl_zbNwkNibSet(u8 attrId, u8 len, u8 *value);
u32 getPassiveAckTimeout(void);

#endif /* NWK_NIB_INIT_H */
