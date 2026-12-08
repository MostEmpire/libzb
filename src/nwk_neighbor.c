/*
 * nwk_neighbor.c -- the neighbour table and the additional neighbour table.
 *
 * The neighbour table (Zigbee spec 3.6.1.5) is the network layer's record of
 * the devices in radio range: this device's parent, its children and the
 * routers around it, with link quality, outgoing cost, ageing and timeout
 * state for each. Its entries live in one array whose length is the RAM
 * variable TL_ZB_NEIGHBOR_TABLE_SIZE, threaded onto two singly linked lists,
 * an active list and a free list; every search walks the active list. An
 * entry does not hold addresses itself but an index into the address map
 * (nwk_addr_map.c).
 *
 * The additional neighbour table is a separate six-entry array of what was
 * learned from beacons during a network discovery -- candidate parents --
 * used to choose where to join.
 *
 * This file holds the queries, counts and walks over both tables, adding,
 * refreshing and deleting entries (including evicting one when the table is
 * full), the start-of-day restore of children from NV, and the periodic
 * sweep that times out children.
 *
 * nwkVaildNeighborToFwd keeps Telink's spelling, since the name is the
 * library's exported symbol.
 *
 * Interface: nwk_neighbor.h.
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
#include "sdk_drv_nv.h"
#include "sdk_ev.h"
#include "sdk_string.h"
#include "sdk_zb_config.h"
#include "aps_binding.h"
#include "sys_diags.h"
#include "nwk_routing.h"

#include "zb_info.h"

#include "nwk_neighbor.h"


/*
 * zb_addrForNeighbor_t, handed to nwk_nodeAddrInfoDelete when a neighbour is
 * retired.
 */
#include "nwk_addr_map.h"
#include "zb_task_queue.h"
#include "sdk_nwk.h"
#include "sdk_zb_mac.h"
#include "nwk_forward_types.h"
#include "nv_item_info.h"
#include "zb_storage.h"


/*
 * The table's length, TL_ZB_NEIGHBOR_TABLE_SIZE, is a RAM variable rather than
 * a macro (sdk_zb_config.h) -- see the flexible array member in
 * nwk_neighbor.h -- and is read in the condition of every loop that walks
 * the array rather than the list. So are NWK_NEIGHBORTBL_ADD_LQITHRESHOLD, the link quality a device must
 * be heard at before it is recorded at all, and TL_ZB_CHILD_TABLE_SIZE, the
 * number of end-device children the table will hold: both can be tuned
 * without a rebuild.
 */

/*
 * A free addition-table entry is stamped with NWK_ADDR_NONE and an all-ones
 * IEEE address: 0xffff is the all-devices broadcast and can never be a unicast
 * destination, and an all-ones IEEE address is not assignable.
 */
#define ADDR_EXT_INVALID_BYTE       0xff

/*
 * The line number tl_zbNeighborTableDelete reports with its exception; see
 * the comment there.
 */
#define NEIGHBOR_TABLE_DELETE_SRC_LINE      290

/*
 * The size of the two list links at the front of a neighbour entry (freeNext
 * and activeNext). A refresh copies everything after them.
 */
#define NEIGHBOR_ENTRY_LINKS_LEN    8

/*
 * The end-device timeout table of the end device timeout request command
 * (Zigbee spec 3.4.11): index 0 is ten seconds and index n is 2^n minutes,
 * which as seconds is exactly 60 << n. Written arithmetically rather than as
 * a lookup table, with only the zero case special.
 */
#define NWK_ED_TIMEOUT_SECONDS(n)   ((n) ? (60u << (n)) : 10u)

/*
 * The deviceType and relationship bits of a neighbour entry's packed byte
 * (+30).
 */
#define NWK_ADDR_INFO_DELETE_MASK   0x7e

/*
 * What "child" counts as, and why it is two relationships.
 *
 * The two child functions below ask the same question -- is this entry one of
 * my end-device children -- and answer it the same way: device type ED, and
 * relationship either CHILD or UNAUTH_CHILD.
 *
 * The second half is the interesting one. An unauthenticated child has
 * associated but has not finished key transport, so it is not yet a full member
 * of the network; it still counts against the child capacity. That
 * is the conservative choice and it has to be: the slot is spoken for from the
 * moment of association, and a table that only counted authenticated children
 * would hand the same slot out twice while a join was in flight.
 *
 * A router child is not counted by either. Child capacity for routers is
 * tracked separately, which is why NWK_DEVICE_TYPE_ROUTER never appears in
 * them.
 */
#define NEIGHBOR_IS_ANY_CHILD(e)                                                   \
	((e)->relationship == NEIGHBOR_IS_CHILD ||                                     \
	 (e)->relationship == NEIGHBOR_IS_UNAUTH_CHILD)

/*
 * How every walk in this file works.
 *
 * The neighbour table is reached as a linked list through activeHead, not
 * as the array it is allocated as, and every walk shares one unusual stopping
 * rule: it stops when it meets an entry whose `used' bit is clear, not only
 * when the next pointer is null.
 *
 * That is stronger than it looks. The active list is kept in use-order, so the
 * first unused entry is the end of the live region -- checking `used' costs the
 * same as checking the pointer and also catches a list whose tail was recycled
 * without being unlinked. The pointer test still happens, for the empty table.
 */

/*
 * Unlink an entry from one of the two lists: the free list when isFreeList is
 * set, the active list otherwise.
 *
 * One function for both chains, selected by the flag, and the two halves are
 * written out rather than shared because the only thing that differs is which
 * `next' word is followed -- freeNext at +0 or activeNext at +4 -- and there is
 * no way to express "the same walk over a different member" in C without a
 * pointer-to-member or a byte offset, so it is written twice.
 *
 * The head is a special case because it is the one link that does not live
 * inside an entry: unlinking the head means writing the table's own head
 * pointer.
 *
 * An entry that is on neither list falls off the end of the walk and the
 * function returns having done nothing. That is deliberate rather than an
 * oversight -- callers unlink before deciding which list an entry belongs on,
 * so asking to remove something that is not there has to be harmless.
 */
void tl_nebListDelete(u8 isFreeList, tl_zb_normal_neighbor_entry_t *pEntry)
{
	tl_zb_normal_neighbor_entry_t *p;

	if (isFreeList) {
		p = g_zb_neighborTbl.freeHead;

		if (p == pEntry) {
			g_zb_neighborTbl.freeHead = p->freeNext;

			return;
		}

		for (; p->freeNext; p = p->freeNext) {
			if (p->freeNext == pEntry) {
				p->freeNext = pEntry->freeNext;

				return;
			}
		}
	} else {
		p = g_zb_neighborTbl.activeHead;

		if (pEntry == p) {
			g_zb_neighborTbl.activeHead = p->activeNext;

			return;
		}

		for (; p->activeNext; p = p->activeNext) {
			if (p->activeNext == pEntry) {
				p->activeNext = pEntry->activeNext;

				return;
			}
		}
	}
}

/*
 * The free list.
 *
 * The functions above walk the active list. The free list is the other one,
 * and it is what makes the table a pair of lists over one array rather than an
 * array with a search: entries move between `freeHead' and `activeHead'
 * instead of being scanned for. An allocation is a pop, a release is a push,
 * and neither costs a walk.
 *
 * Both chains live in the entry itself -- freeNext at +0 and activeNext at +4 --
 * and an entry is only ever on one of them, so the two words are never both
 * meaningful. That is why the reset below can afford to clear activeNext on
 * every entry while it is threading freeNext through them.
 */

/*
 * Empty the neighbour table and rebuild the free list.
 *
 * The size comes from neighborTblSizeGet rather than sizeof, and it has to:
 * neighborTbl is a flexible array whose length is the RAM variable
 * TL_ZB_NEIGHBOR_TABLE_SIZE, so the extent of the thing being cleared is not a
 * compile-time constant.
 *
 * Every entry is then given relationship NONE_OF_ABOVE rather than being left
 * at the zero the memset just wrote. Zero is PARENT, and a table full of
 * entries claiming to be the parent is exactly the wrong default -- so this is
 * not redundant initialisation, it is correcting a value that would otherwise
 * be meaningful and wrong.
 *
 * The last entry is threaded separately because it is the only one whose
 * freeNext is null, and it does not get the relationship written: it is the tail
 * of the free list and nothing reads a free entry's relationship before
 * allocation overwrites it. The asymmetry is Telink's.
 *
 * The addition table's entries are stamped invalid by a loop of its own rather
 * than by calling tl_zbAdditionNeighborReset; the memset at the top has
 * already cleared its count.
 */
void tl_zbNeighborTableRst(void)
{
	tl_zb_normal_neighbor_entry_t *pEntry;
	u32 i;

	memset(&g_zb_neighborTbl, 0, neighborTblSizeGet());

	g_zb_neighborTbl.activeHead = 0;
	g_zb_neighborTbl.freeHead = &g_zb_neighborTbl.neighborTbl[0];

	pEntry = &g_zb_neighborTbl.neighborTbl[0];

	for (i = 0; i < TL_ZB_NEIGHBOR_TABLE_SIZE - 1; i++) {
		pEntry->relationship = NEIGHBOR_IS_NONE_OF_ABOVE;
		pEntry->used = 0;
		pEntry->activeNext = 0;
		pEntry->freeNext = pEntry + 1;

		pEntry++;
	}

	pEntry->freeNext = 0;
	pEntry->used = 0;
	pEntry->activeNext = 0;

	for (i = 0; i < TL_ZB_ADDITION_NEIGHBOR_TABLE_SIZE; i++) {
		g_zb_neighborTbl.additionNeighborTbl[i].shortAddr = NWK_ADDR_NONE;

		memset(g_zb_neighborTbl.additionNeighborTbl[i].extAddr,
		       ADDR_EXT_INVALID_BYTE, EXT_ADDR_LEN);
	}
}

/*
 * How many neighbours there are, and the count is cached as a side effect --
 * the walk writes its own answer into normalNeighborNum on the way out. So this
 * is not a pure query: calling it is how that field stays true.
 */
u8 tl_zbNeighborTableNumGet(void)
{
	tl_zb_normal_neighbor_entry_t *e = g_zb_neighborTbl.activeHead;
	u8 n = 0;

	while (e && e->used) {
		n++;
		e = e->activeNext;
	}

	g_zb_neighborTbl.normalNeighborNum = n;

	return n;
}

/*
 * How many end-device children there are (authenticated or not), cached
 * into childrenNum on the way out -- the same not-quite-a-query shape as
 * tl_zbNeighborTableNumGet above.
 */
u8 tl_zbNeighborTableChildEDNumGet(void)
{
	tl_zb_normal_neighbor_entry_t *e = g_zb_neighborTbl.activeHead;
	u8 n = 0;

	while (e && e->used) {
		if (e->deviceType == NWK_DEVICE_TYPE_ED && NEIGHBOR_IS_ANY_CHILD(e)) {
			n++;
		}

		e = e->activeNext;
	}

	g_zb_neighborTbl.childrenNum = n;

	return n;
}

/*
 * How many neighbours are usable as a next hop.
 *
 * The name says router and the code says router or coordinator, and the
 * code is right: a coordinator routes, so for the purpose this count serves --
 * is there anywhere to send a packet -- it belongs in the total.
 *
 * The zero LQI test is the other half. A router that has never been heard from
 * well enough to score is in the table and absent from this total, which is the
 * difference between "known" and "valid" -- and the whole point of the name.
 */
u8 tl_zbNeighborTableRouterValidNumGet(void)
{
	tl_zb_normal_neighbor_entry_t *e = g_zb_neighborTbl.activeHead;
	u8 n = 0;

	while (e && e->used) {
		if ((e->deviceType == NWK_DEVICE_TYPE_ROUTER ||
		    e->deviceType == NWK_DEVICE_TYPE_COORDINATOR) && e->lqi) {
			n++;
		}

		e = e->activeNext;
	}

	return n;
}

/*
 * The parent, or nothing. A device has at most one, so the first match ends the
 * walk.
 */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableSearchForParent(void)
{
	tl_zb_normal_neighbor_entry_t *e = g_zb_neighborTbl.activeHead;

	while (e && e->used) {
		if (e->relationship == NEIGHBOR_IS_PARENT) {
			return e;
		}

		e = e->activeNext;
	}

	return 0;
}

/*
 * The two iterators: the next end-device child, and the next router.
 *
 * These are not "find the child" and "find the router" -- they are resumable
 * walks. Pass null to start, pass what you were given last time to continue,
 * and the walk begins at that entry's successor rather than at the entry
 * itself. So a caller enumerates the whole set with
 *
 *     e = 0;
 *     while ((e = tl_zbNeighborTabSearchForRouter(e)) != 0) { ... }
 *
 * and never needs to know the table is a list. That is why the null test is on
 * the *argument* rather than on the result of a lookup, and why the first thing
 * a non-null argument gets is activeNext.
 */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTabSearchForChildEndDev(
		tl_zb_normal_neighbor_entry_t *pEntry)
{
	tl_zb_normal_neighbor_entry_t *e =
	    pEntry ? pEntry->activeNext : g_zb_neighborTbl.activeHead;

	for (;;) {
		if (!e) {
			return 0;
		}

		if (!e->used) {
			return 0;
		}

		if (e->deviceType == NWK_DEVICE_TYPE_ED && NEIGHBOR_IS_ANY_CHILD(e)) {
			return e;
		}

		e = e->activeNext;
	}
}

/* The router walk (see the two iterators above): the next active router. */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTabSearchForRouter(
		tl_zb_normal_neighbor_entry_t *pEntry)
{
	tl_zb_normal_neighbor_entry_t *e =
	    pEntry ? pEntry->activeNext : g_zb_neighborTbl.activeHead;

	for (;;) {
		if (!e) {
			return 0;
		}

		if (!e->used) {
			return 0;
		}

		if (e->deviceType == NWK_DEVICE_TYPE_ROUTER) {
			return e;
		}

		e = e->activeNext;
	}
}

/*
 * The n'th live entry, counting from the head.
 *
 * An index into a list, not into the array the list lives in, so it costs a
 * walk. That is the price of the table being kept in use-order: entry 0 is
 * always the oldest live neighbour whatever slot it occupies, which is what
 * makes an index stable enough to hand out to something like an LQI table
 * response that pages through the neighbours a few at a time.
 *
 * Both stopping conditions return null rather than the last entry, so an index
 * past the end is an error and not a clamp.
 */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborEntryGetFromIdx(u8 idx)
{
	tl_zb_normal_neighbor_entry_t *e = g_zb_neighborTbl.activeHead;
	u32 i = 0;

	for (;;) {
		if (!e) {
			return 0;
		}

		if (!e->used) {
			return 0;
		}

		if (i == idx) {
			return e;
		}

		i++;
		e = e->activeNext;
	}
}

/*
 * The parent's short address, or 0xfffe when there is no parent -- the ZigBee
 * "unknown" short address rather than an invented sentinel, so a caller that
 * forwards it without checking still says something true.
 *
 * The neighbour entry holds an index into the address map, not the address, so
 * this ends in a tail call to tl_zbshortAddrByIdx.
 */
u16 tl_zbNeighborParentShortAddrGet(void)
{
	tl_zb_normal_neighbor_entry_t *pEntry = tl_zbNeighborTableSearchForParent();

	if (!pEntry) {
		return NWK_ADDR_UNKNOWN;
	}

	return tl_zbshortAddrByIdx(pEntry->addrmapIdx);
}

/*
 * Four lookups, one walk.
 *
 * Everything below answers the same question in the end -- which neighbour
 * entry has this addrmap index -- and none of them searches on an address
 * directly. That indirection is the design: a neighbour entry stores a 16-bit
 * index into the address map, not the addresses themselves, so the eight-byte
 * IEEE address and the two-byte short address are held once each in the map and
 * the neighbour table costs two bytes to refer to both. The consequence is that
 * every address-shaped lookup here is two steps -- resolve the address to an
 * index, then walk the list comparing indices -- and the walk is the cheap half.
 *
 * The walk is this static helper: the live entry whose addrmap index is
 * `addrmapIdx', or null.
 */
static tl_zb_normal_neighbor_entry_t *neighborTblSearchByAddrmapIdx(u16 addrmapIdx)
{
	tl_zb_normal_neighbor_entry_t *e = g_zb_neighborTbl.activeHead;

	for (;;) {
		if (!e) {
			return 0;
		}

		if (!e->used) {
			return 0;
		}

		if (e->addrmapIdx == addrmapIdx) {
			return e;
		}

		e = e->activeNext;
	}
}

/*
 * The two three-argument searches.
 *
 * These look like they take one address and two outputs, and that reading is
 * wrong in a way worth being explicit about: all three arguments are handed
 * straight through to the address-map call, which decides for itself which it
 * reads and which it writes. tl_zbShortAddrByExtAddr(shortAddr, extAddr, idx)
 * takes the extended address and fills in the other two; this function then
 * uses only the index. So the short-address output is a service to the caller,
 * not something this function needs -- which is why a caller that wants just
 * the entry calls nwk_neTblGetByExtAddr below instead and lets it supply a
 * throwaway index.
 *
 * A non-zero return from the map means the address is not in it, and then there
 * is no entry to find: the neighbour table cannot hold a device the address map
 * has never seen. Returning null immediately is not an optimisation, it is the
 * only correct answer.
 */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableSearchFromExtAddr(u16 *shortAddr,
                                                                  u8 *extAddr,
                                                                  u16 *idx)
{
	if (tl_zbShortAddrByExtAddr(shortAddr, extAddr, idx) != SUCCESS) {
		return 0;
	}

	return neighborTblSearchByAddrmapIdx(*idx);
}

/* The same lookup keyed by short address: fills *extAddr and *idx. */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableSearchFromShortAddr(u16 shortAddr,
                                                                    u8 *extAddr,
                                                                    u16 *idx)
{
	if (tl_zbExtAddrByShortAddr(shortAddr, extAddr, idx) != SUCCESS) {
		return 0;
	}

	return neighborTblSearchByAddrmapIdx(*idx);
}

/*
 * The two one-argument wrappers.
 *
 * Same two steps, but the index is a local the caller never sees, and the
 * address map is asked for *only* the index -- tl_idxByShortAddr rather than
 * tl_zbExtAddrByShortAddr, so no address is copied out on the way past. That is
 * the whole difference from the pair above, and it is why these exist
 * separately rather than being written in terms of them.
 *
 * The local is cleared before the call and not after the failure test, which
 * matters: on a miss the map may leave it untouched, and a stale index from a
 * previous call sitting in the same stack slot would be walked as if it were
 * real. Zeroing first makes the failure path harmless whatever the map does.
 */
tl_zb_normal_neighbor_entry_t *nwk_neTblGetByShortAddr(u16 shortAddr)
{
	u16 idx = 0;

	if (tl_idxByShortAddr(&idx, shortAddr) != SUCCESS) {
		return 0;
	}

	return neighborTblSearchByAddrmapIdx(idx);
}

/* The extended-address wrapper (see the two one-argument wrappers above). */
tl_zb_normal_neighbor_entry_t *nwk_neTblGetByExtAddr(u8 *extAddr)
{
	u16 idx = 0;

	if (tl_idxByExtAddr(&idx, extAddr) != SUCCESS) {
		return 0;
	}

	return neighborTblSearchByAddrmapIdx(idx);
}

/*
 * May a packet be forwarded to this neighbour? Returns the entry when it may
 * and null when it may not, so the caller gets the lookup for free.
 *
 * Two ways to qualify, and they are not the same rule:
 *
 *   - An end-device child always qualifies. It is ours, it has nowhere else
 *     to be, and there is no alternative route to it -- so link quality does not
 *     get a vote.
 *
 *   - Anything else qualifies on outgoing cost: known (non-zero) and below
 *     the threshold. Zero means never measured, which is not the same as good,
 *     and is why it is rejected rather than treated as the best possible cost.
 *
 * The threshold, NWK_NEIGHBOR_SEND_OUTGOING_THRESHOLD, is a RAM variable
 * rather than a constant, so it can be tuned without a rebuild.
 */
tl_zb_normal_neighbor_entry_t *nwkVaildNeighborToFwd(u16 shortAddr)
{
	tl_zb_normal_neighbor_entry_t *e = nwk_neTblGetByShortAddr(shortAddr);

	if (!e) {
		return 0;
	}

	if (e->deviceType == NWK_DEVICE_TYPE_ED &&
	   e->relationship == NEIGHBOR_IS_CHILD) {
		return e;
	}

	if (e->outgoingCost != 0) {
		if (e->outgoingCost < NWK_NEIGHBOR_SEND_OUTGOING_THRESHOLD) {
			return e;
		}

		return 0;
	}

	return 0;
}


/*
 * Retire an entry and give its slot back.
 *
 * The counterpart to allocation: unlink from the active list, push onto the
 * free list, and leave the table's two cached counts true. Everything else here
 * is bookkeeping that has to happen in a particular order.
 *
 * The exception it may post carries Telink's line number. `sys_exceptionPost'
 * takes (line, event) and the SDK's ZB_EXCEPTION_POST macro fills the first
 * from __LINE__; 290 is where this call sits in Telink's own nwk_neighbor.c,
 * and it is passed as a literal so that the report is the same. The event,
 * 51, is SYS_EXCEPTTION_ZB_NWK_NEIGHBOR_TABLE.
 *
 * The assertion itself is the interesting part: deleting when the table already
 * reports zero neighbours is a corrupted-state report, not a recoverable error.
 * It posts and then carries on and does the delete anyway.
 */
void tl_zbNeighborTableDelete(tl_zb_normal_neighbor_entry_t *pEntry)
{
	/*
	 * Two counters, and only one of them is unconditional. Every removal is a
	 * neighbourRemoved; a removal that takes a child with it is also a
	 * childMoved, which is the ZigBee diagnostics attribute for a child
	 * leaving this parent. An unauthenticated child counts as a child here for
	 * the same reason it counts against capacity elsewhere -- the slot was
	 * spoken for from association.
	 */
	if (NEIGHBOR_IS_ANY_CHILD(pEntry)) {
		g_sysDiags.childMoved++;
	}

	if (g_zb_neighborTbl.normalNeighborNum == 0) {
		sys_exceptionPost(NEIGHBOR_TABLE_DELETE_SRC_LINE,
		                  SYS_EXCEPTTION_ZB_NWK_NEIGHBOR_TABLE);
	}

	g_sysDiags.neighborRemoved++;

	/*
	 * The address map entry outlives the neighbour entry when something is
	 * bound to it. A binding names a device by its extended address, which
	 * lives in the address map, so dropping the map entry for a device that is
	 * still a binding target would leave the binding pointing at nothing. A
	 * device that is not bound has no other claim on the map, so its entry
	 * goes with it.
	 */
	if (!aps_bindingTblExist(pEntry->addrmapIdx)) {
		tl_zbNwkAddrMapDelete(pEntry->addrmapIdx);
	}

	pEntry->relationship = NEIGHBOR_IS_NONE_OF_ABOVE;
	pEntry->used = 0;
	pEntry->transFailure = 0;

	tl_nebListDelete(0, pEntry);

	/* Pushed on the front: the most recently freed slot is the next allocated. */
	pEntry->freeNext = g_zb_neighborTbl.freeHead;
	g_zb_neighborTbl.freeHead = pEntry;

	/*
	 * Both cached counts are recomputed rather than decremented. That is not
	 * laziness -- it is why they can be trusted after a sequence of deletes
	 * whose effect on childrenNum depends on what each entry was.
	 */
	tl_zbNeighborTableNumGet();
	tl_zbNeighborTableChildEDNumGet();
}

/*
 * Make room in the neighbour table by throwing one entry out. Returns the
 * entry deleted, or null if none could be.
 *
 * Nothing here is allowed to remove a neighbour the stack still depends on, and
 * there are two separate protections. Relationship rules out the parent and both
 * kinds of child -- losing the parent orphans this device, and losing a child
 * loses the only record of a device that believes it is joined. A live routing
 * table entry rules out everything else that is currently carrying traffic,
 * whatever its relationship happens to be.
 *
 * What is left is ranked by outgoing cost and then by LQI, in that order,
 * because the two answer different questions. An entry with no outgoing cost
 * has never been used as a link, so it is cheap to lose; among those, the
 * weakest signal goes first, and one with no LQI at all is taken immediately
 * without bothering to look at the rest. Only if every removable entry has a
 * cost does the second candidate come into play, and then only if its LQI is
 * below the caller's threshold -- otherwise the table is full of links worth
 * keeping and the answer is honestly "none", which is what lets the caller fail
 * the join rather than damage the network to accept it.
 *
 * The walk ends at the first entry that is not in use. The active list is kept
 * packed, so an unused entry means the end of it.
 */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableDeleteAuto(u8 lqiThreshold)
{
	tl_zb_normal_neighbor_entry_t *pEntry = g_zb_neighborTbl.activeHead;
	tl_zb_normal_neighbor_entry_t *pWorstUnused = 0;
	tl_zb_normal_neighbor_entry_t *pWorstInUse  = 0;
	tl_zb_normal_neighbor_entry_t *pVictim;

	while (likely(pEntry) && pEntry->used) {
		/* Neither kind of child, nor the parent. */
		u8 removable = pEntry->relationship != NEIGHBOR_IS_CHILD
		               && pEntry->relationship != NEIGHBOR_IS_UNAUTH_CHILD
		               && pEntry->relationship != NEIGHBOR_IS_PARENT;

		/* Nor a device a live routing table entry names. */
		if (!nwkRoutingTabEntryFind(tl_zbshortAddrByIdx(pEntry->addrmapIdx))
		   && removable) {
			if (!pEntry->outgoingCost) {
				if (!pEntry->lqi) {
					tl_zbNeighborTableDelete(pEntry);

					return pEntry;
				}

				if (!pWorstUnused || pWorstUnused->lqi > pEntry->lqi) {
					pWorstUnused = pEntry;
				}
			} else if (!pWorstInUse || pEntry->lqi < pWorstInUse->lqi) {
				pWorstInUse = pEntry;
			}
		}

		pEntry = pEntry->activeNext;
	}

	/*
	 * The weakest never-used link if there is one; otherwise the weakest used
	 * one, but only below the caller's threshold.
	 */
	pVictim = pWorstUnused;

	if (!pVictim) {
		if (!pWorstInUse || pWorstInUse->lqi >= lqiThreshold) {
			return 0;
		}

		pVictim = pWorstInUse;
	}

	tl_zbNeighborTableDelete(pVictim);

	return pVictim;
}

/*
 * Add a neighbour, or refresh the one already there.
 *
 * The table's single entry point for learning about a device: everything that
 * hears a frame from someone ends up here. It returns the entry it used, or
 * null if the device was not worth recording.
 *
 * The admission test comes first and is absolute. A device heard below
 * NWK_NEIGHBORTBL_ADD_LQITHRESHOLD is not recorded at all -- not as a new
 * entry, and not as a refresh of an existing one. A neighbour table full of
 * devices at the edge of range is worse than a small one, because every entry
 * is a route the network layer may try. This is also the threshold
 * tl_zbNeighborTableInit steps around when it restores children from NV: it
 * sets lqi to threshold + 1 for the call and zeroes it immediately after.
 *
 * Identity is the addrmap index, not an address. Two frames from one device
 * resolve to one index, so the search below compares indices and needs no
 * address comparison at all.
 *
 * A refresh copies from offset 8, which is where the two list pointers stop.
 * Everything the caller knows -- timers, counters, flags, depth, lqi -- lands
 * on the existing entry while its position in both chains is left alone. That
 * is the whole reason the links are the first two fields.
 *
 * A new entry has to clear two capacity checks, end-device children against
 * TL_ZB_CHILD_TABLE_SIZE and the whole table against
 * TL_ZB_NEIGHBOR_TABLE_SIZE; a full table is made room in by
 * tl_zbNeighborTableDeleteAuto only if `mayEvict' is set. The new entry goes
 * on the front of the active list.
 */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableUpdate(
		tl_zb_normal_neighbor_entry_t *pEntry, u8 mayEvict)
{
	tl_zb_normal_neighbor_entry_t *e;

	/*
	 * `mayEvict' is the SDK header's `delete', and the name there describes
	 * what the function is permitted to do to *other* entries when the table is
	 * full -- not anything done to the one being offered.
	 */
	if (pEntry->lqi < NWK_NEIGHBORTBL_ADD_LQITHRESHOLD) {
		return 0;
	}

	for (e = g_zb_neighborTbl.activeHead; e && e->used; e = e->activeNext) {
		if (e->addrmapIdx == pEntry->addrmapIdx) {
			memcpy(&e->authTimeout, &pEntry->authTimeout,
			       sizeof(tl_zb_normal_neighbor_entry_t)
			       - NEIGHBOR_ENTRY_LINKS_LEN);

			e->used = 1;

			return e;
		}
	}

	/*
	 * End devices are capacity-limited separately. They occupy neighbour slots
	 * like anything else, but a router that filled its whole table with
	 * sleeping children would have nowhere left to record the routers it needs
	 * to reach the rest of the network.
	 */
	if (pEntry->deviceType == NWK_DEVICE_TYPE_ED) {
		if (tl_zbNeighborTableChildEDNumGet() >= TL_ZB_CHILD_TABLE_SIZE) {
			return 0;
		}
	}

	if (tl_zbNeighborTableNumGet() >= TL_ZB_NEIGHBOR_TABLE_SIZE) {
		if (!mayEvict || !tl_zbNeighborTableDeleteAuto(pEntry->lqi)) {
			return 0;
		}
	}

	e = g_zb_neighborTbl.freeHead;

	/*
	 * An entry on the free list that claims to be in use is a corrupted table,
	 * not a recoverable condition, so the function refuses rather than
	 * allocating it. Nothing is posted -- the caller simply gets no entry.
	 */
	if (!e || e->used) {
		return 0;
	}

	e->relationship = NEIGHBOR_IS_NONE_OF_ABOVE;

	memcpy(&e->authTimeout, &pEntry->authTimeout,
	       sizeof(tl_zb_normal_neighbor_entry_t) - NEIGHBOR_ENTRY_LINKS_LEN);

	e->used = 1;

	/*
	 * Off the free list, then onto the front of the active list. The order
	 * matters: freeNext and activeNext are different words, so the unlink reads
	 * a chain this entry is still on while the push writes the other one.
	 */
	tl_nebListDelete(1, e);

	e->activeNext = g_zb_neighborTbl.activeHead;
	g_zb_neighborTbl.activeHead = e;

	g_sysDiags.neighborAdded++;

	tl_zbNeighborTableChildEDNumGet();
	tl_zbNeighborTableNumGet();

	return e;
}

/*
 * The addition table.
 *
 * A different table from the one above, with a different job. The neighbour
 * table proper holds devices this node is on a network with; the addition table
 * holds what was learned from beacons during a scan -- candidate parents in
 * PANs this node has not joined and may never join. Six entries, no linked
 * list, and a plain count rather than a `used' bit, because it is filled in
 * order and cleared wholesale.
 *
 * That difference in purpose is why identity here is a pair. In the
 * neighbour table a device is identified by one addrmap index. In the addition
 * table the same physical device can legitimately appear in two PANs, so both
 * searches below match the extended PAN id *and* an address before they will
 * call two entries the same. Matching on the address alone would collapse two
 * genuinely different beacons into one.
 *
 * Both take a whole candidate entry rather than the address to look for. That
 * reads oddly until you see the caller: they exist to answer "do I already have
 * this beacon", and the thing being asked about is always an entry that has
 * just been filled in from a received beacon.
 *
 * Both also reach entries through tl_zbAdditionNeighborEntryGetFromIdx rather
 * than by subscripting the array.
 */

/*
 * Empty the addition table.
 *
 * The count goes to zero, which is what actually makes the entries unreachable,
 * and then every entry is *also* stamped invalid -- short address 0xffff and an
 * all-ones extended address. Both of those are values no real device can have,
 * so a stale entry read past the count cannot be mistaken for a live one. That
 * belt-and-braces is cheap here (six entries) and it is the difference between a
 * bug that returns nothing and a bug that returns a device that left the area.
 *
 * The count is written last. Anything walking the table concurrently sees
 * entries invalidated before it sees the table shrink, never the other way
 * round.
 */
void tl_zbAdditionNeighborReset(void)
{
	u8 i;

	for (i = 0; i < TL_ZB_ADDITION_NEIGHBOR_TABLE_SIZE; i++) {
		g_zb_neighborTbl.additionNeighborTbl[i].shortAddr = NWK_ADDR_NONE;

		memset(g_zb_neighborTbl.additionNeighborTbl[i].extAddr,
		       ADDR_EXT_INVALID_BYTE, EXT_ADDR_LEN);
	}

	g_zb_neighborTbl.additionNeighborNum = 0;
}

/*
 * Find the entry for the same device in the same PAN, by extended address.
 * Returns it, or null.
 */
tl_zb_addition_neighbor_entry_t *AdditionNeighborEntryGetFromExtAddr(
		tl_zb_addition_neighbor_entry_t *pEntry)
{
	u32 i;

	for (i = 0; i < g_zb_neighborTbl.additionNeighborNum; i++) {
		tl_zb_addition_neighbor_entry_t *e = tl_zbAdditionNeighborEntryGetFromIdx(i);

		if (memcmp(pEntry->extAddr, e->extAddr, EXT_ADDR_LEN) == 0 &&
		   memcmp(pEntry->extPanId, e->extPanId, EXT_ADDR_LEN) == 0) {
			return e;
		}
	}

	return 0;
}

/*
 * The same search by short address: the entry for the same device in the
 * same PAN, or null.
 */
tl_zb_addition_neighbor_entry_t *AdditionNeighborEntryGetFromShortAddr(
		tl_zb_addition_neighbor_entry_t *pEntry)
{
	u8 num = g_zb_neighborTbl.additionNeighborNum;
	u32 i;

	for (i = 0; i < num; i++) {
		tl_zb_addition_neighbor_entry_t *e = tl_zbAdditionNeighborEntryGetFromIdx(i);

		if (e->shortAddr == pEntry->shortAddr &&
		   memcmp(pEntry->extPanId, e->extPanId, EXT_ADDR_LEN) == 0) {
			return e;
		}
	}

	return 0;
}

/*
 * Record a beacon, replacing what it supersedes. Returns SUCCESS, or
 * NWK_STATUS_NEIGHBOR_TABLE_FULL when the beacon was dropped.
 *
 * Three outcomes, in the order the function tries them:
 *
 *   1. Already known. Look the candidate up by whichever address its
 *      addrMode says is meaningful and overwrite that entry in place. The
 *      lookup is skipped entirely for any other addrMode -- there is no
 *      fallback to "try the other one", so a beacon that names neither form is
 *      always treated as new. That is correct: without a usable address there
 *      is nothing that could identify it as a repeat.
 *
 *   2. Room to spare. Append at the end and bump the count.
 *
 *   3. Full. Evict, and the eviction rule is the interesting part -- the
 *      first entry deeper than the candidate is overwritten. Depth is hops
 *      from the coordinator, so this keeps the shallower of any two beacons.
 *      The table exists to choose a parent and a shallower parent is a shorter
 *      route, so when six slots must represent everything heard, the ones worth
 *      keeping are the ones nearest the top of the tree.
 *
 *      If nothing in the table is deeper than the candidate, the candidate is
 *      the worst of the seven and is simply dropped. Nothing is evicted to make
 *      room for something no better.
 */
u8 tl_zbAdditionNeighborTableUpdate(tl_zb_addition_neighbor_entry_t *pEntry)
{
	tl_zb_addition_neighbor_entry_t *e = 0;
	u32 i;

	if (pEntry->addrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		e = AdditionNeighborEntryGetFromShortAddr(pEntry);
	} else if (pEntry->addrMode == ZB_ADDR_64BIT_DEV) {
		e = AdditionNeighborEntryGetFromExtAddr(pEntry);
	}

	if (e) {
		memcpy(e, pEntry, sizeof(tl_zb_addition_neighbor_entry_t));

		return SUCCESS;
	}

	if (likely(g_zb_neighborTbl.additionNeighborNum >= TL_ZB_ADDITION_NEIGHBOR_TABLE_SIZE)) {
		u8 d = pEntry->depth;

		for (i = 0; i < TL_ZB_ADDITION_NEIGHBOR_TABLE_SIZE; i++) {
			if (g_zb_neighborTbl.additionNeighborTbl[i].depth > d) {
				memcpy(&g_zb_neighborTbl.additionNeighborTbl[i], pEntry,
				       sizeof(tl_zb_addition_neighbor_entry_t));

				return SUCCESS;
			}
		}

		return NWK_STATUS_NEIGHBOR_TABLE_FULL;
	}

	e = &g_zb_neighborTbl.additionNeighborTbl[
	        g_zb_neighborTbl.additionNeighborNum++];

	memcpy(e, pEntry, sizeof(tl_zb_addition_neighbor_entry_t));

	return SUCCESS;
}

/*
 * The addition table's count is a plain field read -- unlike the three counters
 * above, nothing walks to produce it, because entries are added and removed
 * through functions that maintain it.
 */
u8 tl_zbAdditionNeighborTableNumGet(void)
{
	return g_zb_neighborTbl.additionNeighborNum;
}

/*
 * The addition table entry at index `idx'. No bounds check -- callers have
 * already decided the index is real.
 */
tl_zb_addition_neighbor_entry_t *tl_zbAdditionNeighborEntryGetFromIdx(u8 idx)
{
	return &g_zb_neighborTbl.additionNeighborTbl[idx];
}

/*
 * Forget every neighbour's incoming frame counter.
 *
 * Run when the network key changes. The counter's whole job is replay
 * rejection -- a frame numbered below what has already been seen from that
 * device is discarded -- and a new key restarts every device's numbering from
 * zero, so keeping the old high-water marks would silently drop every
 * legitimate frame from every neighbour until each one caught up. Clearing them
 * is not housekeeping; it is what makes a key change survivable.
 *
 * This walks the array, not the active list, and by index rather than by
 * link. That is deliberate: a free entry can be reallocated to a different
 * device after the key change, so its stale counter has to go too. Following
 * activeHead would leave exactly those behind.
 *
 * The count is the RAM variable the table was allocated with -- see the
 * flexible array member in nwk_neighbor.h.
 *
 * Telink declares the return type as zb_ret_t, an enum that occupies one
 * byte under -fshort-enums. u8 here is the same ABI; the constant returned is
 * the success code.
 */
u8 tl_neighborFrameCntReset(void)
{
	u8 i;

	for (i = 0; i < TL_ZB_NEIGHBOR_TABLE_SIZE; i++) {
		g_zb_neighborTbl.neighborTbl[i].incomingFrameCnt = 0;
	}

	return ZB_RET_OK;
}

/*
 * The twelve bytes written per child. Its last byte is a copy of the entry's
 * own packed byte at +30, so it carries the same three fields in the same
 * bits, declared here as bit-fields as well. This is the record nwk_addr_map.c
 * keeps in NV as NV_ITEM_ADDRESS_FOR_NEIGHBOR.
 */
typedef struct {
	u16 shortAddr;              /* +0  */
	u8  extAddr[8];             /* +2  */
	u8  depth;                  /* +10 */
	u8  rxOnWhileIdle : 1;      /* +11 */
	u8  deviceType    : 3;
	u8  relationship  : 3;
	u8  reserved      : 1;
} nwk_neighborNvRec_t;         /* 12 */

/*
 * The NIB's endDevTimeoutDefault, the timeout a restored end-device child is
 * given, is read through g_zbInfo.
 */
extern zb_info_t g_zbInfo __attribute__((aligned(4)));	/* this unit sees it 4-aligned */

/*
 * Start-of-day neighbour table: reset it, then restore the child rows saved
 * in NV (see below).
 *
 * Restoring children across a reboot.
 *
 * A router that loses power must not lose its children. They are sleeping end
 * devices that will not re-associate on their own -- they will simply poll a
 * parent that no longer knows them -- so the child rows are written to NV as
 * they change and read back here at start of day.
 *
 * Two NV calls, and the first one is not a read. `nv_flashReadNew' with
 * single = 0 does not touch the item at all: it treats the buffer as an
 * itemIfno_t and fills in where the item lives. Combined with the item id
 * ITEM_FIELD_IDLE, which makes the index search run *backwards for the first
 * slot that is not idle*, the pair answers "what is the highest index in use".
 * That is why the loop below runs to `opIndex' inclusive: opIndex is the last
 * record's index, not a count. (nv_itemInfoGet and nv_itemReadAt,
 * nv_item_info.h, wrap those two calls.)
 *
 * Each record is added to the address map and offered to
 * tl_zbNeighborTableUpdate without eviction. An end-device child gets the
 * NIB's default end-device timeout, in seconds, as both its timeout and its
 * countdown.
 */
void tl_zbNeighborTableInit(void)
{
	tl_zb_normal_neighbor_entry_t entry;
	tl_zb_normal_neighbor_entry_t *pEntry;
	nwk_neighborNvRec_t rec;
	itemIfno_t info;
	u16 addrmapIdx;
	s32 i;

	tl_zbNeighborTableRst();

	memset(&entry, 0, sizeof(entry));

	if (nv_itemInfoGet(NV_MODULE_ADDRESS_TABLE, sizeof(rec), &info) != NV_SUCC) {
		return;
	}

	for (i = 0; i <= info.opIndex; i++) {
		if (nv_itemReadAt(NV_MODULE_ADDRESS_TABLE,
		                 NV_ITEM_ADDRESS_FOR_NEIGHBOR, &info, i,
		                 sizeof(rec), &rec) != NV_SUCC) {
			continue;
		}

		tl_zbNwkAddrMapAdd(rec.shortAddr, rec.extAddr, &addrmapIdx);

		entry.addrmapIdx = addrmapIdx;
		entry.incomingFrameCnt = 0;

		entry.rxOnWhileIdle = rec.rxOnWhileIdle;
		entry.relationship = rec.relationship;
		entry.deviceType = rec.deviceType;

		entry.depth = rec.depth;

		if (entry.deviceType == NWK_DEVICE_TYPE_ED) {
			u32 timeout =
			    NWK_ED_TIMEOUT_SECONDS(g_zbInfo.nwkNib.endDevTimeoutDefault);

			entry.devTimeout = timeout;
			entry.timeoutCnt = timeout;
		}

		/*
		 * One above the threshold that tl_zbNeighborTableUpdate requires
		 * before it will take an entry, and then zeroed again the moment the
		 * entry is in the table. The restored child has not been heard from
		 * since the reboot, so its true link quality is unknown -- but a
		 * truthful zero would be rejected. Lying for exactly the duration of
		 * the call is how a known child gets back into the table without
		 * claiming a link quality it has not earned.
		 */
		entry.lqi = NWK_NEIGHBORTBL_ADD_LQITHRESHOLD + 1;
		entry.outgoingCost = 0;
		entry.used = 1;

		pEntry = tl_zbNeighborTableUpdate(&entry, 0);

		if (pEntry) {
			pEntry->lqi = 0;
		}
	}
}

/*
 * The periodic sweep that retires children whose time is up; second_clock.c
 * calls it once a second, so both countdowns are in seconds.
 *
 * The counterpart to tl_zbNwkNeighborTabAging in nwk.c, and the pair
 * divides the work cleanly: that one ages routers on link quality, this one
 * ages children on time. Between them they explain why neither touches the
 * other's kind.
 *
 * It walks the array by index rather than following activeHead. That is the
 * right choice for a sweep that deletes: deletion relinks both chains, so a
 * walk that followed the links would be standing on the thing it is modifying.
 * The index survives that; the pointer would not.
 *
 * Two timeouts, one countdown.
 *
 *   - An unauthenticated child is timed out on `authTimeout'. That is the
 *     join that never completed: the device associated, took a slot, and never
 *     finished key transport. Nothing else will ever clear it, so this does.
 *
 *   - An end-device child is timed out on `timeoutCnt', but only when
 *     `devTimeout' is non-zero. A child that never negotiated a timeout is
 *     never aged out on this path -- it is kept until something else removes
 *     it, which is the conservative reading of a device that did not ask to be
 *     forgotten.
 *
 * Both run through the same decrement-and-test, which is why one block of code
 * serves two different counters at two different offsets. The test is
 * `already zero, or zero after decrementing' in both cases: an entry found at
 * zero is deleted on the spot rather than waiting a further period.
 *
 * A retired child is reported to nwk_nodeAddrInfoDelete (which deletes its
 * saved NV record) and then deleted from the table.
 */
void nwkNebManagePeriodic(void)
{
	u8 i;

	for (i = 0; i < TL_ZB_NEIGHBOR_TABLE_SIZE; i++) {
		tl_zb_normal_neighbor_entry_t *pEntry =
		    &g_zb_neighborTbl.neighborTbl[i];
		zb_addrForNeighbor_t addrInfo;

		if (!pEntry->used) {
			continue;
		}

		if (pEntry->relationship == NEIGHBOR_IS_UNAUTH_CHILD) {
			if (pEntry->authTimeout && --pEntry->authTimeout) {
				continue;
			}
		} else if (pEntry->deviceType == NWK_DEVICE_TYPE_ED &&
		         pEntry->relationship == NEIGHBOR_IS_CHILD) {
			if (!pEntry->devTimeout) {
				continue;
			}

			if (likely(pEntry->timeoutCnt && --pEntry->timeoutCnt)) {
				continue;
			}
		} else {
			continue;
		}

		/*
		 * The address record is assembled while the entry still exists,
		 * because the entry is where its addrmap index lives -- and the map
		 * is where the two addresses live. Delete the entry first and there
		 * is nothing left to look them up with.
		 *
		 * Only the relationship is carried over from the flags byte. depth,
		 * deviceType and rxOnWhileIdle stay at the zero the clear left, so
		 * what reaches NV is "this relationship ended", not a snapshot of a
		 * device that is going away.
		 */
		memset(&addrInfo, 0, sizeof(addrInfo));

		addrInfo.relationship = pEntry->relationship;
		addrInfo.shortAddr = tl_zbshortAddrByIdx(pEntry->addrmapIdx);

		tl_zbExtAddrByIdx(pEntry->addrmapIdx, addrInfo.extAddr);

		nwk_nodeAddrInfoDelete(&addrInfo);
		tl_zbNeighborTableDelete(pEntry);
	}
}

/*
 * Push a neighbour entry onto the front of the active list, or of the free
 * list when `freeTbl' is set -- the counterpart of tl_nebListDelete.
 */
void tl_nebListAdd(u8 freeTbl, tl_zb_normal_neighbor_entry_t *ent)
{
	if (freeTbl) {
		ent->freeNext = g_zb_neighborTbl.freeHead;
		g_zb_neighborTbl.freeHead = ent;
	} else {
		ent->activeNext = g_zb_neighborTbl.activeHead;
		g_zb_neighborTbl.activeHead = ent;
	}
}

/*
 * The entry at the head of the free list, if it really is free; it is handed
 * out with its relationship reset to "none of the above". A head still marked
 * used means the lists are inconsistent, and nothing is handed out.
 */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborFreeEntryGet(void)
{
	tl_zb_normal_neighbor_entry_t *ent = g_zb_neighborTbl.freeHead;

	if (ent) {
		if (!ent->used) {
			ent->relationship = NEIGHBOR_IS_NONE_OF_ABOVE;
		} else {
			ent = 0;
		}
	}

	return ent;
}

/*
 * The active neighbour whose address-map index is `addrMapIdx', or none: the
 * walk neighborTblSearchByAddrmapIdx makes, written out.
 */
tl_zb_normal_neighbor_entry_t *tl_zbNeighborTableSearchFromAddrmapIdx(u16 addrMapIdx)
{
	tl_zb_normal_neighbor_entry_t *ent;

	for (ent = g_zb_neighborTbl.activeHead; ent && ent->used; ent = ent->activeNext) {
		if (ent->addrmapIdx == addrMapIdx) {
			return ent;
		}
	}

	return 0;
}

/*
 * Delete the neighbour that address-map index `idx'
 * belongs to, if there is one. Always reports success.
 */
u8 tl_nwkNeighborDeleteByAddrmapIdx(u16 idx)
{
	tl_zb_normal_neighbor_entry_t *ent = neighborTblSearchByAddrmapIdx(idx);

	if (ent) {
		tl_zbNeighborTableDelete(ent);
	}

	return 0;
}

/*
 * A beacon-table entry for network `extPanId' that is a potential parent
 * permitting joins, heard at a non-zero link quality.
 */
tl_zb_addition_neighbor_entry_t *AdditionNeighborEntryGetFromExtPanId(u8 *extPanId)
{
	u32 i;

	for (i = 0; i < g_zb_neighborTbl.additionNeighborNum; i++) {
		tl_zb_addition_neighbor_entry_t *e = tl_zbAdditionNeighborEntryGetFromIdx(i);

		if (memcmp(extPanId, e->extPanId, EXT_ADDR_LEN) == 0
		   && e->permitJoining && e->potentialParent && e->lqi) {
			return e;
		}
	}

	return 0;
}
