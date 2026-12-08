/*
 * nwk_join.h -- interface of nwk_join.c, the NWK join and rejoin machinery.
 *
 * Declares the functions nwk_join.c exports: NLME-JOIN.request (association,
 * rejoin and orphan scan), NLME-DIRECT-JOIN.request, the MLME-ASSOCIATE
 * indication/confirm and MLME-COMM-STATUS handlers, the rejoin request and
 * response commands, and the potential-parent bookkeeping, together with the
 * two objects nwk_join.c owns. Every unit that calls one of these functions
 * includes this header rather than declaring it itself.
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

#ifndef NWK_JOIN_H
#define NWK_JOIN_H

#include "fw.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "nwk_primitives.h"
#include "ev_timer_model.h"
#include "nwk_neighbor.h"     /* tl_zb_addition_neighbor_entry_t */

/*
 * Defined in nwk_join.c: the number of rejoin-response waits so far (Telink's
 * private pullCnt) and the rejoin-response timeout timer.
 */
extern u8 nwkRejoinRespWaiting;
extern ev_timer_event_t *rejoinRespTimeoutEvt;

void tl_zbNwkRejoinRespTimeoutStart(void);
void tl_nwkBuildJoinCnfPrimitive(nlme_join_cnf_t *pCnf, u8 status);
void tl_zbMacMlmeOrphanIndicationHandler(void *arg);
void tl_zbNwkAdditionPotentialParentSet(void);
void tl_zbNwkSendRejoinRespCmd(void *arg, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                               u8 indirect, u8 handle);
void tl_zbMacMlmeAssociateIndicationHandler(void *arg);
void tl_zbMcpsRejoinRespCnfHandler(void *arg, u8 status, u16 shortAddress);
void tl_zbMacMlmeCommStatusIndicationHandler(void *arg);
void tl_zbNwkNlmeOrphanScanConfirm(void *arg);
void tl_zbNwkNlmeDirectJoinRequestHandler(void *arg);
s32 tl_zbNlmeRejoinRespTimeoutCb(void *arg);
void tl_zbNwkRejoinReqCmdHandler(void *arg, nwk_hdr_t *pNwkHdr,
                                 nwk_rejoinReqCmd_t *pCmd);
u8 tl_zbNwkJoinAccept__clone0(u8 *pExtAddress, u32 capability,
                              u16 *pShortAddress, u32 rejoin, u8 secured);
void tl_zbNwkRejoinScanConfirm(void *arg);
void tl_zbNwkRemoveParentFromPotentialParents(tl_zb_addition_neighbor_entry_t *parent);
void tl_zbMacMlmeAssociateConfirmHandler(void *arg);
void tl_zbNwkNlmeJoinRequestHandler(void *arg);
void tl_zbNwkRejoinRespCmdHandler(void *arg, nwk_hdr_t *pNwkHdr,
                                  nwkCmd_t *pCmd);

#endif /* NWK_JOIN_H */
