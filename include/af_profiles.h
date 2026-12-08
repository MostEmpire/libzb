/*
 * af_profiles.h -- application profile identifiers and the ZDO endpoint.
 *
 * The profile ids the stack compares against (Home Automation, Light Link
 * and the wildcard profile) and the number of the ZDO's endpoint, as the
 * SDK's zb_af.h defines them.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/af/zb_af.h, whose declarations this file
 *   restates)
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

#ifndef AF_PROFILES_H
#define AF_PROFILES_H

#define HA_PROFILE_ID               0x0104  /* Home Automation */
#define LL_PROFILE_ID               0xc05e  /* ZigBee Light Link (touchlink) */
#define WILDCARD_PROFILE_ID         0xffff  /* matches every endpoint's profile */

/*
 * The ZDO lives on endpoint 0, the one endpoint that is not in the
 * registered table: it has a descriptor of its own.
 */
#define ZDO_EP                      0

#endif /* AF_PROFILES_H */
