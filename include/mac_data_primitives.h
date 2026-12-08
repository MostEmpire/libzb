/*
 * mac_data_primitives.h -- the MAC address type and the data and
 * communication-status primitives that pass between MAC and NWK.
 *
 * MCPS-DATA.indication and MCPS-DATA.confirm (IEEE 802.15.4-2006, 7.1.1)
 * and MLME-COMM-STATUS.indication (7.1.12), laid out as the SDK's
 * tl_zb_mac.h lays them out. Each primitive is written in place over the
 * pool buffer that carried the frame or request, so fields a producer does
 * not set keep whatever bytes were there before; the notes on each type say
 * which.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/mac/includes/tl_zb_mac.h and
 *   proj/common/types.h, whose declarations this file restates)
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

#ifndef MAC_DATA_PRIMITIVES_H
#define MAC_DATA_PRIMITIVES_H
#include "fw.h"

/*
 * proj/common/types.h's addr_t: the address first (short or extended,
 * decided by the mode) and its mode after.
 */
typedef struct {
	union {
		u16 shortAddr;
		u8  extAddr[8];
	} addr;
	u8 addrMode;
} mac_address_t;                      /* 9 */

/*
 * MLME-COMM-STATUS.indication, produced by the MAC (association and orphan
 * responses) and consumed by NWK. tl_zbMacCommStatusSend does not set
 * panId, which keeps the bytes of the frame pointer that were there before;
 * the orphan-response producer also leaves panId and the unused six bytes of
 * a short destination address as they were. NWK reads the destination, its
 * mode and the status before reusing the buffer as an NLME-JOIN.indication.
 */
typedef struct {
	u16 panId;                  /* +0  */
	mac_address_t srcAddr;      /* +2, mode +10 */
	mac_address_t dstAddr;      /* +11, mode +19 */
	u8 status;                  /* +20 */
} zb_mlme_comm_status_ind_t;   /* 21 */

/*
 * tl_zb_mac.h's MCPS-DATA.indication: what the MAC hands up for a received
 * data frame, written in place over the receive buffer.
 */
typedef struct {
	u32 timestamp;              /* +0  */
	u8 *msdu;                   /* +4  */
	u8  keySource[8];           /* +8  */
	u16 srcPanId;               /* +16 */
	u16 dstPanId;               /* +18 */
	mac_address_t srcAddr;      /* +20, mode at +28 */
	u8  msduLength;             /* +29 */
	mac_address_t dstAddr;      /* +30, mode at +38 */
	u8  mpduLinkQuality;        /* +39 */
	u8  dsn;                    /* +40 */
	u8  securityLevel;          /* +41 */
	u8  keyIdMode;              /* +42 */
	u8  keyIndex;               /* +43 */
} zb_mscp_data_ind_t;          /* 44 */

/*
 * tl_zb_mac.h's MCPS-DATA.confirm. tl_zbMacMcpsDataRequestSendConfirm does
 * not fill in timestamp: those four bytes keep the front of the request (or
 * the pending-frame pointer) and are not a transmit time. msdu is copied
 * from the request's msdu pointer (+21) and remains a payload pointer for
 * NWK to parse.
 */
typedef struct {
	u32 timestamp;             /* +0, left untouched by the MAC */
	u8 *msdu;                  /* +4 */
	u8 msduHandle;             /* +8 */
	u8 status;                 /* +9 */
	u16 dstShortAddr;          /* +10, 0xfffe if not short-addressed */
	s8 rssi;                   /* +12 */
	u8 lqi;                    /* +13 */
} zb_mscp_data_conf_t;         /* 14 */

#endif /* MAC_DATA_PRIMITIVES_H */
