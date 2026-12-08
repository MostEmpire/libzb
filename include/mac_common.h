/*
 * mac_common.h -- building and parsing the IEEE 802.15.4 MAC header.
 *
 * Declares what libzb/mac_common.c provides: the length a header with a
 * given frame control will have, the builder that lays a header out from a
 * parsed tl_zb_mac_mhr_t, and the parser that fills one in from a received
 * frame.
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

#ifndef MAC_COMMON_H
#define MAC_COMMON_H
#include "fw.h"
#include "mac_receive.h"    /* tl_zb_mac_mhr_t */

u8   tl_zbMacHdrSize(u16 frameCtrl);
u8  *tl_zbMacHdrBuilder(u8 *pHdr, tl_zb_mac_mhr_t *pMhr);
u8   tl_zbMacHdrParse(tl_zb_mac_mhr_t *pMhr, u8 *pFrame);

#endif /* MAC_COMMON_H */
