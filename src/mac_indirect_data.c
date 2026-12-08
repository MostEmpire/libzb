/*
 * mac_indirect_data.c -- MAC indirect transmission and the data request
 * (poll).
 *
 * A device that sleeps with its receiver off cannot be sent frames
 * directly. Its parent holds them on a pending-data queue, and the device
 * polls with a data request command; the parent acknowledges with the frame
 * pending bit set if it holds something, and then sends it (IEEE
 * 802.15.4-2006, 7.5.6.3). This file has both ends:
 *
 *   * the parent's queue: macDataPending parks a frame, the receive
 *     interrupt asks tl_zbMacPendingDataCheck whether to set frame pending
 *     in the acknowledgement of a data request (and readies the entry), and
 *     tl_zbMacMlmeDataRequestCb sends the readied frame and reports an
 *     MLME-POLL.indication. macIndirPeriodic ages the queue once a second,
 *     and macDataPendingListManage / macDataPendingListProc retire an entry
 *     once its transmission ends;
 *   * the child's poll: tl_zbMacMlmeDataRequestCmdSend sends a data request,
 *     tl_zbMacDataRequestStatusCheck turns its acknowledgement into an
 *     MLME-POLL.confirm and, if the parent has a frame, waits
 *     macMaxFrameTotalWaitTime for it with receiver on.
 *
 * Interface: mac_indirect_data.h; the types are in mac_indirect.h.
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
#include "sdk_ev_buffer.h"
#include "sdk_ev_timer.h"
#include "sdk_list.h"
#include "sdk_string.h"
#include "zb_mac_ctx.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "mac_tx.h"
#include "sdk_mac_pib.h"
#include "zb_info.h"
#include "mac_indirect.h"  /* mac_pendingEntry_t, mac_pendAddr_t, mac_pendingTx_t,
                              zb_mlme_data_req_cmd_t, mac_mlme_poll_ind_t */
#include "zb_storage.h"
#include "rf_phy_api.h"
#include "mac.h"
#include "mac_common.h"
#include "mac_indirect_data.h"
#include "mac_trx.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "mac_state_data.h"
#include "sdk_zb_config.h"
#include "sdk_mac_phy.h"
#include "mac_receive.h"

/* Offset of the transmit handle in a pool buffer (zb_buf_t.hdr.handle). */
#define MAC_BUF_HANDLE_OFFSET           193

/*
 * The states of a pending-data queue entry:
 *   1 WAITING  set on creation, and again when a transmit attempt fails
 *   2 READY    armed by tl_zbMacPendingDataCheck when the device polled; the
 *              only state tl_zbMacMlmeDataRequestCb transmits from
 *   3 SENDING  the frame has been handed to the transmit path
 *   4 EXPIRED  set by the ageing sweep on an entry that is being sent;
 *              macDataPendingListManage turns it into the
 *              TRANSACTION_EXPIRED status
 */
#define MAC_PENDING_STATE_WAITING   1
#define MAC_PENDING_STATE_READY     2
#define MAC_PENDING_STATE_SENDING   3
#define MAC_PENDING_STATE_EXPIRED   4

/*
 * The three statuses that end a pending transaction; anything else puts the
 * entry back to waiting for another poll. 0 is MAC_SUCCESS and 32
 * MAC_STA_FRAME_PENDING, also a success.
 */
#define MAC_PENDING_STATUS_DONE_A       32
#define MAC_PENDING_STATUS_DONE_B       0
#define MAC_PENDING_STATUS_DONE_C       4

/* One 2.4 GHz O-QPSK symbol is 16 us. */
#define ZB_SYMBOL_DURATION_US       16

#define MAC_US_PER_SEC              1000000

/* The data request command's payload: the command id alone. */
#define MAC_DATA_REQ_PAYLOAD_LEN        1

/*
 * tl_zb_mac.h's mac_sts_t value 0xed, which tl_zbMacPendingDataCheck
 * returns for "nothing pending".
 */
#define MAC_STA_OUT_OF_CAP          0xED

/* The head of the pending-data queue, empty at boot. */
void *macPendingQueue_list;

/*
 * A data request (poll) failed to go out or was not acknowledged: report the
 * status as MLME-POLL.confirm in the request's own buffer -- unless the poll
 * was the stack's own (transmit handle MAC_TX_HANDLE_DATA_REQ_POLL), which
 * nobody is waiting on; its buffer is freed instead. status is a u32 but
 * only its low byte is stored.
 */
void tl_zbMacMlmeDataRequestConfirm(u8 *pBuf, u32 status)
{
	if (pBuf[MAC_BUF_HANDLE_OFFSET] == MAC_TX_HANDLE_DATA_REQ_POLL) {
		zb_buf_free(pBuf);

		return;
	}

	pBuf[0] = status;

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_POLL_CNF, pBuf);
}

/*
 * The wait for the frame a parent said it is holding (armed by
 * tl_zbMacDataRequestStatusCheck on a frame-pending acknowledgement) has run
 * out: switch the receiver off and forget the timer. Returns -1, one-shot.
 */
s32 tl_zbWaitForPendingDataTimeout(void *arg)
{
	tl_zbSwitchOffRx();

	g_zbMacCtx.indirectData.timer = 0;

	return -1;
}

/*
 * Stop receiving, then kick the transmit task.
 *
 * The radio is turned off only when macRxOnWhenIdle is clear: a device
 * configured to keep receiving while idle (a router) must not lose its
 * receiver because one poll ended; a sleepy end device may. The transmit
 * task is posted either way, because whatever was queued still needs
 * sending. RF_STATE_OFF comes from mac_phy.h (sdk_mac_phy.h).
 */
void tl_zbSwitchOffRx(void)
{
	if (g_zbInfo.macPib.rxOnWhenIdle == 0) {
		rf_setTrxState(RF_STATE_OFF);
	}

	tl_zbTaskPost(mac_trigger_tx, 0);
}

/*
 * Give up on the indirect transfer: cancel the timer if one is armed, then
 * stop receiving either way. The null check makes this callable whether or
 * not a timer was ever started.
 */
void tl_zbMacIndirectDataTimerCancel(void)
{
	if (g_zbMacCtx.indirectData.timer) {
		ev_timer_taskCancel(&g_zbMacCtx.indirectData.timer);
	}

	tl_zbSwitchOffRx();
}

/*
 * Record how an indirect transmission ended (called from the transmit
 * confirm with the entry the frame was sent for) and post
 * macDataPendingListProc to act on it.
 *
 * The status is the caller's, except for an entry the ageing sweep marked
 * EXPIRED while it was being sent: that one gets TRANSACTION_EXPIRED, the
 * status macIndirPeriodic reports when it expires an entry itself.
 *
 * The null test guards only the state read; the status is stored through
 * pEntry unconditionally, so a null entry is written through.
 */
void macDataPendingListManage(mac_pendingEntry_t *pEntry, u8 status)
{
	u8 newStatus = status;

	if (pEntry && pEntry->state == MAC_PENDING_STATE_EXPIRED) {
		newStatus = MAC_STA_TRANSACTION_EXPIRED;
	}

	pEntry->status = newStatus;

	tl_zbTaskPost(macDataPendingListProc, pEntry);
}

/*
 * Retire a pending transaction, or put it back to waiting (a task posted by
 * macDataPendingListManage).
 *
 * The entry is freed only on the three terminal statuses; on anything else
 * its state goes back to WAITING and it stays queued for the device's next
 * poll. On a terminal status the frame's confirm is routed by
 * tl_zbMaxTxConfirmCb before the entry leaves the list and is freed: the
 * confirm reads the buffer pointer out of the entry, and ev_buf_free hands
 * the entry back to a pool the next allocation can take.
 */
void macDataPendingListProc(void *arg)
{
	mac_pendingEntry_t *pEntry = arg;

	if (pEntry->status == MAC_PENDING_STATUS_DONE_B ||
	   pEntry->status == MAC_PENDING_STATUS_DONE_A ||
	   pEntry->status == MAC_PENDING_STATUS_DONE_C) {
		tl_zbMaxTxConfirmCb(pEntry->pBuf, pEntry->status);

		listRemove(&macPendingQueue_list, pEntry);

		ev_buf_free(pEntry);
	} else {
		pEntry->state = MAC_PENDING_STATE_WAITING;
	}
}

/*
 * Arm the MAC's one indirect-data timer to call cb(arg) after
 * macMaxFrameTotalWaitTime.
 *
 * There is one such timer for the whole MAC, so any timer already running is
 * cancelled first; cancelling through the address of the handle lets
 * ev_timer_taskCancel clear it as well. The PIB holds the wait in symbols:
 * sixteen microseconds a symbol, then down to milliseconds.
 */
void tl_zbMacIndirectDataTimerStart(void *cb, void *arg)
{
	if (g_zbMacCtx.indirectData.timer) {
		ev_timer_taskCancel(&g_zbMacCtx.indirectData.timer);
	}

	g_zbMacCtx.indirectData.timer =
		ev_timer_taskPost(cb, arg,
		                  g_zbInfo.macPib.frameTotalWaitTime
		                  * ZB_SYMBOL_DURATION_US / US_PER_MS);
}

/*
 * A data request has been transmitted: decide what the poll turned into.
 *
 * Only two transmit results mean the poll happened: SUCCESS, and
 * FRAME_PENDING -- acknowledged with the frame pending bit set. Anything else
 * never reached the parent, and the failure is confirmed as it stands
 * (tl_zbMacMlmeDataRequestConfirm).
 *
 * A poll NWK asked for (MAC_TX_HANDLE_DATA_REQ) is owed an MLME-POLL.confirm:
 * FRAME_PENDING, in which case the receiver is kept on and the indirect-data
 * timer armed to wait for the frame, or NO_DATA, an empty answer rather than
 * an error. The stack's own poll (MAC_TX_HANDLE_DATA_REQ_POLL, sent during
 * association) has nobody waiting on a confirm, so its buffer is freed. Any
 * other handle is left alone.
 */
void tl_zbMacDataRequestStatusCheck(void *arg, u8 status)
{
	u8 *pBuf = arg;
	u8  pending;

	/*
	 * Computed once and used twice: whether the poll happened at all and,
	 * further down, whether the parent is holding something.
	 */
	pending = (status == MAC_STA_FRAME_PENDING);

	if (pending || status == MAC_SUCCESS) {
		if (pBuf[MAC_BUF_HANDLE_OFFSET] == MAC_TX_HANDLE_DATA_REQ) {
			if (!pending) {
				pBuf[0] = MAC_STA_NO_DATA;

				tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_POLL_CNF, pBuf);
			} else {
				pBuf[0] = MAC_STA_FRAME_PENDING;

				tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_POLL_CNF, pBuf);

				tl_zbMacIndirectDataTimerStart(tl_zbWaitForPendingDataTimeout,
				                               0);
			}
		} else if (pBuf[MAC_BUF_HANDLE_OFFSET] == MAC_TX_HANDLE_DATA_REQ_POLL) {
			zb_buf_free(pBuf);
		}
	} else {
		tl_zbMacMlmeDataRequestConfirm(pBuf, status);
	}
}

/*
 * Count the frames queued for the device at pAddr (addrMode says whether
 * that is a short or an extended address). The count is what tells
 * tl_zbMacMlmeDataRequestCb whether to set frame pending on the frame it
 * sends: more than one held means the device should poll again.
 *
 * Only entries with a buffer are counted. The mode has to match before the
 * address is compared, two bytes or eight: a short address equal to the
 * first two bytes of an extended one is not the same device.
 */
s8 tl_zbMacPendingDataSearch(u8 addrMode, u8 *pAddr)
{
	mac_pendingEntry_t *pEntry;
	s8 count;

	count = 0;

	if (!listLength(&macPendingQueue_list)) {
		return count;
	}

	pEntry = listHead(&macPendingQueue_list);

	if (!pEntry) {
		return count;
	}

	do {
		if (pEntry->pBuf && pEntry->addrMode == addrMode) {
			if (addrMode == ZB_ADDR_64BIT_DEV) {
				if (!memcmp(pAddr, pEntry->addr, EXT_ADDR_LEN)) {
					count++;
				}
			} else {
				if (!memcmp(pAddr, pEntry->addr, SHORT_ADDR_LEN)) {
					count++;
				}
			}
		}

		pEntry = pEntry->next;
	} while (pEntry);

	return count;
}

/*
 * Park the frame in pBuf for the device `addr' (indirect transmission): queue
 * it until that device polls. Returns 0, or TRANSACTION_OVERFLOW when there
 * is no room -- the queue at ZB_MAC_PENDING_TRANS_QUEUE_SIZE or no memory
 * for the entry, which are the same thing to the caller.
 *
 * The entry is linked in before it is filled. Its expiry is
 * macTransactionPersistenceTime, converted from unit periods (base
 * superframe durations) to the seconds macIndirPeriodic counts in, followed
 * by ZB_MAC_EXT_EXPEIRY_CNT seconds of grace.
 */
u8 macDataPending(void *pBuf, mac_pendAddr_t addr)
{
	mac_pendingEntry_t *pEntry;
	u8 status;

	status = MAC_STA_TRANSACTION_OVERFLOW;

	if (listLength(&macPendingQueue_list) >= ZB_MAC_PENDING_TRANS_QUEUE_SIZE) {
		return status;
	}

	pEntry = ev_buf_allocate(sizeof(mac_pendingEntry_t));

	if (!pEntry) {
		return status;
	}

	memset(pEntry, 0, sizeof(mac_pendingEntry_t));

	listAdd(&macPendingQueue_list, pEntry);

	pEntry->pBuf = pBuf;

	memcpy(pEntry->addr, &addr, sizeof(mac_pendAddr_t));

	pEntry->expiry = g_zbInfo.macPib.transactionPersistenceTime
	                 * ZB_MAC_BASE_SUPERFRAME_DURATION_US / MAC_US_PER_SEC;

	pEntry->extExpiryCnt = ZB_MAC_EXT_EXPEIRY_CNT;
	pEntry->state = MAC_PENDING_STATE_WAITING;

	return 0;
}

/*
 * One second of the pending-data queue's ageing (the one-second clock,
 * second_clock.c).
 *
 * Every held frame has two countdowns spent in order: the persistence time
 * first, then the extended count -- a grace period after the standard one has
 * run out.
 *
 * One expiry per tick: the walk decrements every entry it passes until it
 * finds one with both counts at zero, deals with it and returns, so it never
 * walks on from a node it has just freed.
 *
 * An entry the transmit path is sending is not freed but marked EXPIRED
 * (macDataPendingListManage then reports TRANSACTION_EXPIRED when the send
 * finishes). Any other expired entry is confirmed with TRANSACTION_EXPIRED
 * if it still has a buffer, removed and freed.
 */
void macIndirPeriodic(void)
{
	mac_pendingEntry_t *pEntry;

	if (!listLength(&macPendingQueue_list)) {
		return;
	}

	pEntry = listHead(&macPendingQueue_list);

	if (!pEntry) {
		return;
	}

	do {
		if (pEntry->expiry) {
			pEntry->expiry--;
		} else if (pEntry->extExpiryCnt) {
			pEntry->extExpiryCnt--;
		} else {
			if (pEntry->state == MAC_PENDING_STATE_SENDING
			   || pEntry->state == MAC_PENDING_STATE_EXPIRED) {
				pEntry->state = MAC_PENDING_STATE_EXPIRED;

				return;
			}

			if (pEntry->pBuf) {
				tl_zbMaxTxConfirmCb(pEntry->pBuf,
				                    MAC_STA_TRANSACTION_EXPIRED);
			}

			listRemove(&macPendingQueue_list, pEntry);

			ev_buf_free(pEntry);

			return;
		}

		pEntry = pEntry->next;
	} while (pEntry);
}

/*
 * Build a data request command (a poll) in pBuf and send it, with transmit
 * handle `handle'. Returns the transmit status.
 *
 * The payload is the command id alone; what matters is in the header: who
 * is asking and who is asked, both modes from the caller, because a poll is
 * sent both by a device with no short address yet (during association) and
 * by one that has had one for a long time. The frame is a MAC command,
 * acknowledged, with the PAN ids compressed: a poll never crosses PANs.
 *
 * A transmit refused here is confirmed here. One that went out is confirmed
 * later by the transmit path; if it was the stack's own poll, the MAC state
 * becomes ZB_MAC_STATE_INDIRECT_DATA until the wait for the answer ends.
 */
u8 tl_zbMacMlmeDataRequestCmdSend(zb_mlme_data_req_cmd_t *pAddrInfo, void *pBuf,
                                  u8 handle)
{
	tl_zb_mac_mhr_t mhr;
	u8 *pFrame;
	u8 *pPayload;
	u8  len;
	u8  status;

	memset(&mhr, 0, sizeof(tl_zb_mac_mhr_t));

	mhr.dstPanId = g_zbInfo.macPib.panId;

	memcpy(mhr.dstAddr.extAddr, pAddrInfo->dstAddr, EXT_ADDR_LEN);
	memcpy(mhr.srcAddr.extAddr, pAddrInfo->srcAddr, EXT_ADDR_LEN);

	mhr.frameCtrl = (pAddrInfo->dstAddrMode << MAC_FCF_DST_ADDR_MODE_SHIFT)
	                | (pAddrInfo->srcAddrMode << MAC_FCF_SRC_ADDR_MODE_SHIFT)
	                | MAC_FCF_INTRA_PAN_BIT
	                | MAC_FCF_ACK_REQ_BIT
	                | MAC_FRAME_COMMAND;

	len = tl_zbMacHdrSize(mhr.frameCtrl) + MAC_DATA_REQ_PAYLOAD_LEN;

	pFrame = tl_bufInitalloc(pBuf, len);

	pPayload = tl_zbMacHdrBuilder(pFrame, &mhr);

	pPayload[0] = MAC_CMD_DATA_REQUEST;

	((u8 *)pBuf)[MAC_BUF_HANDLE_OFFSET] = handle;

	status = tl_zbMacTx(pBuf, pFrame, len, 1, 0);

	if (!status) {
		if (handle == MAC_TX_HANDLE_DATA_REQ_POLL) {
			g_zbMacCtx.status = ZB_MAC_STATE_INDIRECT_DATA;
		}
	} else {
		tl_zbMacMlmeDataRequestConfirm(pBuf, status);
	}

	return status;
}

/*
 * A child has polled (a data request command was received and
 * acknowledged): send it the frame being held for it, and tell NWK it
 * polled with an MLME-POLL.indication written over the receive indication.
 *
 * The queue is walked for the first entry held for this device that the
 * receive interrupt readied (READY), and that frame is sent. One poll, one
 * frame: if more than one is held, the frame pending bit is set in the
 * frame's control field to tell the device to poll again. The
 * acknowledgement request is taken from the frame's own control field,
 * read before the pending bit is set.
 *
 * The indication goes up whatever happens, including when nothing was
 * found: NWK is being told that a device polled, not that a frame went out.
 */
void tl_zbMacMlmeDataRequestCb(void *arg)
{
	tl_zb_mac_data_ind_t *pRx = arg;
	mac_mlme_poll_ind_t *pInd = arg;
	mac_pendingEntry_t *pEntry;
	mac_pendingTx_t *pTx;
	u8 *pFrame;
	u8  addr[9];
	u8  ackReq;
	s8  count;
	u8  match;

	count = tl_zbMacPendingDataSearch(pRx->srcAddrMode, pRx->srcAddr.extAddr);

	if (listLength(&macPendingQueue_list)) {
		for (pEntry = listHead(&macPendingQueue_list); pEntry; pEntry = pEntry->next) {
			pTx = (mac_pendingTx_t *)pEntry->pBuf;

			if (!pTx || pEntry->state != MAC_PENDING_STATE_READY
			   || pRx->srcAddrMode != pEntry->addrMode) {
				continue;
			}

			/* The address is compared at its mode's length. */
			match = 0;
			if (pEntry->addrMode == ZB_ADDR_64BIT_DEV) {
				if (!memcmp(pRx->srcAddr.extAddr, pEntry->addr, EXT_ADDR_LEN)) {
					match = 1;
				}
			} else if (!memcmp(pRx->srcAddr.extAddr, pEntry->addr, SHORT_ADDR_LEN)) {
				match = 1;
			}
			if (!match) {
				continue;
			}

			pFrame = pTx->pData;
			ackReq = pFrame[0] & MAC_FCF_ACK_REQ_BIT;

			if (count > 1) {
				pFrame[0] |= MAC_FCF_FRAME_PENDING;

				pFrame = pTx->pData;
			}

			if (tl_zbMacTx(pTx, pFrame, pTx->len, ackReq, (u32)pEntry)) {
				pEntry->state = MAC_PENDING_STATE_WAITING;
			} else {
				pEntry->state = MAC_PENDING_STATE_SENDING;
			}

			break;
		}
	}

	/* The address and its mode together: nine bytes from +10. */
	memcpy(addr, &pRx->srcAddr, sizeof(addr));

	pInd->addrMode = pRx->srcAddrMode;

	memcpy(&pInd->devAddr, addr, EXT_ADDR_LEN);

	tl_zbPrimitivePost(TL_Q_MAC2NWK, MAC_MLME_POLL_IND, pInd);
}

/*
 * Is a frame held for this device? Called by the receive interrupt for a
 * data request command, to decide the frame pending bit of the
 * acknowledgement, and by others who only want to know. Returns MAC_SUCCESS
 * if a frame is held and has been readied for sending, MAC_STA_OUT_OF_CAP
 * otherwise.
 *
 * It runs from RAM because the acknowledgement has a deadline of a few
 * symbol times (aTurnaroundTime) and this lookup sits inside it.
 *
 * The first entry for the device (one with a buffer, same mode, same
 * address) decides. With fromRxIrq set the caller is about to acknowledge,
 * and the entry is moved to READY, so that tl_zbMacMlmeDataRequestCb sends it
 * -- if it is WAITING or READY; an entry already SENDING or EXPIRED answers
 * "nothing pending", even if a later entry could have been sent. With
 * fromRxIrq clear the answer is always MAC_STA_OUT_OF_CAP, and nothing is
 * changed.
 *
 * The extended address is compared byte by byte and the short address as a
 * u16 read through the stored tl_zb_addr_t.
 */
RAM_CODE(tl_zbMacPendingDataCheck)
u8 tl_zbMacPendingDataCheck(u8 addrMode, u8 *pAddr, u8 fromRxIrq)
{
	mac_pendingEntry_t *pEntry;
	u8 status;

	if (!listLength(&macPendingQueue_list)) {
		return MAC_STA_OUT_OF_CAP;
	}

	pEntry = listHead(&macPendingQueue_list);

	if (!pEntry) {
		return MAC_STA_OUT_OF_CAP;
	}

	while (1) {
		if (pEntry->pBuf && pEntry->addrMode == addrMode) {
			if (addrMode == ZB_ADDR_64BIT_DEV) {
				u32 i;

				for (i = 0; i < EXT_ADDR_LEN; i++) {
					if (pAddr[i] != pEntry->addr[i]) {
						goto next;
					}
				}
			} else {
				u16 shortAddr = pAddr[0] + (pAddr[1] << 8);

				if (((tl_zb_addr_t *)pEntry->addr)->shortAddr != shortAddr) {
					goto next;
				}
			}

			status = MAC_STA_OUT_OF_CAP;

			if (!fromRxIrq) {
				return status;
			}

			if ((u8)(pEntry->state - MAC_PENDING_STATE_WAITING)
			   > MAC_PENDING_STATE_READY - MAC_PENDING_STATE_WAITING) {
				return status;
			}

			pEntry->state = MAC_PENDING_STATE_READY;

			return MAC_SUCCESS;
		}

next:
		pEntry = pEntry->next;

		if (!pEntry) {
			return MAC_STA_OUT_OF_CAP;
		}
	}
}
