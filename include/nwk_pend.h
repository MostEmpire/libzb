/*
 * nwk_pend.h -- interface of nwk_pend.c, the table of transmissions waiting
 * for a route.
 *
 * A unicast whose destination has no route is parked in this table while a
 * route discovery runs; nwk_route_disc.c sends or fails it when the discovery
 * ends. This header declares the table, its count and the functions that
 * manage it. The entry and cached-frame layouts are in nwk_pending.h.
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

#ifndef NWK_PEND_H
#define NWK_PEND_H

#include "fw.h"
#include "nwk_frame.h"
#include "nwk_pending.h"

/*
 * Defined in nwk_pend.c: sixteen 12-byte pending transmissions and the count
 * in use. nwk_pend.c reads the table through an aligned(4) view of its own.
 */
extern nwk_txDataPendEntry_t g_txDataPendTab[];
extern u8 g_txDataPendTabCnt;

void nwkTxDataPendTabInit(void);
void nwkTxDataPendTabEntryRst(nwk_txDataPendEntry_t *pEntry);
/*
 * nwk_route_disc.c declares this one itself with (u32, u32) parameters and
 * defines NWK_PEND_RTDISCFIND_OWN_DECL to suppress this prototype.
 */
#ifndef NWK_PEND_RTDISCFIND_OWN_DECL
nwk_txDataPendEntry_t *nwkTxDataPendTabEntryRtDiscFind(u16 dstAddr,
                                                       u8 routeReqId);
#endif
void nwkTxDataPendTabEntryClear(nwk_txDataPendEntry_t *pEntry);
nwk_txDataPendEntry_t *nwkTxDataPendTabEntryFind(u16 srcAddr, u16 dstAddr,
                                                 u8 handle, u8 seqNum);
void *nwkTxDataCachePacketCopy(void *pCache);
void nwkDataPendPeriodic(void);
nwk_txDataPendEntry_t *nwkTxDataPendTabEntryAdd(void *pCache,
                                                nwk_hdr_t *pNwkHdr, u8 *pData,
                                                u8 dataLen, u8 handle);

#endif /* NWK_PEND_H */
