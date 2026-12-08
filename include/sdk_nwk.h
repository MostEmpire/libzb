/*
 * sdk_nwk.h -- the network layer's constants.
 *
 * Restates the constants of zigbee/nwk/includes/nwk.h (and the protocol
 * version from zigbee/common/includes/zb_config.h) that the stack uses, with
 * the SDK's names and values: the broadcast address range, the NLDE/NLME
 * primitive ids the layers post to one another, device types, status codes,
 * network command ids and status codes, routing-table entry states and the
 * NIB attribute ids (Zigbee specification 3.2, 3.4 and 3.5).
 *
 * Most are enum members in the SDK; they are defines here so that a value is
 * a plain constant wherever it is used, as with nwk_handles.h.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/nwk/includes/nwk.h, whose declarations
 *   this file restates)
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

#ifndef SDK_NWK_H
#define SDK_NWK_H

/*
 * The top eight short addresses, 0xfff8 to 0xffff, are the broadcast range.
 * The SDK writes the mask inline; NWK_BROADCAST_MASK is this library's name
 * for it.
 */
#define NWK_BROADCAST_MASK                  0xfff8
#define ZB_NWK_IS_ADDRESS_BROADCAST(addr)   (((addr) & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK)

/* The primitive ids the layers post to one another. */
#define NWK_NLDE_DATA_REQ                   0x70
#define NWK_NLME_NWK_DISCOVERY_REQ          0x73
#define NWK_NLME_NWK_DISCOVERY_CNF          0x74
#define NWK_NLME_NWK_FORMATION_REQ          0x75
#define NWK_NLME_NWK_FORMATION_CNF          0x76
#define NWK_NLME_PERMIT_JOINING_REQ         0x77
#define NWK_NLME_START_ROUTER_REQ           0x79
#define NWK_NLME_ED_SCAN_REQ                0x7b
#define NWK_NLME_JOIN_REQ                   0x7d
#define NWK_NLME_DIRECT_JOIN_REQ            0x80
#define NWK_NLME_LEAVE_REQ                  0x82
#define NWK_NLME_RESET_REQ                  0x85
#define NWK_NLME_SYNC_REQ                   0x87
#define NWK_NLME_GET_REQ                    0x8a
#define NWK_NLME_SET_REQ                    0x8c
#define NWK_NLME_ROUTE_DISCOVERY_REQ        0x8f

/* nwk_deviceType_t. */
#define NWK_DEVICE_TYPE_COORDINATOR         0
#define NWK_DEVICE_TYPE_ROUTER              1
#define NWK_DEVICE_TYPE_ED                  2

/* nwk_broadcast_address_t. */
#define NWK_BROADCAST_ALL_DEVICES           0xffff
#define NWK_BROADCAST_RX_ON_WHEN_IDLE       0xfffd
#define NWK_BROADCAST_ROUTER_COORDINATOR    0xfffc

/*
 * Not SDK names: two short addresses the stack uses as markers rather than as
 * destinations. NWK_ADDR_UNKNOWN (0xfffe, the value the SDK calls
 * NWK_BROADCAST_RESERVED) is what an address-map entry, a broadcast record or
 * a next hop holds while only the IEEE address is known. NWK_ADDR_NONE
 * (0xffff) is "no short address": what an association starts from before one
 * is allocated, and what an address lookup starts from before it finds one.
 */
#define NWK_ADDR_UNKNOWN                    0xfffe
#define NWK_ADDR_NONE                       0xffff

/* zb_nwk_status_t. */
#define NWK_STATUS_SUCCESS                  0x00
#define NWK_STATUS_INVALID_PARAMETER        0xc1
#define NWK_STATUS_INVALID_REQUEST          0xc2
#define NWK_STATUS_NOT_PERMITTED            0xc3
#define NWK_STATUS_STARTUP_FAILURE          0xc4
#define NWK_STATUS_NEIGHBOR_TABLE_FULL      0xc7
#define NWK_STATUS_UNKNOWN_DEVICE           0xc8
#define NWK_STATUS_NO_NETWORKS              0xca
#define NWK_STATUS_ROUTE_DISCOVERY_FAILED   0xd0
#define NWK_STATUS_FRAME_NOT_BUFFERED       0xd3

/* The network status command's status codes. */
#define NWK_COMMAND_STATUS_NONE_TREE_LINK_FAILURE       0x02
#define NWK_COMMAND_STATUS_MANY_TO_ONE_ROUTE_FAILURE    0x0c
#define NWK_COMMAND_STATUS_ADDRESS_CONFLICT             0x0d
#define NWK_COMMAND_STATUS_PAN_IDENTIFIER_UPDATE        0x0f

/* (nwk.h's rejoinNwk_method_t is an enum in nwk_nlme_types.h.) */

/* frameType_t, the frame control's frame type. */
#define FRAME_TYPE_COMMAND                  1
#define FRAME_TYPE_INTERPAN                 3

/* The frame control's protocol version (zb_config.h). */
#define ZB_PROTOCOL_VERSION                 2

/* nwk_cmdId_t. */
#define NWK_CMD_NETWORK_STATUS              0x03
#define NWK_CMD_LEAVE                       0x04
#define NWK_CMD_REJOIN_RESPONSE             0x07

/* nwk_routeState_t, a routing table entry's status. */
#define NWK_ROUTE_STATE_ACTIVE              0
#define NWK_ROUTE_STATE_DISCOVERY_UNDERWAY  1
#define NWK_ROUTE_STATE_DISCOVERY_FAILED    2
#define NWK_ROUTE_STATE_DISCOVERY_INACTIVE  3
#define NWK_ROUTE_STATE_VALIDATION_UNDERWAY 4

/* nib_attribute_t: the NIB attribute ids, those this library names. */
#define NIB_ATTRIBUTE_PAN_ID                        0x80
#define NIB_ATTRIBUTE_SYM_LINK                      0x8E
#define NIB_ATTRIBUTE_NETWORK_ADDRESS               0x96
#define NIB_ATTRIBUTE_EXTENDED_PANID                0x9A
#define NIB_ATTRIBUTE_USE_MULTICAST                 0x9B
#define NIB_ATTRIBUTE_IS_CONCENTRATOR               0x9D
#define NIB_ATTRIBUTE_LEAVEREQALLOWED               0xAA
#define NIB_ATTRIBUTE_END_DEVICE_TIMEOUT_DEFAULT    0xAC

#endif /* SDK_NWK_H */
