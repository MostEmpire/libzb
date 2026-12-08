/*
 * mac_trx.h -- the MAC transceiver.
 *
 * Declares what libzb/mac_trx.c provides: the transmit entry point and its
 * queue, the CSMA-CA and acknowledgement-wait steps the transceiver task
 * drives, the transmit confirm, the MAC's one-shot timer, and the radio
 * interrupt's receive filter and receive/transmit handlers (called from
 * lib/mac_phy.c).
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

#ifndef MAC_TRX_H
#define MAC_TRX_H
#include "fw.h"
#include "mac_indirect.h"   /* mac_pendingEntry_t */
#include "mac_tx.h"         /* mac_txDesc_t */

void mac_trxInit(void);
u8   tl_zbMacTx(void *pBuf, u8 *pData, u8 len, u8 txOption,
                mac_pendingEntry_t *pPendingEntry);
void mac_trigger_tx(void *arg);
s32  mac_csmaStart(void *arg);
s32  mac_ackWaitingTimerCb(void *arg);
void mac_sendTxCnf(mac_txDesc_t *pDesc);
void mac_rxDataParse(void *arg);
void zb_macTimerEventProc(void);

u8  *zb_macDataFilter(u8 *pData, u8 len, u8 *pDrop, u8 *pfAck);
void zb_macDataRecvHander(u8 *pRaw, u8 *pData, u8 len, u8 fAck,
                          u32 timestamp, s8 rssi);
void zb_macDataSendHander(void);
u8   mac_data_pending(void);
bool tl_zbMacStateBusy(void);                   /* mac_trx_api.h */
u8   mac_getTrxState(void);                     /* mac_trx_api.h */

#endif /* MAC_TRX_H */
