/*
 * nwk_address_assign.c -- stochastic network address assignment.
 *
 * Zigbee PRO assigns 16-bit network addresses stochastically: a router
 * giving a joining child an address, or a device choosing its own, draws one
 * at random and keeps it if nothing in the address map already uses it.
 * Address conflicts that slip through are caught later by the conflict
 * detection in nwk_addr_conflict.c. Interface: nwk_address_assign.h.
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

#include "fw.h"
#include "sdk_drv_hw.h"
#include "zb_info.h"
#include "nwk_addr_map.h"
#include "nwk_address_assign.h"

/*
 * 0xfff8 and above are the broadcast addresses, so 0xfff7 is the highest a
 * device may be given -- the same boundary nwk_leave.c tests with a mask.
 */
#define NWK_ADDR_ALLOCATABLE_MAX    0xfff7

/*
 * Pick a network address at random that nothing is using.
 *
 * Four ways to be unacceptable, and the loop simply tries again for all of
 * them. There is no attempt limit and no fallback: the space is sixteen bits
 * and a network holds a few hundred devices, so a collision is rare and a
 * second draw is far cheaper than any scheme for handling exhaustion.
 *
 *   above 0xfff7  -- that is broadcast space
 *   ours          -- this device's own address
 *   zero          -- reserved for the coordinator
 *   already known -- tl_zbExtAddrByShortAddr returning zero means it found
 *                    the address, so somebody has it
 *
 * The last test is the reason the two output buffers exist at all. Neither
 * value is used; they are there because the lookup has nowhere else to put
 * what it finds.
 */
u16 tl_zbNwkStochasticAddrCal(void)
{
	u8 extAddr[8];
	u16 idx;
	u16 addr;

	for (;;) {
		addr = (u16)drv_u32Rand();

		if (NWK_ADDR_ALLOCATABLE_MAX < addr) {
			continue;
		}
		if (addr == g_zbInfo.macPib.shortAddress) {
			continue;
		}
		if (addr == 0) {
			continue;
		}
		if (tl_zbExtAddrByShortAddr(addr, extAddr, &idx) == 0) {
			continue;
		}

		break;
	}

	return addr;
}
