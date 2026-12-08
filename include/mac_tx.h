/*
 * mac_tx.h -- the MAC transmit path's handles, states, descriptor and timer.
 *
 * The transmit handles the MAC gives its own frames, the transceiver state
 * machine's states and events (the SDK's mac_trx_api.h enums), the
 * transceiver's working state, its one-shot timer, and the sixteen-byte
 * transmit queue entry. Object alignment is stated on each extern
 * declaration (mac_state_data.h), not on these types.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a and zigbee/mac/includes/mac_trx_api.h of the Telink
 *   Zigbee SDK, whose behaviour and declarations this file re-implements)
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

#ifndef MAC_TX_H
#define MAC_TX_H
#include "fw.h"
#include "zb_buffer_model.h"   /* zb_buf_t: what pBuf points at */
#include "mac_indirect.h"   /* mac_pendingEntry_t */

/*
 * The transmit handles the MAC gives its own frames. Each names the confirm
 * the frame is owed; mac.c's transmit-confirm routing dispatches on them.
 *
 * 227 is the beacon that answers a beacon request; mac_cr_coordinator.c
 * parks it and sends it after a random delay. 234 is the orphan
 * notification mac_scan.c sends; like a beacon request it expects a frame
 * back, not a confirm.
 */
#define MAC_TX_HANDLE_ASSOCIATE_REQ     224
#define MAC_TX_HANDLE_COMM_STATUS       225
#define MAC_TX_HANDLE_DISASSOCIATE      226
#define MAC_TX_HANDLE_BEACON            227
#define MAC_TX_HANDLE_BEACON_REQ        228
#define MAC_TX_HANDLE_ORPHAN_RESP       229
#define MAC_TX_HANDLE_COORD_REALIGN     230
#define MAC_TX_HANDLE_DATA_REQ          232
#define MAC_TX_HANDLE_DATA_REQ_POLL     233
#define MAC_TX_HANDLE_ORPHAN_NOTIFY     234

/*
 * mac_trx_api.h's transmit states and the events that drive the
 * transceiver state machine, mac_trxTask:
 *
 *   0 NEW_DATA    posted by mac_trigger_tx once the descriptor is stored;
 *                 the only event mac_trxTask tests for on its own.
 *   1 CSMA_IDLE   the channel assessment found the channel clear.
 *   2 CSMA_BUSY   the channel would not clear.
 *   3 SEND_SUCC   posted by zb_macDataSendHander, which rf_tx_irq_handler
 *                 calls when the transmit interrupt fires.
 *   4 SEND_FAIL   posted by mac_waitTxIrqCb, the timer that runs when the
 *                 transmit interrupt did not arrive within
 *                 MAC_TX_IRQ_TIMEOUT_US.
 *   5 ACK_RECV    built by zb_macDataRecvHander when a matching
 *                 acknowledgement arrives.
 *   6 ACK_RETRY   the acknowledgement timer expired and a retry is left.
 *   7 NO_ACK      the acknowledgement timer expired and the retries are
 *                 used up.
 *   8 HAVE_PENDING_DATA
 */
typedef enum {
	MAC_TX_IDLE      = 0,
	MAC_TX_CSMA      = 1,
	MAC_TX_UNDERWAY  = 2,
	MAC_TX_WAIT_ACK  = 3,
	MAC_TX_RETRY     = 4,
	MAC_TX_TIME_OUT  = 5,
	MAC_TX_DONE      = 6,
} mac_txState_t;

typedef enum {
	MAC_TX_EV_NEW_DATA          = 0,
	MAC_TX_EV_CSMA_IDLE         = 1,
	MAC_TX_EV_CSMA_BUSY         = 2,
	MAC_TX_EV_SEND_SUCC         = 3,
	MAC_TX_EV_SEND_FAIL         = 4,
	MAC_TX_EV_ACK_RECV          = 5,
	MAC_TX_EV_ACK_RETRY         = 6,
	MAC_TX_EV_NO_ACK            = 7,
	MAC_TX_EV_HAVE_PENDING_DATA = 8,
} mac_txEvt_t;

/* The transceiver's working state, mac_trx_vars (see mac_state_data.h). */
typedef struct {
	void *pCurTxDesc;           /* +0  */
	u8 state;                   /* +4  */
	u8 unusedAfterState;        /* +5, cleared on CSMA entry, never read */
	u8 backoffCount;            /* +6  */
	u8 backoffExponent;         /* +7  */
	u8 retryCount;              /* +8  */
	u8 ackRequired;             /* +9  */
	u8 txQueueEntryRetained;    /* +10 */
	u8 txSeqNum;                /* +11 */
} mac_trxVars_t;               /* 12 */

/* The MAC's one-shot timer, g_macTimerEvt (see mac_state_data.h). */
typedef struct {
	s32 (*pFunc)(void);         /* +0 */
	u32 expireTime;             /* +4 */
	u8  armed;                  /* +8 */
} mac_timerEvt_t;

/*
 * The transmit queue entry, sixteen bytes (mac_trx.c's
 * MAC_TX_QUEUE_ENTRY_SHIFT). tl_zbMacTx fills it in and mac_sendTxCnf reads
 * it back; frameLen is written from tl_zbMacTx's length argument and never
 * read.
 *
 * The first byte holds two nibbles: tl_zbMacTx clears the low four bits and
 * merges its acknowledgement request into them, leaving the high four
 * alone. mac_trxTask copies the low nibble into mac_trx_vars.ackRequired.
 * The high nibble is set when the acknowledgement says the receiver has a
 * frame pending, and turns a successful confirm into a pending one; only
 * whether it is non-zero is ever asked.
 */
typedef struct {
	u8    ackRequired  : 4;     /* +0  low nibble  */
	u8    framePending : 4;     /*     high nibble */
	u8    frameLen;             /* +1  */
	u8    status;               /* +2  */
	u8    seqNum;               /* +3  */
	void *pBuf;                 /* +4  */
	u8   *pMacFrame;            /* +8  */
	mac_pendingEntry_t *pPendingEntry;  /* +12 */
} mac_txDesc_t;                /* 16 */

#endif /* MAC_TX_H */
