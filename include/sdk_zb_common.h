/*
 * sdk_zb_common.h -- the stack-wide return codes and channel constants.
 *
 * Restates the members of zb_ret_t and the other constants of
 * zigbee/common/includes/zb_common.h that more than one unit uses, with the
 * SDK's names and values. zb_ret_t is an enum in the SDK; its members are
 * defines here so that a value is a plain constant wherever it is used, as
 * with sdk_nwk.h. A member used by one unit only stays with that unit.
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

#ifndef SDK_ZB_COMMON_H
#define SDK_ZB_COMMON_H

/* zb_ret_t. */
#define RET_OK                      0

/* The eleventh member: no buffer to build the request in (zb_api.c). */
#define RET_NO_MEMORY               10

/* The twenty-seventh member. */
#define RET_CONNECTION_LOST         26

/*
 * Not an SDK name. mac_associate.c and mac_trx.c report RET_CONNECTION_LOST
 * when there is no buffer to build a frame in, which is not what the SDK's
 * name describes; this name says what the two units mean by it.
 */
#define RET_NO_FREE_BUFFER          RET_CONNECTION_LOST

/* The zb_rejoin_mode_set modes. */
#define REJOIN_INSECURITY           0
#define REJOIN_SECURITY             1

/* The sixteen 2.4 GHz channels, 11..26, as a channel mask. */
#define ZB_TRANSCEIVER_ALL_CHANNELS_MASK    0x07FFF800

/* What an address-map or neighbour lookup returns on a miss. */
#define TL_RETURN_INVALID           0xff

#endif /* SDK_ZB_COMMON_H */
