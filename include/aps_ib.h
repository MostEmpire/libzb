/*
 * aps_ib.h -- the APS information base.
 *
 * The APS information base (AIB, Zigbee spec 2.2.7) as the SDK's aps_api.h
 * lays it out: nineteen bytes, ending in a byte of flags. aps_me.c defines
 * the object; zb_api.c's rejoin-mode setter writes two of the flag bits.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/aps/aps_api.h, whose declarations this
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

#ifndef APS_IB_H
#define APS_IB_H

#include "fw.h"

typedef struct {
	u32 aps_channel_mask;               /* +0  */
	u8  aps_use_ext_panid[8];           /* +4  */
	u8  aps_designated_coordinator;     /* +12 */
	u8  aps_parent_announce_timer;      /* +13, seconds */
	u8  aps_nonmember_radius;           /* +14 */
	u8  aps_interframe_delay;           /* +15 */
	u8  aps_max_window_size;            /* +16 */
	u8  aps_fragment_payload_size;      /* +17 */
	u8  aps_use_insecure_join            : 1;   /* +18 bit 0 */
	u8  aps_authenticated                : 1;
	u8  aps_updateDevice_holdApsSecurity : 1;
	u8  aps_zdo_restricted_mode          : 1;
	u8  aps_reserved                     : 4;
} aps_pib_attributes_t;                /* 19 */

/*
 * Defined in aps_me.c. Declared here without alignment; some units
 * redeclare it 4-aligned, which changes how they access it.
 */
extern aps_pib_attributes_t aps_ib;

#endif /* APS_IB_H */
