/*
 * nwk_handles.h -- the network layer's internal buffer handles.
 *
 * The handles the network layer puts on frames it originates itself, so
 * that the MAC's MCPS-DATA confirm can be routed back to the command that
 * sent the frame (the SDK's nwk_internal_handle_t in nwk.h, as defines so
 * that each value is a plain constant wherever it is used).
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

#ifndef NWK_HANDLES_H
#define NWK_HANDLES_H

#define NWK_INTERNAL_NSDU_HANDLE                             0xc0
#define NWK_INTERNAL_DATA_RECEIVED_HANDLE                    0xc1
#define NWK_INTERNAL_LINK_STATUS_CMD_HANDLE                  0xc2
#define NWK_INTERNAL_REJOIN_REQ_CMD_HANDLE                   0xc3
#define NWK_INTERNAL_REJOIN_RESP_CMD_HANDLE                  0xc4
#define NWK_INTERNAL_NETWORK_UPDATE_CMD_PAN_ID_UPDATE_HANDLE 0xc5
#define NWK_INTERNAL_LEAVE_REQ_CMD_HANDLE                    0xc6
#define NWK_INTERNAL_LEAVE_REQ_CMD_INDIRECT_HANDLE           0xc7
#define NWK_INTERNAL_NETWORK_REPORT_CMD_HANDLE               0xc8
#define NWK_INTERNAL_NETWORK_STATUS_CMD_HANDLE               0xc9
#define NWK_INTERNAL_ROUTE_REQ_CMD_HANDLE                    0xca
#define NWK_INTERNAL_ROUTE_REPLY_CMD_HANDLE                  0xcb
#define NWK_INTERNAL_ROUTE_RECORD_CMD_HANDLE                 0xcc
#define NWK_INTERNAL_ENDDEVTIMEOUT_REQ_CMD_HANDLE            0xcd
#define NWK_INTERNAL_ENDDEVTIMEOUT_RSP_CMD_HANDLE            0xce

#endif /* NWK_HANDLES_H */
