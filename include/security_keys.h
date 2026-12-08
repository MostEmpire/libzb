/*
 * security_keys.h -- the public Zigbee master keys.
 *
 * The well-known touchlink master key and the distributed-security global
 * link key, defined in zb_initialize.c (zb_common.h in the SDK).
 * appBdbCommissionSetting points at both; the APS decrypt fallback also
 * tries linkKeyDistributedMaster.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/common/includes/zb_common.h, whose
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

#ifndef SECURITY_KEYS_H
#define SECURITY_KEYS_H
#include "fw.h"

extern const u8 touchLinkKeyMaster[16];
extern const u8 linkKeyDistributedMaster[16];

#endif /* SECURITY_KEYS_H */
