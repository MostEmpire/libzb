/*
 * mac_data.h -- the MCPS-DATA service.
 *
 * Declares what libzb/mac_data.c provides: the MCPS-DATA.request that NWK
 * and the Green Power stub hand down, its confirm, and the data indication
 * passed up for a received data frame.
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

#ifndef MAC_DATA_H
#define MAC_DATA_H
#include "fw.h"
#include "mac_receive.h"    /* tl_zb_mac_mhr_t */

void tl_zbMacMcpsDataRequestProc(void *arg);
void tl_zbMacMcpsDataRequestSendConfirm(void *arg, u8 status);
void tl_zbPhyMldeIndication(void *arg, tl_zb_mac_mhr_t *pMhr, u8 hdrLen);

#endif /* MAC_DATA_H */
