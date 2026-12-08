/*
 * zdp_address.h -- the ZDP address-request timer callbacks.
 *
 * Prototypes for the two delayed-task callbacks of zdp_services.c that
 * answer an IEEE_addr_req and an NWK_addr_req (Zigbee spec 2.4.3.1.1 and
 * 2.4.3.1.2). Every unit that posts one includes this header rather than
 * declaring the function itself.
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

#ifndef ZDP_ADDRESS_H
#define ZDP_ADDRESS_H

#include "fw.h"

s32 zdo_ieeeAddrReqDelayCb(void *arg);
s32 zdo_nwkAddrReqDelayCb(void *arg);

#endif /* ZDP_ADDRESS_H */
