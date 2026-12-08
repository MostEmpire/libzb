/*
 * nwk_nlme.h -- interface of nwk_nlme.c, the NLME request and MLME
 * indication handlers.
 *
 * Declares the NLME-RESET, -ED-SCAN, -SYNC, -START-ROUTER, -GET and -SET
 * request handlers, the MLME poll, reset and sync-loss handlers, the
 * NLME-NWK-STATUS.indication builder and the unknown-end-device answer, all
 * defined in nwk_nlme.c.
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

#ifndef NWK_NLME_H
#define NWK_NLME_H

#include "fw.h"

/*
 * Defined in nwk_nlme.c. The short address of the one unknown end device
 * currently being answered, or NWK_ADDR_UNKNOWN. It is what makes
 * nwk_nlme.c's answer happen once rather than on every poll.
 */
extern u16 nwkUnknownEndDevAddr;

void tl_zbMacMlmeResetConfirmHandler(void *pBuf);
void tl_zbNwkNlmeEDScanRequestHandler(void *arg);
void tl_zbNwkNlmeSyncRequestHandler(void *arg);
void tl_zbNwkNlmeResetRequestHandler(void *arg);
void tl_zbNwkNlmeStartRouterRequestHandler(void *arg);
void tl_zbMacMlmePollConfirmHandler(void *arg);
void nwkUnknownEndDevRejoin(void *pBuf, u16 dstAddr);
void tl_zbMacMlmePollIndicationHandler(void *arg);
void tl_zbMacMlmeSyncLossIndicationHandler(void *pBuf);
void tl_zbNwkNlmeNwkStatusInd(void *pBuf, u16 nwkAddr, u8 status);
void tl_zbNwkNlmeGetRequestHandler(void *arg);  /* also in the SDK's nwk.h */
void tl_zbNwkNlmeSetRequestHandler(void *arg);  /* also in the SDK's nwk.h */
void zb_nlme_sync_loss_indication(void *arg);

#endif /* NWK_NLME_H */
