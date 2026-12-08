/*
 * sdk_gp.h -- the SDK's Green Power proxy interface.
 *
 * Restates what the library's Green Power proxy (gp_base.c) uses of
 * zigbee/gp/gp.h and zigbee/zcl/general/zcl_greenPower.h: the proxy table and
 * its entry layout (defined in zigbee/gp/gp_proxyTab.c), the Green Power
 * profile, endpoint and GPD command ids, the application's GP callbacks, and
 * the GP Notification and GP Commissioning Notification commands a proxy
 * tunnels to the sinks (Zigbee Green Power specification, A.3.3.4.1 and
 * A.3.3.4.3).
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/gp/gp.h and
 *   zigbee/zcl/general/zcl_greenPower.h, whose declarations this file
 *   restates)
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

#ifndef SDK_GP_H
#define SDK_GP_H
#include "fw.h"
#include "gp_receive.h"         /* gpdId_t */
#include "af_types.h"           /* epInfo_t */

/* The proxy table's list sizes and entry count (gp.h). */
#define PROXY_LIGHTWEIGHT_SINK_ADDR_LIST_NUM    2
#define PROXY_SINK_GROUP_LIST_NUM               2
#define GPP_MAX_PROXY_TABLE_ENTRIES             5

/* The Green Power profile and endpoint (zb_af.h and gp.h). */
#define GP_PROFILE_ID                           0xA1E0
#define GREEN_POWER_ENDPOINT                    0xF2

#define GPP_COMMISSIONING_WINDOW_DEFAULT        180     /* seconds */
#define GP_TRANSMIT_CHANNEL_TIMEOUT             5       /* seconds */

/* The GPD command ids the GP endpoint treats specially (zcl_greenPower.h). */
#define GP_COMMISSIONING_COMMAND_ID             0xE0
#define GP_DECOMMISSIONING_COMMAND_ID           0xE1
#define GP_SUCCESS_COMMAND_ID                   0xE2
#define GP_CHANNEL_REQ_COMMAND_ID               0xE3
#define GP_COMMISSIONING_REPLY                  0xF0
#define GP_CHANNEL_CONFIGURATION_COMMAND_ID     0xF3

/* A proxy table entry's options (zcl_greenPower.h's bit layout). */
typedef union {
	u16 opts;
	struct {
		u16 appId                : 3;
		u16 entryActive          : 1;
		u16 entryValid           : 1;
		u16 seqNumCap            : 1;
		u16 lightWeightUnicastGPS: 1;
		u16 derivedGroupGPS      : 1;
		u16 commGroupGPS         : 1;
		u16 firstToForward       : 1;
		u16 inRange              : 1;
		u16 gpdFixed             : 1;
		u16 hasAllUnicastRoutes  : 1;
		u16 assignedAlias        : 1;
		u16 secUse               : 1;
		u16 optsExtension        : 1;
	} bits;
} gpProxyEntryOpt_t;

/* A proxy entry's security options (zcl_greenPower.h). */
typedef union {
	u8 opts;
	struct {
		u8 secLevel   : 2;
		u8 secKeyType : 3;              /* gpSecKeyType_t */
		u8 reserved   : 3;
	} bits;
} gpSecOpt_t;

/*
 * A lightweight sink address list item. Ten bytes: who the sink is, and
 * where it is now.
 */
typedef struct {
	u8  sinkIeeeAddr[8];
	u16 sinkNwkAddr;
} gpLwSinkAddrListItem_t;

/* A sink group list item: the group and the alias used to reach it. */
typedef struct {
	u16 groupId;
	u16 alias;
} gpSinkGroupListItem_t;

/*
 * A proxy table entry (Green Power specification A.3.4.2, zcl_greenPower.h).
 * The SDK header's comment says 75 bytes; the entry is 65, the packed sum of
 * the fields with no padding -- the SDK comment counts a natural-alignment
 * layout that -fpack-struct does not produce. The flag byte is at +64, the
 * lightweight sink list at +36 with a stride of ten, and the short address
 * inside its first item at +44.
 */
typedef struct {
	gpdId_t gpdId;                          /* +0  */
	gpProxyEntryOpt_t options;              /* +8  */
	u16 gpdAssignedAlias;                   /* +10 */
	gpSecOpt_t secOptions;                  /* +12 */
	u8  endpoint;                           /* +13 */
	u8  groupcastRadius;                    /* +14 */
	u8  searchCnt;                          /* +15 */
	u8  gpdKey[16];                         /* +16 */
	u32 gpdSecFrameCnt;                     /* +32 */
	gpLwSinkAddrListItem_t
	    lightweightSinkAddrList[PROXY_LIGHTWEIGHT_SINK_ADDR_LIST_NUM];  /* +36 */
	gpSinkGroupListItem_t
	    sinkGroupList[PROXY_SINK_GROUP_LIST_NUM];                       /* +56 */
	u8  used        : 1;                    /* +64 */
	u8  lwSinkCnt   : 2;
	u8  sinkGroupCnt: 2;
	u8  resv        : 3;
} gpProxyTabEntry_t;                       /* 65 */

/* The proxy table (gp.h): the entries and how many are in use. */
typedef struct {
	gpProxyTabEntry_t gpProxyTab[GPP_MAX_PROXY_TABLE_ENTRIES];
	u8 gpProxyTabNum;
} gp_proxyTab_t;

extern gp_proxyTab_t g_gpProxyTab;                      /* gp_proxyTab.c */

u8 gp_getProxyTabEntryTotalNum(void);
void gpProxyTabUpdate(void);
gpProxyTabEntry_t *gp_getProxyTabByGpdId(u8 appId, gpdId_t gpdId);

/* The GP Response's channel byte (gp.h). */
typedef union {
	u8 channel;
	struct {
		u8 operationChannel : 4;
		u8 basic            : 1;
		u8 reserved         : 3;
	} bits;
} gpd_channelConfigurationCmd_payload_t;

/* The application's GP callbacks (gp.h); gp.c defines gpAppCb. */
typedef bool (*gpChangleChannelReqCb_t)(void);
typedef void (*gpCommissioningModeCb_t)(bool isCommissioningMode);

typedef struct {
	gpChangleChannelReqCb_t gpChangleChannelReqCb;
	gpCommissioningModeCb_t gpCommissioningModeCb;
} gp_appCb_t;

extern gp_appCb_t *gpAppCb;

/* The GPP-GPD link byte of a notification (zcl_greenPower.h). */
typedef union {
	u8 link;
	struct {
		u8 rssi : 6;
		u8 lqi  : 2;
	} bits;
} gpGppGpdLink_t;

/* The options of a GP Notification (zcl_greenPower.h). */
typedef union {
	u16 opts;
	struct {
		u16 appId            : 3;
		u16 alsoUnicast      : 1;
		u16 alsoDerivedGroup : 1;
		u16 alsoCommGroup    : 1;
		u16 secLevel         : 2;
		u16 secKeyType       : 3;
		u16 rxAfterTx        : 1;
		u16 gpTxQueueFull    : 1;
		u16 bidirectionalCap : 1;
		u16 proxyInfoPresent : 1;
		u16 reserved         : 1;
	} bits;
} gpNotiOpt_t;

/* GP Notification (zcl_greenPower.h). */
typedef struct {
	gpdId_t gpdId;                  /* +0  */
	u8  *pGpdCmdPayload;            /* +8  */
	u32 gpdSecFrameCnt;             /* +12 */
	gpNotiOpt_t options;            /* +16 */
	u16 gppShortAddr;               /* +18 */
	u8  endpoint;                   /* +20 */
	u8  gpdCmdID;                   /* +21 */
	u8  payloadLen;                 /* +22 */
	gpGppGpdLink_t gppGpdLink;      /* +23 */
} zcl_gp_notificationCmd_t;        /* 24 */

/* The options of a GP Commissioning Notification (zcl_greenPower.h). */
typedef union {
	u16 opts;
	struct {
		u16 appId            : 3;
		u16 rxAfterTx        : 1;
		u16 secLevel         : 2;
		u16 secKeyType       : 3;
		u16 secPrcFailed     : 1;
		u16 bidirectionalCap : 1;
		u16 proxyInfoPresent : 1;
		u16 reserved         : 4;
	} bits;
} gpCommNotiOpt_t;

/* GP Commissioning Notification (zcl_greenPower.h). */
typedef struct {
	gpdId_t gpdId;                  /* +0  */
	u8  *pGpdCmdPayload;            /* +8  */
	u32 gpdSecFrameCnt;             /* +12 */
	u32 mic;                        /* +16 */
	gpCommNotiOpt_t options;        /* +20 */
	u16 gppShortAddr;               /* +22 */
	u8  endpoint;                   /* +24 */
	u8  gpdCmdID;                   /* +25 */
	u8  payloadLen;                 /* +26 */
	gpGppGpdLink_t gppGpdLink;      /* +27 */
} zcl_gp_commissioningNotificationCmd_t;   /* 28 */

/* A notification waiting for its tunneling delay (gp.h). */
typedef struct {
	epInfo_t dstEpInfo;             /* +0  */
	union {
		zcl_gp_notificationCmd_t gpNotificationCmd;
		zcl_gp_commissioningNotificationCmd_t gpCommissioningNotificationCmd;
	};                              /* +18 */
} gp_noti_t;                       /* 46 */

/* Send a GP Notification or GP Commissioning Notification (zcl_greenPower.h). */
status_t zcl_gp_notificationCmd(u8 srcEp, epInfo_t *pDstEpInfo, u8 disableDefaultRsp, u8 seqNo,
                                zcl_gp_notificationCmd_t *pCmd);
status_t zcl_gp_commissioningNotificationCmd(u8 srcEp, epInfo_t *pDstEpInfo, u8 disableDefaultRsp,
                                             u8 seqNo, zcl_gp_commissioningNotificationCmd_t *pCmd);

#endif /* SDK_GP_H */
