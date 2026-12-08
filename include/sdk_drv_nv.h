/*
 * sdk_drv_nv.h -- the SDK's NV (flash item store) API.
 *
 * Restates the modules, item ids, status values and functions of
 * proj/drivers/drv_nv.h that the library uses, defined in
 * proj/drivers/drv_nv.c (compiled from the SDK sources). nv_sts_t is in fw.h.
 *
 * Every call returns the status, including the two frame-counter and reset
 * calls whose callers ignore it. Callers must use these prototypes:
 * nv_nwkFrameCountSaveToFlash takes the counter by value, and a declaration
 * without the argument would let a caller drop the counter it means to save.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/drivers/drv_nv.h, whose declarations this
 *   file restates)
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

#ifndef SDK_DRV_NV_H
#define SDK_DRV_NV_H
#include "fw.h"

/*
 * nv_module_t: the modules more than one unit names. Module 7 is the one the
 * SDK sizes at four sectors and calls KEYPAIR; this firmware keeps the APS key
 * pairs there and also the two large ZCL tables, scenes (lib/zcl_scene_tab.c)
 * and reporting (lib/zcl_reporting_nv.c) -- the reporting table does not go
 * to NV_MODULE_ZCL.
 */
#define NV_MODULE_APS                   2
#define NV_MODULE_ADDRESS_TABLE         1
#define NV_MODULE_ZCL                   3
#define NV_MODULE_KEYPAIR               7

/* nv_item_t. */
#define NV_ITEM_ADDRESS_FOR_NEIGHBOR    2
#define NV_ITEM_ADDRESS_FOR_BIND        3
#define NV_ITEM_APS_BINDING_TABLE       6

/* nv_sts_t's values. */
#define NV_SUCC                         0
#define NV_ITEM_NOT_FOUND               3

/* The state byte of an item slot that has never been written. */
#define ITEM_FIELD_IDLE                 0xFF

nv_sts_t nv_resetModule(u8 modules);
nv_sts_t nv_flashWriteNew(u8 single, u16 id, u8 itemId, u16 len, u8 *buf);
nv_sts_t nv_flashReadNew(u8 single, u8 id, u8 itemId, u16 len, u8 *buf);
nv_sts_t nv_itemDeleteByIndex(u8 id, u8 itemId, u8 opSect, u16 opIdx);
nv_sts_t nv_flashReadByIndex(u8 id, u8 itemId, u8 opSect, u16 opIdx,
                             u16 len, u8 *buf);
nv_sts_t nv_resetToFactoryNew(void);
bool     nv_facrotyNewRstFlagCheck(void);
nv_sts_t nv_nwkFrameCountSaveToFlash(u32 frameCount);
nv_sts_t nv_nwkFrameCountFromFlash(u32 *frameCount);

/*
 * Where the MAC and configuration sectors are (drv_nv.c), chosen by the flash
 * size.
 */
extern u32 g_u32MacFlashAddr;
extern u32 g_u32CfgFlashAddr;

#endif /* SDK_DRV_NV_H */
