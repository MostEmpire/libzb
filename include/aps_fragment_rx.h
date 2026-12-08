/*
 * aps_fragment_rx.h -- the APS fragmentation receive window.
 *
 * State for reassembling one fragmented APS transfer (Zigbee spec
 * 2.2.8.4.5): the window of blocks being received, kept as two slots, and
 * the transfer-wide bookkeeping around them. aps_data.c owns the object and
 * all the functions.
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

#ifndef APS_FRAGMENT_RX_H
#define APS_FRAGMENT_RX_H
#include "fw.h"

/*
 * The slot state, the seven-bit field at +35 of a slot. The top bit of that
 * byte is a separate flag that records whether the window ack was sent.
 */
#define APS_FRAGMENT_SLOT_STATE_FILLING 1       /* blocks arriving */
#define APS_FRAGMENT_SLOT_STATE_RCVING  2       /* window being acknowledged */

struct aps_data_ind_s;

/* One window of up to eight received blocks. */
typedef struct {
	struct aps_data_ind_s *pBlock[8]; /* +0  */
	u8    blockCnt;             /* +32 */
	u8    firstBlock;
	u8    ackBitfield;
	u8    state   : 7;          /* +35, bits 0-6 */
	u8    ackSent : 1;          /* +35, bit 7: window ack sent */
} aps_fragment_rcv_slot_t;     /* 36 */

/* The transfer being reassembled. */
typedef struct {
	void *pTimer;               /* +0  */
	u8   *pBuf;                 /* +4  */
	aps_fragment_rcv_slot_t slot[2]; /* +8 */
	u16   blockSize;            /* +80 */
	u16   sourceAddr;
	u8    apsCounter;
	u8    blockNum;             /* +85 */
	u8    blockRcvd;            /* +86 */
	u8    nextBlock;
	u8    timeoutCnt;           /* +88 */
	u8    inUse;                /* +89 */
} aps_fragment_rcv_win_t;

/* Defined 4-aligned in aps_data.c, its only reader. */
extern aps_fragment_rcv_win_t g_apsDataFragmentRcvWin __attribute__((aligned(4)));

/* aps_data.c */
void apsRcvingWindowHandling(aps_fragment_rcv_slot_t *pSlot);
void apsDataFragmentRcvWinClear(void);
s32  aps_data_fragment_process_timeout(void *arg);

#endif /* APS_FRAGMENT_RX_H */
