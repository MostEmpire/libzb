/*
 * nwk_brc.c -- broadcast transactions.
 *
 * A Zigbee broadcast is flooded: every router that hears it rebroadcasts it
 * once, after a short random delay. Two things keep that from running away
 * (Zigbee specification 3.6.5, broadcast communication):
 *
 *   - the broadcast transaction table (BTT): a record per broadcast, keyed by
 *     its originator and NWK sequence number, so that a copy arriving again
 *     over another path is recognised and not relayed twice. Records expire
 *     after the NIB's broadcast delivery time;
 *   - passive acknowledgement: a router takes a neighbour's own rebroadcast
 *     as proof that it received the frame, records who it has heard, and
 *     retransmits (up to the NIB's maxBroadcastRetries) until every
 *     neighbouring router has been heard or the retries run out.
 *
 * A router also relays a broadcast to its sleeping end-device children one
 * at a time, since they were not listening when it went out. Interface:
 * nwk_brc.h; the record is nwk_broadcast.h's.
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

/*
 * This unit keeps its own declaration of tl_zbNeighborTabSearchForChildEndDev
 * (below), which differs from nwk_neighbor.h's; defining this makes
 * nwk_neighbor.h skip that one prototype. It is defined before any include,
 * since sdk_zb_config.h includes nwk_neighbor.h too.
 */
#define NWK_NEIGHBOR_CHILD_SEARCH_OWN_DECL
#include "fw.h"
#include "sdk_zb_common.h"
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_drv_hw.h"
#include "sdk_ev_buffer.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "sdk_zb_config.h"
#include "nwk_frame.h"
#include "nwk_pending.h"
#include "nwk_broadcast.h"
#include "zb_info.h"
#include "nwk_addr_map.h"
#include "nwk_brc.h"
#include "nwk_data.h"
#include "nwk_forward.h"
#include "nwk_neighbor.h"
#include "nwk_pend.h"
#include "zb_buffer_model.h"
#include "sdk_nwk.h"

/* sizeof(nwk_brcTransEntry_t). */
#define NWK_BRC_TRANS_ENTRY_SIZE    20

/* The NIB holds its broadcast times in microseconds; timers take ms. */
#define NWK_BRC_US_PER_MS           1000

/*
 * nwkcMaxBroadcastJitter: a rebroadcast is delayed by (rand & 63) + 1, so 1
 * to 64 ms.
 */
#define NWK_BRC_JITTER_MASK         63

/* The SDK's zb_ret_t value for "the event scheduler has no timer left". */
#define RET_NO_RESOURCES            20

/* The number of broadcast transaction records in use, zero at boot. */
u8 g_brcTransTabCnt;

/*
 * Clear the broadcast transaction table.
 *
 * Entries are reached through brcTransRecordEntryGet rather than by
 * arithmetic, so nothing here needs to know the entry size; the table size
 * is the configuration's NWK_BRC_TRANSTBL_SIZE.
 */
void nwkBrcTransTabInit(void)
{
	u8 i;

	for (i = 0; i < NWK_BRC_TRANSTBL_SIZE; i++) {
		nwkBrcTransTabEntryRst(brcTransRecordEntryGet(i));
	}
}

/*
 * Send one queued broadcast message: the nwk_txDataCache_t in buffer `arg'
 * (a length, a payload pointer and a whole 32-byte network header, the
 * cached-frame layout nwk_pend.c builds and copies). The argument is untyped
 * because this is a task callback.
 *
 * The header and the payload pointer are copied onto the stack before the
 * forward: the message structure lives inside the buffer that is about to be
 * forwarded, and nwk_fwdPacket rewrites that buffer. Reading the header out
 * of it afterwards would read whatever the frame builder had put there. The
 * payload pointer is copied as four raw bytes, into a byte array, so that the
 * copy is a real copy taken before the buffer is rewritten.
 */
void nwkMsgSendCb(void *arg)
{
	nwk_txDataCache_t *pMsg = arg;
	nwk_hdr_t nwkHdr;
	u8  pPayload[4];
	u8  len = pMsg->dataLen;

	memcpy(pPayload, &pMsg->pData, sizeof(pPayload));
	memcpy(&nwkHdr, &pMsg->nwkHdr, sizeof(nwkHdr));

	nwk_fwdPacket(pMsg, &nwkHdr, *(u8 **)pPayload, len);
}

/*
 * Return one broadcast transaction record to its empty state.
 *
 * The record's passive-acknowledgement list (an ev_buffer holding the short
 * address of each neighbour heard relaying, one halfword each) is freed
 * before the clear: clearing first would lose the pointer and leak the buffer
 * for the lifetime of the device. A record with no list is the normal case
 * and is handled by the test rather than by always freeing.
 *
 * The source address is then set to 0xfffe, the ZigBee "unknown" short address,
 * rather than left at the zero the clear wrote -- zero is the coordinator, and
 * a slot claiming a broadcast from the coordinator is worse than one claiming
 * nothing.
 */
void nwkBrcTransTabEntryRst(void *pEntry)
{
	nwk_brcTransEntry_t *e = pEntry;

	if (e->passiveAckAddr) {
		ev_buf_free((u8 *)e->passiveAckAddr);
	}

	memset(e, 0, NWK_BRC_TRANS_ENTRY_SIZE);

	e->srcAddr = NWK_ADDR_UNKNOWN;
}

/*
 * Retire a broadcast transaction, but only once nothing is still attached to
 * it.
 *
 * The record must be in use, and its pending transmission (`entry') must be
 * gone: while it is set the broadcast is still being retried and waiting on
 * passive acknowledgements, and clearing the record would forget a broadcast
 * that neighbours have not yet relayed.
 *
 * The count is decremented here rather than in the reset, because the reset is
 * also used at start of day when there is no count to adjust.
 */
void nwkBrcTransTabEntryClear(void *pEntry)
{
	nwk_brcTransEntry_t *e = pEntry;

	if (!e || !e->used) {
		return;
	}

	if (e->entry == 0) {
		nwkBrcTransTabEntryRst(e);

		g_brcTransTabCnt--;
	}
}

/*
 * Is this node one of the devices a broadcast to `dstAddr' is addressed to?
 *
 * The three broadcast addresses are not interchangeable and each is answered
 * from a different place:
 *
 *   0xffff  all devices                 -- always yes, no state to consult
 *   0xfffd  all devices with the         -- the MAC PIB's rxOnWhenIdle, because
 *           receiver on when idle          this is a property of the radio
 *   0xfffc  all routers and the          -- the NIB's capability information,
 *           coordinator                    the device-type bit
 *
 * Anything else is not a broadcast this node answers to, including 0xfffe --
 * which is the "unknown address" marker, not a group, and must not match.
 *
 * The two state reads come from different structures on purpose. Whether the
 * receiver stays on is a radio setting the MAC owns; whether this node is a
 * router is what it told the network when it joined. They can disagree during
 * a rejoin, and 0xfffd and 0xfffc are meant to follow the one each names.
 */
u8 nwkBrcCheckDevMatch(u16 dstAddr)
{
	switch (dstAddr) {
	case NWK_BROADCAST_RX_ON_WHEN_IDLE:
		return (g_zbInfo.macPib.rxOnWhenIdle != 0);

	case NWK_BROADCAST_ALL_DEVICES:
		return 1;

	case NWK_BROADCAST_ROUTER_COORDINATOR:
		return g_zbInfo.nwkNib.capabilityInfo.devType;

	default:
		return 0;
	}
}

/*
 * Have we seen this broadcast before? Returns its transaction record, or
 * null.
 *
 * A broadcast is identified by who started it and the sequence number they put
 * on it -- not by its contents, which is the point: the same frame arrives
 * several times over different paths, and every copy carries the same pair. The
 * first copy creates the entry, and every later one finds it here and is
 * dropped rather than rebroadcast again.
 *
 * The entries are reached through brcTransRecordEntryGet rather than by
 * indexing an array, because the table lives wherever the build's configuration
 * put it and its stride is not this file's business.
 *
 * `used' is tested as well because a retired entry keeps its address and sequence number, so the pair
 * alone would match a broadcast that has already been forgotten.
 */
nwk_brcTransEntry_t *nwkBrcTransEntryFind(u16 srcAddr, u8 seqNum)
{
	u8 i;

	for (i = 0; i < NWK_BRC_TRANSTBL_SIZE; i++) {
		nwk_brcTransEntry_t *pEntry = brcTransRecordEntryGet(i);

		if (pEntry->srcAddr == srcAddr &&
		   pEntry->seqNum == seqNum &&
		   pEntry->used) {
			return pEntry;
		}
	}

	return 0;
}

/*
 * The next child end device in the neighbour table after `pEntry', or the
 * first when it is null. The argument is a cursor, not an index.
 */
void *tl_zbNeighborTabSearchForChildEndDev(void *pEntry);

/*
 * Start relaying broadcast transaction `arg' to the sleeping children.
 *
 * A router holds a broadcast for its end devices because they are not listening
 * when it arrives -- they collect it on their next poll. This arms the timer
 * that does the relaying, and only if there is at least one child end device to
 * relay to: with none, the search returns nothing and the whole mechanism is
 * skipped rather than run against an empty table.
 *
 * The interval is the passive acknowledgement timeout divided by the neighbour
 * table size, then converted to milliseconds. Dividing by the table size is
 * what spreads the retransmissions out: the whole set of children has to be
 * served inside the window in which the broadcast is still being acknowledged,
 * so each one gets an equal share of it rather than all of them being served at
 * once.
 */
void nwkBrcMsgAllEndDevStart(void *arg)
{
	if (tl_zbNeighborTabSearchForChildEndDev(0) == 0) {
		return;
	}

	ev_timer_taskPost(nwkBrcMsgAllDevicesCb, arg,
	                  g_zbInfo.nwkNib.passiveAckTimeout
	                  / TL_ZB_NEIGHBOR_TABLE_SIZE / NWK_BRC_US_PER_MS);
}

/*
 * Age the broadcast transaction table, once a second.
 *
 * A broadcast has to be remembered for as long as it might still be relayed
 * back, so every record carries a countdown and is cleared when it runs out.
 * Forgetting one too early lets the same broadcast be accepted twice.
 *
 * Two guards before the walk, and they are different questions: is any record
 * live at all, and does the table have any entries to walk. The first is the
 * common case -- most seconds have nothing to age -- and skipping the whole
 * scan for it is why this can run every second cheaply.
 *
 * A record whose countdown is already zero is cleared rather than
 * decremented, which is what makes the ageing safe against a record that was
 * created with no time left: it goes on the first pass instead of wrapping to
 * 255 and lingering for four minutes.
 */
void nwkBrcPeriodic(void)
{
	u8 i;

	if (!g_brcTransTabCnt) {
		return;
	}

	if (!NWK_BRC_TRANSTBL_SIZE) {
		return;
	}

	for (i = 0; i < NWK_BRC_TRANSTBL_SIZE; i++) {
		nwk_brcTransEntry_t *pEntry = brcTransRecordEntryGet(i);

		if (!pEntry->used) {
			continue;
		}
		if (pEntry->expirationTime) {
			pEntry->expirationTime--;
		}
		if (!pEntry->expirationTime) {
			nwkBrcTransTabEntryClear(pEntry);
		}
	}
}

/*
 * Arm the passive-acknowledgement timer for a broadcast still in flight.
 *
 * A broadcast is not acknowledged; it is overheard. A router knows its
 * neighbours received one because they rebroadcast it, and this timer is how
 * long it waits to hear that before retrying. The NIB holds the interval in
 * microseconds and the event scheduler takes milliseconds, which is the only
 * reason a division appears in a function that otherwise just starts a timer.
 *
 * Three things stop it arming, and the third is the one that matters: a slot
 * whose timer is already running must not have a second one posted against it.
 * The entry keeps the handle precisely so this can be asked, and the answer is
 * stored straight back into it.
 */
void nwkBrcMsgPassiveAckTimeoutStart(nwk_brcTransEntry_t *pEntry)
{
	if (!pEntry || !pEntry->used || pEntry->retryTimer) {
		return;
	}

	pEntry->retryTimer =
		ev_timer_taskPost(nwkBrcMsgPassiveAckTimeoutCb, pEntry,
		                  g_zbInfo.nwkNib.passiveAckTimeout / NWK_BRC_US_PER_MS);
}

/*
 * Record that a neighbour was heard rebroadcasting this message.
 *
 * That is what a passive acknowledgement is: nobody acknowledges a broadcast,
 * so a router takes a neighbour's own rebroadcast as proof it arrived. The
 * sender's address goes into the entry's list, and when the list covers every
 * neighbour that could have relayed, the broadcast is done.
 *
 * A sleeping end device is excluded, and it has to be. It never rebroadcasts,
 * so waiting for it would mean the list never completes and every broadcast
 * ran to its full retry count. Its parent is responsible for it instead.
 *
 * Duplicates are dropped rather than counted. Hearing the same neighbour relay
 * twice says nothing new, and counting it twice would complete the list early
 * and drop the retry that a genuinely silent neighbour still needs.
 */
void nwkBrcMsgAddSender(nwk_brcTransEntry_t *pEntry, u16 srcAddr)
{
	tl_zb_normal_neighbor_entry_t *pNbr;
	u16 *pPassiveAck;
	u8  num;
	u8  i;

	pNbr = nwk_neTblGetByShortAddr(srcAddr);

	if (!pNbr) {
		return;
	}

	if (!pNbr->rxOnWhileIdle
	   && pNbr->deviceType == NWK_DEVICE_TYPE_ED) {
		return;
	}

	pPassiveAck = pEntry->passiveAckAddr;

	if (!pPassiveAck) {
		return;
	}

	num = pEntry->activeNum;

	for (i = 0; i < num; i++) {
		if (pPassiveAck[i] == srcAddr) {
			return;
		}
	}

	if (num >= TL_ZB_NEIGHBOR_TABLE_SIZE) {
		return;
	}

	pPassiveAck[num] = srcAddr;

	pEntry->activeNum = num + 1;
}

/*
 * Park a broadcast (the frame in buffer `arg': header `pNwkHdr', payload
 * `pPayload' of `len' bytes) to be sent again after a random delay. Returns
 * RET_OK, RET_NO_RESOURCES when no timer is free, or
 * NWK_STATUS_FRAME_NOT_BUFFERED when no buffer is.
 *
 * Every router that hears a broadcast rebroadcasts it, so without a delay they
 * would all transmit at once and collide -- which is exactly the case where the
 * broadcast most needs to get through. The jitter is 1 to 64 ms, drawn fresh
 * each time.
 *
 * It parks a copy, not the buffer. The caller's buffer is about to be
 * reused; by the time this fires it would hold something else. So the whole
 * thing is copied and the copy is what the timer owns -- and the payload
 * pointer is rebased into the copy, because the caller's pointer points into
 * the caller's buffer and would be dangling. The offset is what survives, not
 * the address.
 *
 * The message is written over the first thirty-seven bytes of the copy, which
 * is free space: tl_bufInitalloc lays payloads out from the far end, so nothing
 * a broadcast carries reaches that far forward.
 *
 * Refusing early when the scheduler is out of timers matters: allocating a
 * buffer first and discovering afterwards that it cannot be scheduled would
 * leak it, since there is no path here that frees a copy it has already made.
 *
 * The jitter is drawn as the SDK's zb_random(), (u16)drv_u32Rand().
 */
u8 nwkBrcTimerStart(void *arg, nwk_hdr_t *pNwkHdr, u8 *pPayload, u8 len)
{
	u8 *pBuf = arg;
	u8 *pCopy;
	nwk_txDataCache_t *pMsg;
	u8 offset;

	if (!ev_timer_enough()) {
		return RET_NO_RESOURCES;
	}

	pCopy = zb_buf_allocate();

	if (!pCopy) {
		return NWK_STATUS_FRAME_NOT_BUFFERED;
	}

	memcpy(pCopy, pBuf, ZB_BUF_COPY_LEN);

	offset = pPayload - pBuf;

	pMsg = (nwk_txDataCache_t *)pCopy;

	{   /* the payload pointer, stored byte-wise: the field is unaligned */
		u32 data = (u32)(pCopy + offset);
		u8 *pField = (u8 *)&pMsg->pData;

		pMsg->dataLen = len;
		pField[0] = data;
		pField[1] = data >> 8;
		pField[2] = data >> 16;
		pField[3] = data >> 24;
	}

	memcpy(&pMsg->nwkHdr, pNwkHdr, sizeof(nwk_hdr_t));

	ev_timer_taskPost(nwkMsgSendCbDelay, pCopy,
	                  ((u16)drv_u32Rand() & NWK_BRC_JITTER_MASK) + 1);

	return RET_OK;
}

/*
 * Has every neighbour that was supposed to relay this broadcast done so?
 * Returns 1 if so, 0 if somebody still owes a relay.
 *
 * The answer decides whether the retry timer can stop. It is asked of the
 * neighbour table rather than of a count, because the set of neighbours that
 * owe a relay depends on the destination:
 *
 *   0xffff  every device -- but an end device never rebroadcasts, so it is
 *           excluded even though it is a legitimate recipient
 *   0xfffc  routers and the coordinator
 *   0xfffd  devices with the receiver on, which for relaying purposes is the
 *           same set as 0xfffc
 *
 * Anything else is not a broadcast this tracks and the neighbour is skipped.
 *
 * An empty neighbour table means there is nobody who owes anything, so the
 * answer is yes -- the broadcast is finished, not stuck.
 *
 * A missing acknowledgement list, or an empty one, answers no rather than
 * yes. That is the safe direction: with nothing recorded there is no evidence
 * anyone relayed, and retrying a broadcast that did get through is harmless
 * where stopping one that did not is not.
 *
 * A neighbour found in the list moves straight on to the next neighbour; one
 * not found answers no at once.
 */
u8 nwkBrcAllRelayed(nwk_brcTransEntry_t *pEntry)
{
	tl_zb_normal_neighbor_entry_t *pNbr;
	nwk_txDataPendEntry_t *pTx;
	u16 *pPassiveAck;
	u16 shortAddr;
	u8  num;
	u8  activeNum;
	u8  i;
	u8  j;

	num = tl_zbNeighborTableNumGet();

	if (unlikely(!num)) {
		return 1;
	}

	for (i = 0; i < num; i++) {
		pNbr = tl_zbNeighborEntryGetFromIdx(i);

		pTx = pEntry->entry;

		if (pTx->dstAddr == NWK_BROADCAST_ALL_DEVICES) {
			if (pNbr->deviceType == NWK_DEVICE_TYPE_ED) {
				continue;
			}
		} else {
			if (pTx->dstAddr != NWK_BROADCAST_ROUTER_COORDINATOR
			   && pTx->dstAddr != NWK_BROADCAST_RX_ON_WHEN_IDLE) {
				continue;
			}

			if (pNbr->deviceType != NWK_DEVICE_TYPE_ROUTER
			   && pNbr->deviceType != NWK_DEVICE_TYPE_COORDINATOR) {
				continue;
			}
		}

		shortAddr = tl_zbshortAddrByIdx(pNbr->addrmapIdx);

		pPassiveAck = pEntry->passiveAckAddr;

		if (!pPassiveAck) {
			return 0;
		}

		activeNum = pEntry->activeNum;

		if (!activeNum) {
			return 0;
		}

		for (j = 0; j < activeNum; j++) {
			u16 ack = pPassiveAck[j];

			if (shortAddr == ack) {
				goto RELAYED;
			}
		}

		return 0;

RELAYED:
		;
	}

	return 1;
}

/*
 * The passive-acknowledgement window closed. Retry the broadcast, or give up.
 *
 * Every expiry counts as one retry whatever happens next, which is why the
 * counter is incremented before anything is decided -- a broadcast that ran out
 * of retries and one that succeeded on its last are the same number of
 * transmissions, and the counter has to say so.
 *
 * Three conditions must all hold to retry: retries left, somebody still owing a
 * relay, and the parked transmission still being there. The last two can change
 * underneath this between one expiry and the next -- a neighbour may have
 * relayed since, and the pending-transmission slot may have been reclaimed --
 * so both are re-read here rather than trusted from when the timer was armed.
 *
 * The retry sends a copy. The parked buffer belongs to the pending-transmission
 * table and will be freed when that entry is cleared; handing it to the send
 * path would give the same buffer two owners. If the copy cannot be made the
 * timer is left armed and 0 is returned, so the next expiry tries again --
 * a full buffer pool is temporary and is not a reason to abandon a broadcast.
 *
 * Giving up releases both things this entry owns: the acknowledgement list and
 * the pending-transmission slot. The slot is cleared through its own function
 * rather than by zeroing the pointer, because the buffer it holds has to be
 * freed by whoever understands that table.
 *
 * Returning -1 stops the timer. The retry path returns -1 too and clears the
 * handle: the send it just posted will arm a fresh one, and leaving this one
 * running would have two timers against one entry.
 */
s32 nwkBrcMsgPassiveAckTimeoutCb(void *arg)
{
	nwk_brcTransEntry_t *pEntry = arg;
	nwk_txDataPendEntry_t *pTx;
	void *pCopy;

	if (!pEntry->used || !pEntry->entry) {
		goto STOP;
	}

	pEntry->retries++;

	if (pEntry->retries < g_zbInfo.nwkNib.maxBroadcastRetries
	   && !nwkBrcAllRelayed(pEntry)) {
		pTx = pEntry->entry;

		if (pTx->bf.used && pTx->srcBuf) {
			pCopy = nwkTxDataCachePacketCopy(pTx->srcBuf);

			if (!pCopy) {
				return 0;
			}

			tl_zbTaskPost(nwkMsgSendCb, pCopy);

			pEntry->retryTimer = 0;

			return -1;
		}
	}

	if (pEntry->passiveAckAddr) {
		ev_buf_free((u8 *)pEntry->passiveAckAddr);

		pEntry->passiveAckAddr = 0;
	}

	nwkTxDataPendTabEntryClear(pEntry->entry);

	pEntry->entry = 0;

STOP:
	pEntry->retryTimer = 0;

	return -1;
}

/*
 * Timer callback: relay held broadcast `arg' to the next sleeping child.
 *
 * A router keeps a broadcast for its end devices because they were not awake to
 * hear it. This fires once per tick and serves one child, advancing the
 * cursor; the interval was chosen by nwkBrcMsgAllEndDevStart so that the whole
 * set is served inside the passive-acknowledgement window.
 *
 * The cursor, pNebEntry, is a function-scope static, so the position in the
 * neighbour table survives between ticks. It is not per-entry: two broadcasts
 * in flight share the cursor and interleave their children rather than each
 * restarting the walk. Its section name is fixed because the firmware's
 * linker script places the variable by that name.
 *
 * Only sleeping children are served. A child that keeps its receiver on heard
 * the broadcast when it was sent and does not need it again -- sending it twice
 * would be a duplicate the application has to filter.
 *
 * The originator is skipped too. A broadcast arriving back where it started is
 * not useful, and this device may itself be relaying on behalf of the child
 * that raised it.
 *
 * Each relay sends a copy: the parked buffer belongs to the
 * pending-transmission table, and this function is called once per child, so
 * handing the original out would give it away on the first tick.
 *
 * The payload pointer is copied as four raw bytes, the same way nwkMsgSendCb
 * does it and for the same reason -- nwk_tx rewrites the buffer, so the value
 * has to be taken to the stack before the call.
 *
 * Returning -1 stops the timer, which is what "no more children" and "nothing
 * to relay" both mean. Returning 0 keeps it armed for the next child.
 */
s32 nwkBrcMsgAllDevicesCb(void *arg)
{
	static tl_zb_normal_neighbor_entry_t *pNebEntry
		__attribute__((section(".bss.pNebEntry.8749")));

	nwk_brcTransEntry_t *pEntry = arg;
	nwk_txDataPendEntry_t *pTx;
	nwk_txDataCache_t *pMsg;
	nwk_hdr_t nwkHdr;
	u8  pPayload[4];
	u8  len;
	s32 ret;

	if (!pEntry) {
		return -1;
	}

	if (!pEntry->entry) {
		return -1;
	}

	pNebEntry = tl_zbNeighborTabSearchForChildEndDev(pNebEntry);

	if (!pNebEntry) {
		return -1;
	}

	ret = 0;

	if (tl_zbshortAddrByIdx(pNebEntry->addrmapIdx) == pEntry->srcAddr) {
		return ret;
	}

	if (pNebEntry->rxOnWhileIdle) {
		return ret;
	}

	pTx = pEntry->entry;

	pMsg = nwkTxDataCachePacketCopy(pTx->srcBuf);

	if (!pMsg) {
		return ret;
	}

	len = pMsg->dataLen;

	memcpy(pPayload, &pMsg->pData, sizeof(pPayload));
	memcpy(&nwkHdr, &pMsg->nwkHdr, sizeof(nwkHdr));

	nwk_tx(pMsg, &nwkHdr, tl_zbshortAddrByIdx(pNebEntry->addrmapIdx),
	       !pNebEntry->rxOnWhileIdle, *(u8 **)pPayload, len);

	return ret;
}

/*
 * Claim a broadcast transaction record for the broadcast (`srcAddr',
 * `seqNum') whose pending transmission is `pTx'. Returns the record, or null
 * when no list or no record is free.
 *
 * The slot is what makes a broadcast trackable: it remembers who originated it
 * and with which sequence number, so a copy arriving back is recognised as the
 * same broadcast rather than relayed again, and it holds the retry state until
 * the message is done.
 *
 * The acknowledgement list is allocated first, before a slot is even looked
 * for, and freed again if none is found. That order is deliberate: the list is
 * the allocation that can fail, and a slot filled in with a null list would be
 * a transaction that can never complete -- nwkBrcAllRelayed answers "no" to a
 * missing list forever. Better to fail the whole creation.
 *
 * It is sized at two bytes per neighbour because it holds short addresses, one
 * per neighbour that has been heard relaying.
 *
 * Passive acknowledgement is a build option. With it off no list is allocated
 * and the slot carries none, which is why the free at the end is guarded rather
 * than unconditional.
 *
 * The expiration is the broadcast delivery time in milliseconds plus one.
 * The extra tick is not slack: the countdown is decremented by a periodic sweep
 * that may run immediately after this returns, and without it a broadcast
 * created just before that sweep would expire a whole tick early.
 */
nwk_brcTransEntry_t *nwkBrcTransEntryCreate(void *pTx, u16 srcAddr, u8 seqNum)
{
	nwk_brcTransEntry_t *pEntry;
	u16 *pPassiveAck;
	u8  i;

	pPassiveAck = 0;

	if (NWK_BRC_PASSIVE_ACK_ENABLE) {
		pPassiveAck = ev_buf_allocate(TL_ZB_NEIGHBOR_TABLE_SIZE
		                              * sizeof(u16));

		if (!pPassiveAck) {
			return 0;
		}
	}

	for (i = 0; i < NWK_BRC_TRANSTBL_SIZE; i++) {
		pEntry = brcTransRecordEntryGet(i);

		if (!pEntry->used) {
			pEntry->passiveAckAddr = pPassiveAck;
			pEntry->entry = pTx;
			pEntry->srcAddr = srcAddr;
			pEntry->seqNum = seqNum;
			pEntry->retries = 0;

			pEntry->expirationTime =
				g_zbInfo.nwkNib.nwkBroadcastDeliveryTime
					/ NWK_BRC_US_PER_MS + 1;

			pEntry->used = 1;
			pEntry->status = 1;

			g_brcTransTabCnt++;

			return pEntry;
		}
	}

	if (pPassiveAck) {
		ev_buf_free((u8 *)pPassiveAck);
	}

	return 0;
}

/*
 * Timer callback: the delayed half of the broadcast send. Returning -1
 * cancels the repeat, so this fires once: the timer exists to delay the send
 * by the jitter, not to schedule it again.
 */
s32 nwkMsgSendCbDelay(void *arg)
{
	nwkMsgSendCb(arg);

	return -1;
}

/*
 * Has the neighbour `addr' already been heard relaying this broadcast? The
 * entry's passive-ack list holds the activeNum relayers heard so far.
 */
bool nwkBrcAckFind(u16 addr, nwk_brcTransEntry_t *entry)
{
	u8 i;

	if (!entry->passiveAckAddr) {
		return FALSE;
	}

	for (i = 0; i < entry->activeNum; i++) {
		if (entry->passiveAckAddr[i] == addr) {
			return TRUE;
		}
	}

	return FALSE;
}
