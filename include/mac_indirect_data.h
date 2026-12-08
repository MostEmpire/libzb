/*
 * mac_indirect_data.h -- MAC indirect transmission.
 *
 * Declares what libzb/mac_indirect_data.c provides: the pending-data queue a
 * parent keeps for its sleeping children (adding, searching, expiring and
 * sending its entries), and the data request command a child sends its
 * parent to poll for them. The types are in mac_indirect.h.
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

#ifndef MAC_INDIRECT_DATA_H
#define MAC_INDIRECT_DATA_H
#include "fw.h"
#include "mac_indirect.h"   /* mac_pendAddr_t, mac_pendingEntry_t,
                               zb_mlme_data_req_cmd_t */

u8   macDataPending(void *pBuf, mac_pendAddr_t addr);
void macDataPendingListManage(mac_pendingEntry_t *pEntry, u8 status);
void macDataPendingListProc(void *arg);
void macIndirPeriodic(void);
u8   tl_zbMacPendingDataCheck(u8 addrMode, u8 *pAddr, u8 fromRxIrq);
s8   tl_zbMacPendingDataSearch(u8 addrMode, u8 *pAddr);

u8   tl_zbMacMlmeDataRequestCmdSend(zb_mlme_data_req_cmd_t *pAddrInfo,
                                    void *pBuf, u8 handle);
void tl_zbMacMlmeDataRequestCb(void *arg);
void tl_zbMacDataRequestStatusCheck(void *arg, u8 status);
void tl_zbMacIndirectDataTimerStart(void *cb, void *arg);
void tl_zbMacIndirectDataTimerCancel(void);
void tl_zbSwitchOffRx(void);

#endif /* MAC_INDIRECT_DATA_H */
