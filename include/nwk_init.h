/*
 * nwk_init.h -- network layer initialisation.
 *
 * Declares tl_zbNwkInit (nwk.c), which clears the network context,
 * initialises the address map, the NIB, the neighbour, pending, broadcast,
 * route discovery and routing tables, and seeds the NWK sequence number.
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

#ifndef NWK_INIT_H
#define NWK_INIT_H

#include "fw.h"

void tl_zbNwkInit(u8 coldReset);

#endif /* NWK_INIT_H */
