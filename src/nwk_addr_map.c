/*
 * nwk_addr_map.c -- the network layer's address map.
 *
 * The address map (the NIB's nwkAddressMap) pairs each known device's 64-bit
 * IEEE address with its current 16-bit network address. Every other table
 * -- neighbours, routes, bindings -- names a device by its index here, so
 * that a change of network address after a rejoin or an address conflict
 * is one store in one place. The entries live in g_nwkAddrMap, a twelve-byte
 * header (free list head, active list head, count in use) followed by the
 * entries, threaded on two singly linked lists: free and active. The
 * table's capacity, TL_ZB_NWK_ADDR_MAP_SIZE, is a value read from RAM, set
 * by the application's configuration.
 *
 * This file provides the lookups either way round, adding, completing and
 * deleting mappings, and the address records kept in NV (the
 * NV_MODULE_ADDRESS_TABLE module), which is what lets a router come back up
 * still knowing its parent, its children and the devices its bindings name.
 * An all-zero IEEE address (g_zero_addr) is this stack's "not known yet".
 * Interface: nwk_addr_map.h.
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

#include "fw.h"
#include "sdk_zb_common.h"
#include "zb_storage.h"       /* g_zero_addr */
#include "sdk_drv_nv.h"
#include "sdk_ev.h"
#include "sdk_ev_buffer.h"
#include "sdk_string.h"
#include "sdk_zb_config.h"

#include "nwk_addr_map.h"
#include "sdk_nwk.h"
#include "nv_item_info.h"
#include "nwk_neighbor.h"

/* The exception posted when tl_addrByShort is given no index pointer. */
#define SYS_EXCEPTTION_ZB_NWK_ADDR_IDX      0x30

/* The first argument of tl_addrMapListDelete: which list to unlink from. */
#define TL_ADDR_MAP_LIST_ACTIVE     0
#define TL_ADDR_MAP_LIST_FREE       1

/* sizeof(tl_zb_addrMapEntry_t). */
#define TL_ADDR_MAP_ENTRY_SIZE              20

/*
 * Mark mapping `idx' as one a binding depends on (bit 0 of `bindFlag'), or
 * clear that mark.
 *
 * Two guards, and they are not interchangeable. The range check protects the
 * indexing; the used check protects the meaning. An index inside the table
 * but pointing at a free slot is not an error -- entries are recycled, and the
 * binding that asked for this one may refer to a device whose mapping has
 * since been dropped. Setting the flag on a free slot would keep it from being
 * reused for as long as the binding lived.
 *
 * The flag is written from bit 0 of the argument rather than from the argument
 * being non-zero, so callers can pass a bit straight through.
 */
void tl_addrMappingForBind(u8 bindFlag, u16 idx)
{
	if (idx >= TL_ZB_NWK_ADDR_MAP_SIZE) {
		return;
	}

	if (!(TL_ADDR_MAP_ENTRY_USED & g_nwkAddrMap.addrMap[idx].flags)) {
		return;
	}

	g_nwkAddrMap.addrMap[idx].bf.bind = bindFlag;
}

/*
 * Find the address-map slot for a short address, and optionally make one.
 *
 * The index comes back through pIdx, so a null pointer there is not something
 * to work around -- there would be nowhere to put the answer. It raises
 * SYS_EXCEPTTION_ZB_NWK_ADDR_IDX and gives up.
 *
 * When the address is already mapped the caller gets its slot and nothing is
 * created. When it is not, `createIfAbsent' decides: a caller that only wants
 * to look something up gets TL_RETURN_INVALID, and a caller that is about to
 * store against this address gets a fresh entry.
 *
 * Returns 0 on success, TL_RETURN_INVALID otherwise, or the status of
 * tl_zbNwkAddrMapAdd.
 *
 * The new entry gets `pExtAddr' as its IEEE address, or eight zero bytes
 * (unknown) when `pExtAddr' is null, as at the one call site, in
 * aps_data_indication_process: what the caller knows there is the short
 * address, and the IEEE address is filled in later, when a device announce
 * or a key exchange supplies it. tl_zbNwkAddrMapAdd never matches an entry
 * by an unknown IEEE address, so each unmapped short address gets an entry
 * of its own.
 */
u8 tl_addrByShort(u16 shortAddr, u8 createIfAbsent, const u8 *pExtAddr,
                  u16 *pIdx)
{
	if (pIdx == 0) {
		sys_exceptionPost(318, SYS_EXCEPTTION_ZB_NWK_ADDR_IDX);

		return TL_RETURN_INVALID;
	}

	if (tl_idxByShortAddr(pIdx, shortAddr) == 0) {
		return 0;
	}

	if (createIfAbsent == 0) {
		return TL_RETURN_INVALID;
	}

	return tl_zbNwkAddrMapAdd(shortAddr, pExtAddr ? pExtAddr : g_zero_addr,
	                          pIdx);
}

/*
 * Find a device's short address, and its map index, from its IEEE address.
 * Returns 0 if found, TL_RETURN_INVALID if not.
 *
 * Walks the active list rather than scanning the array, so the cost is the
 * number of devices actually mapped and not the size of the table. That is also
 * why the index has to be recovered by arithmetic at the end: the walk knows
 * where the entry is, not what slot it came from. (The index is the byte
 * distance divided by the entry size, an unsigned division.)
 *
 * Both outputs are written only on success. A caller that ignores the return
 * value therefore keeps whatever it had rather than being handed a zero that
 * looks like a real address.
 */
u8 tl_zbShortAddrByExtAddr(u16 *pShortAddr, u8 *pExtAddr, u16 *pIdx)
{
	tl_zb_addrMapEntry_t *pEntry = g_nwkAddrMap.activeHead;

	while (pEntry) {
		if (memcmp(pExtAddr, pEntry->extAddr, 8) == 0) {
			*pShortAddr = pEntry->shortAddr;

			*pIdx = ((u8 *)pEntry - (u8 *)g_nwkAddrMap.addrMap)
			        / sizeof(tl_zb_addrMapEntry_t);

			return 0;
		}

		pEntry = pEntry->activeNext;
	}

	return TL_RETURN_INVALID;
}

/*
 * The map index of the device with this IEEE address, into *pIdx: 0 if
 * found, TL_RETURN_INVALID if not.
 *
 * The same walk as tl_zbShortAddrByExtAddr, with one difference that is worth
 * reading carefully (shared by the short-address lookups below): an entry
 * without `used' ends the search rather than being skipped. The active list is threaded through
 * entries that are in use by construction, so an unused one means the list is
 * no longer trustworthy, and walking further would follow links that may have
 * been recycled. Stopping is the safe answer and it reports not-found, which is
 * true.
 */
u8 tl_idxByExtAddr(u16 *pIdx, u8 *pExtAddr)
{
	tl_zb_addrMapEntry_t *pEntry = g_nwkAddrMap.activeHead;

	while (pEntry && pEntry->bf.used) {
		if (memcmp(pEntry->extAddr, pExtAddr, 8) == 0) {
			*pIdx = ((u8 *)pEntry - (u8 *)g_nwkAddrMap.addrMap)
			        / sizeof(tl_zb_addrMapEntry_t);

			return 0;
		}

		pEntry = pEntry->activeNext;
	}

	return TL_RETURN_INVALID;
}

/*
 * The address map index of the active entry with this short address, into
 * *pIdx: 0 if found, TL_RETURN_INVALID if not (the walk of tl_idxByExtAddr,
 * keyed by short address; an unused entry ends it).
 */
u8 tl_idxByShortAddr(u16 *pIdx, u16 shortAddr)
{
	tl_zb_addrMapEntry_t *pEntry = g_nwkAddrMap.activeHead;

	while (pEntry && pEntry->bf.used) {
		if (pEntry->shortAddr == shortAddr) {
			*pIdx = ((u8 *)pEntry - (u8 *)g_nwkAddrMap.addrMap)
			        / sizeof(tl_zb_addrMapEntry_t);

			return 0;
		}

		pEntry = pEntry->activeNext;
	}

	return TL_RETURN_INVALID;
}

/*
 * The extended address of the device with this short address, as a pointer
 * into the table's own copy, or null when there is none.
 *
 * The same walk again, keyed by short address, in the two forms the rest of the
 * stack asks for: a pointer into the table (this one), and a copy
 * (tl_zbExtAddrByShortAddr).
 *
 * The pointer form returns null on failure where the copying form returns
 * TL_RETURN_INVALID, and that difference is not an inconsistency. One returns an
 * address and has a natural way to say "none"; the other returns a status and
 * has to have a value that is not success. Making them agree would mean
 * inventing a sentinel pointer or losing the distinction between zero and
 * not-found.
 *
 * The pointer form hands out the address of the table's own copy rather than
 * duplicating eight bytes, which is what makes it worth having beside the
 * other -- callers that only read the address avoid the memcpy entirely. It
 * also means the pointer is only good until the entry is recycled, which is why
 * nothing here holds one across a call that might change the map.
 */
u8 *tl_zbExtAddrPtrByShortAddr(u16 shortAddr)
{
	tl_zb_addrMapEntry_t *pEntry = g_nwkAddrMap.activeHead;

	while (pEntry && pEntry->bf.used) {
		if (pEntry->shortAddr == shortAddr) {
			return pEntry->extAddr;
		}

		pEntry = pEntry->activeNext;
	}

	return 0;
}

/*
 * The copying form (see above): the extended address of the device with this
 * short address into pExtAddr and its map index into *pIdx. Returns 0 if
 * found, TL_RETURN_INVALID if not, and then writes neither.
 */
u8 tl_zbExtAddrByShortAddr(u16 shortAddr, u8 *pExtAddr, u16 *pIdx)
{
	tl_zb_addrMapEntry_t *pEntry = g_nwkAddrMap.activeHead;

	while (pEntry && pEntry->bf.used) {
		if (pEntry->shortAddr == shortAddr) {
			memcpy(pExtAddr, pEntry->extAddr, 8);

			*pIdx = ((u8 *)pEntry - (u8 *)g_nwkAddrMap.addrMap)
			        / sizeof(tl_zb_addrMapEntry_t);

			return 0;
		}

		pEntry = pEntry->activeNext;
	}

	return TL_RETURN_INVALID;
}

/*
 * zb_address_ieee_by_short: the extended address for a network address. The
 * map index tl_zbExtAddrByShortAddr also returns is not wanted, so it goes to
 * a local that is discarded. Defined through its u16 view (nwk_addr_map.h);
 * the u32 view names the same symbol. Returns 0 when found.
 */
u8 zb_address_ieee_by_short_u16(u16 nwkAddr, u8 *pExtAddr)
{
	u16 index;

	return tl_zbExtAddrByShortAddr(nwkAddr, pExtAddr, &index);
}

/*
 * Put the address map back to empty.
 *
 * The whole table is cleared first and the size comes from addrMapTblSizeGet
 * rather than a constant here: the map is sized by the application's
 * configuration and this function must not hold a second opinion.
 *
 * Then every entry is threaded onto the free list and the last is terminated.
 * Several of the stores that follow the clear are redundant against it -- the
 * active head, the used bits, the last entry's links -- and say what the
 * function guarantees rather than relying on the memset to have covered it.
 *
 * A map of one entry skips the loop and is still correct: that entry is both
 * first and last, so only the termination applies. Which is why the bound is a
 * signed comparison against `size - 1' and not a count.
 */
void tl_zbNwkAddrMapRst(void)
{
	tl_zb_addrMapEntry_t *pEntry;
	u16 i;

	memset(&g_nwkAddrMap, 0, addrMapTblSizeGet());

	g_nwkAddrMap.activeHead = 0;
	g_nwkAddrMap.freeHead   = g_nwkAddrMap.addrMap;

	pEntry = g_nwkAddrMap.addrMap;

	for (i = 0; i < TL_ZB_NWK_ADDR_MAP_SIZE - 1; i++) {
		pEntry->bf.used    = 0;
		pEntry->activeNext = 0;
		pEntry->freeNext   = pEntry + 1;

		pEntry = pEntry->freeNext;
	}

	pEntry->bf.used    = 0;
	pEntry->freeNext   = 0;
	pEntry->activeNext = 0;

	g_nwkAddrMap.validNum = 0;
}

/*
 * Release address map entry `idx'.
 *
 * Three steps and the order is the whole of it: mark the entry unused, take it
 * off the active list, then push it onto the free list. Pushing before
 * unlinking would leave the same entry on both lists at once, and any walk of
 * either would then be walking the other.
 *
 * `bind' is cleared alongside `used'. A binding that referred to this entry is
 * gone with it, and leaving the flag set would have the entry look bound the
 * moment it is handed out again.
 *
 * Deleting an entry that is not in use does nothing at all, which makes a
 * double delete harmless -- the count would otherwise go down twice for one
 * entry and the free list would gain a duplicate.
 *
 * The free list is pushed at the head, so a released entry is the next one
 * handed out. That is not a fairness choice; it is what makes release and
 * allocate both constant time with a singly linked list.
 */
void tl_zbNwkAddrMapDelete(u16 idx)
{
	tl_zb_addrMapEntry_t *pEntry = &g_nwkAddrMap.addrMap[idx];

	if (!pEntry->bf.used) {
		return;
	}

	pEntry->bf.used = 0;
	pEntry->bf.bind = 0;

	tl_addrMapListDelete(TL_ADDR_MAP_LIST_ACTIVE, pEntry);

	pEntry->freeNext = g_nwkAddrMap.freeHead;

	g_nwkAddrMap.freeHead = pEntry;

	g_nwkAddrMap.validNum--;
}

/*
 * Unlink `pEntry' from one of the map's two singly linked lists: the active
 * list when `list' is TL_ADDR_MAP_LIST_ACTIVE, the free list otherwise.
 *
 * The two halves are the same code over different fields: each is the SDK's
 * ZB_LIST_DELETE (zigbee/common/includes/zb_list.h) expanded. Removing the head
 * is a separate case from removing anything else, as it must be in a singly
 * linked list: there is no previous entry to fix up, only the head pointer.
 * Everything after it needs the predecessor, which is why the walk looks one
 * link ahead rather than at the entry it is standing on, and stops on the
 * link that is either null or the entry.
 *
 * An entry that is on neither list falls out of the loop and returns quietly.
 * That is what makes it safe for tl_zbNwkAddrMapDelete to call this without
 * first checking -- an entry is only on the active list while it is in use, and
 * the caller has just cleared that flag.
 */
void tl_addrMapListDelete(u8 list, tl_zb_addrMapEntry_t *pEntry)
{
	tl_zb_addrMapEntry_t *pPrev;

	if (list != TL_ADDR_MAP_LIST_ACTIVE) {
		pPrev = g_nwkAddrMap.freeHead;

		if (pEntry == g_nwkAddrMap.freeHead) {
			g_nwkAddrMap.freeHead = g_nwkAddrMap.freeHead->freeNext;
		} else {
			while (pPrev->freeNext && pPrev->freeNext != pEntry) {
				pPrev = pPrev->freeNext;
			}

			if (pPrev->freeNext) {
				pPrev->freeNext = pEntry->freeNext;
			}
		}
	} else {
		pPrev = g_nwkAddrMap.activeHead;

		if (pEntry == g_nwkAddrMap.activeHead) {
			g_nwkAddrMap.activeHead = g_nwkAddrMap.activeHead->activeNext;
		} else {
			while (pPrev->activeNext && pPrev->activeNext != pEntry) {
				pPrev = pPrev->activeNext;
			}

			if (pPrev->activeNext) {
				pPrev->activeNext = pEntry->activeNext;
			}
		}
	}
}

/*
 * Forget a device that used to be a neighbour, in NV as well as in RAM.
 *
 * The address table is a flat sequence of NV records with no index of its own,
 * so finding one means reading them all. The first call is not a read: with
 * `single' zero, nv_flashReadNew reports where the module last wrote rather
 * than fetching anything, and that is what bounds the walk -- opIndex is the
 * last record's index, not a count, which is why the loop is inclusive.
 *
 * Returns NV_SUCC when a record was deleted, NV_ITEM_NOT_FOUND otherwise.
 *
 * A record matches on two things, and both are needed. The extended address
 * says which device, and the relationship says which of this device's
 * several possible views of it -- a device can have been a child and then a
 * sibling, and retiring one relationship must not delete the record for the
 * other. Nothing else is compared: the short address may have changed since the
 * record was written, and the depth is not identity.
 *
 * A record that cannot be read is skipped rather than treated as the end. NV
 * records are erased in place, so a hole in the middle is ordinary.
 */
s32 nwk_nodeAddrInfoDelete(zb_addrForNeighbor_t *pAddrForNeighbor)
{
	zb_addrForNeighbor_t rec;
	itemIfno_t info;
	s32 i;

	if (nv_itemInfoGet(NV_MODULE_ADDRESS_TABLE, sizeof(zb_addrForNeighbor_t),
	                  &info) != NV_SUCC) {
		return NV_ITEM_NOT_FOUND;
	}

	for (i = 0; i <= info.opIndex; i++) {
		if (nv_itemReadAt(NV_MODULE_ADDRESS_TABLE,
		                 NV_ITEM_ADDRESS_FOR_NEIGHBOR, &info, i,
		                 sizeof(rec), &rec) != NV_SUCC) {
			continue;
		}

		if (memcmp(pAddrForNeighbor->extAddr, rec.extAddr, 8)) {
			continue;
		}

		if (rec.relationship != pAddrForNeighbor->relationship) {
			continue;
		}

		nv_itemDeleteAt(NV_MODULE_ADDRESS_TABLE,
		                NV_ITEM_ADDRESS_FOR_NEIGHBOR, &info, i);

		return NV_SUCC;
	}

	return NV_ITEM_NOT_FOUND;
}

/*
 * Record a device's address pair (the zb_addrForNeighbor_t in buffer `arg')
 * in NV, replacing whatever it invalidates, and free the buffer.
 *
 * A record is a pair -- an extended address and the short address it currently
 * has -- and a new pair makes stale any record that shares either half. The
 * same device with a different short address has moved; a different device with
 * the same short address means the address has been reassigned. Both old
 * records are deleted as the walk finds them, and the walk continues, because
 * both kinds can be present at once.
 *
 * The one case that writes nothing is a record that matches on both halves:
 * nothing has changed, so the buffer is freed and the flash is left alone. That
 * matters more than it looks -- this runs whenever a neighbour is refreshed, and
 * writing an identical record every time would wear the sector out.
 *
 * If the module has never been written the walk is skipped entirely and the
 * record is simply added. Same reading of nv_flashReadNew as in
 * nwk_nodeAddrInfoDelete above: with `single' zero it reports where the module
 * last wrote rather than fetching anything, and a failure means there is
 * nothing there yet.
 *
 * The buffer belongs to this function on every path, which is why the free is
 * unconditional at the end and duplicated on the early return.
 */
void nwk_nodeAddrInfoStore(void *arg)
{
	zb_addrForNeighbor_t *pAddrForNeighbor = arg;
	zb_addrForNeighbor_t rec;
	itemIfno_t info;
	s32 i;

	if (nv_itemInfoGet(NV_MODULE_ADDRESS_TABLE, sizeof(zb_addrForNeighbor_t),
	                  &info) == NV_SUCC) {
		for (i = 0; i <= info.opIndex; i++) {
			if (nv_itemReadAt(NV_MODULE_ADDRESS_TABLE,
			                 NV_ITEM_ADDRESS_FOR_NEIGHBOR, &info, i,
			                 sizeof(rec), &rec) != NV_SUCC) {
				continue;
			}

			if (!memcmp(pAddrForNeighbor->extAddr, rec.extAddr, 8)) {
				if (rec.shortAddr == pAddrForNeighbor->shortAddr) {
					ev_buf_free(arg);

					return;
				}
			} else if (rec.shortAddr != pAddrForNeighbor->shortAddr) {
				continue;
			}

			nv_itemDeleteAt(NV_MODULE_ADDRESS_TABLE,
			                NV_ITEM_ADDRESS_FOR_NEIGHBOR, &info, i);
		}
	}

	nv_flashWriteNew(0, NV_MODULE_ADDRESS_TABLE, NV_ITEM_ADDRESS_FOR_NEIGHBOR,
	                 sizeof(zb_addrForNeighbor_t), arg);

	ev_buf_free(arg);
}

/*
 * Bring the stored binding record for a device (the zb_addrForBind_t at
 * `pWork') up to date.
 *
 * A binding names a device by its extended address, because that is the only
 * name that does not change. What the record adds is which binding rows point at
 * that device, so that a reboot can put the address-map index it resolves back
 * into the right rows -- which is exactly what aps_bindingTblNvInit does with it.
 *
 * So the extended address is the key and the row mask is the value, and
 * the three outcomes follow from that. An unchanged value is left alone -- the
 * flash is not rewritten for a value it already holds. A changed value has the
 * old record deleted and the new one written. And a value that has become
 * zero has the old record deleted and nothing written: there is no address
 * to remember, and an absent record is how that is said.
 *
 * The return distinguishes only one thing: NV_ITEM_NOT_FOUND says there was no
 * record for this device and one was added. Every path that found a record
 * returns success, whatever it then did with it.
 */
s32 nwk_bindAddrInfoUpdate(u8 *pWork)
{
	zb_addrForBind_t *pAddrForBind = (zb_addrForBind_t *)pWork;
	zb_addrForBind_t rec;
	itemIfno_t info;
	s32 i;

	if (nv_itemInfoGet(NV_MODULE_ADDRESS_TABLE, sizeof(zb_addrForBind_t),
	                  &info) == NV_SUCC) {
		for (i = 0; i <= info.opIndex; i++) {
			if (nv_itemReadAt(NV_MODULE_ADDRESS_TABLE,
			                 NV_ITEM_ADDRESS_FOR_BIND, &info, i,
			                 sizeof(rec), &rec) != NV_SUCC) {
				continue;
			}

			if (!memcmp(pAddrForBind->extAddr, rec.extAddr, 8)) {
				if (rec.dstRowMask == pAddrForBind->dstRowMask) {
					return NV_SUCC;
				}

				nv_itemDeleteAt(NV_MODULE_ADDRESS_TABLE,
				                NV_ITEM_ADDRESS_FOR_BIND, &info, i);

				if (!pAddrForBind->dstRowMask) {
					return NV_SUCC;
				}

				nv_flashWriteNew(0, NV_MODULE_ADDRESS_TABLE,
				                 NV_ITEM_ADDRESS_FOR_BIND,
				                 sizeof(zb_addrForBind_t), pWork);

				return NV_SUCC;
			}
		}
	}

	nv_flashWriteNew(0, NV_MODULE_ADDRESS_TABLE, NV_ITEM_ADDRESS_FOR_BIND,
	                 sizeof(zb_addrForBind_t), pWork);

	return NV_ITEM_NOT_FOUND;
}

/*
 * Write down which device this node's parent is, so a reboot can find it again.
 *
 * Exactly one record in the address table may say parent, so the old one is
 * removed before the new one is written -- and it is removed whether or not
 * there is a new one to write. A node that has lost its parent must not come
 * back up believing it still has one.
 *
 * The parent's addresses do not come from the neighbour entry. The entry holds
 * an index into the address map and that is where the short and extended
 * addresses actually live, so both are fetched from there; only the depth, the
 * device type and the receive-when-idle flag come from the entry itself. The
 * relationship is written as parent, which is the whole point of the record.
 *
 * The three flag fields are written one at a time into a byte nothing cleared,
 * which leaves the `used' bit as whatever the stack held; nothing reads that
 * bit back out of a parent record.
 *
 * The return is a constant -1 on every path, including the one that wrote
 * nothing. Whatever the caller does with it, it is not a status.
 */
s32 nwk_parentNodeInfoStore(void)
{
	tl_zb_normal_neighbor_entry_t *pParent = tl_zbNeighborTableSearchForParent();
	zb_addrForNeighbor_t rec;
	zb_addrForNeighbor_t addrForNeighbor;
	itemIfno_t info;
	s32 i;

	if (nv_itemInfoGet(NV_MODULE_ADDRESS_TABLE, sizeof(zb_addrForNeighbor_t),
	                  &info) == NV_SUCC) {
		for (i = 0; i <= info.opIndex; i++) {
			if (nv_itemReadAt(NV_MODULE_ADDRESS_TABLE,
			                 NV_ITEM_ADDRESS_FOR_NEIGHBOR, &info, i,
			                 sizeof(rec), &rec) != NV_SUCC) {
				continue;
			}

			if (rec.relationship != NEIGHBOR_IS_PARENT) {
				continue;
			}

			nv_itemDeleteAt(NV_MODULE_ADDRESS_TABLE,
			                NV_ITEM_ADDRESS_FOR_NEIGHBOR, &info, i);
		}
	}

	if (pParent) {
		addrForNeighbor.shortAddr =
		    g_nwkAddrMap.addrMap[pParent->addrmapIdx].shortAddr;

		memcpy(addrForNeighbor.extAddr,
		       g_nwkAddrMap.addrMap[pParent->addrmapIdx].extAddr, 8);

		addrForNeighbor.relationship = NEIGHBOR_IS_PARENT;
		addrForNeighbor.depth = pParent->depth;
		addrForNeighbor.deviceType = pParent->deviceType;
		addrForNeighbor.rxOnWhileIdle = pParent->rxOnWhileIdle;

		nv_flashWriteNew(0, NV_MODULE_ADDRESS_TABLE,
		                 NV_ITEM_ADDRESS_FOR_NEIGHBOR,
		                 sizeof(zb_addrForNeighbor_t),
		                 (u8 *)&addrForNeighbor);
	}

	return -1;
}

/*
 * Initialise the address map. It has nothing to set up that a reset does not
 * already do, so initialising it and clearing it are the same operation.
 */
void tl_zbNwkAddrMapInit(void)
{
	tl_zbNwkAddrMapRst();
}

/* The short address in address map entry `idx'; the index is not checked. */
u16 tl_zbshortAddrByIdx(u16 idx)
{
	return g_nwkAddrMap.addrMap[idx].shortAddr;
}

/* Copy out the extended address of address map entry `idx' (not checked). */
void tl_zbExtAddrByIdx(u16 idx, u8 *pExtAddr)
{
	memcpy(pExtAddr, g_nwkAddrMap.addrMap[idx].extAddr, 8);
}

/*
 * Record a short-address / extended-address pairing, creating or updating a
 * mapping as needed. The mapping's index goes to *pIdx. Returns 0, or
 * NWK_STATUS_NEIGHBOR_TABLE_FULL when a new entry is needed and none is free.
 *
 * The two addresses are looked up independently first, and what happens next
 * depends on which of the two lookups found anything. That is four cases, and
 * they are not symmetric:
 *
 *   both found      If the two lookups landed on different entries the
 *                   map has gone stale: two entries now claim to describe one
 *                   device. The extended address is the durable identity, so
 *                   its entry wins and the one the short address found is
 *                   deleted outright.
 *   short only      The entry is reused, and the extended address is written
 *                   into it -- but only if the entry has no extended address
 *                   yet, which is the check below.
 *   extended only   The entry is reused unconditionally. A device that kept
 *                   its IEEE address and changed its short one is the ordinary
 *                   case after a rejoin, and this is the path that follows it.
 *   neither         A new entry comes off the free list.
 *
 * The test that separates "reuse" from "allocate" is whether the entry already
 * carries an extended address. An entry created by tl_zbNwkAddrMapAddWithNoExt
 * -- which is this function called with `g_zero_addr' -- holds a short address
 * and eight zero bytes, and it is exactly the entry that should be completed
 * rather than duplicated when the extended address finally turns up.
 *
 * Allocation is a pop from the free list, checked: a null head, or a head
 * whose `used' bit is already set, both give NWK_STATUS_NEIGHBOR_TABLE_FULL.
 * The second is a corruption check wearing the same status as the first --
 * the free list should never hold a used entry.
 *
 * The index handed back is recomputed from the entry pointer by dividing by
 * the entry size rather than being remembered.
 *
 * A null `pExtAddr' writes eight zero bytes instead of copying, so callers may
 * pass one; the duplicate-rejection counter and its clock are cleared either
 * way, because a mapping that has just been created has no history worth
 * keeping.
 *
 * An unknown extended address (null, or eight zero bytes) is not an identity
 * and is never looked up: every entry still waiting for its IEEE address
 * holds those same zero bytes, so a lookup by them would land on whichever
 * of those entries comes first and overwrite another device's short address.
 * With an unknown extended address the short address alone decides: its
 * entry is returned unchanged if there is one, and a new entry is made
 * otherwise.
 *
 * In the same way, a short address of NWK_ADDR_UNKNOWN (0xfffe) or above is a
 * placeholder, not an identity: the binding table adds its devices with it
 * before their short addresses are known. It is never looked up, and it never
 * replaces a short address an entry already holds.
 */
u8 tl_zbNwkAddrMapAdd(u16 shortAddr, const u8 *pExtAddr, u16 *pIdx)
{
	tl_zb_addrMapEntry_t *pEntry;
	u16 idxByShort = 0;
	u16 idxByExt   = 0;
	u8  stShort;
	u8  stExt;

	if (shortAddr >= NWK_ADDR_UNKNOWN) {
		stShort = 1;                          /* a placeholder: not found */
	} else {
		stShort = tl_idxByShortAddr(&idxByShort, shortAddr);
	}

	if (!pExtAddr || !memcmp(pExtAddr, g_zero_addr, 8)) {
		if (!stShort) {
			*pIdx = idxByShort;

			return 0;
		}

		goto allocate;
	}

	stExt   = tl_idxByExtAddr(&idxByExt, (u8 *)pExtAddr);

	*pIdx = idxByShort;

	if (stShort) {
		if (stExt) {
			goto allocate;
		}

		/*
		 * Only the extended address is known: a device that rejoined
		 * with a new short address, so its entry is reused.
		 */
		*pIdx = idxByExt;

		goto reuse;
	}

	if (!stExt && idxByShort != idxByExt) {
		/*
		 * Two entries for one device. The extended address is the
		 * identity that does not change, so its entry is the one kept.
		 */
		*pIdx = idxByExt;

		tl_zbNwkAddrMapDelete(idxByShort);
	}

	/*
	 * An entry with no extended address yet is one waiting to be completed;
	 * anything else is only reusable when the extended address is what
	 * found it.
	 */
	if (memcmp(g_nwkAddrMap.addrMap[*pIdx].extAddr, g_zero_addr, 8) != 0
	   && stExt) {
		goto allocate;
	}

reuse:
	memcpy(g_nwkAddrMap.addrMap[*pIdx].extAddr, pExtAddr, 8);

	if (shortAddr < NWK_ADDR_UNKNOWN) {
		g_nwkAddrMap.addrMap[*pIdx].shortAddr = shortAddr;
	}

	return 0;

allocate:
	pEntry = g_nwkAddrMap.freeHead;

	if (!pEntry || pEntry->bf.used) {
		return NWK_STATUS_NEIGHBOR_TABLE_FULL;
	}

	g_nwkAddrMap.validNum++;

	pEntry->bf.used = 1;
	pEntry->shortAddr = shortAddr;

	if (pExtAddr) {
		memcpy(pEntry->extAddr, pExtAddr, 8);
	} else {
		pEntry->extAddr[0] = 0;
		pEntry->extAddr[1] = 0;
		pEntry->extAddr[2] = 0;
		pEntry->extAddr[3] = 0;
		pEntry->extAddr[4] = 0;
		pEntry->extAddr[5] = 0;
		pEntry->extAddr[6] = 0;
		pEntry->extAddr[7] = 0;
	}

	pEntry->aps_dup_cnt      = 0;
	pEntry->bf.aps_dup_clock = 0;

	*pIdx = (u16)(((u32)pEntry - (u32)g_nwkAddrMap.addrMap)
	              / TL_ADDR_MAP_ENTRY_SIZE);

	tl_addrMapListDelete(TL_ADDR_MAP_LIST_FREE, pEntry);

	pEntry->activeNext    = g_nwkAddrMap.activeHead;
	g_nwkAddrMap.activeHead = pEntry;

	return 0;
}

/*
 * Push an address-map entry onto the front of the active list, or of the free
 * list when `freeTbl' is set -- the counterpart of tl_addrMapListDelete.
 */
void tl_addrMapListAdd(u8 freeTbl, tl_zb_addrMapEntry_t *ent)
{
	if (freeTbl) {
		ent->freeNext = g_nwkAddrMap.freeHead;
		g_nwkAddrMap.freeHead = ent;
	} else {
		ent->activeNext = g_nwkAddrMap.activeHead;
		g_nwkAddrMap.activeHead = ent;
	}
}

/*
 * The address map entry at position `orderIndex' of the active list, or null
 * when the list is shorter.
 */
tl_zb_addrMapEntry_t *tl_zbNwkAddrMapEntryGet(u16 orderIndex)
{
	u16 idx = 0;
	tl_zb_addrMapEntry_t *rent = 0;
	tl_zb_addrMapEntry_t *ent = g_nwkAddrMap.activeHead;

	while (ent) {
		if (idx == orderIndex) {
			rent = ent;
			break;
		}
		ent = ent->activeNext;
		idx++;
	}

	return rent;
}

/*
 * Forget a bound device's address record in NV: the record whose extended
 * address matches is deleted. Same walk as nwk_nodeAddrInfoDelete, over the
 * binding records. Returns NV_SUCC, or NV_ITEM_NOT_FOUND when there is none.
 */
s32 nwk_bindAddrInfoDelete(zb_addrForBind_t *pAddrForBind)
{
	zb_addrForBind_t addInfo;
	itemIfno_t itemInfo;
	s32 i;

	if (nv_itemInfoGet(NV_MODULE_ADDRESS_TABLE, sizeof(zb_addrForBind_t),
	                  &itemInfo) != NV_SUCC) {
		return NV_ITEM_NOT_FOUND;
	}

	for (i = 0; i <= itemInfo.opIndex; i++) {
		if (nv_itemReadAt(NV_MODULE_ADDRESS_TABLE,
		                 NV_ITEM_ADDRESS_FOR_BIND, &itemInfo, i,
		                 sizeof(addInfo), &addInfo) != NV_SUCC) {
			continue;
		}

		if (memcmp(pAddrForBind->extAddr, addInfo.extAddr, 8)) {
			continue;
		}

		nv_itemDeleteAt(NV_MODULE_ADDRESS_TABLE,
		                NV_ITEM_ADDRESS_FOR_BIND, &itemInfo, i);

		return NV_SUCC;
	}

	return NV_ITEM_NOT_FOUND;
}
