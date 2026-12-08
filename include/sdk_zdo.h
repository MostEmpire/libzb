/*
 * sdk_zdo.h -- the ZDO status codes.
 *
 * Restates the members of zdo_status_t, zigbee/zdo/zdo_api.h, that the stack
 * uses, with the SDK's names and values (Zigbee specification 2.4.5). A ZDP
 * response's status byte is one of these, so ZDO_SUCCESS is also what a ZDP
 * response carries on success.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/zdo/zdo_api.h, whose declarations this
 *   file restates)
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

#ifndef SDK_ZDO_H
#define SDK_ZDO_H

#define ZDO_SUCCESS                 0x00
#define ZDO_INVALID_REQUEST         0x80
#define ZDO_DEVICE_NOT_FOUND        0x81
#define ZDO_INSUFFICIENT_SPACE      0x8a

#endif /* SDK_ZDO_H */
