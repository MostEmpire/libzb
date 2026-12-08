/*
 * sdk_zcl.h -- the SDK's ZCL core.
 *
 * Restates what the library uses of zigbee/zcl/zcl.h, defined in
 * zigbee/zcl/zcl.c (compiled from the SDK sources): ZCL initialisation and
 * cluster registration, attribute access, the Read Attributes and Report
 * Attributes commands, and the ZCL sequence number (ZCL specification 2.5).
 *
 * Spellings that differ from zcl.h without differing in code:
 *   - status_t is fw.h's u8, and bool is fw.h's u8 (proj/common/types.h);
 *   - the cluster command handler is zcl_types.h's cluster_cmdHandler_t,
 *     u8 (*)(void *), where zcl.h has status_t (*)(zclIncoming_t *);
 *   - zcl_hookFn_t takes void * where zcl.h has zclIncoming_t *.
 * zcl_cmdHandler is the task-queue callback zcl.c defines and zcl.h does not
 * declare.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/zcl/zcl.h, whose declarations this file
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

#ifndef SDK_ZCL_H
#define SDK_ZCL_H
#include "fw.h"
#include "zcl_types.h"          /* zclAttrInfo_t, cluster_*_t */
#include "af_types.h"           /* epInfo_t */
#include "app_zcl_tables.h"     /* zcl_specClusterInfo_t, as zcl.h has it */

/*
 * The manuCode of a command or cluster that is not manufacturer-specific.
 */
#define MANUFACTURER_CODE_NONE							0x0000

/* The hook zcl_init installs for every incoming ZCL frame. */
typedef void (*zcl_hookFn_t)(void *pInHdlrMsg);

/*
 * A Read Attributes command: a count followed by a flexible array of
 * attribute ids, so the caller supplies the storage. The struct is packed,
 * so attrID[0] sits at offset 1 and is not aligned.
 */
typedef struct {
	u8  numAttr;
	u16 attrID[];
} zclReadCmd_t;

void zcl_init(zcl_hookFn_t fn);
void zcl_register(u8 endpoint, u8 clusterNum,
                  zcl_specClusterInfo_t *info);
status_t zcl_registerCluster(u8 endpoint, u16 clusterId, u16 manuCode,
                             u8 attrNum, const zclAttrInfo_t *pAttrTbl,
                             cluster_cmdHandler_t cmdHdlrFn,
                             cluster_forAppCb_t cb);
bool     zcl_analogDataType(u8 dataType);
u16      zcl_getAttrSize(u8 dataType, u8 *pData);
status_t zcl_getAttrVal(u8 endpoint, u16 clusterId, u16 attrId,
                        u16 *len, u8 *val);
status_t zcl_setAttrVal(u8 endpoint, u16 clusterId, u16 attrId,
                        u8 *val);
status_t zcl_read(u8 srcEp, epInfo_t *pDstEpInfo, u16 clusterId,
                  u16 manuCode, u8 disableDefaultRsp, u8 direction,
                  u8 seqNo, zclReadCmd_t *readCmd);
status_t zcl_report(u8 srcEp, epInfo_t *pDstEpInfo, u8 disableDefaultRsp,
                    u8 direction, u8 seqNo, u16 manuCode, u16 clusterId,
                    u16 attrID, u8 dataType, u8 *pData);
void     zcl_cmdHandler(void *pCmd);                                    /* zcl.c */

extern u8 zcl_seqNum;

/*
 * ZCL_ATTR_GLOBAL_CLUSTER_REVISION_DEFAULT (zcl.c); every cluster's 0xfffd
 * attribute points at it.
 */
extern const u16 zcl_attr_global_clusterRevision;

#endif /* SDK_ZCL_H */
