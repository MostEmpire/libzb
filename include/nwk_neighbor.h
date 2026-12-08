/*
 * nwk_neighbor.h -- the network neighbour table: entry layouts and the
 * interface of nwk_neighbor.c.
 *
 * The neighbour table (Zigbee spec 3.6.1.5) records every device within
 * radio range that this device knows about: its parent, its children and its
 * sibling routers, each with link quality, age and relationship. Telink's
 * table has two parts: a small "addition" table of beacon-derived entries
 * used while choosing a parent to join, and the normal table proper, whose
 * entries sit on a free list and an active list. This header holds the
 * complete layout of both and declares the functions nwk_neighbor.c exports.
 *
 * The table object itself is declared in sdk_zb_config.h, without an
 * alignment promise.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements, and the SDK's zigbee/nwk/includes/nwk_neighbor.h, whose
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

#ifndef NWK_NEIGHBOR_H
#define NWK_NEIGHBOR_H

#include "fw.h"

/*
 * The values of the relationship field below, with the SDK's names
 * (nwk_neighbor.h). The deviceType field holds sdk_nwk.h's
 * NWK_DEVICE_TYPE_COORDINATOR, _ROUTER and _ED, as the SDK's comment on it
 * says.
 */
#define NEIGHBOR_IS_PARENT          0
#define NEIGHBOR_IS_CHILD           1
#define NEIGHBOR_IS_SIBLING         2
#define NEIGHBOR_IS_NONE_OF_ABOVE   3
#define NEIGHBOR_IS_PREVIOUS_CHILD  4
#define NEIGHBOR_IS_UNAUTH_CHILD    5

/*
 * Number of entries in the addition (beacon-derived) table, see
 * tl_zb_neighbor_entry_t below.
 */
#define TL_ZB_ADDITION_NEIGHBOR_TABLE_SIZE  6

/*
 * A normal neighbour table entry, as in the SDK's nwk_neighbor.h.
 *
 * The byte at +30 packs three bitfields, and code that walks the table
 * masks that byte; each mask is a field:
 *
 *     0x80  used          the entry is in use
 *     0x70  relationship  parent, child, sibling, unauthenticated child
 *     0x0e  deviceType    coordinator, router, end device
 *
 * A field compared against a constant is tested without shifting it down,
 * so `relationship == 5' amounts to `(byte & 0x70) == 0x50' and
 * `deviceType == 1' to `(byte & 0x0e) == 2'.
 */
typedef struct nebTbl_t {
	struct nebTbl_t *freeNext;   /* +0  */
	struct nebTbl_t *activeNext; /* +4  */
	u32   authTimeout;          /* +8  */
	u32   timeoutCnt;           /* +12 */
	u32   devTimeout;           /* +16 */
	u16   endDevCfg;            /* +20 */
	u16   addrmapIdx;           /* +22 */
	u32   incomingFrameCnt;     /* +24 */
	u8    keySeqNum;            /* +28 */
	u8    keepaliveRcvd;        /* +29 */
	u8    rxOnWhileIdle : 1;    /* +30 */
	u8    deviceType    : 3;
	u8    relationship  : 3;
	u8    used          : 1;
	u8    age;                  /* +31 */
	u8    depth;                /* +32 */
	u8    transFailure;         /* +33 */
	u8    lqi;                  /* +34 */
	u8    outgoingCost;         /* +35 */
} tl_zb_normal_neighbor_entry_t;     /* 36 */

/*
 * The beacon-derived entry. Its bitfields are the beacon payload's own layout,
 * which is why deviceType is two bits here and three in the entry above -- the
 * over-the-air superframe/capability octets pack it that way, and the table
 * does not.
 */
typedef struct {
	u8  extPanId[8];            /* +0  */
	u8  extAddr[8];             /* +8  */
	u16 shortAddr;              /* +16 */
	u16 panId;                  /* +18 */
	u8  addrMode;               /* +20 */
	u8  logicChannel;           /* +21 */
	u8  depth          : 4;     /* +22 */
	u8  beaconOrder    : 4;
	u8  permitJoining  : 1;     /* +23 */
	u8  potentialParent: 1;
	u8  routerCapacity : 1;
	u8  edCapacity     : 1;
	u8  stackProfile   : 4;
	u8  deviceType     : 2;     /* +24 */
	u8  superframeOrder: 6;
	u8  lqi;                    /* +25 */
	u8  nwkUpdateId;            /* +26 */
	u8  rsv;                    /* +27 */
} tl_zb_addition_neighbor_entry_t;   /* 28 */


/*
 * The whole neighbour table, as in the SDK's nwk_neighbor.h:
 *
 *     +0    additionNeighborTbl[6]   168 bytes of 28-byte entries
 *     +168  freeHead
 *     +172  activeHead
 *     +176  additionNeighborNum
 *     +177  normalNeighborNum
 *     +178  childrenNum
 *     +179  resv
 *     +180  neighborTbl[]            36-byte entries
 *
 * neighborTbl is a genuine flexible array -- the SDK's comment says it
 * "shall be allocated at the last field in the structure". Its entry count
 * is a RAM variable, TL_ZB_NEIGHBOR_TABLE_SIZE, rather than a macro: the
 * application sizes the table, the stack allocates it once at start of day
 * and the count is fixed thereafter, but only at run time, so nothing here
 * may assume a length. Nothing needs one either -- every function reaches
 * entries through activeHead.
 */
typedef struct {
	tl_zb_addition_neighbor_entry_t additionNeighborTbl[
	        TL_ZB_ADDITION_NEIGHBOR_TABLE_SIZE];  /* +0   */
	tl_zb_normal_neighbor_entry_t *freeHead;      /* +168 */
	tl_zb_normal_neighbor_entry_t *activeHead;    /* +172 */
	u8    additionNeighborNum;                    /* +176 */
	u8    normalNeighborNum;                      /* +177 */
	u8    childrenNum;                            /* +178 */
	u8    resv;                                   /* +179 */
	tl_zb_normal_neighbor_entry_t neighborTbl[];  /* +180 */
} tl_zb_neighbor_entry_t __attribute__((aligned(4)));


/*
 * Functions defined in nwk_neighbor.c.
 *
 * Three are guarded: one unit each declares that function itself with a
 * different pointer type, and defines the guard macro to suppress the
 * prototype here.
 */
u8 tl_zbNeighborTableNumGet(void);
u8 tl_zbNeighborTableChildEDNumGet(void);
u8 tl_zbNeighborTableRouterValidNumGet(void);
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableSearchForParent(void);
/*
 * The argument is a cursor, not an index: pass an entry to continue after
 * it, or null to start at the head of the active list. nwk_brc.c declares it
 * void * -> void *.
 */
#ifndef NWK_NEIGHBOR_CHILD_SEARCH_OWN_DECL
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTabSearchForChildEndDev(
		tl_zb_normal_neighbor_entry_t *pEntry);
#endif
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTabSearchForRouter(
		tl_zb_normal_neighbor_entry_t *pEntry);
tl_zb_normal_neighbor_entry_t *tl_zbNeighborEntryGetFromIdx(u8 idx);
u16 tl_zbNeighborParentShortAddrGet(void);
/* nwk_join.c declares this one returning void *. */
#ifndef NWK_NEIGHBOR_EXT_SEARCH_OWN_DECL
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableSearchFromExtAddr(
		u16 *shortAddr, u8 *extAddr, u16 *idx);
#endif
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableSearchFromShortAddr(
		u16 shortAddr, u8 *extAddr, u16 *idx);
tl_zb_normal_neighbor_entry_t *nwk_neTblGetByShortAddr(u16 shortAddr);
tl_zb_normal_neighbor_entry_t *nwk_neTblGetByExtAddr(u8 *extAddr);
tl_zb_normal_neighbor_entry_t *nwkVaildNeighborToFwd(u16 shortAddr);
void tl_zbNeighborTableDelete(tl_zb_normal_neighbor_entry_t *pEntry);
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableDeleteAuto(u8 lqiThreshold);
/* Two arguments: the entry to add or refresh, and whether it may evict. */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableUpdate(
		tl_zb_normal_neighbor_entry_t *pEntry, u8 mayEvict);
void tl_zbAdditionNeighborReset(void);
u8 tl_zbAdditionNeighborTableUpdate(tl_zb_addition_neighbor_entry_t *pEntry);
u8 tl_zbAdditionNeighborTableNumGet(void);
/* nwk_discovery.c declares this one returning void *. */
#ifndef NWK_NEIGHBOR_ADDITION_GET_OWN_DECL
tl_zb_addition_neighbor_entry_t *tl_zbAdditionNeighborEntryGetFromIdx(u8 idx);
#endif
u8 tl_neighborFrameCntReset(void);
void tl_zbNeighborTableInit(void);
void nwkNebManagePeriodic(void);
void tl_nebListAdd(u8 freeTbl, tl_zb_normal_neighbor_entry_t *ent);
tl_zb_normal_neighbor_entry_t *tl_zbNeighborFreeEntryGet(void);
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableSearchFromAddrmapIdx(u16 addrMapIdx);
u8 tl_nwkNeighborDeleteByAddrmapIdx(u16 idx);                       /* also in the SDK's nwk_neighbor.h */
tl_zb_addition_neighbor_entry_t *AdditionNeighborEntryGetFromExtPanId(u8 *extPanId);

#endif /* NWK_NEIGHBOR_H */
