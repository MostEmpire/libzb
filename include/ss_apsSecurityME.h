/*
 * ss_apsSecurityME.h -- the APS security management entity's command
 * handlers and request entry points.
 *
 * Declares the functions of ss_apsSecurityME.c that the APS layer and the
 * public API post as task callbacks: the handlers for incoming APS tunnel,
 * confirm-key and transport-key commands, and the APSME-TRANSPORT-KEY,
 * APSME-REMOVE-DEVICE and APSME-SWITCH-KEY requests. The rest of that file's
 * interface is in ss_aps_security.h.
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

#ifndef SS_APSSECURITYME_H
#define SS_APSSECURITYME_H

#include "fw.h"

void ss_apsTunnelCmdHandle(void *arg);
void ss_apsConfirmKeyCmdHandle(void *arg);
void ss_apsmeTransportKeyReq(void *arg);
/*
 * Task callbacks the public API (zb_api.c) posts with a request buffer:
 * an ss_apsmeRemoveDeviceReq_t and an ss_apsmeSwitchKeyReq_t.
 */
void ss_apsmeRemoveDeviceReq(void *arg);
void ss_apsmeSwitchKeyReq(void *arg);
void ss_apsTransportKeyCmdHandle(void *arg);

#endif /* SS_APSSECURITYME_H */
