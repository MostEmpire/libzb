/*
 * nv_item_info.h -- where the NV module last wrote an item, and the idiom
 * that restores a table from it.
 *
 * itemIfno_t is proj/drivers/drv_nv.h's type (the SDK's spelling, kept). It
 * is the answer half of an idiom four units use to restore a table at start
 * of day: aps_me.c (bindings), nwk_addr_map.c (address records),
 * nwk_neighbor.c (child rows) and ss_aps_security.c (key pairs).
 *
 * nv_flashReadNew with single = 0 does not read the item at all: it treats
 * the buffer it is given as an itemIfno_t and fills in where the module last
 * wrote. Combined with the item id ITEM_FIELD_IDLE, which makes the index
 * search run backwards for the first slot that is not idle, the pair answers
 * "what is the highest index in use". So opIndex is the last record's index,
 * not a count, and the restoring loops run to it inclusive. The length
 * passed with the call is the record's, and the module does not use it for
 * this. nwk_neighbor.c's tl_zbNeighborTableInit describes the idiom at
 * length.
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

#ifndef NV_ITEM_INFO_H
#define NV_ITEM_INFO_H

#include "fw.h"
#include "sdk_drv_nv.h"

typedef struct {
	u16 opIndex;                /* +0 */
	u8  opSect;                 /* +2 */
} itemIfno_t;                  /* 3 */

/*
 * The first half of the idiom: clear *pInfo and have module `id' fill in
 * the highest index in use and its sector. `len' is the record length, which
 * the module ignores here. Returns the NV status; NV_SUCC means *pInfo holds
 * an answer and the restoring loop can run to opIndex inclusive.
 */
static inline __attribute__((always_inline)) nv_sts_t
nv_itemInfoGet(u8 id, u16 len, itemIfno_t *pInfo)
{
	pInfo->opIndex = 0;
	pInfo->opSect = 0;

	return nv_flashReadNew(0, id, ITEM_FIELD_IDLE, len, (u8 *)pInfo);
}

/*
 * The loop's first step on record `idx' of item `itemId', in the sector
 * nv_itemInfoGet reported: read it into `buf' (`len' bytes). Returns the NV
 * status.
 */
static inline __attribute__((always_inline)) nv_sts_t
nv_itemReadAt(u8 id, u8 itemId, const itemIfno_t *pInfo, u16 idx, u16 len,
              void *buf)
{
	return nv_flashReadByIndex(id, itemId, pInfo->opSect, idx, len,
	                           (u8 *)buf);
}

/*
 * The loop's other step: delete record `idx' of item `itemId' in the sector
 * nv_itemInfoGet reported. Returns the NV status.
 */
static inline __attribute__((always_inline)) nv_sts_t
nv_itemDeleteAt(u8 id, u8 itemId, const itemIfno_t *pInfo, u16 idx)
{
	return nv_itemDeleteByIndex(id, itemId, pInfo->opSect, idx);
}

#endif /* NV_ITEM_INFO_H */
