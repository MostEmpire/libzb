/*
 * mac_trx.c -- the MAC transceiver: transmit queue, CSMA-CA, acknowledgement
 * waits, and the receive filter.
 *
 * Every frame the MAC sends goes through tl_zbMacTx, which puts a
 * descriptor (mac_tx.h's mac_txDesc_t) on a small ring, and through
 * mac_trxTask, the transmit state machine: unslotted CSMA-CA (IEEE
 * 802.15.4-2006, 7.5.1.4) with random backoffs on hardware timer 3, the
 * transmission itself, the wait for the transmit interrupt, the wait for an
 * acknowledgement, retries up to macMaxFrameRetries, and finally
 * mac_sendTxCnf, which routes the confirm and starts the next frame. A
 * one-shot software timer (g_macTimerEvt), polled from the MAC task,
 * watches for a missing transmit interrupt or acknowledgement.
 *
 * On the receive side, the radio interrupt (the PHY layer, mac_phy.c) calls
 * zb_macDataFilter to accept or drop a frame and find its source address,
 * then zb_macDataRecvHander, which wakes the state machine for a matching
 * acknowledgement or queues mac_rxDataParse for anything else.
 * mac_rxDataParse applies the scan filters and turns the frame into the
 * internal receive indication for tl_zbPhyIndication (mac.c).
 *
 * Interface: mac_trx.h and mac_trx_task.h; the state is declared in
 * mac_state_data.h.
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
#include "sdk_drv_hw.h"
#include "sdk_ev.h"
#include "sdk_mac_phy.h"
#include "sdk_string.h"
#include "mac_receive.h"
#include "mac_tx.h"
#include "zb_mac_ctx.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "zb_info.h"
#include "rf_cca.h"
#include "rf_phy_api.h"
#include "mac.h"
#include "mac_common.h"
#include "mac_indirect_data.h"
#include "mac_trx.h"
#include "mac_trx_task.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "mac_state_data.h"
#include "sdk_zb_config.h"
#include "sdk_register.h"
#include "sys_diags.h"
#include "sdk_drv_timer.h"

/* A transmit ring entry is sixteen bytes: 1 << 4. */
#define MAC_TX_QUEUE_ENTRY_SHIFT    4

/*
 * How long to wait for the transmit interrupt before giving up, in
 * microseconds; sysTimerPerUs converts it to system ticks, the unit
 * expireTime is kept in.
 */
#define MAC_TX_IRQ_TIMEOUT_US       10000

/*
 * The exception posted when the one-shot timer is found already armed: code
 * 0x23 of the MAC's 0x20 block, with the line number sys_exceptionPost
 * reports.
 */
#define SYS_EXCEPTTION_ZB_MAC_TRX_TASK    35
#define MAC_CSMA_START_LINE                 104

/* The radio's frame length includes the two-byte FCS. */
#define MAC_FCS_LEN                 2
#define MAC_HDR_SEQ_NUM_OFFSET      2

/*
 * Of the user task queue's 32 slots: with more than this many taken, a
 * received frame is dropped.
 */
#define MAC_RX_TASKQ_HIGH_WATER     26

/*
 * zb_macDataFilter's drop reasons. Beacon (4), PAN id (5) and short
 * destination address (6) have the values and meanings of the SDK's
 * RF_DROP_REASON_ list in mac_phy.c; the others are this stack's own.
 */
#define MAC_DROP_BAD_ACK_LENGTH     2
#define MAC_DROP_BAD_FRAME_TYPE     3
#define MAC_DROP_BAD_BEACON         4   /* = RF_DROP_REASON_INVALIC_BEACON */
#define MAC_DROP_FILTER_PANID       5   /* = RF_DROP_REASON_FILTER_PANID */
#define MAC_DROP_FILTER_DSTADDR     6   /* = RF_DROP_REASON_FILTER_DSTADDR */
#define MAC_DROP_FILTER_DSTEXTADDR  7
#define MAC_DROP_NO_DST_ADDR        8
#define MAC_DROP_BAD_LENGTH         9

/* The radio reports a length including the FCS; 3 and 129 are the extremes. */
#define MAC_FRAME_LEN_MIN           3
#define MAC_FRAME_LEN_MAX           129

/* An acknowledgement: frame control, sequence number and FCS. */
#define MAC_ACK_FRAME_LEN           5

#define MAC_HDR_AFTER_SEQ_NUM       3   /* frame control (2) + sequence (1) */
#define MAC_HDR_AFTER_DST_PANID     5

/*
 * The transmit state machine's timings: one symbol of the 2.4 GHz PHY, in
 * which the PIB's macAckWaitDuration is given, and the backoff period
 * (aUnitBackoffPeriod, 20 symbols).
 */
#define MAC_SYMBOL_US 16
#define MAC_BACKOFF_PERIOD_US 320

/*
 * The transmit state, its one-shot timer and the transmit ring, zero at
 * boot (mac_state_data.h).
 */
mac_trxVars_t mac_trx_vars __attribute__((aligned(4)));
mac_timerEvt_t g_macTimerEvt __attribute__((aligned(4)));
void *g_pTxQueue;
u8 tx_fifo_rptr;
u8 tx_fifo_wptr;

/*
 * The length of one CSMA-CA backoff (IEEE 802.15.4-2006, 7.5.1.4, step 2),
 * in microseconds: a random whole number of unit backoff periods in
 * 0..2^be - 1. The low be bits of the random word rnd give the count, which
 * is uniform over the range because its size is a power of two. be is at
 * most macMaxBE, 8.
 */
static u32 mac_csmaBackoffUs(u8 be, u32 rnd)
{
	return (rnd & ((1u << be) - 1)) * MAC_BACKOFF_PERIOD_US;
}

/*
 * The acknowledgement wait has run out: post ACK_RETRY to the transmit state
 * machine. Returns -1, so that a missed acknowledgement is reported once.
 */
s32 mac_ackWaitingTimerCb(void *arg)
{
	tl_zbTaskPost(mac_trxTask, (void *)MAC_TX_EV_ACK_RETRY);

	return -1;
}

/*
 * Release the transmit ring entry just sent: advance the ring's read index.
 * Interrupts are off around the increment because the radio interrupt also
 * reads the ring, and a read-modify-write of one byte has windows in it.
 */
void free_tx_buff(void)
{
	u32 saved = drv_disable_irq();

	tx_fifo_rptr++;

	drv_restore_irq(saved);
}

/*
 * The transmit interrupt did not arrive within MAC_TX_IRQ_TIMEOUT_US: the
 * one-shot timer armed when the frame was handed to the radio has fired.
 * Drop the busy bit by hand, force the radio back to receive, and post
 * SEND_FAIL to the transmit state machine. Returns -1.
 */
s32 mac_waitTxIrqCb(void *arg)
{
	rf_busyFlag &= ~TX_BUSY;

	rf_setTrxState(RF_STATE_RX);

	tl_zbTaskPost(mac_trxTask, (void *)MAC_TX_EV_SEND_FAIL);

	return -1;
}

/*
 * The next descriptor to send, or null if the ring is empty (read index equal
 * to write index). The indices run free and are masked on use, which works
 * because the queue size is a power of two.
 */
void *get_next_data(void)
{
	if (tx_fifo_wptr == tx_fifo_rptr) {
		return 0;
	}

	return (u8 *)g_pTxQueue
	       + ((tx_fifo_rptr & (MAC_TX_QUEUE_SIZE - 1))
	          << MAC_TX_QUEUE_ENTRY_SHIFT);
}

/*
 * A transmission is over: give the ring entry back, cancel the one-shot
 * timer, and clear the transmit state. The entry is released before the
 * clear, which is what forgets that a frame was in flight.
 * txQueueEntryRetained would keep the entry, but nothing sets it, so the
 * entry is always released.
 */
void mac_resetTx_info(void)
{
	if (!mac_trx_vars.txQueueEntryRetained) {
		free_tx_buff();
	}

	g_macTimerEvt.armed = 0;

	memset(&mac_trx_vars, 0, sizeof(mac_trx_vars));
}

/*
 * Start of day for the transmit path: clear the transmit state, point the
 * ring at its storage (g_txQueue, sized by the configuration) and initialise
 * the radio. The ring's entries are left as they are; with both indices zero
 * none is reachable until one is written.
 */
void mac_trxInit(void)
{
	memset(&mac_trx_vars, 0, sizeof(mac_trx_vars));

	g_pTxQueue = g_txQueue;

	rf_init();
}

/*
 * Hand the next queued frame to the transmit state machine, if now is a good
 * time. Called at every opportunity, so an empty ring is the common case.
 *
 * Two things stop it. A transmission already in flight (a non-zero state).
 * And a live indirect-data timer: this device is waiting for a frame its
 * parent said it holds, or for an association response, and the queue waits
 * until that ends.
 *
 * The argument is not read; the function has the task-callback signature
 * because mac_indirect_data.c posts it as a task.
 */
void mac_trigger_tx(void *arg)
{
	void *pDesc;

	if (mac_trx_vars.state) {
		return;
	}

	if (g_zbMacCtx.indirectData.timer) {
		return;
	}

	pDesc = get_next_data();

	if (!pDesc) {
		return;
	}

	mac_trx_vars.pCurTxDesc = pDesc;

	mac_trxTask(0);
}

/*
 * Poll the transmit path's one-shot timer (from the MAC task) and run its
 * callback once it has expired.
 *
 * The deadline test is a subtraction and an unsigned comparison against
 * 0x80000000, not `tick >= expireTime': the difference is read as a signed
 * offset, so the test survives the tick counter wrapping.
 *
 * The callback runs with interrupts off, and the armed flag is cleared after
 * it returns, so a callback that re-armed this timer would have its flag
 * cleared; the callbacks re-arm through the event system instead.
 */
void zb_macTimerEventProc(void)
{
	u32 saved;

	if (!g_macTimerEvt.armed) {
		return;
	}

	if ((g_macTimerEvt.expireTime - reg_system_tick) <= 0x80000000u) {
		return;
	}

	saved = drv_disable_irq();

	if (g_macTimerEvt.pFunc) {
		g_macTimerEvt.pFunc();
	}

	g_macTimerEvt.armed = 0;

	drv_restore_irq(saved);
}

/*
 * The end of a CSMA-CA backoff (hardware timer callback, or called directly
 * after a backoff of zero periods): assess the channel and transmit, or post
 * CSMA_BUSY to the transmit state machine, which backs off again or gives
 * up (IEEE 802.15.4-2006, 7.5.1.4, steps 3 and 4). arg is the descriptor and
 * is not read. Returns -1 on every path: the timer must not fire again.
 * rf_performCCA also records the sample rfInitTimerCb adapts the CCA
 * threshold from.
 *
 * The interrupt mask is released between starting the transmission and
 * arming the transmit-interrupt timer, so the transmit interrupt is not held
 * off. If the one-shot timer turns out to be armed already, an exception is
 * posted and nothing is armed; the frame has already gone to the radio.
 * rf_busyFlag is volatile: the radio interrupt writes it too.
 */
s32 mac_csmaStart(void *arg)
{
	u32 saved;

	saved = drv_disable_irq();

	if (unlikely(rf_performCCA() != PHY_CCA_IDLE)) {
		drv_restore_irq(saved);

		tl_zbTaskPost(mac_trxTask, (void *)MAC_TX_EV_CSMA_BUSY);

		return -1;
	}

	if (rf_busyFlag & TX_ACKPACKET) {
		rf_busyFlag &= ~TX_ACKPACKET;
	}

	mac_trx_vars.state = MAC_TX_UNDERWAY;

	rf_busyFlag |= TX_BUSY;

	rf802154_tx();

	drv_restore_irq(saved);

	saved = drv_disable_irq();

	if (g_macTimerEvt.armed) {
		sys_exceptionPost(MAC_CSMA_START_LINE,
		                  SYS_EXCEPTTION_ZB_MAC_TRX_TASK);
	} else {
		/* The timer's callback takes no argument; this one ignores its own. */
		g_macTimerEvt.pFunc = (s32 (*)(void))mac_waitTxIrqCb;

		g_macTimerEvt.expireTime =
			reg_system_tick + sysTimerPerUs * MAC_TX_IRQ_TIMEOUT_US;

		g_macTimerEvt.armed = 1;
	}

	drv_restore_irq(saved);

	return -1;
}

/*
 * A transmission has finished: report it, put the radio back where it
 * belongs, and start the next frame if there is one.
 *
 * The transmit state is released first: the confirm can reach NWK, which
 * may queue another frame at once.
 *
 * A successful transmission becomes a pending one if its acknowledgement had
 * the frame pending bit set: the far side holds a frame for this device, and
 * FRAME_PENDING tells the layer above to expect it.
 *
 * The receiver goes off only when nothing is expected: this device does not
 * listen when idle (macRxOnWhenIdle clear), the MAC is in its normal state,
 * and this is not a data request (poll) answered with frame pending, whose
 * frame is still to come.
 *
 * A frame that came off the pending-data queue is reported back to it
 * (macDataPendingListManage), which owns the buffer; anything else goes to
 * the MAC's confirm routing (tl_zbMaxTxConfirmCb).
 *
 * The next frame is started only when this confirm was not a pending one, so
 * that it does not delay the frame the far side is about to send.
 */
void mac_sendTxCnf(mac_txDesc_t *pDesc)
{
	u8 handle;
	u8 pending = 0;

	mac_resetTx_info();

	handle = ((zb_buf_t *)pDesc->pBuf)->hdr.handle;

	if (pDesc->status == MAC_SUCCESS && pDesc->framePending) {
		pDesc->status = MAC_STA_FRAME_PENDING;

		pending = 1;
	}

	if (!g_zbInfo.macPib.rxOnWhenIdle
	   && g_zbMacCtx.status == ZB_MAC_STATE_NORMAL) {
		if (!pending
		   || (handle != MAC_TX_HANDLE_DATA_REQ
		       && handle != MAC_TX_HANDLE_DATA_REQ_POLL)) {
			rf_setTrxState(RF_STATE_OFF);
		}
	}

	if (pDesc->pPendingEntry) {
		macDataPendingListManage(pDesc->pPendingEntry, pDesc->status);
	} else {
		tl_zbMaxTxConfirmCb(pDesc->pBuf, pDesc->status);
	}

	if (!pending && tx_fifo_wptr != tx_fifo_rptr) {
		mac_trigger_tx(0);
	}
}

/*
 * Queue a frame for transmission: pData/len is the built MAC frame in pBuf,
 * txOption non-zero asks for an acknowledgement, and pPendingEntry is the
 * pending-data queue entry the frame is sent for (null for a direct
 * frame). Returns MAC_SUCCESS, MAC_STA_FRAME_TOO_LONG, or RET_NO_FREE_BUFFER
 * when the ring is full -- a stack status, not a MAC one.
 *
 * A PHY frame length is seven bits (aMaxPHYPacketSize, 127), so a length
 * with its top bit set cannot be sent; that is checked before the ring is
 * touched. The ring is full when the free-running indices differ by its
 * size, computed in eight bits so that it stays right across the wrap.
 *
 * The write index is advanced while interrupts are still off, and the
 * descriptor filled in after: the radio interrupt only reaches entries
 * behind the read index, and this one cannot be reached until the state
 * machine takes it. The acknowledgement request goes into the low nibble of
 * the descriptor's first byte, leaving the high nibble (frame pending) to
 * the acknowledgement path. The sequence number is copied out of the frame
 * (byte 2, after the frame control), so the descriptor cannot disagree with
 * what goes on the air.
 *
 * mac_trigger_tx is called on every path, the failures included: the ring
 * may hold frames the state machine has not been told about.
 */
u8 tl_zbMacTx(void *pBuf, u8 *pData, u8 len, u8 txOption,
              mac_pendingEntry_t *pPendingEntry)
{
	mac_txDesc_t *pDesc;
	u32 saved;
	u8  status;

	if (unlikely((s8)len < 0)) {
		mac_trigger_tx(0);

		return MAC_STA_FRAME_TOO_LONG;
	}

	saved = drv_disable_irq();

	if ((u8)(tx_fifo_wptr - tx_fifo_rptr) >= MAC_TX_QUEUE_SIZE) {
		drv_restore_irq(saved);

		status = RET_NO_FREE_BUFFER;
	} else {
		pDesc = (mac_txDesc_t *)((u8 *)g_pTxQueue
		        + ((tx_fifo_wptr & (MAC_TX_QUEUE_SIZE - 1))
		           << MAC_TX_QUEUE_ENTRY_SHIFT));

		tx_fifo_wptr++;

		drv_restore_irq(saved);

		status = RET_NO_FREE_BUFFER;

		if (pDesc) {
			pDesc->pBuf = pBuf;

			pDesc->ackRequired = (txOption != 0);

			pDesc->frameLen = len;

			pDesc->pMacFrame = pData;

			pDesc->seqNum = pData[2];

			pDesc->pPendingEntry = pPendingEntry;

			status = MAC_SUCCESS;
		}
	}

	mac_trigger_tx(0);

	return status;
}

/*
 * What zb_macDataRecvHander leaves at the front of a received frame's
 * buffer for mac_rxDataParse.
 */
typedef struct {
	u8 *pFrame;                 /* +0 */
	u32 timestamp;              /* +4 */
	s8  rssi;                   /* +8 */
	u8  frameLen;               /* +9 */
} mac_rxRaw_t;

/*
 * A frame has arrived (a task posted by zb_macDataRecvHander): decide
 * whether the stack wants it, and if so turn the buffer into the internal
 * receive indication and hand it to tl_zbPhyIndication.
 *
 * The indication is built over the raw form zb_macDataRecvHander left, which
 * has the frame pointer and the timestamp the other way round, so everything
 * is read into locals before anything is written.
 *
 * The RSSI is kept twice: in the buffer header, where it lasts as long as the
 * buffer, and turned into the link quality the indication carries.
 *
 * A frame no longer than its own header carries nothing and is dropped. The
 * scans filter what gets through: an energy scan takes no frames at all, an
 * active or passive scan only beacons, and an orphan scan only the
 * coordinator realignment command. Any other state takes every frame.
 *
 * The source address is copied by mode: eight bytes when extended, the
 * halfword when short.
 */
void mac_rxDataParse(void *arg)
{
	mac_rxRaw_t          *pRaw = arg;
	tl_zb_mac_data_ind_t *pInd = arg;
	tl_zb_mac_mhr_t mhr;
	u8   *pFrame;
	u32   timestamp;
	u8    frameLen;
	u8    lqi;
	u8    hdrLen;
	u8    frameCtrl0;
	u8    frameType;
	u8    accept;

	((zb_buf_t *)arg)->hdr.rssi = pRaw->rssi;

	lqi = rf_getLqi(pRaw->rssi);

	timestamp = pRaw->timestamp;
	frameLen  = pRaw->frameLen;
	pFrame    = pRaw->pFrame;

	frameCtrl0 = pFrame[0];

	hdrLen = tl_zbMacHdrParse(&mhr, pFrame);

	if (frameLen <= hdrLen || g_zbMacCtx.status == ZB_MAC_STATE_ED_SCAN) {
		zb_buf_free(arg);

		return;
	}

	frameType = frameCtrl0 & MAC_FCF_FRAME_TYPE;

	accept = 1;

	/*
	 * The scan filters. During an orphan scan most frames heard are not the
	 * realignment.
	 */
	switch (g_zbMacCtx.status) {
	case ZB_MAC_STATE_ACTIVE_SCAN:
	case ZB_MAC_STATE_PASSIVE_SCAN:
		accept = (frameType == MAC_FRAME_BEACON);
		break;
	case ZB_MAC_STATE_ORPHAN_SCAN:
		accept = 0;
		if (unlikely(frameType == MAC_FRAME_COMMAND)) {
			accept = (pFrame[hdrLen] == MAC_CMD_COORDINATOR_REALIGNMENT);
		}
		break;
	default:
		break;
	}

	if (!accept) {
		zb_buf_free(arg);

		return;
	}

	pInd->timestamp = timestamp;
	pInd->msdu = pFrame;

	pInd->lqi = lqi;
	pInd->msduLength = frameLen;
	pInd->channel = rf_getChannel();

	pInd->srcPanId = mhr.srcPanId;
	pInd->srcAddrMode = mhr.srcAddrMode;

	if (mhr.srcAddrMode == ZB_ADDR_64BIT_DEV) {
		memcpy(pInd->srcAddr.extAddr, mhr.srcAddr.extAddr,
		       sizeof(pInd->srcAddr.extAddr));
	} else {
		pInd->srcAddr.shortAddr = mhr.srcAddr.shortAddr;
	}

	tl_zbPhyIndication(pInd, &mhr, hdrLen);
}

/*
 * The radio's transmit interrupt has fired (rf_tx_irq_handler, mac_phy.c):
 * the frame is out. Wake the transmit state machine with SEND_SUCC, the
 * counterpart of mac_waitTxIrqCb's SEND_FAIL.
 */
void zb_macDataSendHander(void)
{
	mac_trxTask((void *)MAC_TX_EV_SEND_SUCC);
}

/*
 * A frame came off the radio and passed zb_macDataFilter (called from the
 * receive interrupt, so it runs from RAM). pRaw is the receive buffer, pData
 * and len the frame, fAck the filter's verdict that it is an
 * acknowledgement.
 *
 * An acknowledgement never reaches the stack. It wakes the transmit state
 * machine only if that is waiting for one (MAC_TX_WAIT_ACK) and the sequence
 * number matches the frame sent; either way the buffer is freed here. The
 * wake-up is a single packed word, the callback's only argument:
 *
 *     31..24  the sequence number that matched
 *     23..16  the frame pending bit, in place as bit 4 of the frame-control
 *             byte, not normalised to 0 or 1
 *     15..8   the RSSI, as an unsigned byte
 *      7..0   MAC_TX_EV_ACK_RECV
 *
 * Any other frame gets the mac_rxRaw_t written in front of it -- frame
 * pointer, timestamp, RSSI, and the length less the FCS -- in the room
 * tl_phyRxBufTozbBuf left, and mac_rxDataParse is posted for it. That is the
 * one place a good frame can be dropped: with more than
 * MAC_RX_TASKQ_HIGH_WATER of the user task queue's 32 slots taken, the
 * buffer is freed instead, so that a burst of traffic cannot fill the queue
 * and starve everything else. RX_BUSY is cleared before that check; nothing
 * in this stack sets it.
 */
RAM_CODE(zb_macDataRecvHander)
void zb_macDataRecvHander(u8 *pRaw, u8 *pData, u8 len, u8 fAck,
                          u32 timestamp, s8 rssi)
{
	mac_rxRaw_t *pInd = tl_phyRxBufTozbBuf(pRaw);

	if (fAck) {
		u8 frameCtrl0 = pData[0];
		u8 seqNum     = pData[MAC_HDR_SEQ_NUM_OFFSET];

		if (unlikely(mac_trx_vars.state == MAC_TX_WAIT_ACK)
		   && mac_trx_vars.txSeqNum == seqNum) {
			s32 ackInfo = ((frameCtrl0 & MAC_FCF_FRAME_PENDING) << 16)
			            | (s32)((u32)mac_trx_vars.txSeqNum << 24);

			mac_trxTask((void *)((u32)ackInfo
			                     | MAC_TX_EV_ACK_RECV
			                     | ((u32)(u8)rssi << 8)));
		}

		zb_buf_free(pInd);

		return;
	}

	pInd->pFrame     = pData;
	pInd->frameLen   = len - MAC_FCS_LEN;
	pInd->timestamp  = timestamp;
	pInd->rssi       = rssi;

	rf_busyFlag &= ~RX_BUSY;

	if (tl_zbUserTaskQNum() > MAC_RX_TASKQ_HIGH_WATER) {
		zb_buf_free(pInd);

		return;
	}

	tl_zbTaskPost(mac_rxDataParse, pInd);
}

/*
 * Decide what to do with a frame that just came off the radio. Called from
 * the receive interrupt, before the acknowledgement turnaround, so it runs
 * from RAM. Returns where the source address starts (or null), sets *pDrop
 * to a drop reason (MAC_DROP_*) if the frame is to be dropped, and sets
 * *pfAck if it is the acknowledgement the transmit path is waiting for.
 *
 * A length outside 3..129 is dropped (and counted in g_sysDiags). Only while
 * the transmit path waits for an acknowledgement is an incoming one
 * accepted, and only at five bytes; at any other time an acknowledgement is
 * dropped as a frame type this filter does not pass on.
 *
 * A beacon is accepted only with frame control exactly "beacon, no
 * destination, short or extended source": a first byte of zero and a second
 * of 0x80 or 0xc0. It returns null either way; a beacon is parsed later.
 *
 * For data and command frames a cursor walks the header past each field
 * present, to the source address. Two filters reject a well-formed frame
 * (IEEE 802.15.4-2006, 7.5.6.2, third-level filtering), each accepting the
 * broadcast value as well as this device's own:
 *
 *   the destination PAN id, unless it is 0xffff or macPANId;
 *   the destination address, unless it is 0xffff or macShortAddress, or for
 *   extended addressing all eight bytes of this device's IEEE address.
 *
 * A frame with no destination address is dropped (MAC_DROP_NO_DST_ADDR). A
 * destination addressing mode of 1, which the standard reserves, matches
 * none of the tests and is accepted with no drop reason and a cursor not
 * advanced past any destination address.
 */
RAM_CODE(zb_macDataFilter)
u8 *zb_macDataFilter(u8 *pData, u8 len, u8 *pDrop, u8 *pfAck)
{
	u8  frameCtrl0 = pData[0];
	u8  frameCtrl1 = pData[1];
	u8 *pCursor;
	u8  frameType;
	u8  dstAddrMode;
	u8  panIdRejected;

	if ((u8)(len - MAC_FRAME_LEN_MIN) > MAC_FRAME_LEN_MAX - MAC_FRAME_LEN_MIN) {
		*pDrop = MAC_DROP_BAD_LENGTH;

		g_sysDiags.phyLengthError++;

		return 0;
	}

	if (mac_trx_vars.state == MAC_TX_WAIT_ACK
	   && (frameCtrl0 & MAC_FCF_FRAME_TYPE) == MAC_FRAME_ACKNOWLEDGMENT) {
		if (len != MAC_ACK_FRAME_LEN) {
			*pDrop = MAC_DROP_BAD_ACK_LENGTH;

			return 0;
		}

		*pfAck = 1;

		return 0;
	}

	frameType = frameCtrl0 & MAC_FCF_FRAME_TYPE;

	if (frameType > MAC_FRAME_COMMAND) {
		*pDrop = MAC_DROP_BAD_FRAME_TYPE;

		return 0;
	}

	if (frameType == MAC_FRAME_BEACON) {
		if (frameCtrl0 != 0) {
			*pDrop = MAC_DROP_BAD_BEACON;
		} else if (frameCtrl1 != MAC_FCF_SRC_ADDR_EXT
		         && frameCtrl1 != MAC_FCF_SRC_ADDR_SHORT) {
			*pDrop = MAC_DROP_BAD_BEACON;
		}

		return 0;
	}

	pCursor       = pData + MAC_HDR_AFTER_SEQ_NUM;
	dstAddrMode   = frameCtrl1 & MAC_FCF_DST_ADDR_BIT;
	panIdRejected = 0;

	if (dstAddrMode) {
		u16 dstPanId = *(u16 *)(pData + MAC_HDR_AFTER_SEQ_NUM);

		pCursor = pData + MAC_HDR_AFTER_DST_PANID;

		/* Both tests are evaluated and their results ANDed. */
		u8 notBroadcast = (dstPanId != MAC_PAN_ID_BROADCAST);
		u8 notOurs      = (dstPanId != g_zbInfo.macPib.panId);

		panIdRejected = notBroadcast & notOurs;
	}

	if (frameCtrl1 & MAC_FCF_SRC_ADDR_BIT) {
		if (!(frameCtrl0 & MAC_FCF_INTRA_PAN_BIT)) {
			pCursor += 2;
		}
	}

	if (panIdRejected) {
		*pDrop = MAC_DROP_FILTER_PANID;

		return 0;
	}

	if (dstAddrMode == MAC_FCF_DST_ADDR_SHORT) {
		u16 dstAddr = *(u16 *)(pData + MAC_HDR_AFTER_DST_PANID);

		if (dstAddr != MAC_SHORT_ADDR_BROADCAST
		   && dstAddr != g_zbInfo.macPib.shortAddress) {
			*pDrop = MAC_DROP_FILTER_DSTADDR;
		}

		pCursor += 2;

		return pCursor;
	}

	if (dstAddrMode == MAC_FCF_DST_ADDR_EXT) {
		u16 *pDstAddr = (u16 *)(pData + MAC_HDR_AFTER_DST_PANID);
		u16 *pMyAddr  = (u16 *)g_zbInfo.macPib.extAddress;

		if (pDstAddr[0] != pMyAddr[0] || pDstAddr[1] != pMyAddr[1]
		   || pDstAddr[2] != pMyAddr[2] || pDstAddr[3] != pMyAddr[3]) {
			*pDrop = MAC_DROP_FILTER_DSTEXTADDR;
		}

		pCursor += 8;

		return pCursor;
	}

	if (dstAddrMode == 0) {
		*pDrop = MAC_DROP_NO_DST_ADDR;
	}

	return pCursor;
}

/*
 * Is anything waiting in the transmit ring? The two byte pointers run free,
 * so the ring is non-empty exactly when they differ.
 */
u8 mac_data_pending(void)
{
	return (tx_fifo_wptr != tx_fifo_rptr);
}

/* The transmit state machine's current state (mac_trx_api.h). */
u8 mac_getTrxState(void)
{
	return mac_trx_vars.state;
}

/*
 * Is the MAC busy (mac_trx_api.h)? It is during an active, passive or
 * orphan scan, while an indirect-data timer is armed, while a frame is in
 * flight, and while the transmit ring still holds frames.
 */
bool tl_zbMacStateBusy(void)
{
	if (g_zbMacCtx.status == ZB_MAC_STATE_ACTIVE_SCAN
	   || g_zbMacCtx.status == ZB_MAC_STATE_PASSIVE_SCAN
	   || g_zbMacCtx.status == ZB_MAC_STATE_ORPHAN_SCAN) {
		return TRUE;
	}

	if (g_zbMacCtx.indirectData.timer) {
		return TRUE;
	}

	if (mac_trx_vars.state != MAC_TX_IDLE) {
		return TRUE;
	}

	return mac_data_pending();
}

/*
 * The transmit state machine. arg is a packed event word: the event
 * (mac_txEvt_t) in byte 0 and, for ACK_RECV, the acknowledgement's RSSI in
 * byte 1 and its frame pending bit in byte 2. The descriptor being sent is
 * captured on entry.
 *
 *   IDLE or RETRY + NEW_DATA: start unslotted CSMA-CA (IEEE 802.15.4-2006,
 *     7.5.1.4). From IDLE, record the frame's sequence number and
 *     acknowledgement request, reset the retry count and load the frame into
 *     the radio; a retry reuses the loaded frame. NB = 0, BE = macMinBE, then
 *     a backoff.
 *   CSMA + CSMA_BUSY: the channel was busy. NB and BE are raised, BE no
 *     higher than macMaxBE; once NB exceeds macMaxCSMABackoffs the frame is
 *     confirmed CHANNEL_ACCESS_FAILURE, otherwise another backoff follows.
 *
 *   A backoff waits a random number of unit backoff periods in 0..2^BE - 1
 *   (mac_csmaBackoffUs) on hardware timer 3 before the channel assessment,
 *   the first assessment included; a draw of zero assesses at once. Should
 *   the timer refuse, an exception is posted and the frame is confirmed
 *   CHANNEL_ACCESS_FAILURE, so the transmit path does not stall.
 *
 *   UNDERWAY + SEND_SUCC: the frame is out. Without an acknowledgement
 *     request it is confirmed SUCCESS; with one, the one-shot timer is armed
 *     for macAckWaitDuration and the state becomes WAIT_ACK.
 *   UNDERWAY + SEND_FAIL: the transmit interrupt never came; confirmed
 *     MAC_TX_ABORTED.
 *   WAIT_ACK + ACK_RECV: confirmed SUCCESS, with the acknowledgement's frame
 *     pending bit and RSSI recorded.
 *   WAIT_ACK + ACK_RETRY: retry from CSMA-CA while macMaxFrameRetries
 *     allows, otherwise confirm NO_ACK with an RSSI of -110.
 *
 * Any other combination is ignored. The one-shot timer's armed flag says
 * which wait it is (1: the transmit interrupt, 2: the acknowledgement), and
 * an event that does not match the wait is ignored.
 */
void mac_trxTask(void *arg)
{
	u32 packedEvent = (u32)arg;
	u8 event = packedEvent;
	mac_txDesc_t *desc = mac_trx_vars.pCurTxDesc;
	u8 state = mac_trx_vars.state;
	u32 saved, delay;
	u8 previous;

	if ((state == MAC_TX_IDLE || state == MAC_TX_RETRY) && event == MAC_TX_EV_NEW_DATA) {
		if (state == MAC_TX_IDLE) {
			mac_trx_vars.txSeqNum = desc->seqNum;
			mac_trx_vars.ackRequired = desc->ackRequired;
			mac_trx_vars.retryCount = 0;
			rf802154_tx_ready(desc->pMacFrame, desc->frameLen);
		}
		mac_trx_vars.backoffCount = 0;
		mac_trx_vars.backoffExponent = g_zbInfo.macPib.minBe;
		mac_trx_vars.state = MAC_TX_CSMA;
		mac_trx_vars.unusedAfterState = 0;

		/* A backoff and CCA; also entered from the CSMA-busy case below. */
	csma_backoff:
		if (rf_TrxStateGet() != RF_STATE_RX) {
			rf_setTrxState(RF_STATE_RX);
		}
		delay = mac_csmaBackoffUs(mac_trx_vars.backoffExponent, drv_u32Rand());
		if (!delay) {
			mac_csmaStart(desc);
		} else if (drv_hwTmr_set(3, delay, mac_csmaStart, desc)) {
			sys_exceptionPost(294, 33);
			mac_trx_vars.state = MAC_TX_DONE;
			desc->status = MAC_STA_CHANNEL_ACCESS_FAILURE;
			mac_sendTxCnf(desc);
		}
		return;
	}
	if (state == MAC_TX_CSMA) {
		if (event == MAC_TX_EV_CSMA_BUSY) {
			mac_trx_vars.backoffCount++;
			mac_trx_vars.backoffExponent = mac_trx_vars.backoffExponent < g_zbInfo.macPib.maxBe
				? mac_trx_vars.backoffExponent + 1 : g_zbInfo.macPib.maxBe;
			if (mac_trx_vars.backoffCount > g_zbInfo.macPib.maxCsmaBackoffs) {
				g_sysDiags.macTxCcaFail++;
				mac_trx_vars.state = MAC_TX_DONE;
				desc->status = MAC_STA_CHANNEL_ACCESS_FAILURE;
				mac_sendTxCnf(desc);
				return;
			}
			goto csma_backoff;
		}
		return;
	}
	if (state == MAC_TX_UNDERWAY) {
		if (event == MAC_TX_EV_SEND_SUCC) {
			if (g_macTimerEvt.armed != 1) {
				return;
			}
			g_macTimerEvt.armed = 0;
			if (mac_trx_vars.ackRequired) {
				mac_trx_vars.state = MAC_TX_WAIT_ACK;
				saved = drv_disable_irq();
				if (g_macTimerEvt.armed) {
					sys_exceptionPost(104, 35);
				} else {
					g_macTimerEvt.pFunc = (s32 (*)(void))mac_ackWaitingTimerCb;
					g_macTimerEvt.expireTime = reg_system_tick + sysTimerPerUs * MAC_SYMBOL_US
					* g_zbInfo.macPib.ackWaitDuration;
					g_macTimerEvt.armed = 2;
				}
				drv_restore_irq(saved);
			} else {
				mac_trx_vars.state = MAC_TX_DONE;
				desc->status = 0;
				tl_zbTaskPost((void (*)(void *))mac_sendTxCnf, desc);
			}
		} else if (event == MAC_TX_EV_SEND_FAIL) {
			mac_trx_vars.state = MAC_TX_DONE;
			desc->status = MAC_TX_ABORTED;
			g_sysDiags.macTxIrqTimeoutCnt++;
			mac_sendTxCnf(desc);
		}
		return;
	}
	if (state == MAC_TX_WAIT_ACK) {
		if (event == MAC_TX_EV_ACK_RECV) {
			if (g_macTimerEvt.armed != 2) {
				return;
			}
			g_macTimerEvt.armed = 0;
			if ((u8)(packedEvent >> 16)) {
				desc->framePending = 1;
			} else {
				desc->framePending = 0;
			}
			mac_trx_vars.state = MAC_TX_DONE;
			desc->status = 0;
			((zb_buf_t *)desc->pBuf)->hdr.rssi = packedEvent >> 8;
			mac_sendTxCnf(desc);
		} else if (event == MAC_TX_EV_ACK_RETRY) {
			previous = mac_trx_vars.retryCount++;
			if (previous < g_zbInfo.macPib.frameRetryNum) {
				g_sysDiags.macTxUcastRetry++;
				mac_trx_vars.state = MAC_TX_RETRY;
				tl_zbTaskPost(mac_trxTask, 0);
			} else {
				g_sysDiags.macTxUcastFail++;
				mac_trx_vars.state = MAC_TX_DONE;
				desc->status = MAC_STA_NO_ACK;
				((zb_buf_t *)desc->pBuf)->hdr.rssi = -110;
				mac_sendTxCnf(desc);
			}
		}
	}
	return;
}
