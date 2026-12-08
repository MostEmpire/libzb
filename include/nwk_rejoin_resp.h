/*
 * nwk_rejoin_resp.h -- the rejoin response buffer over its transmit lifetime.
 *
 * nwk_tx builds the MCPS-DATA.request (tl_zb_mac.h's zb_mscp_data_req_t,
 * mac_request.h) over the first 38 bytes, and the MAC turns the same front
 * into the 14-byte confirm. `secured' rides past both at +40: the senders
 * (nwk_join.c and nwk_addr_conflict.c) write it, tl_zbNwkSendRejoinRespCmd
 * and nwk_tx leave it alone, and tl_zbMcpsRejoinRespCnfHandler reads it back
 * from the confirm buffer. No SDK header names it; it appears to be a private
 * NWK scratch byte. +38 and +39 are touched by nothing on this path -- the
 * senders, nwk_tx, tl_zbMacMcpsDataRequestProc/SendConfirm,
 * tl_zbMacMcpsDataConfirmHandler or the confirm handler.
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

#ifndef NWK_REJOIN_RESP_H
#define NWK_REJOIN_RESP_H

#include "fw.h"
#include "mac_request.h"        /* zb_mscp_data_req_t */

typedef struct {
	zb_mscp_data_req_t macDataReq;  /* +0, built by nwk_tx */
	u8 unused38[2];                 /* +38 */
	u8 secured;                     /* +40 */
} nwk_rejoinRespBuf_t;             /* 41 */

#endif /* NWK_REJOIN_RESP_H */
