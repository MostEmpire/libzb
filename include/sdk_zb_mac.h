/*
 * sdk_zb_mac.h -- the MAC's constants.
 *
 * Restates constants of zigbee/mac/includes/tl_zb_mac.h: the reserved
 * addresses, the MCPS/MLME primitive ids NWK and MAC post to each other, the
 * frame-control bits, the frame types and command ids, mac_sts_t, the MAC
 * context states and the scan types (IEEE 802.15.4-2006, 5.2 and 7.1).
 *
 * The SDK's names throughout; tl_zb_mac.h's enums are spelled as macros so a
 * unit can take one value without the rest. The frame layout tl_zb_mac.h
 * does not name is in mac_frame.h.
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

#ifndef SDK_ZB_MAC_H
#define SDK_ZB_MAC_H

/*
 * Reserved addresses. 0xfffe in a short-address field says the device is
 * addressed by its extended address instead: it has no short address to send
 * from.
 */
#define MAC_PAN_ID_BROADCAST            0xffff
#define MAC_ADDR_USE_EXT                0xfffe
#define MAC_SHORT_ADDR_BROADCAST        0xffff
#define MAC_SHORT_ADDR_NONE             0xffff   /* no short address yet */

/*
 * A beacon or superframe order of 15: no beacons, the only mode a Zigbee PRO
 * network uses.
 */
#define ZB_TURN_OFF_ORDER               15

/*
 * The first and last of the sixteen 2.4 GHz channels; the SDK writes the
 * last as START + TL_ZB_MAC_CHANNEL_NUM - 1.
 */
#define TL_ZB_MAC_CHANNEL_START         11
#define TL_ZB_MAC_CHANNEL_STOP          26

/* The MCPS/MLME primitive ids. */
#define MAC_MCPS_DATA_CNF               0x41
#define MAC_MCPS_DATA_IND               0x42
#define MAC_MLME_ASSOCIATE_CNF          0x46
#define MAC_MLME_ASSOCIATE_REQ          0x45
#define MAC_MLME_ASSOCIATE_IND          0x47
#define MAC_MLME_ASSOCIATE_RES          0x48
#define MAC_MLME_DISASSOCIATE_REQ       0x49
#define MAC_MLME_BEACON_NOTIFY_IND      0x4c
#define MAC_MLME_ORPHAN_IND             0x4f
#define MAC_MLME_ORPHAN_RES             0x50
#define MAC_MLME_RESET_REQ              0x51
#define MAC_MLME_RESET_CNF              0x52
#define MAC_MLME_SCAN_REQ               0x55
#define MAC_MLME_SCAN_CNF               0x56
#define MAC_MLME_COMM_STATUS_IND        0x57
#define MAC_MLME_START_REQ              0x5a
#define MAC_MLME_START_CNF              0x5b
#define MAC_MLME_POLL_REQ               0x5d
#define MAC_MLME_POLL_CNF               0x5e
#define MAC_MLME_POLL_IND               0x63

/*
 * Frame-control masks: ACK_REQ, INTRA_PAN and FRAME_TYPE in the low byte,
 * the two address-mode fields in the high byte. Intra-PAN is the 2006
 * standard's PAN ID compression: one PAN id serves both addresses.
 */
#define MAC_FCF_ACK_REQ_BIT             0x20
#define MAC_FCF_INTRA_PAN_BIT           0x40
#define MAC_FCF_DST_ADDR_BIT            0x0c
#define MAC_FCF_SRC_ADDR_BIT            0xc0
#define MAC_FCF_FRAME_TYPE              0x07

/*
 * zb_addr_mode_t: one encoding for the 802.15.4 frame's two-bit address-mode
 * fields, an addr_t's mode, the NWK primitives' address mode and a neighbour
 * entry's. (proj/common/types.h names the same three values ADDR_MODE_*; the
 * SDK's own sources use these.) The APS destination mode is a different
 * enumeration: sdk_aps.h.
 */
#define ZB_ADDR_NO_ADDR                 0
#define ZB_ADDR_16BIT_DEV_OR_BROADCAST  2
#define ZB_ADDR_64BIT_DEV               3

/* mac_tx_options_bits_e. */
#define MAC_TX_OPTION_ACKNOWLEDGED_BIT          1
#define MAC_TX_OPTION_INDIRECT_TRANSMISSION_BIT 4

/* mac_frame_type_e: the frame type in frame-control bits 0..2. */
#define MAC_FRAME_BEACON                0
#define MAC_FRAME_DATA                  1
#define MAC_FRAME_ACKNOWLEDGMENT        2
#define MAC_FRAME_COMMAND               3

/* mac_command_frame_id. */
#define MAC_CMD_ASSOCIATION_REQUEST     1
#define MAC_CMD_ASSOCIATION_RESPONSE    2
#define MAC_CMD_DISASSOCIATION_NOTIFICATION 3
#define MAC_CMD_DATA_REQUEST            4
#define MAC_CMD_ORPHAN_NOTIFICATION     6
#define MAC_CMD_BEACON_REQUEST          7
#define MAC_CMD_COORDINATOR_REALIGNMENT 8

/* g_zbMacCtx.status: what the MAC is in the middle of. */
#define ZB_MAC_STATE_NORMAL             0
#define ZB_MAC_STATE_ED_SCAN            1
#define ZB_MAC_STATE_ACTIVE_SCAN        2
#define ZB_MAC_STATE_ORPHAN_SCAN        3
#define ZB_MAC_STATE_PASSIVE_SCAN       4
#define ZB_MAC_STATE_INDIRECT_DATA      5

/*
 * mac_sts_t. MAC_STA_FRAME_PENDING is a success too: the frame went and its
 * acknowledgement came back with the frame-pending bit set, the far side
 * holding something for us.
 */
#define MAC_SUCCESS                     0x00
#define MAC_TX_ABORTED                  0x1d
#define MAC_STA_FRAME_PENDING           0x20
#define MAC_STA_CHANNEL_ACCESS_FAILURE  0xe1
#define MAC_STA_FRAME_TOO_LONG          0xe5
#define MAC_STA_INVALID_PARAMETER       0xe8
#define MAC_STA_NO_ACK                  0xe9
#define MAC_STA_NO_BEACON               0xea   /* a scan heard nothing */
#define MAC_STA_NO_DATA                 0xeb
#define MAC_STA_NO_SHORT_ADDRESS        0xec
#define MAC_STA_TRANSACTION_EXPIRED     0xf0
#define MAC_STA_TRANSACTION_OVERFLOW    0xf1
#define MAC_STA_TX_ACTIVE               0xf2
#define MAC_STA_IN_SCAN_DOING           0xfc   /* a scan is already running */

/* zb_mac_scan_type_e. The firmware never makes a passive scan (2). */
#define ED_SCAN                         0
#define ACTIVE_SCAN                     1
#define ORPHAN_SCAN                     3

#endif /* SDK_ZB_MAC_H */
