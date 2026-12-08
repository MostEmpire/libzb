/*
 * nwk_discovery.h -- network discovery, and the route discovery entry.
 *
 * Declares the NLME-NETWORK-DISCOVERY request handler and the confirm that
 * finishes it (nwk_discovery.c, Zigbee specification 3.2.2.1 and 3.2.2.2),
 * and the route discovery table entry (Zigbee specification 3.6.3.2's route
 * discovery table) that nwk_route_disc.c keeps; its functions are in
 * nwk_route_disc.h.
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

#ifndef NWK_DISCOVERY_H
#define NWK_DISCOVERY_H
#include "fw.h"

/*
 * One route discovery table entry, 22 bytes: the route request being
 * discovered (originator, sender, destination and request id), its expiry,
 * the forward and residual path costs, and the rebroadcast timer and count.
 */
typedef struct {
	void *buf;                  /* +0  */
	void *retryTimer;           /* +4  */
	u16 srcAddr;                /* +8  */
	u16 senderAddr;             /* +10 */
	u16 dstAddr;                /* +12 */
	u16 expiry;                 /* +14 */
	u8  routeReqId;             /* +16 */
	u8  forwardCost;            /* +17 */
	u8  residCost;              /* +18 */
	u8  lastCost;               /* +19 */
	u8  retries;                /* +20 */
	u8  used;                   /* +21 */
} nwk_routeDiscEntry_t;        /* 22 */

/* Defined in nwk_discovery.c. */
void tl_zbNwkNlmeNwkDiscRequestHandler(void *arg);
void tl_zbNwkNlmeNwkDiscConfirm(void *arg);

#endif /* NWK_DISCOVERY_H */
