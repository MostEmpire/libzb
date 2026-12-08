/*
 * sdk_zcl_zll.h -- the SDK's touchlink commissioning interface.
 *
 * Restates what the library uses of
 * zigbee/zcl/zll_commissioning/zcl_zll_commissioning.h, defined in
 * zcl_zll_commissioning.c and zcl_zllTouchLinkJoinOrStart.c: touchlink
 * registration, the LQI threshold and key mode settings, and the indication
 * that a touchlink start has finished.
 *
 * zcl_touchLinkDevStartIndicate is an ev-timer callback: it takes its status
 * smuggled through the void * argument, and returns the s32 an ev-timer
 * callback returns. The application's callback table is passed through
 * without being looked into, so it is declared here without its layout.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's
 *   zigbee/zcl/zll_commissioning/zcl_zll_commissioning.h, whose declarations
 *   this file restates)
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

#ifndef SDK_ZCL_ZLL_H
#define SDK_ZCL_ZLL_H
#include "fw.h"

typedef struct zcl_touchlinkAppCallbacks_s zcl_touchlinkAppCallbacks_t;

/*
 * Defined in zcl_zll_commissioning.c. The one-shot that says a touchlink
 * device information response is what is being sent (nwk_data.c reads it).
 */
extern u8 deviceInfoRsp;

status_t zcl_touchlink_register(u8 endpoint,
                                const zcl_touchlinkAppCallbacks_t *cb);
s32  zcl_touchLinkDevStartIndicate(void *arg);
void touchlink_lqiThresholdSet(u8 lqi);
void touchlink_keyModeSet(u8 keyType, u8 *key);

#endif /* SDK_ZCL_ZLL_H */
