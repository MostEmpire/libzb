/*
 * nwk_addr_conflict.h -- network address conflict detection and resolution.
 *
 * Declares what nwk_addr_conflict.c provides: detecting that two devices use
 * the same 16-bit network address (Zigbee PRO, "Address Conflict" in the
 * network layer's address management), the delayed handling that resolves
 * it, and the NWK status command (code 0x0d, address conflict) that reports
 * it to the network.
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

#ifndef NWK_ADDR_CONFLICT_H
#define NWK_ADDR_CONFLICT_H

#include "fw.h"
#include "nwk_neighbor.h"
#include "ev_timer_model.h"

/*
 * Defined in nwk_addr_conflict.c. The buffer holding the conflicting address
 * until the timer fires, and the timer itself. One of each: a second conflict
 * replaces the first rather than queueing behind it.
 */
extern void *conflictInfo;
extern ev_timer_event_t *addrConflictHandleTimer;

u8 tl_zbNwkAddrConflictDetect(void *pBuf, u16 addr, u8 *pExtAddr);
void tl_zbNwkStatusAddrConflictInd(void *pBuf);
s32 nwk_addrConflictCb(void *arg);
void tl_zbNwkAddrConflictStatusSend(u16 dstAddr, u16 conflictAddr,
                                    u8 suppressSeqNum);
void tl_zbNwkNeighborAddrConflictHandle(void *pBuf,
                                        tl_zb_normal_neighbor_entry_t *pNbr);

#endif /* NWK_ADDR_CONFLICT_H */
