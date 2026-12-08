/*
 * zb_api_fns.h -- the exported functions of zb_api.c.
 *
 * Prototypes for the stack's application-facing API in zb_api.c: device
 * state queries, rejoin and factory reset, the ZDO callback registration,
 * and address and binding-table lookups. Every unit that calls one of them
 * includes this header.
 *
 * Not named zb_api.h: the SDK has one, on the include path of every unit.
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

#ifndef ZB_API_FNS_H
#define ZB_API_FNS_H

#include "fw.h"

void zb_zdoCbRegister(void *pCbTbl);
u8 zb_isDeviceFactoryNew(void);
u8 zb_isDeviceJoinedNwk(void);
u8 zb_rejoinReq(u8 method, u32 channelMask);
u8 zb_bindingTblSearched(u16 clusterId, u8 endpoint);
/*
 * zb_api.c's copy of the address-map lookup; the firmware links
 * nwk_addr_map.c's identical zb_address_ieee_by_short instead.
 */
u8 zb_getExtAddrByNwkAddr(u16 nwkAddr, u8 *pExtAddr);
u32 zb_apsChannelMaskGet(void);
void zb_rejoin_mode_set(u8 mode);          /* REJOIN_SECURITY or REJOIN_INSECURITY */
void zb_zdoNwkAddrReq(u16 dstNwkAddr, void *pReq, u8 *pSeqNo, void *indCb);
void zb_factoryReset(void);
void zb_factoryResetNotify(void *arg);

#endif /* ZB_API_FNS_H */
