/*
 * mac_state_data.h -- the MAC's working state.
 *
 * Declares the MAC's global state, each object defined in the unit that
 * owns it: the transmit ring and transceiver state (mac_trx.c), the scan
 * state (mac_scan.c), the outstanding association request
 * (mac_associate.c), the application hooks (mac.c) and the head of the
 * pending-data queue (mac_indirect_data.c). The MAC's large contexts are
 * declared beside their types: g_zbInfo in zb_info.h, g_zbMacCtx in
 * zb_mac_ctx.h and g_zbNwkCtx in nwk_ctx.h.
 *
 * An alignment attribute appears here only where every unit that reads the
 * object relies on it; otherwise the declaration is plain, and a unit that
 * wants the word-aligned view redeclares the object after including this
 * header.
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

#ifndef MAC_STATE_DATA_H
#define MAC_STATE_DATA_H
#include "fw.h"
#include "mac_tx.h"         /* mac_trxVars_t, mac_timerEvt_t */
#include "mac_scan.h"       /* mac_scan_param_t */
#include "mac_receive.h"    /* mac_appIndCb_t */

/*
 * The transmit ring: g_pTxQueue points at MAC_TX_QUEUE_SIZE sixteen-byte
 * descriptors, and the two byte indices run free and are masked on use.
 */
extern void *g_pTxQueue;
extern u8 tx_fifo_rptr;
extern u8 tx_fifo_wptr;

/*
 * mac_trx_vars -- everything the transmit path remembers between the moment
 * a frame is handed to the radio and the moment it is confirmed. Twelve
 * bytes, all cleared whenever a transmission ends, successfully or not,
 * which is why mac_resetTx_info is a memset.
 *
 * mac_trxTask is the state machine that owns it: state is what it switches
 * on; backoffCount and backoffExponent are the CSMA-CA NB and BE, the
 * exponent seeded from the MAC PIB's macMinBE and capped at macMaxBE;
 * retryCount counts retries against macMaxFrameRetries; ackRequired is
 * copied from the descriptor's low nibble and decides whether an
 * acknowledgement is waited for; txSeqNum is the sequence number a received
 * acknowledgement has to match.
 *
 * Word-aligned, so the clear is three word stores. Its one user, mac_trx.c,
 * relies on that.
 */
extern mac_trxVars_t mac_trx_vars __attribute__((aligned(4)));

/*
 * The one-shot timer the transmit path arms for a backoff or an
 * acknowledgement wait. zb_macTimerEventProc polls `armed', compares
 * `expireTime' against the system tick and calls `pFunc', so clearing
 * `armed' cancels a pending timer without touching the rest. Word-aligned:
 * zb_macTimerEventProc reads expireTime with a single word load.
 */
extern mac_timerEvt_t g_macTimerEvt __attribute__((aligned(4)));

/* mac_scan.h's scan state. Its one user, mac_scan.c, wants it word-aligned. */
extern mac_scan_param_t g_macScanParam __attribute__((aligned(4)));

/*
 * The channel a scan is currently on, and the channel an energy detect is
 * running on. Both are whole words, which mac_scan.c reads as words.
 */
extern u32 g_macScanChannel;
extern u32 g_macEdScanChannel;

/*
 * The buffer the association request went out in, kept so the exchange can
 * be closed when the response arrives (mac_associate.c, mac_mlme.c).
 */
extern void *associationReqOrigBuffer;

/*
 * tl_zb_mac.h: three hooks the application may register to see MAC events
 * before the stack does.
 */
extern mac_appIndCb_t *macAppIndCb;

/* The head of the indirect-transmission pending queue (mac_indirect_data.c). */
extern void *macPendingQueue_list;

#endif /* MAC_STATE_DATA_H */
