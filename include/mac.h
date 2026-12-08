/*
 * mac.h -- the IEEE 802.15.4 MAC layer's top level.
 *
 * Declares what libzb/mac.c provides: MAC reset and initialisation, the
 * MAC PIB's non-volatile image, the channel setter, the MAC task pump that
 * the stack's main loop runs, the transmit-confirm callback every MAC frame
 * is routed through, and the registration of the application's MAC event
 * hooks.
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

#ifndef MAC_H
#define MAC_H
#include "fw.h"
#include "mac_receive.h"     /* mac_appIndCb_t */

void mac_pibNvInit(u8 useDefaults);
void tl_zbMacReset(void);
void tl_zbMacInit(u8 isReset);
void tl_zbMacChannelSet(u8 channel);
void tl_zbMacTaskProc(void);
void tl_zbMaxTxConfirmCb(void *pBuf, u8 status);
void mac_appIndCbRegister(mac_appIndCb_t *cb);      /* tl_zb_mac.h */

#endif /* MAC_H */
