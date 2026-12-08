/*
 * zb_mac_ctx.h -- the MAC layer's working context, g_zbMacCtx's type.
 *
 * Twelve bytes, as the SDK's tl_zb_mac.h lays them out. The byte at +1 is a
 * status, not a state: mac.c writes it once at start of day, and the scan
 * and transmit paths test it for the value a failed operation leaves.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/mac/includes/tl_zb_mac.h, whose
 *   declarations this file restates)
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

#ifndef ZB_MAC_CTX_H
#define ZB_MAC_CTX_H

#include "fw.h"

/*
 * The nested `indirectData' is the SDK's and holds one member, the timer of
 * the pending indirect transmission, which
 * tl_zbMacIndirectDataTimerCancel tests and cancels.
 */
typedef struct {
	u8 warmStart;               /* +0 */
	u8 status;                  /* +1 */
	u8 curChannel;              /* +2 */
	u8 beaconTriesNum;          /* +3 */
	struct {
		void *timer;            /* +4 */
	} indirectData;
	u8 *txRawDataBuf;           /* +8 */
} tl_zb_mac_ctx_t;             /* 12 */

/*
 * Defined in libzb/mac.c. Declared without alignment: a unit that needs the
 * word-aligned view redeclares it, after including this header, with
 * `__attribute__((aligned(4)))'.
 */
extern tl_zb_mac_ctx_t g_zbMacCtx;

#endif /* ZB_MAC_CTX_H */
