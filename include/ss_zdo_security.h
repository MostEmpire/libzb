/*
 * ss_zdo_security.h -- the ZDO security manager's key and device services.
 *
 * Prototypes for the remaining non-static functions of ss_zdoSecurityME.c:
 * the security-mode and preconfigured-key queries, activating a network key,
 * the device key-pair timeout, insecure rejoin, refreshing the security
 * information base after start-up, the APSME-REMOVE-DEVICE and
 * APSME-UPDATE-DEVICE indication handlers, and installing network and link
 * keys. The other half of that file's interface is ss_zdoSecurityME.h.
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

#ifndef SS_ZDO_SECURITY_H
#define SS_ZDO_SECURITY_H

#include "fw.h"

u8 ss_securityModeIsDistributed(void);
u8 ss_keyPreconfigured(void);
void ss_zdoUseKey(u8 keyIdx);
s32 ss_devKeyPairTimeoutCb(void *arg);
void ss_zdoInsecureRejoin(void *arg);
void zdo_ssInfoUpdate(void);
void ss_zdoRemoveDeviceIndHandle(void *arg);
void ss_zdoNwkKeyConfigure(const u8 *pKey, u8 keySeqNum, u8 keyType);
bool ss_keyIsEmpty(u8 *key);
void ss_zdoLinkKeyConfigure(u8 *addr, u8 *key, u8 keyAttr, u8 keyType);
void ss_zdoUpdateDeviceIndHandle(void *arg);

#endif /* SS_ZDO_SECURITY_H */
