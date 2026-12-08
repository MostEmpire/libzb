/*
 * nwk_route_disc.h -- interface of nwk_route_disc.c, NWK route discovery.
 *
 * Declares the route discovery table, its count, the route request id
 * counter and the concentrator's many-to-one discovery timer, and the
 * functions nwk_route_disc.c exports: NLME-ROUTE-DISCOVERY.request, the route
 * request, route reply and route record commands (Zigbee spec 3.4.1, 3.4.2
 * and 3.4.5) and the release of frames parked while a discovery runs.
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

#ifndef NWK_ROUTE_DISC_H
#define NWK_ROUTE_DISC_H

#include "fw.h"
#include "zb_buffer_model.h"
#include "nwk_cmd.h"
#include "nwk_discovery.h"
#include "nwk_frame.h"
#include "nwk_nlme_types.h"
#include "ev_timer_model.h"

/*
 * Defined in nwk_route_disc.c: the route discovery table (ten 22-byte
 * entries, word-aligned), its in-use count, the last route request id, and
 * the concentrator's periodic many-to-one discovery timer. nwk_route_disc.c
 * reads the table through an aligned(4) view of its own.
 */
extern nwk_routeDiscEntry_t g_routeDiscTab[];
extern u8 g_routeDiscTabCnt;
extern u8 g_routeReqId;
extern ev_timer_event_t *concentratorDiscoveryTimer;

void nwkRouteDiscTabInit(void);
nwk_routeDiscEntry_t *nwkRouteDiscEntryDstFind(u16 dstAddr);
u8 nwkTxDataRouteDiscStart(nwk_hdr_t *pNwkHdr);
u8 nwkDiscDataPendClear(u32 dstAddr, u32 routeReqId);
u8 nwkDiscDataPendSend(u32 dstAddr, u32 routeReqId);
void nwkRouteRecordCmdHandler(void *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd);
void nwkRouteReplyCmdSend(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                          u8 handle);
void tl_zbNwkNlmeRouteDiscRequestHandler(void *arg);
void nwkRouteRecordInitiation(u16 srcAddr, u16 dstAddr);
void nwkRouteDiscPeriodic(void);
void nwkRouteReqConcentInitiation(zb_buf_t *pBuf, nlme_routeDisc_req_t *pReq,
                                  nwk_routeDiscEntry_t *pEntry);
void nwkRouteReplyCmdHandler(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr,
                             nwkCmd_t *pCmd);
void nwkRouteReqCmdHandler(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd);
u8 nwkRouteDiscStart(nlme_routeDisc_req_t *pReq);

#endif /* NWK_ROUTE_DISC_H */
