/*
 * mac_receive.h -- what the MAC's receive path produces.
 *
 * The parsed MAC header (tl_zb_mac_mhr_t) that mac_common.c's parser fills
 * in, the internal receive indication the transceiver writes over a received
 * frame's buffer, the beacon notification passed up to NWK during an active
 * scan, and the application's MAC event hooks. The internal indication is
 * distinct from the 44-byte MCPS-DATA.indication NWK receives
 * (mac_data_primitives.h).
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

#ifndef MAC_RECEIVE_H
#define MAC_RECEIVE_H
#include "fw.h"
#include "mac_data_primitives.h"

/*
 * proj/common/types.h's tl_zb_addr_t: a short or an extended address; the
 * address mode stored beside it says which member is live.
 */
typedef union {
	u16 shortAddr;
	u8  extAddr[8];
} tl_zb_addr_t;                /* 8 */

/* tl_zb_mac.h's tl_zb_mac_mhr_t, the parsed MAC header. */
typedef struct {
	u16 frameCtrl;              /* +0  */
	u8  dstAddrMode;            /* +2  */
	u8  srcAddrMode;            /* +3  */
	u8  panIdMode;              /* +4  */
	u8  seqNum;                 /* +5  */
	u16 dstPanId;               /* +6  */
	tl_zb_addr_t dstAddr;       /* +8  */
	u16 srcPanId;               /* +16 */
	tl_zb_addr_t srcAddr;       /* +18 */
} tl_zb_mac_mhr_t;             /* 26 */

/* The transceiver's internal receive indication. */
typedef struct {
	u32 timestamp;              /* +0  */
	u8 *msdu;                   /* +4  */
	u16 srcPanId;               /* +8  */
	tl_zb_addr_t srcAddr;       /* +10 */
	u8  srcAddrMode;            /* +18 */
	u8  msduLength;             /* +19 */
	u8  lqi;                    /* +20 */
	u8  channel;                /* +21 */
} tl_zb_mac_data_ind_t;        /* 22 */

/* An application hook; it sees a MAC event before the stack does. */
typedef u8 (*mac_callback)(void *p);

/* The three hooks mac_appIndCbRegister installs. */
typedef struct {
	mac_callback macBeaconReqRcvCb;         /* +0 */
	mac_callback macBeaconRcvCb;            /* +4 */
	mac_callback macAssociationReqRcvCb;    /* +8 */
} mac_appIndCb_t;

/*
 * tl_zb_mac.h's PAN descriptor (36 bytes) and MLME-BEACON-NOTIFY.indication
 * (48 bytes). The producer does not clear either object before filling the
 * subset NWK uses, so the other fields keep the bytes of the incoming
 * buffer.
 */
typedef struct {
	u32 timestamp;             /* +0 */
	u16 coordPanId;            /* +4 */
	u16 superframeSpec;        /* +6 */
	mac_address_t coordAddr;   /* +8, mode +16 */
	struct {
		u8 keySource[8];
		u8 securityLevel;
		u8 keyIdMode;
		u8 keyIndex;
	} sec;                     /* +17 */
	u8 logicalChannel;         /* +28 */
	u8 channelPage;
	u8 gtsPermit;
	u8 linkQuality;
	u8 securityFailure;
	u8 rsv[3];
} mac_panDesc_t;

typedef struct {
	mac_panDesc_t panDesc;
	u8 *pAddrList;             /* +36 */
	u8 *psdu;                  /* +40 */
	u8 bsn;                    /* +44 */
	u8 pendAddrSpec;
	u8 psduLength;
	u8 resved;
} zb_mlme_beacon_notify_ind_t;

/* libzb/mac.c */
void tl_zbPhyIndication(void *arg, tl_zb_mac_mhr_t *pMhr, u8 hdrLen);

#endif /* MAC_RECEIVE_H */
