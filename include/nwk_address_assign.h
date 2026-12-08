/*
 * nwk_address_assign.h -- stochastic network address assignment.
 *
 * Declares the function in nwk_address_assign.c that picks a random 16-bit
 * network address, the Zigbee PRO stochastic addressing scheme a parent
 * uses for a joining child and a device uses for itself.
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

#ifndef NWK_ADDRESS_ASSIGN_H
#define NWK_ADDRESS_ASSIGN_H

#include "fw.h"

u16 tl_zbNwkStochasticAddrCal(void);

#endif /* NWK_ADDRESS_ASSIGN_H */
