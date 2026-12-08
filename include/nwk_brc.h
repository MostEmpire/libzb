/*
 * nwk_brc.h -- broadcast transactions.
 *
 * Declares what nwk_brc.c provides: the broadcast transaction table (the
 * Zigbee specification's BTT, 3.6.5), with which a router recognises a
 * broadcast it has already relayed, the passive acknowledgement of
 * broadcasts (a relayed broadcast is retransmitted until every neighbouring
 * router has been heard relaying it, or the retries run out), and the
 * timers that relay a broadcast after its random delay.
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

#ifndef NWK_BRC_H
#define NWK_BRC_H

#include "fw.h"
#include "nwk_broadcast.h"
#include "nwk_frame.h"

/* Defined in nwk_brc.c: the number of broadcast transaction records in use. */
extern u8 g_brcTransTabCnt;

void nwkBrcTransTabInit(void);
void nwkMsgSendCb(void *arg);
void nwkBrcTransTabEntryRst(void *pEntry);
void nwkBrcTransTabEntryClear(void *pEntry);
u8 nwkBrcCheckDevMatch(u16 dstAddr);
nwk_brcTransEntry_t *nwkBrcTransEntryFind(u16 srcAddr, u8 seqNum);
void nwkBrcMsgAllEndDevStart(void *arg);
void nwkBrcPeriodic(void);
void nwkBrcMsgPassiveAckTimeoutStart(nwk_brcTransEntry_t *pEntry);
void nwkBrcMsgAddSender(nwk_brcTransEntry_t *pEntry, u16 srcAddr);
u8 nwkBrcTimerStart(void *arg, nwk_hdr_t *pNwkHdr, u8 *pPayload, u8 len);
s32 nwkBrcMsgPassiveAckTimeoutCb(void *arg);
s32 nwkBrcMsgAllDevicesCb(void *arg);
nwk_brcTransEntry_t *nwkBrcTransEntryCreate(void *pTx, u16 srcAddr, u8 seqNum);
s32 nwkMsgSendCbDelay(void *arg);
bool nwkBrcAckFind(u16 addr, nwk_brcTransEntry_t *entry);

#endif /* NWK_BRC_H */
