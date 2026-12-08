/*
 * nwk_addr_map.h -- the address map: IEEE addresses against network
 * addresses.
 *
 * The network layer keeps one table pairing each known device's 64-bit IEEE
 * address with its 16-bit network address (the Zigbee NIB's
 * nwkAddressMap). Neighbour, routing and binding entries refer to a device
 * by its index in this map rather than by either address, and the entries
 * also carry the APS layer's duplicate-rejection state for that device. The
 * entries are kept on two linked lists, free and active.
 *
 * This header declares the map and its NV records, as the SDK's
 * zigbee/nwk/includes/nwk_addr_map.h lays them out, and the functions
 * nwk_addr_map.c provides: lookups either way round, adding and deleting
 * entries, and storing the address records that neighbour and binding
 * tables keep in NV.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements)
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

#ifndef NWK_ADDR_MAP_H
#define NWK_ADDR_MAP_H
#include "fw.h"

/*
 * The flags byte below as masks, for the units that test it with an AND:
 * bf.used and bf.aps_dup_clock.
 */
#define TL_ADDR_MAP_ENTRY_USED      0x01
#define TL_ADDR_MAP_ENTRY_DUP_CLOCK 0x0e

/*
 * One address map entry: the list links, the two addresses, and the APS
 * duplicate-rejection counter and clock for the device.
 */
typedef struct tl_zb_addrMapEntry_s {
	struct tl_zb_addrMapEntry_s *freeNext;   /* +0  */
	struct tl_zb_addrMapEntry_s *activeNext; /* +4  */
	u8  extAddr[8];                          /* +8  */
	u16 shortAddr;                           /* +16 */
	u8  aps_dup_cnt;                         /* +18 */
	union {
		u8 flags;                            /* +19 */
		struct {
			u8 used          : 1;        /* bit 0   */
			u8 aps_dup_clock : 3;        /* bits 1-3 */
			u8 bind          : 1;        /* bit 4   */
			u8 resv          : 3;
		} bf;
	};
} tl_zb_addrMapEntry_t;                     /* 20 */

/*
 * The map itself. The entries start twelve bytes in because the header holds
 * the two list heads and the count of entries in use.
 */
typedef struct {
	tl_zb_addrMapEntry_t *freeHead;         /* +0  */
	tl_zb_addrMapEntry_t *activeHead;       /* +4  */
	u32 validNum;                           /* +8  */
	tl_zb_addrMapEntry_t addrMap[];         /* +12 */
} tl_zb_addrMap_t;

/*
 * The twelve bytes an address-table NV record holds, and the same twelve the
 * caller hands nwk_nodeAddrInfoDelete to have one matched: enough to identify
 * the device in NV without the neighbour entry it came from.
 */
typedef struct {
	u16 shortAddr;              /* +0  */
	u8  extAddr[8];             /* +2  */
	u8  depth;                  /* +10 */
	u8  rxOnWhileIdle : 1;      /* +11 */
	u8  deviceType    : 3;
	u8  relationship  : 3;
	u8  used          : 1;
} zb_addrForNeighbor_t;        /* 12 */

/*
 * The ten bytes a binding address record holds: which device, and which
 * binding rows point at it. Two bytes shorter than the neighbour record
 * because a binding has no use for depth or relationship.
 *
 * The halfword is not an address but a bitmask of destination rows (the
 * SDK's `mask_dstTable'; the address is its `dstExtAddr'): aps_me_bind_req
 * fills it from bindDstAddrUsedMaskGet, and aps_bindingTblNvInit shifts it
 * right by a row index and tests it a bit at a time when restoring the
 * table. nwk_addr_map.c only compares it for equality or against zero.
 */
typedef struct {
	u16 dstRowMask;             /* +0 */
	u8  extAddr[8];             /* +2 */
} zb_addrForBind_t;            /* 10 */

/*
 * The extended address for a network address, from the address map
 * (nwk_addr_map.c). Returns 0 (ZB_RET_OK) when found.
 *
 * One function with two C views of its argument, because Telink's own
 * declarations of it differ between units: nwkLeaveReqStart and
 * nwkUnknownEndDevRejoin pass the address word-wide, without narrowing it,
 * and the other callers pass a u16. Both views name the same symbol, so
 * every call reaches the one body. The SDK's zb_getExtAddrByNwkAddr
 * (zb_api.c) is an identical function that this firmware does not use.
 */
u8 zb_address_ieee_by_short(u32 shortAddr, u8 *pExtAddr);
u8 zb_address_ieee_by_short_u16(u16 nwkAddr, u8 *pExtAddr) __asm__("zb_address_ieee_by_short");


/*
 * Functions defined in nwk_addr_map.c. The lookups returning u8
 * (tl_addrByShort, tl_zbShortAddrByExtAddr, tl_idxByExtAddr,
 * tl_idxByShortAddr, tl_zbExtAddrByShortAddr) report zero on success.
 */
void tl_addrMappingForBind(u8 bindFlag, u16 idx);
u8 tl_addrByShort(u16 shortAddr, u8 createIfAbsent, const u8 *pExtAddr,
                  u16 *pIdx);
u8 tl_zbShortAddrByExtAddr(u16 *pShortAddr, u8 *pExtAddr, u16 *pIdx);
u8 tl_idxByExtAddr(u16 *pIdx, u8 *pExtAddr);
u8 tl_idxByShortAddr(u16 *pIdx, u16 shortAddr);
u8 *tl_zbExtAddrPtrByShortAddr(u16 shortAddr);
u8 tl_zbExtAddrByShortAddr(u16 shortAddr, u8 *pExtAddr, u16 *pIdx);
void tl_zbNwkAddrMapDelete(u16 idx);
void tl_addrMapListDelete(u8 list, tl_zb_addrMapEntry_t *pEntry);
void tl_addrMapListAdd(u8 freeTbl, tl_zb_addrMapEntry_t *ent);
tl_zb_addrMapEntry_t *tl_zbNwkAddrMapEntryGet(u16 orderIndex);
s32 nwk_nodeAddrInfoDelete(zb_addrForNeighbor_t *pAddrForNeighbor);
void nwk_nodeAddrInfoStore(void *arg);
s32 nwk_bindAddrInfoUpdate(u8 *pWork);
/*
 * Forget one bound device's stored address record. Returns 0, or 3 when
 * there is none. Not used by this firmware.
 */
s32 nwk_bindAddrInfoDelete(zb_addrForBind_t *pAddrForBind);
void tl_zbNwkAddrMapInit(void);
u16 tl_zbshortAddrByIdx(u16 idx);
void tl_zbExtAddrByIdx(u16 idx, u8 *pExtAddr);
u8 tl_zbNwkAddrMapAdd(u16 shortAddr, const u8 *pExtAddr, u16 *pIdx);

#endif /* NWK_ADDR_MAP_H */
