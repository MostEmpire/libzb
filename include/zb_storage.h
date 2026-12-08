/*
 * zb_storage.h -- the stack's address and key lengths and constant values.
 *
 * The lengths of short and extended addresses, green-power source ids,
 * security keys and extended PAN ids, and the constant all-zero and
 * all-ones addresses and null key that zb_initialize.c defines. The SDK
 * declares these in zb_common.h, spelling the two addresses as addrExt_t,
 * an EXT_ADDR_LEN byte array.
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

#ifndef ZB_STORAGE_H
#define ZB_STORAGE_H
#include "fw.h"

#define SHORT_ADDR_LEN 2   /* a network address */
#define EXT_ADDR_LEN   8   /* an IEEE address */
#define SRC_ID_LEN     4   /* a green-power source id */
#define SEC_KEY_LEN    16  /* a security key */
/*
 * An extended PAN id is eight bytes too (the SDK types it extPANId_t, an
 * addrExt_t); a separate name because it is not an address.
 */
#define EXT_PANID_LEN 8

/*
 * Eight zero bytes. An all-zero IEEE address is this stack's "not known
 * yet", and in a leave confirm it means "this device".
 */
extern const u8 g_zero_addr[EXT_ADDR_LEN];
/*
 * The all-ones IEEE address: "nobody". ss_ib holds it as the trust centre
 * address when no trust centre is known.
 */
extern const u8 g_invalid_addr[EXT_ADDR_LEN];
extern const u8 g_null_securityKey[SEC_KEY_LEN];

#endif /* ZB_STORAGE_H */
