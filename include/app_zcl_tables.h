/*
 * app_zcl_tables.h -- the shapes of the application endpoint's constant
 * tables.
 *
 * The stack reads the application's simple descriptor, its cluster list and
 * its default reporting configuration; the application defines them. These
 * structures are shared between the file that defines each table and the
 * files that read it. The offsets and sizes in the comments are those under
 * -fpack-struct, which the whole firmware is built with, and each is the
 * stride of the corresponding table in flash.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/zcl/zcl.h and sample applications, whose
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

#ifndef APP_ZCL_TABLES_H
#define APP_ZCL_TABLES_H

#include "zcl_types.h"              /* zclAttrInfo_t */
#include "af_simple_descriptor.h"   /* af_simple_descriptor_t */

/* The one application endpoint: every table here describes it. */
#define APP_ENDPOINT                1

/* Tuya's manufacturer-specific cluster. */
#define ZCL_CLUSTER_TUYA_PRIVATE    0xE000

/* A cluster's register function, as zcl_register calls it for each entry. */
typedef u8 (*cluster_registerFunc_t)(u8 endpoint, u16 manuCode, u8 attrNum,
                                     const zclAttrInfo_t *attrTbl,
                                     cluster_forAppCb_t cb);

/* zcl.h's zcl_specClusterInfo_t: one cluster of the endpoint. */
typedef struct {
	u16 clusterId;                        /* +0  */
	u16 manuCode;                         /* +2  */
	u16 attrNum;                          /* +4  */
	const zclAttrInfo_t *attrTbl;         /* +6  */
	cluster_registerFunc_t registerFunc;  /* +10 */
	cluster_forAppCb_t appCb;             /* +14 */
} zcl_specClusterInfo_t;                  /* 18 */

/* One default attribute-reporting entry. */
typedef struct {
	u8  endpoint;             /* +0  */
	u16 clusterId;            /* +1  */
	u16 attrId;               /* +3  */
	u16 minInterval;          /* +5  seconds */
	u16 maxInterval;          /* +7  seconds */
	u8  reportableChange[4];  /* +9  */
} appReportCfg_t;                 /* 13 */

extern const af_simple_descriptor_t appSimpleDesc;
extern const zcl_specClusterInfo_t zclClusterList[];
extern const u16 appInClusterList[];
extern const u16 appOutClusterList[];

u8 zcl_tuyaRegister(u8 endpoint, u16 manuCode, u8 attrNum,
                    const zclAttrInfo_t *attrTbl, cluster_forAppCb_t cb);
u8 tuyaCluster_register(u8 endpoint, u16 manuCode, u8 attrNum,
                        const zclAttrInfo_t *attrTbl, cluster_forAppCb_t cb);
u8 app_identifyCb(void *addressInfo, u8 cmdId, void *payload);
u8 zcl_tuya_cmdHandler(void *message);

/* app_report_cfg.c: the reporting table and its default entries. */
void app_reportingTabInit(void);
void app_defaultReportingCfgApply(u8 count, appReportCfg_t *tab);

#endif /* APP_ZCL_TABLES_H */
