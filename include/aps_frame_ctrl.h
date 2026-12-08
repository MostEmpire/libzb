/*
 * aps_frame_ctrl.h -- APS frame-control and extended-header bits.
 *
 * The fields of the APS frame-control octet (Zigbee spec 2.2.5.1.1) as masks
 * and values, and the fragmentation field of the extended header
 * (2.2.5.1.8), shared by aps.c, aps_data.c and the indication path.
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

#ifndef APS_FRAME_CTRL_H
#define APS_FRAME_CTRL_H

/* Frame type, bits 0-1. */
#define APS_FC_FRAME_TYPE_MASK      0x03
#define APS_FRAME_TYPE_DATA         0x00
#define APS_FRAME_TYPE_CMD          0x01
#define APS_FRAME_TYPE_ACK          0x02
#define APS_FRAME_TYPE_INTERPAN     0x03

/* Delivery mode, bits 2-3. */
#define APS_FC_DELIVERY_MODE_MASK   0x0c
#define APS_DELIVERY_UNICAST        0x00
#define APS_DELIVERY_INDIRECT       0x04
#define APS_DELIVERY_BROADCAST      0x08
#define APS_DELIVERY_GROUP          0x0c

#define APS_FC_ACK_FORMAT           0x10    /* ack frame acknowledges a command */
#define APS_FC_SECURITY             0x20
#define APS_FC_ACK_REQUEST          0x40
#define APS_FC_EXT_HEADER           0x80

/*
 * The two-bit fragmentation field of the extended header (blockControl). One
 * says this is the first block of a transfer, two says it is one of the
 * rest, and which it is decides what the byte after it means.
 */
#define APS_EXT_FC_FIRST_FRAGMENT   1
#define APS_EXT_FC_FRAGMENT         2

#endif /* APS_FRAME_CTRL_H */
