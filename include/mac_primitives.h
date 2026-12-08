/*
 * mac_primitives.h -- the MLME association, disassociation, orphan and
 * start primitives.
 *
 * MLME-ASSOCIATE, MLME-DISASSOCIATE, MLME-ORPHAN.response and
 * MLME-START.request (IEEE 802.15.4-2006, 7.1.3, 7.1.4, 7.1.8, 7.1.14), laid
 * out as the SDK's tl_zb_mac.h lays them out and shared by NWK and the MAC.
 * Like every primitive here, each is written in place over a pool buffer,
 * so a field its producer does not set keeps the bytes that were there.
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

#ifndef MAC_PRIMITIVES_H
#define MAC_PRIMITIVES_H
#include "fw.h"
#include "mac_data_primitives.h"

/* The MAC security parameters every MLME primitive carries. */
typedef struct {
	u8 keySource[8];
	u8 securityLevel;
	u8 keyIdMode;
	u8 keyIndex;
} mac_security_t;               /* 11 */

/* MLME-ASSOCIATE.request. */
typedef struct {
	u8  logicalChannel;         /* +0  */
	u8  channelPage;
	u16 coordPanId;             /* +2  */
	u8  coordAddress[8];        /* +4  */
	u8  coordAddrMode;          /* +12 */
	u8  capability;             /* +13 */
	mac_security_t sec;         /* +14 */
} mac_associateReq_t;           /* 25 */

/* MLME-ASSOCIATE.confirm. */
typedef struct {
	u8 parentAddress[8];
	u16 shortAddress;
	u8 status;
	mac_security_t sec;
} mac_associateCnf_t;           /* 22 */

/*
 * The disassociation primitives. They share one buffer but are separate
 * lifetimes: the confirm's status replaces the request's reason at +11. The
 * sender ignores txIndirect and the security fields, which keep the bytes
 * they arrived with. A received notification first saves the internal
 * receive payload pointer, then replaces bytes 0..7 with the parsed source
 * address; it reads the reason after that copy and leaves the security
 * bytes 9..19 alone.
 */
typedef struct {
	u16 devPanId;                   /* +0 */
	mac_address_t devAddr;          /* +2, mode +10 */
	u8 disassociateReason;          /* +11 */
	u8 txIndirect;                  /* +12 */
	mac_security_t sec;             /* +13 */
} zb_mlme_disassociate_req_t;      /* 24 */

typedef struct {
	u8 devAddress[8];               /* +0 */
	u8 disassociateReason;          /* +8 */
	mac_security_t sec;             /* +9 */
} zb_mlme_disassociate_ind_t;      /* 20 */

typedef struct {
	u16 devPanId;                   /* +0 */
	mac_address_t devAddr;          /* +2, mode +10 */
	u8 status;                      /* +11 */
} zb_mlme_disassociate_conf_t;     /* 12 */

/*
 * MLME-ORPHAN.response, built by nwk_join.c and consumed by
 * mac_cr_coordinator.c: the orphan's IEEE address (all the indication
 * carried), the short address it was given, and whether it is one of our
 * children at all (an SDK `bool').
 */
typedef struct {
	u8  orphanAddr[8];          /* +0  */
	u16 shortAddr;              /* +8  */
	u8  associated;             /* +10 */
} mac_mlme_orphan_resp_t;      /* 11 */

/*
 * MLME-START.request. The 35-byte primitive lives at the start of a pool
 * buffer; the transmit handle at +193 belongs to zb_buf_t.hdr. Producers
 * fill different subsets of the request without clearing it: the security
 * records and startTime keep the bytes they arrived with, and a router
 * start or a PAN id change also leaves channelPage untouched. Orphan
 * realignment writes only panId, logicalChannel and channelPage, after
 * saving the overlapping orphan response on the stack.
 */
typedef struct {
	u32 startTime;                   /* +0  */
	u16 panId;                       /* +4  */
	u8 logicalChannel;               /* +6  */
	u8 channelPage;                  /* +7  */
	u8 beaconOrder;                  /* +8  */
	u8 superframeOrder;              /* +9  */
	u8 panCoordinator;               /* +10 */
	u8 batteryLifeExt;               /* +11 */
	mac_security_t coordRealignSec;  /* +12 */
	u8 coordRealignment;             /* +23 */
	mac_security_t beaconSec;        /* +24 */
} zb_mac_mlme_start_req_t;          /* 35 */

#endif /* MAC_PRIMITIVES_H */
