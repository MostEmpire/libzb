/*
 * nwk_addr_conflict.c -- network address conflict detection and resolution.
 *
 * Stochastic addressing means two devices can end up with the same 16-bit
 * network address. The Zigbee PRO network layer detects that whenever a
 * frame pairs a short address with an extended address that disagrees with
 * what this device already knows, and resolves it: the device whose address
 * it is picks a new one and announces itself, a parent renumbers a sleeping
 * end-device child on its behalf with an unsolicited rejoin response, and
 * the conflict is reported to the network in a network status command
 * (status code "address conflict", Zigbee specification 3.4.3).
 *
 * The sibling of nwk_panid_conflict.c: a PAN id conflict is two networks
 * colliding and is resolved by the network manager for everybody, while an
 * address conflict is two devices colliding and is resolved locally by
 * whichever of them notices. Interface: nwk_addr_conflict.h.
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
#include "zb_storage.h"       /* g_zero_addr */
#include "sdk_drv_hw.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "zb_info.h"
#include "nwk_addr_conflict.h"
#include "nwk_address_assign.h"
#include "nwk_hdr.h"
#include "nwk_join.h"
#include "nwk_routing_find.h"
#include "ss_zdo_security.h"
#include "zdp_services.h"

#include "nwk_neighbor.h"
#include "zb_buffer_model.h"
#include "sdk_zb_config.h"
#include "ss_info_base.h"
#include "sdk_nwk.h"
#include "nwk_handles.h"
#include "nwk_addr_map.h"
#include "mac_request.h"
#include "nwk_rejoin_resp.h"

/*
 * The delay before the conflict is acted on is a random 1 to 64 milliseconds.
 * Every device that saw the conflict is about to react to it, and without the
 * jitter they would all transmit at once.
 */
#define NWK_ADDR_CONFLICT_DELAY_MASK    63

/* The rejoin status a renumbered child is sent (the SDK's nwk.h). */
#define NWK_REJOIN_STATUS_SUCCESS               0x00

/*
 * The pending conflict, zero at boot: the buffer holding the conflicting
 * address until the timer fires, and the timer.
 */
void *conflictInfo;
ev_timer_event_t *addrConflictHandleTimer;

extern ss_info_base_t ss_ib __attribute__((aligned(4)));   /* this unit sees it 4-aligned */

/*
 * An address conflict has been seen on `addr'. Deal with it. `pNbr' is the
 * neighbour whose address it is, or null when it is this device's own.
 *
 * The conflict is remembered and reported after a short random delay, not
 * immediately. Every device that heard the frame that revealed the conflict is
 * about to react to it, and a jitter of one to sixty-four milliseconds is what
 * stops them all transmitting in the same instant.
 *
 * Only one conflict is held at a time. A second arriving before the timer
 * fires cancels the timer, frees the buffer the first was held in, and takes
 * its place: resolving the most recent one is what matters, where queueing them
 * would resolve a stale one and then have to resolve the fresh one anyway.
 *
 * The conflicting address is written into the front of the buffer being
 * kept, which is what the timer callback reads. The buffer is doing two jobs
 * -- holding the address and being the frame that later carries the report --
 * and that is why it is passed to the timer as well as stored.
 *
 * Then it matters whose address is in conflict.
 *
 * No neighbour means the address is this device's own. It picks a new one
 * stochastically, writes it into both the MAC PIB and the NIB -- the MAC filters
 * on its copy and the network layer addresses frames from its own, and a device
 * whose two copies disagree can transmit but not receive -- and announces
 * itself (ZDO Device_annce) so the rest of the network updates its address
 * maps.
 *
 * A sleeping end-device child is handled on its behalf, because it cannot
 * hear the conflict and cannot act on it: the test is all three of device type,
 * relationship and the receiver-off bit at once. A child that is awake, or a
 * neighbour that is not a child, is left to sort itself out -- it heard the
 * same frame this device did.
 *
 * A failed allocation there is simply dropped. The conflict is still recorded
 * and the timer still armed, so the report still goes out; only the message
 * to the child is lost.
 */
void tl_zbNwkAddrConflictHandle(void *pBuf, u16 addr,
                                tl_zb_normal_neighbor_entry_t *pNbr)
{
	void *pNew;
	u16 newAddr;

	if (addrConflictHandleTimer) {
		ev_timer_taskCancel(&addrConflictHandleTimer);
	}

	if (conflictInfo) {
		zb_buf_free(conflictInfo);
	}

	conflictInfo = pBuf;

	*(u16 *)pBuf = addr;

	addrConflictHandleTimer =
		ev_timer_taskPost(nwk_addrConflictCb, pBuf,
		                  ((u16)drv_u32Rand() & NWK_ADDR_CONFLICT_DELAY_MASK) + 1);

	if (!pNbr) {
		newAddr = tl_zbNwkStochasticAddrCal();

		g_zbInfo.macPib.shortAddress = newAddr;
		g_zbInfo.nwkNib.nwkAddr = newAddr;

		zdo_device_announce_send();

		return;
	}

	if (pNbr->rxOnWhileIdle || pNbr->deviceType != NWK_DEVICE_TYPE_ED
	   || pNbr->relationship != NEIGHBOR_IS_CHILD) {
		return;
	}

	pNew = zb_buf_allocate();

	if (!pNew) {
		return;
	}

	tl_zbNwkNeighborAddrConflictHandle(pNew, pNbr);
}

/*
 * Does this frame reveal an address conflict? `addr' and `pExtAddr' are the
 * short and extended address the frame pairs; `pBuf' is the buffer handed
 * to the conflict handler if so. Returns 1 when a conflict was found and is
 * being handled, 0 otherwise.
 *
 * Every frame that carries both a short and an extended address is a claim
 * about which is which, and a conflict is that claim disagreeing with what this
 * device already believes. Two places to disagree with, checked in that order
 * because only one of them is about this device itself.
 *
 * Our own address. If the frame claims our short address but a different
 * extended address, somebody else has taken ours and this device is the one
 * that must move. The neighbour argument to the handler is null to say so.
 *
 * The neighbour table. Otherwise the short address is looked up there, and
 * a hit with a different extended address is a conflict between two other
 * devices -- reported with the neighbour entry, because it is that neighbour
 * whose address is in question rather than this device's.
 *
 * Three things make it not a conflict. No neighbour entry means there is
 * nothing to disagree with. A matching extended address means the frame is
 * from the device we already thought it was. And an all-zero stored extended
 * address means the entry never learned one, so it has no opinion to
 * contradict -- the same reasoning tl_zbNwkPanidConflictDetect applies in
 * reverse, where an unknown extended PAN id is treated as a conflict: an
 * unidentified network might be another network, but an unidentified
 * neighbour is not another device.
 *
 * Address zero is refused at both ends -- once before the comparison against
 * our own and again before the handler is called. It is the coordinator's
 * address and also what an uninitialised field reads as, and a conflict
 * declared on it would have this device renumber itself over a frame that said
 * nothing. The two refusals are not symmetric: a frame claiming address zero
 * as ours returns immediately, where one claiming it as somebody else's is
 * looked up first and refused at the end. The lookup is a pure search, so the
 * answer is the same either way.
 */
u8 tl_zbNwkAddrConflictDetect(void *pBuf, u16 addr, u8 *pExtAddr)
{
	tl_zb_normal_neighbor_entry_t *pNbr = 0;
	u8  extAddr[EXT_ADDR_LEN];
	u16 idx;
	u16 myAddr = g_zbInfo.nwkNib.nwkAddr;
	u8  addrIsZero = (addr == 0);

	if (myAddr == addr && addrIsZero) {
		return 0;
	}

	if (myAddr != addr
	   || !memcmp(pExtAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN)) {
		pNbr = tl_zbNeighborTableSearchFromShortAddr(addr, extAddr, &idx);

		if (!pNbr
		   || memcmp(pExtAddr, extAddr, EXT_ADDR_LEN) == 0
		   || memcmp(extAddr, g_zero_addr, EXT_ADDR_LEN) == 0
		   || addrIsZero) {
			return 0;
		}
	}

	tl_zbNwkAddrConflictHandle(pBuf, addr, pNbr);

	return 1;
}

/*
 * The address a reported conflict is about, at the front of the buffer that
 * carries it (read as a packed structure, a byte at a time, where the held
 * conflict is read through a plain halfword pointer).
 */
typedef struct {
	u16 addr;                   /* +0 */
} nwk_addrConflict_t;

/*
 * Somebody else has told us about an address conflict.
 *
 * A network status command carrying the address-conflict code arrives here, and
 * it does three things in order: drop a pending conflict this one supersedes,
 * decide whether the address is ours, and pass the news on to the child that
 * cannot hear it.
 *
 * Superseding. If a conflict about the same address is already waiting on
 * its timer, that timer is cancelled and its buffer freed. This report is more
 * authoritative than the local observation: somebody has already worked out
 * which address is in dispute and said so, and reacting twice would have this
 * device renumber and then renumber again.
 *
 * Ours or not. If the address is this device's own, it renumbers -- the same
 * stochastic pick and the same write into both the MAC PIB and the NIB that
 * tl_zbNwkAddrConflictHandle makes, and for the same reason. The buffer is freed
 * first here, because nothing downstream needs it once the answer is "change
 * ourselves"; the announcement that follows builds its own.
 *
 * Address zero is refused again, and the frame falls through to the not-ours
 * path rather than returning -- a report about address zero is still worth
 * clearing the route for.
 *
 * Not ours. The routing entry for the disputed address is deleted, because
 * whatever route we had led to a device that may no longer answer to that
 * address. Then, if the address belongs to an end-device child, the report
 * is handed to the code that renumbers it. The test here is device type and
 * relationship only -- the sleeping bit that tl_zbNwkAddrConflictHandle also
 * checks is not tested: that function is reacting to a frame the child might
 * have heard for itself, where this one is relaying a report the child
 * certainly did not.
 *
 * The address is read out of the buffer again after the route is deleted rather
 * than kept in a local: the buffer is the frame, and nothing promises the
 * delete left it alone.
 */
void tl_zbNwkStatusAddrConflictInd(void *pBuf)
{
	tl_zb_normal_neighbor_entry_t *pNbr;
	u8  extAddr[EXT_ADDR_LEN];
	u16 idx;
	u16 addr;
	u16 newAddr;

	if (conflictInfo && addrConflictHandleTimer
	   && *(u16 *)conflictInfo == ((nwk_addrConflict_t *)pBuf)->addr) {
		ev_timer_taskCancel(&addrConflictHandleTimer);

		zb_buf_free(conflictInfo);

		conflictInfo = 0;
	}

	addr = ((nwk_addrConflict_t *)pBuf)->addr;

	if (addr == g_zbInfo.macPib.shortAddress) {
		if (addr) {
			zb_buf_free(pBuf);

			newAddr = tl_zbNwkStochasticAddrCal();

			g_zbInfo.macPib.shortAddress = newAddr;
			g_zbInfo.nwkNib.nwkAddr = newAddr;

			zdo_device_announce_send();

			return;
		}
	}

	nwkRoutingTabEntryDstDel(addr);

	pNbr = tl_zbNeighborTableSearchFromShortAddr(
			((nwk_addrConflict_t *)pBuf)->addr, extAddr, &idx);

	if (pNbr && pNbr->deviceType == NWK_DEVICE_TYPE_ED
	   && pNbr->relationship == NEIGHBOR_IS_CHILD) {
		tl_zbNwkNeighborAddrConflictHandle(pBuf, pNbr);

		return;
	}

	zb_buf_free(pBuf);
}

/*
 * Timer callback: the conflict delay has expired. Tell the network.
 *
 * By now the local half of the resolution has already happened --
 * tl_zbNwkAddrConflictHandle renumbered this device or messaged the child
 * before arming this timer -- so all that is left is to say so, as a network
 * status command carrying the address-conflict code and the address in dispute.
 *
 * The address is read out of the held buffer before it is cleared, because
 * the clear is what makes the buffer reusable as the frame that carries it. One
 * buffer does both jobs: it held the address across the delay and now carries
 * the report, which is why there is no allocation here and no path that can
 * fail for want of one. (`arg' and `conflictInfo' are the same pointer: the
 * timer was armed with the buffer that was stored.)
 *
 * It goes to 0xfffd, every device with its receiver on, rather than to all
 * devices. A sleeping end device cannot hear a broadcast anyway, and the ones
 * that need to act on an address conflict -- routers keeping address maps, and
 * the device that has to renumber -- are all awake.
 *
 * The source address is taken from the MAC PIB rather than the NIB. Either
 * would read the same value in a settled device; the renumber that led here
 * writes the PIB first, so the PIB is the copy that is certainly current.
 *
 * The timer handle and the held buffer are both cleared on every path,
 * including the one where there was no buffer to begin with, and the callback
 * returns -1 so the one-shot timer is not re-armed; leaving the handle set
 * would have the next conflict think a resolution was still running.
 */
s32 nwk_addrConflictCb(void *arg)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	u16 addr;

	if (conflictInfo) {
		addr = *(u16 *)conflictInfo;

		zb_buf_clear(arg);

		memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
		memset(&cmd, 0, sizeof(nwkCmd_t));

		nwk_cmdFrameCtrlSet(&nwkHdr, nwk_cmdSecurity());
		NWK_CMD_HDR_FILL(&nwkHdr, NWK_BROADCAST_RX_ON_WHEN_IDLE,
		                 g_zbInfo.macPib.shortAddress,
		                 g_zbInfo.nwkNib.maxDepth * 2);

		cmd.cmdId = NWK_CMD_NETWORK_STATUS;
		cmd.nwkStatus.statusCode = NWK_COMMAND_STATUS_ADDRESS_CONFLICT;
		cmd.nwkStatus.dstAddr = addr;

		tl_zbNwkSendNwkStatusCmd(conflictInfo, &nwkHdr, &cmd,
		                         NWK_INTERNAL_NETWORK_STATUS_CMD_HANDLE);
	}

	conflictInfo = 0;
	addrConflictHandleTimer = 0;

	return -1;
}

/*
 * Report an address conflict on `conflictAddr' to `dstAddr'.
 *
 * The same network status command nwk_addrConflictCb sends, built from
 * arguments rather than from the held conflict -- so this is the entry point
 * for code that noticed a conflict some other way and has no buffer waiting on
 * a timer. It allocates its own, and a failed allocation is simply dropped:
 * the conflict is somebody else's to notice again.
 *
 * `suppressSeqNum' chooses between the network sequence counter and a zero
 * sequence number: a non-zero flag stores zero, and zero takes the counter
 * and advances it. The only caller in this firmware is the Green Power
 * device-announce check, which passes one and broadcasts to every device with
 * its receiver on, so the counter branch is never taken here.
 *
 * The source address comes from the MAC PIB, as in nwk_addrConflictCb, and for
 * the same reason.
 */
void tl_zbNwkAddrConflictStatusSend(u16 dstAddr, u16 conflictAddr,
                                    u8 suppressSeqNum)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	void *pBuf;

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		return;
	}

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	nwk_cmdFrameCtrlSet(&nwkHdr, nwk_cmdSecurity());

	memcpy(nwkHdr.srcIeeeAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

	nwkHdr.dstAddr = dstAddr;
	nwkHdr.srcAddr = g_zbInfo.macPib.shortAddress;
	nwkHdr.radius = g_zbInfo.nwkNib.maxDepth * 2;

	nwkHdr.seqNum = suppressSeqNum ? 0 : g_zbInfo.nwkNib.seqNum++;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	cmd.cmdId = NWK_CMD_NETWORK_STATUS;
	cmd.nwkStatus.statusCode = NWK_COMMAND_STATUS_ADDRESS_CONFLICT;
	cmd.nwkStatus.dstAddr = conflictAddr;

	tl_zbNwkSendNwkStatusCmd(pBuf, &nwkHdr, &cmd,
	                         NWK_INTERNAL_NETWORK_STATUS_CMD_HANDLE);
}

/*
 * Renumber an end-device child that cannot renumber itself.
 *
 * A sleeping child in an address conflict never hears about it, so its parent
 * does the work: pick a new address, tell the child in a rejoin response
 * (Zigbee specification 3.4.7), and record the new address in the address map
 * so everything else on this device starts using it.
 *
 * A rejoin response is the right frame and not a convenience. It is the one
 * command in the protocol that means "this is your address now", and a child
 * that receives one applies it without having asked -- which is exactly the
 * situation here, since the child never sent a rejoin request.
 *
 * The child is identified through the address map index kept in its
 * neighbour entry, and both its current short address and its extended address
 * are fetched from the map, because the map is what holds them.
 *
 * The extended address goes in the header only if the map has one. An
 * all-zero entry means it was never learned, and a frame claiming an all-zero
 * IEEE address would be worse than one claiming none -- the same judgement
 * nwkRouteRecordInitiation makes about its two addresses. The flag is
 * computed first and the copy is then made conditional on the flag as stored
 * in the header: one test, two uses.
 *
 * Whether the frame was secured is recorded in the buffer (`secured' of
 * nwk_rejoinRespBuf_t): it survives the transmit, and
 * tl_zbMcpsRejoinRespCnfHandler reads it back from the confirm.
 *
 * The frame is sent indirectly when the child sleeps, which is what the
 * fourth argument says: a receiver-off child is not listening, so the response
 * has to wait in the pending queue for the child to poll for it.
 *
 * The map is updated after the response is handed over, and that ordering
 * is the safe one: the frame is addressed to the child's old address, so the
 * map has to still hold it while the frame is being built.
 */
void tl_zbNwkNeighborAddrConflictHandle(void *pBuf,
                                        tl_zb_normal_neighbor_entry_t *pNbr)
{
	nwk_hdr_t nwkHdr;
	nwkCmd_t cmd;
	u8  childExtAddr[EXT_ADDR_LEN];
	u16 newAddr;
	u16 curAddr;
	u8  security;

	newAddr = tl_zbNwkStochasticAddrCal();

	curAddr = tl_zbshortAddrByIdx(pNbr->addrmapIdx);

	tl_zbExtAddrByIdx(pNbr->addrmapIdx, childExtAddr);

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));
	memset(&cmd, 0, sizeof(nwkCmd_t));

	security = nwk_cmdSecurity();

	nwkHdr.frameControl.frameType = FRAME_TYPE_COMMAND;
	nwkHdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	nwkHdr.frameControl.srcIEEEAddr = 1;
	nwkHdr.frameControl.dstIEEEAddr =
		(memcmp(childExtAddr, g_zero_addr, EXT_ADDR_LEN) != 0);
	nwkHdr.frameControl.security = security;

	if (nwkHdr.frameControl.dstIEEEAddr) {
		memcpy(nwkHdr.dstIeeeAddr, childExtAddr, EXT_ADDR_LEN);
	}

	memcpy(nwkHdr.srcIeeeAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

	nwkHdr.dstAddr = curAddr;
	nwkHdr.srcAddr = g_zbInfo.macPib.shortAddress;
	nwkHdr.radius = g_zbInfo.nwkNib.maxDepth * 2;
	nwkHdr.seqNum = g_zbInfo.nwkNib.seqNum++;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	cmd.cmdId = NWK_CMD_REJOIN_RESPONSE;
	cmd.rejoinResp.nwkAddr = newAddr;
	cmd.rejoinResp.status = NWK_REJOIN_STATUS_SUCCESS;

	((nwk_rejoinRespBuf_t *)pBuf)->secured = security;

	tl_zbNwkSendRejoinRespCmd(pBuf, &nwkHdr, &cmd, !pNbr->rxOnWhileIdle,
	                          NWK_INTERNAL_REJOIN_RESP_CMD_HANDLE);

	g_nwkAddrMap.addrMap[pNbr->addrmapIdx].shortAddr = newAddr;
}
