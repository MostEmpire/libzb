/*
 * ss_aps_security.h -- the APS security management entity: key-pair store
 * and APSME requests.
 *
 * Declares the remaining functions of ss_apsSecurityME.c (see also
 * ss_apsSecurityME.h): the device link-key pair table kept in NV
 * (ss_devKeyPair*), the APSME-UPDATE-DEVICE, APSME-REQUEST-KEY and
 * APSME-VERIFY-KEY requests, the handlers for incoming remove-device and
 * switch-key commands, and the outgoing NWK frame counter.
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

#ifndef SS_APS_SECURITY_H
#define SS_APS_SECURITY_H

#include "fw.h"
#include "ss_dev_pair.h"

s32 updateDeviceSendAgain(void *pReq);
void ss_devKeyPairSave(u8 *pKeyPair);
void ss_apsRemoveDeviceCmdHandle(void *pBuf);
void ss_apsmeUpdateDevReqSend(void *pReq, u32 apsSecurity);
void ss_apsmeRequestKeyReq(void *pReq);
void ss_apsmeUpdateDevReq(void *pReq);
void ss_apsSwitchKeyCmdHandle(void *pBuf);
u16 ss_devKeyPairInfoGet(void);
nv_sts_t ss_devKeyPairDelete(u8 *pExtAddr);
nv_sts_t ss_devKeyPairFind(u8 *pExtAddr, ss_dev_pair_set_t *pRec);
void ss_apsmeVerifyKeyReq(void *pReq);
u32 ss_outgoingFrameCntGet(void);                                  /* security_service.h */
u16 ss_nodeMacAddrFromdevKeyPair(u16 start_idx, u8 num, u8 *validNum,
                                 u8 (*nodeMacAddrList)[8]);        /* security_service.h */

#endif /* SS_APS_SECURITY_H */
