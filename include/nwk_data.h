/*
 * nwk_data.h -- the network layer's data service.
 *
 * Declares what nwk_data.c provides: the NLDE-DATA request, confirm and
 * indication (Zigbee specification 3.2.1), the transmission of a NWK frame
 * through the MAC (nwk_tx) and the handling of the MAC's MCPS-DATA confirm,
 * inter-PAN data in both directions, and two application hooks: a callback
 * that sees every frame the network layer delivers, and a switch that makes
 * an end device's broadcasts skip its parent.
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

#ifndef NWK_DATA_H
#define NWK_DATA_H

#include "fw.h"
#include "nwk_frame.h"

void tl_zbMacInterPanDataHandle(void *pData);
void nwkNldeDataCnf(void *pBuf, u8 status, u8 nsduHandle);
void nwkNldeDataInd(void *arg, nwk_hdr_t *pNwkHdr);
void tl_zbNwkInterPanDataReq(void *arg);
void nwk_tx(void *arg, nwk_hdr_t *pNwkHdr, u16 dstAddr, u8 indirect, u8 *pNsdu,
            u8 nsduLen);
void tl_zbNwkNldeDataRequestHandler(void *arg);
void tl_zbMacMcpsDataConfirmHandler(void *arg);

/*
 * Defined in nwk_data.c. Set by the application to watch every frame the
 * network layer delivers.
 */
extern void (*g_nwkDataIndCb)(void *arg);
extern bool g_edBrcSkipParent;

/* The SDK's nwk.h declarations of the two hooks' setters. */
typedef void (*nwkDataIndCb_t)(void *p);
void tl_nwkDataIndRegister(nwkDataIndCb_t cb);
void tl_edBrcDataSkipParentSet(bool skip);

#endif /* NWK_DATA_H */
