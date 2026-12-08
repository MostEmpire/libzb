/*
 * sdk_bdb.h -- the SDK's base device behaviour.
 *
 * Restates what the library uses of zigbee/bdb/includes/bdb.h and
 * zigbee/bdb/bdb.c (compiled from the SDK sources): the BDB context, its
 * initialisation and reset, the Finding & Binding and reporting helpers, and
 * the completion hook for retrieving the Trust Center link key (Zigbee Base
 * Device Behavior specification).
 *
 * bdb_task and bdb_commissioningInfoSave are posted as task callbacks by the
 * library's commissioning units but bdb.h does not declare them; they are
 * declared here from their definitions in bdb.c.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/bdb/includes/bdb.h, whose declarations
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

#ifndef SDK_BDB_H
#define SDK_BDB_H
#include "fw.h"
#include "bdb_commission.h"     /* findBindDst_t */
#include "bdb_ctx.h"            /* bdb_ctx_t */

/*
 * The BDB context, defined in bdb.c. Declared plain: bdb_base.c and
 * ss_zdoSecurityME.c reach it a byte at a time and must not be promised
 * alignment (bdb_ctx.h); the units that word-access it --
 * bdb_commissioning_ctx.c and bdb_zdo_start_cnf.c -- each add an aligned(4)
 * view of their own.
 */
extern bdb_ctx_t g_bdbCtx;

void bdb_commissioningInfoSave(void *arg);                      /* bdb.c */
void bdb_task(void *arg);                                       /* bdb.c */
bool bdb_addIdentifyActiveEpForFB(findBindDst_t dstInfo);
status_t bdb_defaultReportingCfg(u8 endpoint, u16 profileID, u16 clusterID,
                                 u16 attrID, u16 minReportInt,
                                 u16 maxReportInt,
                                 u8 *reportableChange);
void tl_bdbAttrInit(void);
void tl_bdbUseInstallCode(u8 *pInstallCode, u8 *pKey);          /* bdb.c */

/*
 * bdb.h's first parameter is an af_simple_descriptor_t *; the one caller,
 * user_init.c, hands over the descriptor's bytes.
 */
u8   bdb_init(u8 *simpleDesc, bdb_commissionSetting_t *setting,
              bdb_appCb_t *cb, u8 repower);
void bdb_retrieveTcLinkKeyDone(u8 status);
void tl_bdbReset2FN(void);

#endif /* SDK_BDB_H */
