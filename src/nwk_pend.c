/*
 * nwk_pend.c -- the table of transmissions waiting on route discovery.
 *
 * When a unicast has no route, the network layer starts a route discovery
 * (Zigbee spec, "Route Discovery") and parks the frame here until it ends.
 * The table has sixteen twelve-byte slots (nwk_txDataPendEntry_t,
 * nwk_pending.h); each holds a private copy of the frame in a pool buffer
 * (nwk_txDataCache_t), the identity of the transmission, the route request id
 * of the discovery it waits for, and a lifetime. nwk_route_disc.c releases
 * the frames when the discovery succeeds (nwkDiscDataPendSend) or fails
 * (nwkDiscDataPendClear).
 *
 * Interface: nwk_pend.h.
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
#include "sdk_string.h"
#include "nwk_frame.h"
#include "nwk_pending.h"
#include "nwk_pend.h"
#include "zb_buffer_model.h"
#include "sdk_nwk.h"
#include "nwk_handles.h"

#define NWK_TXDATA_PEND_TAB_SIZE    16

/*
 * The lifetime a new entry starts with, in nwkDataPendPeriodic ticks of one
 * second: sixty seconds. Six bits hold it, so sixty is close to the top of
 * the range.
 */
#define NWK_TXDATA_PEND_EXPIRATION      60

/*
 * The pending-transmission table, sixteen 12-byte entries, and its count.
 * The table starts zero-filled; nwkTxDataPendTabInit installs the
 * unknown-address markers. Array alignment does not change the packed entry
 * stride.
 *
 * The table is defined under a second C name that carries the assembler name
 * g_txDataPendTab, so that the functions below address it through the
 * header's extern (one literal-pool word per access) rather than through a
 * section anchor. It is the same object, section and symbol.
 */
nwk_txDataPendEntry_t g_txDataPendTab_object[16] __asm__("g_txDataPendTab") __attribute__((aligned(4)));
u8 g_txDataPendTabCnt;

/*
 * This unit sees the table 4-aligned. The entry is twelve bytes, so dstAddr
 * at +6 is always two-byte aligned, and with the promise it is read with one
 * halfword load where -fpack-struct alone would force two byte loads. The
 * route discovery table in nwk_route_disc.c is treated the same way.
 */
extern nwk_txDataPendEntry_t g_txDataPendTab[] __attribute__((aligned(4)));   /* this unit sees it 4-aligned */

/* Empty all sixteen slots of the pending-transmission table. */
void nwkTxDataPendTabInit(void)
{
	u8 i;

	for (i = 0; i < NWK_TXDATA_PEND_TAB_SIZE; i++) {
		nwkTxDataPendTabEntryRst(&g_txDataPendTab[i]);
	}
}

/*
 * Return one slot to its empty state.
 *
 * The whole entry is cleared and then the two address fields are set to the
 * "unknown address" marker, the same distinction nwkRouteDiscTabEntryRst and
 * nwkRoutingTabEntryClear make: zero is the coordinator, so an all-zero entry
 * would claim a frame parked for a real device.
 */
void nwkTxDataPendTabEntryRst(nwk_txDataPendEntry_t *pEntry)
{
	memset(pEntry, 0, sizeof(nwk_txDataPendEntry_t));

	pEntry->dstAddr = NWK_ADDR_UNKNOWN;
	pEntry->srcAddr = NWK_ADDR_UNKNOWN;
}

/*
 * Find the parked frame whose route discovery is running for this destination,
 * the discovery being identified by its route request id. Returns the entry,
 * or null.
 *
 * Two entries can be waiting on the same destination -- one whose discovery is
 * under way and one only just parked -- so matching on the address alone would
 * hand back either. Bit 6 is what separates them, and it is tested together
 * with the in-use bit in a single masked comparison rather than as two
 * conditions.
 */
nwk_txDataPendEntry_t *nwkTxDataPendTabEntryRtDiscFind(u16 dstAddr,
                                                       u8 routeReqId)
{
	u32 i;

	for (i = 0; i < NWK_TXDATA_PEND_TAB_SIZE; i++) {
		if (g_txDataPendTab[i].dstAddr == dstAddr &&
		   g_txDataPendTab[i].routeReqId == routeReqId &&
		   (g_txDataPendTab[i].flags & ~0x3f) == 0xc0) {
			return &g_txDataPendTab[i];
		}
	}

	return 0;
}

/*
 * Give up on a parked frame and free the slot.
 *
 * The buffer pointer is taken before the reset and freed after, because the
 * reset zeroes it -- reading it afterwards would free nothing and leak the
 * buffer for the lifetime of the device. The same order, and the same reason,
 * as nwkBrcTransTabEntryRst in nwk_brc.c.
 *
 * A slot that is not in use is left alone rather than reset again. That is not
 * only an optimisation: the count below is decremented once per release, and
 * clearing an already-free slot would take it negative.
 */
void nwkTxDataPendTabEntryClear(nwk_txDataPendEntry_t *pEntry)
{
	void *pBuf;

	if (!pEntry || !pEntry->bf.used) {
		return;
	}

	pBuf = pEntry->srcBuf;

	nwkTxDataPendTabEntryRst(pEntry);

	if (pBuf) {
		zb_buf_free(pBuf);
	}

	g_txDataPendTabCnt--;
}

/*
 * Find the pending entry a data confirm belongs to. Returns it, or null.
 *
 * Four fields have to match, and between them they are the identity of one
 * transmission: who it was from, who it was for, the handle the MAC was given
 * and the network sequence number. Neither address alone is enough -- a node
 * can have several frames in flight to the same neighbour -- and the handle
 * alone is not either, because handles are reused as soon as a confirm frees
 * them.
 *
 * The `used' bit is tested after the four comparisons. A free slot holds
 * whatever the last transmission left in it, so a stale slot can match every
 * field, and only the bit rules it out.
 */
nwk_txDataPendEntry_t *nwkTxDataPendTabEntryFind(u16 srcAddr, u16 dstAddr,
                                                 u8 handle, u8 seqNum)
{
	u8 i;

	for (i = 0; i < NWK_TXDATA_PEND_TAB_SIZE; i++) {
		nwk_txDataPendEntry_t *pEntry = &g_txDataPendTab[i];

		if (pEntry->srcAddr == srcAddr
		   && pEntry->dstAddr == dstAddr
		   && pEntry->handle == handle
		   && pEntry->seqNum == seqNum
		   && pEntry->bf.used) {
			return pEntry;
		}
	}

	return 0;
}

/*
 * Take a free slot and record a transmission in it. Returns the entry, or
 * null when all sixteen slots are in use.
 *
 * The first free slot wins and the search stops there; the table is not
 * ordered and an entry's position means nothing, so there is no better one to
 * look for.
 *
 * `routeReqId` is deliberately not written. It belongs to a route discovery
 * that has not happened yet -- nwk_fwdPacket fills it in, with the
 * needRouteDisc bit, when one is started -- and writing a placeholder here
 * would make an entry look as though it were waiting on a discovery it never
 * asked for.
 *
 * The three flag fields are written separately: the discovery bit cleared,
 * the lifetime set, then the in-use bit set.
 */
nwk_txDataPendEntry_t *nwkTxDataPendTabEntryCreate(void *srcBuf, u16 srcAddr,
                                                   u16 dstAddr, u8 handle,
                                                   u8 seqNum)
{
	u8 i;

	for (i = 0; i < NWK_TXDATA_PEND_TAB_SIZE; i++) {
		nwk_txDataPendEntry_t *pEntry = &g_txDataPendTab[i];

		if (!pEntry->bf.used) {
			pEntry->srcBuf  = srcBuf;
			pEntry->srcAddr = srcAddr;
			pEntry->dstAddr = dstAddr;
			pEntry->handle  = handle;
			pEntry->seqNum  = seqNum;

			pEntry->bf.needRouteDisc  = 0;
			pEntry->bf.expirationTime = NWK_TXDATA_PEND_EXPIRATION;
			pEntry->bf.used           = 1;

			g_txDataPendTabCnt++;

			return pEntry;
		}
	}

	return 0;
}


/*
 * Duplicate a cached frame (nwk_txDataCache_t, nwk_pending.h), buffer and
 * all, so the copy can outlive the slot it came from. Returns the new buffer,
 * or null when pCache is null or no buffer is free.
 *
 * 195 bytes are copied: the payload, the identifier and the handle, but not the
 * flags byte at +195, because that byte is the allocator's description of the
 * new buffer and copying it would hand the copy the original place in the pool.
 * The copy handle is then stamped, which is what marks it as cached rather than
 * as a request waiting for a confirmation.
 *
 * The two pointers that point into the buffer have to be rebased, and the
 * arithmetic is neater than it looks. A buffer is 208 bytes, so nothing inside
 * one can be further than 208 from its start, so the offset of a pointer within
 * its slot is exactly the difference of the two low bytes. Subtract the low byte
 * of the old slot address and add the new slot address, and no other part of
 * either address is needed.
 *
 * The second of the two, the source-route relay list at +28 of the header, is
 * only rebased when the frame carries a source route. Without one that field is
 * not a pointer into this buffer at all and rebasing it would corrupt whatever
 * it is.
 *
 * A null slot and a failed allocation both leave through the same return, and
 * both return null -- the first because the argument already was.
 */
void *nwkTxDataCachePacketCopy(void *pCache)
{
	nwk_hdr_t *pSrcHdr;
	nwk_hdr_t *pDstHdr;
	u8 *pNew;
	u8 *pOld;
	u8 *pRelay;
	nwk_hdr_t nwkHdr;
	u8  base;

	if (!pCache) {
		return pCache;
	}

	pNew = zb_buf_allocate();

	if (!pNew) {
		return pNew;
	}

	memcpy(pNew, pCache, ZB_BUF_COPY_LEN);

	pNew[193] = NWK_INTERNAL_NSDU_HANDLE;   /* the copy is the stack's own */

	memcpy(&pOld, (u8 *)pCache + 1, 4);

	base = (u8)(u32)pCache;

	/*
	 * The rebased payload pointer into the copy's unaligned pData (+1),
	 * stored a byte at a time off a pointer to the field.
	 */
	{
		u32 v = (u8)((u32)pOld - base);
		u8 *p = pNew + 1;

		v += (u32)pNew;
		p[0] = (u8)v;
		p[1] = (u8)(v >> 8);
		p[2] = (u8)(v >> 16);
		p[3] = (u8)(v >> 24);
	}

	/* The headers at +5 (nwk_txDataCache_t.nwkHdr). */
	pSrcHdr = (nwk_hdr_t *)((u8 *)pCache + 5);

	memcpy(&nwkHdr, pSrcHdr, sizeof(nwk_hdr_t));

	/* Only a pointer into the buffer when the frame carries a source route. */
	pRelay = pSrcHdr->srcRouteSubframe.relayList;

	if (nwkHdr.frameControl.srcRoute) {
		pDstHdr = (nwk_hdr_t *)(pNew + 5);

		memcpy(pDstHdr, &nwkHdr, sizeof(nwk_hdr_t));

		pDstHdr->srcRouteSubframe.relayList = pNew + (u8)((u32)pRelay - base);
	}

	return pNew;
}

/*
 * Park a frame that cannot go out yet, and remember it. Returns the entry
 * (an existing one if the frame is already parked), or null if the frame
 * could not be copied or no slot is free.
 *
 * An entry is looked for before one is made, and the lookup is not an
 * optimisation. The same frame can reach this point more than once -- a route
 * discovery that is already running will have parked it -- and a second entry
 * for it would mean two copies of one frame going out when the route arrives.
 *
 * The caller's cache slot is filled in and then *copied*, because the slot
 * belongs to the caller's stack frame and the entry has to outlive it. If the
 * copy fails there is nothing to park and nothing to undo; if the entry cannot
 * be made afterwards the copy is freed, which is the only path here that owns a
 * buffer long enough to have to release it.
 *
 * All four outcomes leave through one return, and three of them return the same
 * variable holding whatever the lookup found -- null in every failing case,
 * because the lookup is what set it.
 */
nwk_txDataPendEntry_t *nwkTxDataPendTabEntryAdd(void *pCache,
                                                nwk_hdr_t *pNwkHdr,
                                                u8 *pData, u8 dataLen,
                                                u8 handle)
{
	nwk_txDataCache_t     *pSlot = pCache;
	nwk_txDataPendEntry_t *pEntry;
	void                  *pPkt;

	pEntry = nwkTxDataPendTabEntryFind(pNwkHdr->srcAddr, pNwkHdr->dstAddr,
	                                   handle, pNwkHdr->seqNum);

	if (!pEntry) {
		/*
		 * The slot's dataLen, then pData byte by byte: the pointer is
		 * unaligned at +1.
		 */
		u8 *p = pCache;

		*p++ = dataLen;
		p[0] = (u32)pData;
		p[1] = (u32)pData >> 8;
		p[2] = (u32)pData >> 16;
		p[3] = (u32)pData >> 24;

		memcpy(&pSlot->nwkHdr, pNwkHdr, sizeof(nwk_hdr_t));

		pPkt = nwkTxDataCachePacketCopy(pSlot);

		if (pPkt) {
			pEntry = nwkTxDataPendTabEntryCreate(pPkt, pNwkHdr->srcAddr,
			                                     pNwkHdr->dstAddr, handle,
			                                     pNwkHdr->seqNum);

			if (!pEntry) {
				zb_buf_free(pPkt);
			}
		}
	}

	return pEntry;
}


/*
 * Age the pending-transmission table, once a second (second_clock.c's
 * list): a used entry counts its expiration time down and is dropped, buffer
 * and all, once it reaches zero, so a frame is held at most sixty seconds.
 * That is a backstop well beyond everything that normally releases an entry
 * -- the MAC data confirm, the end of a route discovery
 * (nwkDiscDataPendSend, nwkDiscDataPendClear) and the end of a broadcast --
 * for a frame none of them ever comes for. Returns at once when the table is
 * empty.
 */
void nwkDataPendPeriodic(void)
{
	u32 i;
	nwk_txDataPendEntry_t *entry;

	if (!g_txDataPendTabCnt) {
		return;
	}

	for (i = 0; i < NWK_TXDATA_PEND_TAB_SIZE; i++) {
		entry = &g_txDataPendTab[i];
		if (entry->bf.used) {
			if (entry->bf.expirationTime) {
				entry->bf.expirationTime--;
			}
			if (!entry->bf.expirationTime) {
				nwkTxDataPendTabEntryClear(entry);
			}
		}
	}
}
