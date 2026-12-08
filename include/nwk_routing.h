/*
 * nwk_routing.h -- interface of nwk_routing.c, the NWK routing table.
 *
 * Declares the routing table's maintenance (initialisation, ageing, entry
 * creation and lookup), next-hop selection for mesh and source-routed frames,
 * and route repair after a delivery failure, all defined in nwk_routing.c.
 * nwk_routing_entry.h and nwk_routing_find.h declare the
 * rest of that file's functions.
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

#ifndef NWK_ROUTING_H
#define NWK_ROUTING_H

#include "fw.h"
#include "nwk_forward_types.h"
#include "nwk_frame.h"

void nwkRoutingTabPeriodic(void);
void nwkRoutingTabInit(void);
nwk_routingTabEntry_t *nwkRoutingTabEntryFind(u16 addr);
u8 nwkSourceRoutePacketRelayFilter(nwk_hdr_t *pNwkHdr);
nwk_routingTabEntry_t *nwkRoutingTabGetNextHop(nwk_hdr_t *pNwkHdr);
u16 nwkSrcRouteReplayNextHop(nwk_hdr_t *pNwkHdr);
void nwkRouteRepair(void *pBuf, u16 dstAddr, u16 failedAddr, u8 statusCode);
void nwkRouteMaintenance(nwk_hdr_t *pNwkHdr, u16 failedNextHop);
nwk_routingTabEntry_t *nwkRoutingTabEntryCreate(u16 dstAddr);
u16 nwkRoutingTabActiveNumGet(void);
nwk_routingTabEntry_t *nwkRoutingTabEntryNextHopActiveGet(u16 shortAddr);
void nwkRoutingTabRst(void);

#endif /* NWK_ROUTING_H */
