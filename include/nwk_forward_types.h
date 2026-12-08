/*
 * nwk_forward_types.h -- the routing table entry.
 *
 * The entry of the network layer's routing table (Zigbee specification
 * 3.6.3.2), with the SDK's nwk.h field names: destination, next hop, route
 * status, the many-to-one, route-record-required and group-id flags, the
 * transmit failure count, the residual cost and the forget counter. Also
 * brings in the buffer pool model (zb_buffer_model.h) its users need.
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

#ifndef NWK_FORWARD_TYPES_H
#define NWK_FORWARD_TYPES_H
#include "fw.h"

#include "zb_buffer_model.h"

/* One routing table entry, 8 bytes. */
typedef struct {
	u16 dstAddr;                /* +0 */

	u16 nextHopAddr;            /* +2 */
	u8  status;                 /* +4 */
	u8  noRouteCache        : 1; /* +5 */
	u8  manyToOne           : 1;
	u8  routeRecordRequired : 1;
	u8  groupIdFlag         : 1;
	u8  transFail           : 4;
	u8  residCost;              /* +6 */
	u8  forgetCnt;              /* +7 */
} nwk_routingTabEntry_t;       /* 8 */

#endif /* NWK_FORWARD_TYPES_H */
