/*
 * nwk_routing_find.h -- routing table lookups by destination, from
 * nwk_routing.c.
 *
 * Declares the functions that find, delete or update a routing table entry
 * by its destination address, including clearing a destination's
 * route-record-required flag once a frame from it has arrived with a source
 * route.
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

#ifndef NWK_ROUTING_FIND_H
#define NWK_ROUTING_FIND_H

#include "fw.h"
#include "nwk_forward_types.h"

nwk_routingTabEntry_t *nwkRoutingTabEntryDstActiveGet(u16 dstAddr);
nwk_routingTabEntry_t *nwkRoutingTabEntryDstFind(u16 dstAddr);
void nwkRoutingTabEntryDstDel(u16 addr);
void nwkSrcRouteRequiredClear(u16 dstAddr);

#endif /* NWK_ROUTING_FIND_H */
