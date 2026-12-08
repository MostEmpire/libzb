/*
 * zb_info.h -- the stack information block, g_zbInfo's type.
 *
 * g_zbInfo holds the stack's persistent configuration in one 192-byte
 * block, as the SDK's zb_common.h lays it out:
 *
 *     +0    macPib          the MAC PIB (tl_zb_mac_pib.h),        76 bytes
 *     +76   nwkNib          the NWK NIB (nwk_nib.h),              60 bytes
 *     +136  touchlinkAttr   touchlink attributes,                  8 bytes
 *     +144  bdbAttr         the BDB attributes (bdb.h),           48 bytes
 *
 * Every unit that reads it uses this one type. The declaration below
 * carries no alignment attribute: alignment belongs on the object, and some
 * units reach its wider fields a byte at a time, so each unit that wants the
 * word-aligned view adds it on a redeclaration of its own.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/common/includes/zb_common.h and the
 *   headers it draws on, whose declarations this file restates)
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

#ifndef ZB_INFO_H
#define ZB_INFO_H

#include "fw.h"

/*
 * The MAC capability information octet (IEEE 802.15.4 7.3.1.2). The SDK
 * declares the bitfield alone; `raw' is added here because several units
 * assign the whole octet and test it against the MAC_CAP_* masks rather
 * than reading a field. The anonymous struct is legal because the build
 * passes -fms-extensions, so `x.devType' and `x.raw' name the same byte.
 */
typedef union {
	u8 raw;
	struct {
		u8 altPanCoord    : 1;
		u8 devType        : 1;
		u8 powerSrc       : 1;
		u8 rcvOnWhenIdle  : 1;
		u8 reserved       : 2;
		u8 secuCapability : 1;
		u8 allocAddr      : 1;
	};
} capability_info_t;               /* 1 */

/*
 * The Zigbee beacon payload (Zigbee spec 3.6.7): what a beacon says about
 * this device and its network. It sits inside the PIB as a structure;
 * nwk_formation.c writes six of its fields one at a time.
 */
typedef struct {
	u8 protocol_id;                 /* +0 */
	u8 stack_profile    : 4;        /* +1 */
	u8 protocol_version : 4;
	u8 long_uptime        : 1;      /* +2 bit 0 */
	u8 tc_connectivity    : 1;
	u8 router_capacity    : 1;
	u8 device_depth       : 4;
	u8 end_device_capacity: 1;
	u8 extended_panid[8];           /* +3  */
	u8 txoffset[3];                 /* +11 */
	u8 nwk_update_id;               /* +14 */
} zb_mac_beacon_payload_t;         /* 15 */

/* The MAC PIB (IEEE 802.15.4 7.4.2), as the SDK's tl_zb_mac_pib.h lays it out. */
typedef struct {
	u32 beaconTxTime;               /* +0  */
	u8  coordExtAddress[8];         /* +4  */
	u8  extAddress[8];              /* +12 */
	u16 ackWaitDuration;            /* +20 */
	u16 coordShortAddress;          /* +22 */
	u16 panId;                      /* +24 */
	u16 shortAddress;               /* +26 */
	u16 superframeOrder;            /* +28 */
	u16 transactionPersistenceTime; /* +30 */
	u16 frameTotalWaitTime;         /* +32 */
	u16 syncSymbolOffset;           /* +34 */
	zb_mac_beacon_payload_t beaconPayload; /* +36 */
	u8  beaconPayloadLen;           /* +51 */
	u8  associationPermit;          /* +52 */
	u8  associatedPanCoord;         /* +53 */
	u8  autoReq;                    /* +54 */
	u8  battLifeExt;                /* +55 */
	u8  battLifeExtPeriods;         /* +56 */
	u8  beaconOrder;                /* +57 */
	u8  beaconSeqNum;               /* +58 */
	u8  seqNum;                     /* +59 */
	u8  frameRetryNum;              /* +60 */
	u8  respWaitTime;               /* +61 */
	u8  maxCsmaBackoffs;            /* +62 */
	u8  promiscuousMode;            /* +63 */
	u8  timeStampSupported;         /* +64 */
	u8  securityEnabled;            /* +65 */
	u8  gtsPermit;                  /* +66 */
	u8  minBe;                      /* +67 */
	u8  maxBe;                      /* +68 */
	u8  phyPageCur;                 /* +69 */
	u8  phyChannelCur;              /* +70 */
	u8  rxOnWhenIdle;               /* +71 */
	u8  txPower;                    /* +72 */
	u8  resv[3];                    /* +73 */
} tl_zb_mac_pib_t;                 /* 76 */

/*
 * The NWK information base (Zigbee spec 3.5.2), in the SDK's router-role
 * layout (nwk_nib.h).
 */
typedef struct {
	u32 passiveAckTimeout;          /* +0  */
	u8  linkStatusPeriod;           /* +4  */
	u8  maxBroadcastRetries;        /* +5  */
	u8  maxChildren;                /* +6  */
	u8  maxRouters;                 /* +7  */
	u8  maxSourceRoute;             /* +8  */
	u8  concentratorRadius;         /* +9  */
	u8  concentratorDiscoveryTime;  /* +10 */
	u8  routerAgeLimit;             /* +11 */
	u32 nwkBroadcastDeliveryTime;   /* +12 */
	u8  extPANId[8];                /* +16 */
	u16 panId;                      /* +24 */
	u16 nwkAddr;                    /* +26 */
	u16 managerAddr;                /* +28 */
	u16 txTotal;                    /* +30 */
	u16 txFail;                     /* +32 */
	u16 transactionPersistenceTime; /* +34 */
	u8  seqNum;                     /* +36 */
	u8  depth;                      /* +37 */
	capability_info_t capabilityInfo; /* +38 */
	u8  addrAlloc;                  /* +39 */
	u8  updateId;                   /* +40 */
	u8  stackProfile;               /* +41 */
	u8  allFresh;                   /* +42 */
	u8  secAllFrames;               /* +43 */
	u8  maxDepth;                   /* +44 */
	u8  reportConstantCost : 1;     /* +45 */
	u8  symLink            : 1;
	u8  useTreeRouting     : 1;
	u8  useMulticast       : 1;
	u8  isConcentrator     : 1;
	u8  uniqueAddr         : 1;
	u8  timeStamp          : 1;
	u8  leaveReqAllowed    : 1;
	u8  parentInfo;                 /* +46 */
	u8  endDevTimeoutDefault;       /* +47 */
	u8  ieeeAddr[8];                /* +48 */
	u8  leaveReqWithoutRejoinAllowed; /* +56 */
	u8  resv[3];                    /* +57 */
} nwk_nib_t;                       /* 60 */

/*
 * The address ranges a touchlink initiator hands out (zcl_touchlink_attr.h).
 * This firmware is not one, so all four are zero and nothing reads them.
 */
typedef struct {
	u16 freeNwkAddressRangeBegin;   /* +0 */
	u16 freeNwkAddressRangeEnd;     /* +2 */
	u16 freeGroupAddressRangeBegin; /* +4 */
	u16 freeGroupAddressRangeEnd;   /* +6 */
} touchlink_attr_t;                /* 8 */

/* The BDB commissioning mode bits (bdb.h). */
typedef struct {
	u8 touchlink       : 1;
	u8 networkSteer    : 1;
	u8 networkFormation: 1;
	u8 findOrBind      : 1;
	u8 resv            : 4;
} bdb_commissioningMode_t;         /* 1 */

/*
 * The BDB attributes (Base Device Behavior spec 5.3), as the SDK's bdb.h
 * lays them out. `nodeCommissioningCapability' is an enum in the SDK and one
 * byte because the build passes -fshort-enums.
 */
typedef struct {
	u32 primaryChannelSet;          /* +0  */
	u32 secondaryChannelSet;        /* +4  */
	u16 commissioningGroupId;       /* +8  */
	bdb_commissioningMode_t commissioningMode; /* +10 */
	u8  commissioningStatus;        /* +11 */
	u8  joiningNodeEui64[8];        /* +12 */
	u8  joiningNodeNewTCLinkKey[16];/* +20 */
	u8  nodeCommissioningCapability;/* +36 */
	u8  joinUsesInstallCodeKey;     /* +37 */
	u8  nodeIsOnANetwork;           /* +38 */
	u8  nodeJoinLinkKeyType;        /* +39 */
	u8  tcRequireKeyExchange;       /* +40 */
	u8  scanDuration;               /* +41 */
	u8  tcLinkKeyExchangeAttempts;  /* +42 */
	u8  tcLinkKeyExchangeAttemptsMax; /* +43 */
	u8  tcLinkKeyExchangeMethod;    /* +44 */
	u8  tcNodeJoinTimeout;          /* +45 */
	u8  resv[2];                    /* +46 */
} bdb_attr_t;                      /* 48 */

typedef struct {
	tl_zb_mac_pib_t  macPib;        /* +0   */
	nwk_nib_t        nwkNib;        /* +76  */
	touchlink_attr_t touchlinkAttr; /* +136 */
	bdb_attr_t       bdbAttr;       /* +144 */
} zb_info_t;                       /* 192 */

/*
 * Defined in libzb/zb_initialize.c. Declared without alignment, per the
 * note at the top: a unit that needs the word-aligned view redeclares it,
 * after including this header, with `__attribute__((aligned(4)))'.
 */
extern zb_info_t g_zbInfo;

#endif /* ZB_INFO_H */
