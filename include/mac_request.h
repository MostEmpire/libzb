/*
 * mac_request.h -- the MCPS-DATA.request primitive.
 *
 * What NWK and the Green Power stub hand the MAC to send a data frame
 * (IEEE 802.15.4-2006, 7.1.1.1), laid out as tl_zb_mac.h lays it out. It
 * sits at the front of the pool buffer that carries the frame; network
 * security reads it as well. When the frame is queued for indirect
 * transmission, the MAC overwrites the request's first five bytes with
 * mac_indirect.h's mac_pendingTx_t once the MAC header has been built.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/mac/includes/tl_zb_mac.h, whose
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

#ifndef MAC_REQUEST_H
#define MAC_REQUEST_H
#include "mac_data_primitives.h"

/* tl_zb_mac.h's zb_mscp_data_req_t; the offsets are packed TC32 offsets. */
typedef struct {
	mac_address_t srcAddr;      /* +0, mode at +8 */
	u16 dstPanId;              /* +9 */
	mac_address_t dstAddr;      /* +11, mode at +19 */
	u8 msduLength;             /* +20 */
	u8 *msdu;                  /* +21 */
	u8 msduHandle;             /* +25 */
	u8 txOptions;              /* +26 */
	u8 securityLevel;          /* +27 */
	u8 keyIdMode;              /* +28 */
	u8 keySource[8];           /* +29 */
	u8 keyIndex;               /* +37 */
} zb_mscp_data_req_t;          /* 38 */

#endif /* MAC_REQUEST_H */
