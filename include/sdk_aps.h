/*
 * sdk_aps.h -- the APS layer's constants.
 *
 * Restates the status codes, transmit options and destination address modes
 * of zigbee/aps/aps_api.h, with the SDK's names and values. They are enums in
 * the SDK; they are defines here so that a value is a plain constant wherever
 * it is used, as with sdk_nwk.h. Every unit that needs one of these values,
 * library or application, takes it from here.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/aps/aps_api.h, whose declarations this
 *   file restates)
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

#ifndef SDK_APS_H
#define SDK_APS_H

/* aps_status_t: the ones this firmware produces or tests. */
#define APS_STATUS_SUCCESS               0x00
#define APS_STATUS_INVALID_BINDING       0xa4
#define APS_STATUS_INVALID_PARAMETER     0xa6
#define APS_STATUS_NO_ACK                0xa7
#define APS_STATUS_NO_BOUND_DEVICE       0xa8
#define APS_STATUS_NO_SHORT_ADDRESS      0xa9
#define APS_STATUS_SECURITY_FAIL         0xad
#define APS_STATUS_TABLE_FULL            0xae
#define APS_STATUS_HANDLE_BACKING        0xb1
#define APS_STATUS_SHORT_ADDR_REQUESTING 0xb2
#define APS_STATUS_INTERNAL_BUF_FULL     0xb9

/* aps_tx_options. A bitwise OR of these is a data request's txOptions. */
#define APS_TX_OPT_SECURITY_ENABLED      0x01
#define APS_TX_OPT_DISABLE_NWK_KEY       0x02
#define APS_TX_OPT_ACK_TX                0x04   /* ask the peer to acknowledge */
#define APS_TX_OPT_FRAG_PERMITTED        0x08
#define APS_TX_OPT_INCLUDE_NONCE         0x10
#define APS_TX_OPT_UNICAST_SKIP_ROUTING  0x20
#define APS_TX_OPT_INTRA_PAN             0x80

/* aps_dst_addr_mode. The SDK's spelling of NOTPRESETNT is kept. */
#define APS_DSTADDR_EP_NOTPRESETNT       0x00   /* bind: no address, no endpoint */
#define APS_SHORT_GROUPADDR_NOEP         1      /* group: address only */
#define APS_SHORT_DSTADDR_WITHEP         2      /* unicast by network address */
#define APS_LONG_DSTADDR_WITHEP          3      /* unicast by IEEE address */

#endif /* SDK_APS_H */
