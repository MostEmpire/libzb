/*
 * nwk_primitives.h -- network discovery, join and data request primitives,
 * and the upper-layer callback table.
 *
 * The NLME-NETWORK-DISCOVERY.confirm with its network descriptors, the
 * NLME-JOIN request and confirm, the NLDE-DATA.request, and the table of
 * callbacks through which the network layer reports discovery and scan
 * results upwards. The layouts are those of the SDK's nwk.h; the discovery,
 * join and callback-registration code shares them.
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

#ifndef NWK_PRIMITIVES_H
#define NWK_PRIMITIVES_H
#include "fw.h"
#include "nwk_ctx.h"

/* One network found by a discovery: the NetworkDescriptor of the spec. */
typedef struct {
	u8 extPANId[8];             /* +0  */
	u8 logicalChannel;          /* +8  */
	u8 stackProfile;            /* +9  */
	u8 zigbeeVer;               /* +10 */
	u8 beaconOrder;             /* +11 */
	u8 superframeOrder;         /* +12 */
	u8 permitJoining;           /* +13 */
	u8 routerCapacity;          /* +14 */
	u8 endDevCapacity;          /* +15 */
} nwk_descriptor_t;            /* 16 */

/* NLME-NETWORK-DISCOVERY.confirm. */
typedef struct {
	nwk_descriptor_t nwkDescriptor[PANID_TABLE_SIZE];   /* +0   */
	u8 status;                                          /* +128 */
	u8 nwkCount;                                        /* +129 */
} nlme_nwkDisc_cnf_t;

/* The callbacks the layer above registers with the network layer. */
typedef struct {
	void (*scanConfCb)(void *arg);  /* +0 */
	void (*attrClrCb)(void);        /* +4 */
	void (*discoveryCb)(void);      /* +8, the SDK's nwkDiscoveryUserCb_t: no argument */
} nwk_upLayerCb_t;

/* NLME-JOIN.request. */
typedef struct {
	u8  extPANId[8];            /* +0  */
	u32 scanChannels;           /* +8  */
	u8  rejoinNwk;              /* +12 a rejoinNwk_method_t */
	u8  scanDuration;           /* +13 */
	u8  capabilityInfo;         /* +14 */
	bool securityEnabled;       /* +15 */
} nlme_join_req_t;             /* 16 */

/*
 * NLME-JOIN.confirm: built by nwk_join.c, read by zdo_nlme_join_confirm and
 * zdo_auth_check_timer_cb. +2 is the join status, which a timeout never
 * looks at.
 */
typedef struct {
	u16 nwkAddr;                /* +0 */
	u8  status;                 /* +2 */
	u8  activeChannel;          /* +3 */
	u8  extPANId[8];            /* +4 */
} nlme_join_cnf_t;             /* 12 */

/* NLDE-DATA.request. */
typedef struct {
	u8  ieeAddr[8];             /* +0  only meaningful inter-PAN */
	u16 dstAddr;                /* +8  */
	u8  radius;                 /* +10 */
	u8  addrMode;               /* +11 */
	u8  nonmemberRadius;        /* +12 */
	u8  discoverRoute;          /* +13 */
	u8  securityEnable;         /* +14 */
	u8  ndsuHandle;             /* +15 */
	u8 *nsdu;                   /* +16 */
	u8  nsduLen;                /* +20 */
	u8  useAlias;               /* +21 */
	u16 aliasSrcAddr;           /* +22 */
	u8  aliasSeqNum;            /* +24 */
	u8  unicastSkipRouting;     /* +25 */
} nlde_data_req_t;             /* 26 */

#endif /* NWK_PRIMITIVES_H */
