/*
 * aps_me.c -- the APS management entity: binding table and AIB.
 *
 * The APSME's binding service (Zigbee spec 2.2.4.3): APSME-BIND and
 * APSME-UNBIND, the searches over the binding table that the data service
 * uses to resolve a binding-addressed send, deleting the bindings of a
 * departed device, and saving the table to and restoring it from flash. The
 * table stores devices as references into the NWK address map, so restoring
 * it means re-pointing every reference at the current map. Also the APS
 * information base (AIB, 2.2.7): its defaults at start-up and its setters.
 * Interface: aps_binding.h; the AIB is aps_ib.h's, the binding work area
 * aps_runtime.h's.
 *
 * The binding table's row types carry aligned(4) (the SDK's own
 * attribute), so the code reads their halfwords with single loads, while
 * the MAC PIB inside g_zbInfo is not assumed aligned.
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
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_aps_group.h"
#include "sdk_drv_nv.h"
#include "sdk_string.h"
#include "sdk_zb_config.h"
#include "aps_ib.h"
#include "aps_runtime.h"     /* bindAddrInfoWork */
#include "nwk_addr_map.h"
#include "sdk_nwk.h"
#include "sdk_aps.h"

/* This unit sees the AIB 4-aligned. */
extern aps_pib_attributes_t aps_ib __attribute__((aligned(4)));
#include "zb_info.h"
#include "aps_binding.h"
#include "aps_tx.h"
#include "nv_item_info.h"

/*
 * The answer when no row matches. It is an index, so it has to be a value
 * no slot can have; the capacity byte cannot reach 255.
 */
#define APS_BIND_TBL_IDX_INVALID    0xff
#define BIND_ROW_NONE                   0xff

/*
 * zb_config.h. Channels 11 to 26, the whole of the 2.4 GHz band Zigbee
 * uses: bits 11 through 26 of the mask.
 */
#define APS_DEFAULT_CHANNEL_MASK    0x07fff800

/* aps_api.h. Two is the specification's default apsNonmemberRadius. */
#define APS_DEFAULT_NONMEMBER_RADIUS 2

/* tl_zbApsPibSet's one settable attribute: the extended PAN id to use. */
#define APS_IB_ATTR_USE_EXT_PANID   1

/*
 * The entity's state, zero-filled at boot: the APS information base, and
 * the binding work area, a u16 destination-row mask followed by the
 * eight-byte IEEE address (a zb_addrForBind_t record; the SDK's private
 * bindTblExtAddr).
 *
 * aps_ib is defined under a second C name that carries the real symbol as
 * its assembler name, so the code here sees only the extern declaration
 * above and addresses the object on its own rather than through a section
 * anchor. The object, its section and its symbol are the same.
 */
aps_pib_attributes_t aps_ib_object __asm__("aps_ib") __attribute__((aligned(4)));
u8 bindAddrInfoWork[10] __attribute__((aligned(4)));

/*
 * Write the binding table out to non-volatile storage.
 *
 * The size is asked for rather than assumed, because the table is sized
 * from the build's configuration and the stored copy has to match what the
 * next boot will read back.
 *
 * `refreshAddrInfo' is only tested: the bind, unbind and delete paths post
 * this task with a pointer to the binding work area, bindAddrInfoWork,
 * which holds the IEEE address of a long destination and the mask of
 * destination rows that name it. That record (read from bindAddrInfoWork
 * itself) is saved by nwk_bindAddrInfoUpdate first, so that a reboot
 * can re-point the rows at the address map (aps_bindingTblNvInit). Callers
 * with no address record to save pass zero.
 *
 * The parameter is a full word and the length is the full width
 * bindTblSizeGet returns, narrowed only by nv_flashWriteNew's prototype.
 */
void aps_bindingTblSave2Flash(u32 refreshAddrInfo)
{
	u32 len = bindTblSizeGet();

	if (refreshAddrInfo) {
		nwk_bindAddrInfoUpdate(bindAddrInfoWork);
	}

	nv_flashWriteNew(1, NV_MODULE_APS, NV_ITEM_APS_BINDING_TABLE,
	                 len, (u8 *)&aps_binding_tbl);
}


/*
 * Return whether anything is bound to this cluster on this source endpoint.
 *
 * The search stops at the first match. It is the decision every
 * application-side send makes before it builds a frame: an unbound cluster
 * has nowhere to go, and finding that out costs a table walk rather than a
 * failed transmission.
 *
 * Two bounds, and both are needed. The walk is over slots, so it stops at
 * the capacity; but used rows are not required to be contiguous, so it also
 * counts the used ones it has seen and stops once it has seen them all.
 * Every walk over the table in this file has this shape.
 *
 * The endpoint is compared before the cluster: an endpoint is a byte and a
 * cluster a halfword, and most rows fail on the endpoint.
 */
u8 aps_bindingTblMatched(u16 clusterId, u8 srcEp)
{
	u8 i;
	u8 usedSeen = 0;

	for (i = 0;
	    i < APS_BINDING_TABLE_SIZE
	    && usedSeen < aps_binding_tbl.src_n_elements;
	    i++) {
		if (aps_binding_tbl.table[i].src_table.used != 1) {
			continue;
		}

		if (aps_binding_tbl.table[i].src_table.src_ep == srcEp
		   && aps_binding_tbl.table[i].src_table.cluster_id == clusterId) {
			return 1;
		}

		usedSeen++;
	}

	return 0;
}

/*
 * Find the source row for a binding, by the three things that identify one.
 * Returns its index, or APS_BIND_TBL_IDX_INVALID.
 *
 * A source row is a (device, endpoint, cluster) triple, and all three have
 * to agree. The device is held as a reference into the address map rather
 * than as an address, which is what makes a row survive a device changing
 * its short address.
 *
 * The three comparisons are ordered reference, endpoint, cluster.
 */
u8 aps_me_find_src_ref(u16 srcAddrRef, u8 srcEp, u16 clusterId)
{
	u8 usedSeen = 0;
	u8 i;

	for (i = 0;
	    i < APS_BINDING_TABLE_SIZE
	    && usedSeen < aps_binding_tbl.src_n_elements;
	    i++) {
		if (aps_binding_tbl.table[i].src_table.used != 1) {
			continue;
		}

		if (aps_binding_tbl.table[i].src_table.src_addr_ref == srcAddrRef
		   && aps_binding_tbl.table[i].src_table.src_ep == srcEp
		   && aps_binding_tbl.table[i].src_table.cluster_id == clusterId) {
			return i;
		}

		usedSeen++;
	}

	return APS_BIND_TBL_IDX_INVALID;
}

/*
 * Does destination row i name the device behind address-map reference
 * `addrRef'? Only a long-addressed row can: a group row holds a group id in
 * the same union (see bindDstAddrUsedMaskGet).
 */
static inline __attribute__((always_inline)) int
aps_bindDstIsDevice(u8 i, u16 addrRef)
{
	return aps_binding_tbl.table[i].dst_table.dst_addr_mode == APS_BIND_DST_ADDR_LONG
	       && aps_binding_tbl.table[i].dst_table.long_addr.dst_addr == addrRef;
}

/*
 * Return which destination rows point at this device (named by its
 * address-map reference).
 *
 * The answer is a bitmask over row indices, not a list, because the caller
 * records it alongside the device's IEEE address in flash: slot n of the
 * table is bit n of the answer.
 *
 * Only long-addressed destinations are considered. A group destination has
 * no device behind it -- the address in the union is a group id, and
 * comparing it against a device reference would match by coincidence -- so
 * the address mode is checked before the address.
 *
 * The destination half of a row has its own used flag and its own count:
 * this walk is bounded by `dst_n_elements' where the source-side walks are
 * bounded by `src_n_elements'.
 */
u32 bindDstAddrUsedMaskGet(u16 dstAddr)
{
	u32 mask = 0;
	u8 usedSeen = 0;
	u8 i;

	for (i = 0;
	    i < APS_BINDING_TABLE_SIZE
	    && usedSeen < aps_binding_tbl.dst_n_elements;
	    i++) {
		if (aps_binding_tbl.table[i].dst_table.used != 1) {
			continue;
		}

		if (aps_bindDstIsDevice(i, dstAddr)) {
			mask |= (u32)1 << i;
		}

		usedSeen++;
	}

	return mask;
}


/*
 * Bring the APS management entity up.
 *
 * The group and binding tables are restored from non-volatile storage, and
 * each has its own fallback when that fails: a group table that will not
 * load is reset (aps_groupTblReset); a binding table that will not load is
 * cleared. When the group table loads, aps_init_group_num_set recounts the
 * groups it holds.
 *
 * The AIB is then set to its defaults unconditionally and last: whatever
 * the two loads did, these are what the stack starts from. apsChannelMask
 * is the whole band, apsUseExtendedPANID zero, apsNonmemberRadius 2,
 * insecure join allowed and not authenticated, and the interframe delay,
 * window size and fragment payload size come from the build configuration.
 * The window size defaults to one when the configuration says zero: a zero
 * window would stall fragmentation completely.
 *
 * The flag bits are set one at a time rather than as a byte, because the
 * other bits of that byte belong to other code.
 */
void aps_me_init(void)
{
	if (aps_groupTblNvInit()) {
		aps_groupTblReset();

		if (aps_bindingTblNvInit()) {
			aps_bindingTabInit();
		}
	} else {
		aps_init_group_num_set();

		if (aps_bindingTblNvInit()) {
			aps_bindingTabInit();
		}
	}

	aps_ib.aps_designated_coordinator = 0;

	aps_ib.aps_channel_mask = APS_DEFAULT_CHANNEL_MASK;

	memset(aps_ib.aps_use_ext_panid, 0, sizeof(aps_ib.aps_use_ext_panid));

	aps_ib.aps_nonmember_radius = APS_DEFAULT_NONMEMBER_RADIUS;

	aps_ib.aps_use_insecure_join = 1;
	aps_ib.aps_authenticated = 0;

	aps_ib.aps_interframe_delay = APS_INTERFRAME_DELAY;

	aps_ib.aps_max_window_size = APS_MAX_WINDOW_SIZE ? APS_MAX_WINDOW_SIZE : 1;

	aps_ib.aps_fragment_payload_size = APS_FRAGMEMT_PAYLOAD_SIZE;

	aps_ib.aps_zdo_restricted_mode = 0;
}

/*
 * Return whether this address-map reference is used by any binding at all.
 *
 * Two walks, because a device can appear in a binding at either end, and
 * the two ends are kept in different halves of the row with different
 * counts. A source row names the device the binding is from; a destination
 * row names the device it is to. Both are searched and the first hit
 * answers.
 *
 * What it is for is the address map: the map may only release an entry
 * once nothing refers to it, and a binding is one of the things that
 * refers. That is why the argument is a reference rather than an address.
 *
 * The destination side requires a long address mode, for the reason
 * bindDstAddrUsedMaskGet gives.
 */
u16 aps_bindingTblExist(u16 addrRef)
{
	u8 usedSeen;
	u8 i;

	for (i = 0, usedSeen = 0;
	    i < APS_BINDING_TABLE_SIZE
	    && usedSeen < aps_binding_tbl.src_n_elements;
	    i++) {
		if (aps_binding_tbl.table[i].src_table.used != 1) {
			continue;
		}

		if (aps_binding_tbl.table[i].src_table.src_addr_ref == addrRef) {
			return 1;
		}

		usedSeen++;
	}

	for (i = 0, usedSeen = 0;
	    i < APS_BINDING_TABLE_SIZE
	    && usedSeen < aps_binding_tbl.dst_n_elements;
	    i++) {
		if (aps_binding_tbl.table[i].dst_table.used != 1) {
			continue;
		}

		if (aps_bindDstIsDevice(i, addrRef)) {
			return 1;
		}

		usedSeen++;
	}

	return 0;
}

/*
 * Find the destination row a bind request refers to. Returns its index, or
 * APS_BIND_TBL_IDX_INVALID.
 *
 * The request names a destination the way an application thinks of one --
 * a group id, or an IEEE address and an endpoint -- and the table stores it
 * the way the stack does, as a reference into the address map. So for the
 * long case the row's reference is resolved back to an IEEE address
 * (tl_zbExtAddrByIdx) and compared with the request's.
 *
 * The group case needs no resolution: a group id is stored literally, so it
 * is compared literally.
 *
 * The address mode has to agree on both sides, and the two encodings are
 * not the same numbers: a request says 3 for long and 1 for group, a row
 * says 1 for long and 0 for group.
 *
 * The endpoint is compared before the address: a byte against eight bytes
 * and a call to fetch them.
 *
 * The used count is advanced as soon as a row is known to be in use, before
 * any of the matching, so the bound counts rows examined.
 */
u8 aps_me_find_dst_ref(aps_me_bind_req_t *pReq)
{
	u8 extAddr[8] = {0};
	u8 usedSeen = 0;
	u8 i;

	for (i = 0;
	    i < APS_BINDING_TABLE_SIZE
	    && usedSeen < aps_binding_tbl.dst_n_elements;
	    i++) {
		if (aps_binding_tbl.table[i].dst_table.used != 1) {
			continue;
		}

		usedSeen++;

		if (pReq->dst_addr_mode == APS_LONG_DSTADDR_WITHEP) {
			if (aps_binding_tbl.table[i].dst_table.dst_addr_mode != APS_BIND_DST_ADDR_LONG) {
				continue;
			}

			if (pReq->dst_ep != aps_binding_tbl.table[i].dst_table.long_addr.dst_end) {
				continue;
			}

			tl_zbExtAddrByIdx(aps_binding_tbl.table[i].dst_table.long_addr.dst_addr, extAddr);

			if (memcmp(extAddr, pReq->dst_ext_addr,
			          sizeof(extAddr)) == 0) {
				return i;
			}
		} else if (pReq->dst_addr_mode == APS_SHORT_GROUPADDR_NOEP) {
			if (aps_binding_tbl.table[i].dst_table.dst_addr_mode != APS_BIND_DST_ADDR_GROUP) {
				continue;
			}

			if (aps_binding_tbl.table[i].dst_table.group_addr == pReq->dst_group_addr) {
				return i;
			}
		}
	}

	return APS_BIND_TBL_IDX_INVALID;
}


/*
 * Resolve a binding-addressed send (APS indirect addressing, Zigbee spec
 * 2.2.4.1.1.3): fill pBindList with every destination bound to the
 * request's source endpoint and cluster. Returns APS_STATUS_SUCCESS if
 * there is at least one, else APS_STATUS_NO_BOUND_DEVICE.
 *
 * A source row carries, in `dst_tbl_idx', one bit per destination row it is
 * bound to. So resolving a send is find-the-source-row once, then walk the
 * bits.
 *
 * The source row is found by this device's own short address, resolved to
 * an address-map reference first: a binding names its source the same way
 * it names its destinations.
 *
 * Three ways to fail and all report the same thing: an unresolvable own
 * address, no matching source row and no destination bits all mean the
 * frame has nowhere to go.
 *
 * The two destination kinds are written into the list differently. A long
 * destination is resolved back to an IEEE address and keeps its endpoint; a
 * group destination is copied literally and is given the no-endpoint
 * marker, because a group has none.
 *
 * The count and the status are rewritten inside the loop, once per
 * destination found, so the list is consistent after every entry.
 */
u8 aps_search_dst_from_bind_tbl(aps_data_req_t *pReq, bind_dst_list_tbl *pBindList)
{
	u16 srcAddrRef = 0;
	u8  srcRow;
	u8  i;
	u8  count = 0;
	u8  status = APS_STATUS_NO_BOUND_DEVICE;
	bind_dst_list *pDst = pBindList->list;

	if (tl_idxByShortAddr(&srcAddrRef, g_zbInfo.macPib.shortAddress)) {
		return status;
	}

	srcRow = aps_me_find_src_ref(srcAddrRef, pReq->src_endpoint,
	                             pReq->cluster_id);

	if (srcRow == APS_BIND_TBL_IDX_INVALID) {
		return status;
	}

	for (i = 0; i < APS_BINDING_TABLE_SIZE; i++) {
		if (!((aps_binding_tbl.table[srcRow].src_table.dst_tbl_idx >> i) & 1)) {
			continue;
		}

		if (aps_binding_tbl.table[i].dst_table.dst_addr_mode
		   == APS_BIND_DST_ADDR_LONG) {
			tl_zbExtAddrByIdx(
				aps_binding_tbl.table[i].dst_table.long_addr.dst_addr,
				pDst->aps_addr.dst_ext_addr);

			pDst->aps_addr.dst_endpoint =
				aps_binding_tbl.table[i].dst_table.long_addr.dst_end;

			pDst->dst_addr_mode =
				APS_LONG_DSTADDR_WITHEP;
		} else {
			pDst->dst_addr_mode =
				APS_SHORT_GROUPADDR_NOEP;

			pDst->aps_addr.dst_endpoint =
				APS_ENDPOINT_NONE;

			pDst->aps_addr.dst_group_addr =
				aps_binding_tbl.table[i].dst_table.group_addr;
		}

		pDst++;
		count++;

		pBindList->txCnt = 0;
		pBindList->totalCnt = count;

		status = APS_STATUS_SUCCESS;
	}

	return status;
}

/*
 * Restore the binding table from non-volatile storage, and re-point it at
 * the address map. Returns the status of reading the table.
 *
 * The table is read back in one piece, and then every address reference in
 * it is stale. A binding stores devices as indices into the address map,
 * and the map is rebuilt at every boot, so the indices a stored table
 * carries belong to a previous boot's map. Repairing that is the rest of
 * this function, and it is why the binding address records exist as a
 * separate NV item: they hold the IEEE addresses the indices have to be
 * recovered from.
 *
 * The destination side, record by record. Each stored record
 * (zb_addrForBind_t) names one device and, in `dstRowMask', which
 * destination rows referred to it -- the mask bindDstAddrUsedMaskGet
 * returned when the record was written. The device is looked up in the map,
 * added if it is not there yet (with no short address, because a record
 * only remembers the extended one), and the fresh index is written into
 * every row the mask names.
 *
 * The source side, once. Every source row belongs to this device -- a
 * binding's source is always local -- so there is one address to resolve,
 * the NIB's own IEEE address, added to the map with the device's real short
 * address.
 *
 * A record that will not read is skipped: one unrecoverable binding should
 * not cost the others. The status returned is the table read's, not the
 * repair's, because that is the part a caller can act on: aps_me_init
 * clears the table when it fails.
 *
 * The record count query (ITEM_FIELD_IDLE, not single) only fills the
 * three-byte itemIfno_t with the operating sector and index: the SDK's
 * nv_flashReadNew stores nothing else through the buffer in that mode and
 * ignores the length for ITEM_FIELD_IDLE, so the length passed is
 * immaterial.
 */
u8 aps_bindingTblNvInit(void)
{
	itemIfno_t info;
	zb_addrForBind_t rec;
	u16 addrmapIdx;
	u8  status;
	/* The loop counters are compared signed and never narrowed. */
	int i;
	int usedSeen;
	int j;

	status = nv_flashReadNew(1, NV_MODULE_APS, NV_ITEM_APS_BINDING_TABLE,
	                         bindTblSizeGet(), (u8 *)&aps_binding_tbl);

	info.opIndex = 0;
	info.opSect = 0;

	addrmapIdx = 0;

	if (nv_flashReadNew(0, NV_MODULE_ADDRESS_TABLE, ITEM_FIELD_IDLE,
	                   sizeof(rec), (u8 *)&info) == NV_SUCC) {
		for (i = 0; i <= info.opIndex; i++) {
			if (nv_itemReadAt(NV_MODULE_ADDRESS_TABLE,
			                 NV_ITEM_ADDRESS_FOR_BIND, &info, i,
			                 sizeof(rec), &rec)
			   == NV_ITEM_NOT_FOUND) {
				continue;
			}

			/*
			 * A binding record keeps only the IEEE address, so
			 * the device is added with NWK_ADDR_UNKNOWN (0xfffe),
			 * the address map's marker for "only the IEEE address
			 * is known", as aps_me_bind_req does.
			 */
			if (tl_idxByExtAddr(&addrmapIdx, rec.extAddr) != NV_SUCC) {
				tl_zbNwkAddrMapAdd(NWK_ADDR_UNKNOWN, rec.extAddr,
				                   &addrmapIdx);

				tl_addrMappingForBind(1, addrmapIdx);
			}

			for (j = 0; j < APS_BINDING_TABLE_SIZE; j++) {
				if ((rec.dstRowMask >> j) & 1) {
					aps_binding_tbl.table[j].dst_table.long_addr.dst_addr =
						addrmapIdx;
				}
			}
		}
	}

	if (aps_binding_tbl.bound_cnt == 0) {
		return status;
	}

	if (tl_idxByExtAddr(&addrmapIdx, g_zbInfo.nwkNib.ieeeAddr) != NV_SUCC) {
		tl_zbNwkAddrMapAdd(g_zbInfo.nwkNib.nwkAddr, g_zbInfo.nwkNib.ieeeAddr,
		                   &addrmapIdx);

		tl_addrMappingForBind(1, addrmapIdx);
	}

	for (j = 0, usedSeen = 0;
	    j < APS_BINDING_TABLE_SIZE
	    && usedSeen < aps_binding_tbl.src_n_elements;
	    j++) {
		if (aps_binding_tbl.table[j].src_table.used != 1) {
			continue;
		}

		aps_binding_tbl.table[j].src_table.src_addr_ref = addrmapIdx;

		usedSeen++;
	}

	return status;
}
/*
 * Delete every binding whose destination is one particular device, named by
 * its address-map index. Called when the device leaves the network.
 *
 * Only destinations in APS_BIND_DST_ADDR_LONG form can match. A group
 * destination holds a group id in the same halfword and never an
 * address-map reference.
 *
 * Three structures unwind for each row that matches, in order:
 *
 *   the bind-info list   Pairs naming this row are removed by shifting the
 *                        tail down over them, and `bound_cnt' comes down
 *                        with each. The scan does not advance past a
 *                        removal -- what moved into the slot has not been
 *                        looked at yet -- so the loop re-tests the same
 *                        index.
 *   the source rows      Each carries a bitmask of the destination rows it
 *                        feeds. This row's bit is cleared from every one of
 *                        them, and a source row left with no destinations
 *                        is itself freed and `src_n_elements' comes down.
 *   the destination row  Marked unused last, and `dst_n_elements' with it.
 *
 * Nothing is written to flash unless something was deleted. The save is
 * posted as a task rather than done here, with the device's address record
 * (its IEEE address and the now-empty row mask) in the binding work area:
 * this runs from the APS layer and a flash erase is far too long to hold it
 * up.
 */
void aps_delete_bind_by_dst(u16 addrMapIdx)
{
	boundTblMapList_t *pMapList = bindTblMapListGet();
	u8  dstSeen  = 0;
	u8  deleted  = 0;
	u8  i;

	for (i = 0;
	    i < APS_BINDING_TABLE_SIZE
	    && dstSeen < aps_binding_tbl.dst_n_elements;
	    i++) {
		if (aps_binding_tbl.table[i].dst_table.used != 1) {
			continue;
		}

		if (aps_binding_tbl.table[i].dst_table.dst_addr_mode == APS_BIND_DST_ADDR_LONG
		   && aps_binding_tbl.table[i].dst_table.long_addr.dst_addr == addrMapIdx) {
			/* Compared signed and never narrowed. */
			int k    = 0;
			u8  j;

			while (k < aps_binding_tbl.bound_cnt) {
				if (pMapList[k].dstTblIdx == i) {
					memcpy(&pMapList[k], &pMapList[k + 1],
					       (u32)(aps_binding_tbl.bound_cnt - k - 1)
					       * sizeof(boundTblMapList_t));

					aps_binding_tbl.bound_cnt--;

					continue;
				}

				k++;
			}

			for (j = 0; j < APS_BINDING_TABLE_SIZE; j++) {
				if (aps_binding_tbl.table[j].src_table.used != 1) {
					continue;
				}

				if (!(aps_binding_tbl.table[j].src_table.dst_tbl_idx & (1 << i))) {
					continue;
				}

				aps_binding_tbl.table[j].src_table.dst_tbl_idx &= ~(1 << i);

				if (aps_binding_tbl.table[j].src_table.dst_tbl_idx) {
					continue;
				}

				aps_binding_tbl.src_n_elements--;

				aps_binding_tbl.table[j].src_table.used = 0;
			}

			aps_binding_tbl.dst_n_elements--;

			aps_binding_tbl.table[i].dst_table.used = 0;

			deleted = 1;
		}

		dstSeen++;
	}

	if (deleted) {
		/*
		 * The work buffer is a zb_addrForBind_t record: the address goes
		 * in through the record's field, the row mask as one halfword
		 * store at its start.
		 */
		zb_addrForBind_t *pWork = (zb_addrForBind_t *)bindAddrInfoWork;

		tl_zbExtAddrByIdx(addrMapIdx, pWork->extAddr);

		*(u16 *)pWork = (u16)bindDstAddrUsedMaskGet(addrMapIdx);

		tl_zbTaskPost((void (*)(void *))aps_bindingTblSave2Flash, pWork);
	}
}

/*
 * Have the binding table saved to flash from a posted task, together with the
 * address record of a long destination: its IEEE address and the mask of
 * destination rows that now name it (bindDstAddrUsedMaskGet), written into
 * bindAddrInfoWork. The work buffer is a zb_addrForBind_t record; see
 * aps_delete_bind_by_dst.
 */
static inline __attribute__((always_inline)) void
aps_bindAddrSavePost(aps_me_bind_req_t *pReq, u16 *pDstAddrIdx)
{
	zb_addrForBind_t *pWork = (zb_addrForBind_t *)bindAddrInfoWork;

	memcpy(pWork->extAddr, pReq->dst_ext_addr, 8);

	*(u16 *)pWork = (u16)bindDstAddrUsedMaskGet(*pDstAddrIdx);

	tl_zbTaskPost((void (*)(void *))aps_bindingTblSave2Flash, pWork);
}

/*
 * Undo a binding (APSME-UNBIND.request, Zigbee spec 2.2.4.3.3). Returns
 * APS_STATUS_SUCCESS, or APS_STATUS_INVALID_BINDING when there is nothing
 * to undo.
 *
 * The mirror of aps_me_bind_req, and it finds the same two rows the same
 * way: the source by address-map reference, endpoint and cluster, the
 * destination by whatever the request's addressing mode says. Either
 * missing, or an empty bind-info list, means there was nothing to undo.
 *
 * What it then takes apart is the pairing, not the rows. A source row and a
 * destination row can each take part in several bindings, and the
 * bind-info list records which pairs exist, one boundTblMapList_t each.
 * Removing the pair means removing that entry and clearing one bit in each
 * direction:
 *
 *   the source row's `dst_tbl_idx' loses the destination row's bit
 *   the destination row's `src_table_index' loses the source row's bit
 *
 * Both of those fields are bitmasks with "index" in their names (the SDK's
 * names). A row whose mask reaches zero has no bindings left and is freed,
 * which is the only time either count changes.
 *
 * The walk keeps going after a removal rather than stopping, bounded by the
 * live `bound_cnt', and examines the same index again after a removal,
 * because the next pair has slid into it; so every copy of the pair goes.
 * A row is freed, and its count lowered, only once, by the removal that
 * empties it.
 *
 * Only a long destination writes an address record before the save. A
 * group destination has no IEEE address to record, so the save task is
 * posted with a null argument and writes the table alone.
 */
u8 aps_me_unbind_req(aps_me_bind_req_t *pReq)
{
	u16 clusterId = (u16)(pReq->cid16_l + (pReq->cid16_h << 8));
	boundTblMapList_t *pMapList = bindTblMapListGet();
	u16 srcAddrRef;
	u16 dstAddrIdx;
	u8  srcRow;
	u8  dstRow;
	int k;
	u8  status;

	if (tl_idxByExtAddr(&srcAddrRef, pReq->ext_src_addr) != 0) {
		return APS_STATUS_INVALID_BINDING;
	}

	srcRow = aps_me_find_src_ref(srcAddrRef, pReq->src_ep, clusterId);

	dstRow = aps_me_find_dst_ref(pReq);

	if (aps_binding_tbl.bound_cnt == 0 || srcRow == BIND_ROW_NONE) {
		return APS_STATUS_INVALID_BINDING;
	}

	if (dstRow == BIND_ROW_NONE) {
		return APS_STATUS_INVALID_BINDING;
	}

	if (pReq->dst_addr_mode == APS_LONG_DSTADDR_WITHEP) {
		if (tl_idxByExtAddr(&dstAddrIdx, pReq->dst_ext_addr) != 0) {
			return APS_STATUS_INVALID_BINDING;
		}
	} else if (pReq->dst_addr_mode != APS_SHORT_GROUPADDR_NOEP) {
		return APS_STATUS_INVALID_BINDING;
	}

	status = APS_STATUS_INVALID_BINDING;

	for (k = 0; k < aps_binding_tbl.bound_cnt; ) {
		if (pMapList[k].dstTblIdx == dstRow && pMapList[k].srcTblIdx == srcRow) {
			/* The pairs after this one move down by one. */
			memcpy(&pMapList[k], &pMapList[k + 1],
			       (aps_binding_tbl.bound_cnt - 1 - k) * sizeof(boundTblMapList_t));

			aps_binding_tbl.bound_cnt--;

			aps_binding_tbl.table[srcRow].src_table.dst_tbl_idx &= (u16)~(1 << dstRow);

			if (!aps_binding_tbl.table[srcRow].src_table.dst_tbl_idx
			    && aps_binding_tbl.table[srcRow].src_table.used) {
				aps_binding_tbl.src_n_elements--;

				aps_binding_tbl.table[srcRow].src_table.used = 0;
			}

			aps_binding_tbl.table[dstRow].dst_table.src_table_index &= (u16)~(1 << srcRow);

			if (!aps_binding_tbl.table[dstRow].dst_table.src_table_index
			    && aps_binding_tbl.table[dstRow].dst_table.used) {
				aps_binding_tbl.dst_n_elements--;

				aps_binding_tbl.table[dstRow].dst_table.used = 0;
			}

			status = APS_STATUS_SUCCESS;
		} else {
			k++;
		}
	}

	if (status != APS_STATUS_SUCCESS) {
		return status;
	}

	if (pReq->dst_addr_mode == APS_LONG_DSTADDR_WITHEP) {
		aps_bindAddrSavePost(pReq, &dstAddrIdx);
	} else {
		tl_zbTaskPost((void (*)(void *))aps_bindingTblSave2Flash, 0);
	}

	return status;
}
/*
 * Create a binding (APSME-BIND.request, Zigbee spec 2.2.4.3.1). Returns
 * APS_STATUS_SUCCESS, or APS_STATUS_TABLE_FULL.
 *
 * Both ends are named by IEEE address and both must exist in the address
 * map, so an address that is not there yet is added -- with 0xfffe for the
 * short address, because none is known -- and then marked with
 * tl_addrMappingForBind. That mark stops the mapping being reclaimed while
 * a binding still refers to it.
 *
 * After that the work depends on what already exists:
 *
 *   both rows found      Only the pairing may be missing. The two mask bits
 *                        are set, the pair is appended, and nothing is
 *                        initialised. If both bits are already set the
 *                        binding exists and the request succeeds without
 *                        changing anything.
 *   source row missing   A free row is found by scanning `used' and filled
 *                        in with the address reference, endpoint and
 *                        cluster.
 *   dest row missing     A free row is found the same way and filled in
 *                        from the request.
 *   neither found        Both of the above.
 *
 * The two `dst_addr_mode' fields are not the same encoding. The request
 * uses the over-the-air values, APS_SHORT_GROUPADDR_NOEP (1) and
 * APS_LONG_DSTADDR_WITHEP (3); the binding table uses its own,
 * APS_BIND_DST_ADDR_GROUP (0) and APS_BIND_DST_ADDR_LONG (1).
 *
 * The linking is the mirror of aps_me_unbind_req: the source row's
 * `dst_tbl_idx' gains the destination row's bit, the destination row's
 * `src_table_index' gains the source row's, both `used' flags are set, and
 * a (source, destination) pair is appended to the bind-info list at
 * `bound_cnt'.
 *
 * Only a newly created long destination row writes an address record
 * before the save; an existing row already has its record.
 */
u8 aps_me_bind_req(aps_me_bind_req_t *pReq)
{
	u16 clusterId = (u16)(pReq->cid16_l + (pReq->cid16_h << 8));
	u16 srcAddrRef;
	u16 dstAddrIdx;
	u8  srcRow;
	u8  dstRow;
	u8  newSrcRow = 0;
	u8  newDstRow = 0;
	u8  st;
	u8  i;

	st = tl_idxByExtAddr(&srcAddrRef, pReq->ext_src_addr);

	if (st == TL_RETURN_INVALID) {
		if (tl_zbNwkAddrMapAdd(NWK_ADDR_UNKNOWN, pReq->ext_src_addr,
		                      &srcAddrRef) != 0) {
			return APS_STATUS_TABLE_FULL;
		}

		tl_addrMappingForBind(1, srcAddrRef);
	} else if (st != 0) {
		return APS_STATUS_TABLE_FULL;
	}

	srcRow = aps_me_find_src_ref(srcAddrRef, pReq->src_ep, clusterId);
	dstRow = aps_me_find_dst_ref(pReq);

	if (dstRow != BIND_ROW_NONE && srcRow != BIND_ROW_NONE) {
		boundTblMapList_t *pMapList = bindTblMapListGet();
		aps_bind_src_tbl_t   *pSrc = &aps_binding_tbl.table[srcRow].src_table;
		aps_bind_dst_table_t *pDst = &aps_binding_tbl.table[dstRow].dst_table;

		if (((pSrc->dst_tbl_idx >> dstRow) & 1)
		   && ((pDst->src_table_index >> srcRow) & 1)) {
			/* Already bound: nothing to do, and that is success. */
			return APS_STATUS_SUCCESS;
		}

		pSrc->dst_tbl_idx     |= (u16)(1 << dstRow);
		pDst->src_table_index |= (u16)(1 << srcRow);

		pMapList[aps_binding_tbl.bound_cnt].dstTblIdx = dstRow;
		pMapList[aps_binding_tbl.bound_cnt].srcTblIdx = srcRow;

		aps_binding_tbl.bound_cnt++;

		tl_zbTaskPost((void (*)(void *))aps_bindingTblSave2Flash, 0);

		return APS_STATUS_SUCCESS;
	}

	if (srcRow == BIND_ROW_NONE) {
		if (!APS_BINDING_TABLE_SIZE) {
			return APS_STATUS_TABLE_FULL;
		}

		srcRow = BIND_ROW_NONE;

		for (i = 0; i < APS_BINDING_TABLE_SIZE; i++) {
			if (!aps_binding_tbl.table[i].src_table.used) {
				srcRow = i;

				break;
			}
		}

		if (srcRow == BIND_ROW_NONE) {
			return APS_STATUS_TABLE_FULL;
		}

		newSrcRow = 1;
	}

	if (dstRow == BIND_ROW_NONE) {
		if (!APS_BINDING_TABLE_SIZE) {
			return APS_STATUS_TABLE_FULL;
		}

		dstRow = BIND_ROW_NONE;

		for (i = 0; i < APS_BINDING_TABLE_SIZE; i++) {
			if (!aps_binding_tbl.table[i].dst_table.used) {
				dstRow = i;

				break;
			}
		}

		if (dstRow == BIND_ROW_NONE) {
			return APS_STATUS_TABLE_FULL;
		}

		newDstRow = 1;
	}

	if (srcRow >= APS_BINDING_TABLE_SIZE || dstRow >= APS_BINDING_TABLE_SIZE) {
		return APS_STATUS_TABLE_FULL;
	}

	if (pReq->dst_addr_mode == APS_LONG_DSTADDR_WITHEP) {
		st = tl_idxByExtAddr(&dstAddrIdx, pReq->dst_ext_addr);

		if (st == TL_RETURN_INVALID) {
			if (tl_zbNwkAddrMapAdd(NWK_ADDR_UNKNOWN, pReq->dst_ext_addr,
			                      &dstAddrIdx) != 0) {
				return APS_STATUS_TABLE_FULL;
			}

			tl_addrMappingForBind(1, dstAddrIdx);
		} else if (st != 0) {
			return APS_STATUS_TABLE_FULL;
		}
	} else if (pReq->dst_addr_mode != APS_SHORT_GROUPADDR_NOEP) {
		return APS_STATUS_TABLE_FULL;
	}

	if (newSrcRow) {
		aps_bind_src_tbl_t *pSrc = &aps_binding_tbl.table[srcRow].src_table;

		pSrc->src_addr_ref = srcAddrRef;
		pSrc->src_ep       = pReq->src_ep;
		pSrc->cluster_id   = clusterId;

		aps_binding_tbl.src_n_elements++;
	}

	if (newDstRow) {
		aps_bind_dst_table_t *pDst = &aps_binding_tbl.table[dstRow].dst_table;

		if (pReq->dst_addr_mode == APS_LONG_DSTADDR_WITHEP) {
			pDst->dst_addr_mode        = APS_BIND_DST_ADDR_LONG;
			pDst->long_addr.dst_addr   = dstAddrIdx;
			pDst->long_addr.dst_end    = pReq->dst_ep;
		} else {
			pDst->dst_addr_mode = APS_BIND_DST_ADDR_GROUP;
			pDst->group_addr    = pReq->dst_group_addr;
		}

		aps_binding_tbl.dst_n_elements++;
	}

	{
		boundTblMapList_t *pMapList;
		aps_bind_src_tbl_t   *pSrc = &aps_binding_tbl.table[srcRow].src_table;
		aps_bind_dst_table_t *pDst = &aps_binding_tbl.table[dstRow].dst_table;

		pSrc->dst_tbl_idx     |= (u16)(1 << dstRow);
		pDst->src_table_index |= (u16)(1 << srcRow);

		pMapList = bindTblMapListGet();

		pMapList[aps_binding_tbl.bound_cnt].dstTblIdx = dstRow;
		pMapList[aps_binding_tbl.bound_cnt].srcTblIdx = srcRow;

		pSrc->used = 1;
		pDst->used = 1;

		aps_binding_tbl.bound_cnt++;
	}

	if (newDstRow && pReq->dst_addr_mode == APS_LONG_DSTADDR_WITHEP) {
		aps_bindAddrSavePost(pReq, &dstAddrIdx);
	} else {
		tl_zbTaskPost((void (*)(void *))aps_bindingTblSave2Flash, 0);
	}

	return APS_STATUS_SUCCESS;
}

/* Return the binding table's address. */
void *aps_bindingTblGet(void)
{
	return &aps_binding_tbl;
}

/*
 * Clear the binding table. The size is asked for rather than assumed:
 * bindTblSizeGet reports what this build was configured with.
 */
void aps_bindingTabInit(void)
{
	memset(&aps_binding_tbl, 0, bindTblSizeGet());
}

/*
 * Set apsChannelMask. Only 2.4 GHz channels may be set:
 * APS_STATUS_INVALID_PARAMETER otherwise. Not linked by this firmware.
 */
u8 apsSetChnMsk(u32 chnMask)
{
	if (chnMask & ~ZB_TRANSCEIVER_ALL_CHANNELS_MASK) {
		return APS_STATUS_INVALID_PARAMETER;
	}

	aps_ib.aps_channel_mask = chnMask;

	return APS_STATUS_SUCCESS;
}

/*
 * Set an AIB attribute; only the extended PAN id (apsUseExtendedPANID) is
 * supported. Not linked by this firmware.
 */
void tl_zbApsPibSet(u8 attrId, u8 len, u8 *value)
{
	if (attrId == APS_IB_ATTR_USE_EXT_PANID) {
		memcpy(aps_ib.aps_use_ext_panid, value, len);
	}
}

/* Return how many bindings the table holds. */
u8 aps_bindingTblNum(void)
{
	return aps_binding_tbl.bound_cnt;
}

/*
 * Clear the binding table: every device a binding points at by
 * extended address has its stored address record deleted, then the table is
 * reinitialised and saved.
 */
void aps_bindingTab_clear(void)
{
	u32 tblSize = bindTblSizeGet();
	boundTblMapList_t *boundList = bindTblMapListGet();
	u8 i;

	for (i = 0; i < aps_binding_tbl.bound_cnt; i++) {
		u8 dstIdx = boundList[i].dstTblIdx;

		if (aps_binding_tbl.table[dstIdx].dst_table.used
		   && aps_binding_tbl.table[dstIdx].dst_table.dst_addr_mode == APS_BIND_DST_ADDR_LONG) {
			zb_addrForBind_t bindAddrInfo;

			memset(&bindAddrInfo, 0, sizeof(bindAddrInfo));
			tl_zbExtAddrByIdx(aps_binding_tbl.table[dstIdx].dst_table.long_addr.dst_addr,
			                  bindAddrInfo.extAddr);
			nwk_bindAddrInfoDelete(&bindAddrInfo);
		}
	}

	aps_bindingTabInit();

	nv_flashWriteNew(1, NV_MODULE_APS, NV_ITEM_APS_BINDING_TABLE, tblSize,
	                 (u8 *)&aps_binding_tbl);
}

/* Return the first unused source row, or TL_RETURN_INVALID if the table is full. */
u8 aps_me_free_src_table_find(void)
{
	u8 i;

	for (i = 0; i < APS_BINDING_TABLE_SIZE; i++) {
		if (!aps_binding_tbl.table[i].src_table.used) {
			return i;
		}
	}

	return TL_RETURN_INVALID;
}

/* Return the first unused destination row, or TL_RETURN_INVALID. */
u8 aps_me_free_dst_table_find(void)
{
	u8 i;

	for (i = 0; i < APS_BINDING_TABLE_SIZE; i++) {
		if (!aps_binding_tbl.table[i].dst_table.used) {
			return i;
		}
	}

	return TL_RETURN_INVALID;
}
