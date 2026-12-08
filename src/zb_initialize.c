/*
 * zb_initialize.c -- bringing the stack up.
 *
 * zb_init() and zb_reset() bring the stack's layers up in dependency order
 * (MAC, NWK, APS, keys, BDB attributes, then AF and ZDO), restoring the
 * persistent information block g_zbInfo from NV when there is one and
 * starting factory-new otherwise. os_init()/os_reset() bring up the event
 * layer under it. The file also defines the stack's data: g_zbInfo
 * (zb_info.h), the public Zigbee master keys (security_keys.h) and the
 * constant addresses and null key (zb_storage.h). Interface:
 * zb_initialize.h.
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
#include "sdk_af.h"
#include "sdk_bdb.h"
#include "sdk_drv_hw.h"
#include "sdk_drv_nv.h"
#include "sdk_string.h"
#include "aps_tx.h"
#include "zb_info.h"
#include "nwk_init.h"
#include "ss_zdo_security.h"
#include "zb_initialize.h"
#include "zdo_cb_register.h"
#include "mac.h"
#include "sdk_zb_config.h"
#include "sdk_mac_phy.h"       /* rf_busyFlag */
#include "mac_trx.h"           /* tl_zbMacStateBusy */
#include "ev_init.h"       /* ev_buf_init, ev_timer_init */
#include "second_clock.h"         /* secondClockRun */
#include "zb_buffer_model.h"      /* tl_zbBufferInit */
#include "zb_task_queue.h"        /* zb_sched_init */
#include "security_keys.h"
#include "zb_storage.h"

/*
 * g_zbInfo's NV item. The whole block goes to NV as one item, sizeof
 * g_zbInfo (192) bytes long.
 */
#define NV_MODULE_ZB_INFO       0
#define NV_ITEM_ZB_INFO         1

/* A Zigbee network key is 128 bits. */
#define NWK_KEY_LEN                     16

/*
 * The stack information block, saved to and loaded from NV whole. It starts
 * in zeroed BSS.
 */
zb_info_t g_zbInfo __attribute__((aligned(4)));

/*
 * The public Zigbee master keys: touchLinkKeyMaster, which the application's
 * commissioning setting selects for touchlink, and linkKeyDistributedMaster,
 * the distributed-security global link key, also used by the APS decrypt
 * fallback. These are protocol constants, not this device's unique keys.
 */
const u8 touchLinkKeyMaster[16] __attribute__((aligned(4))) = {
	0x9f, 0x55, 0x95, 0xf1, 0x02, 0x57, 0xc8, 0xa4,
	0x69, 0xcb, 0xf4, 0x2b, 0xc9, 0x3f, 0xee, 0x31,
};

const u8 linkKeyDistributedMaster[16] __attribute__((aligned(4))) = {
	0x81, 0x42, 0x86, 0x86, 0x5d, 0xc1, 0xc8, 0xb2,
	0xc8, 0xcb, 0xc5, 0x2e, 0x5d, 0x65, 0xd1, 0xb8,
};

/* The constant addresses and key the stack compares against. */
const u8 g_zero_addr[8] __attribute__((aligned(4))) = {0};
const u8 g_invalid_addr[8] __attribute__((aligned(4))) = {
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
};
const u8 g_null_securityKey[16] __attribute__((aligned(4))) = {0};

/*
 * Section order. The linker lays read-only data out object by object, in
 * each object's section order, and GCC emits these five constants in an
 * order of its own. Naming their sections here, first, fixes the order
 * they take in flash. Directives only: no bytes, no symbols.
 */
__asm__(".section .rodata.touchLinkKeyMaster,\"a\",%progbits\n"
        ".section .rodata.linkKeyDistributedMaster,\"a\",%progbits\n"
        ".section .rodata.g_zero_addr,\"a\",%progbits\n"
        ".section .rodata.g_null_securityKey,\"a\",%progbits\n"
        ".section .rodata.g_invalid_addr,\"a\",%progbits\n"
        ".text\n");

/*
 * Load g_zbInfo from NV.
 *
 * Load and save are the same call with a different verb: the module, the
 * item and the length are identical on both sides, and must stay so.
 *
 * Returns the NV status, which zb_init branches on: zero means the block
 * was found and loaded.
 */
nv_sts_t zb_info_load(void)
{
	return nv_flashReadNew(1, NV_MODULE_ZB_INFO, NV_ITEM_ZB_INFO,
	                       sizeof(g_zbInfo), (u8 *)&g_zbInfo);
}

/*
 * Save g_zbInfo to NV: zb_info_load's call with the other verb. The argument
 * is unused; it makes this a task callback (zb_initialize.h).
 */
void zb_info_save(void *arg)
{
	nv_flashWriteNew(1, NV_MODULE_ZB_INFO, NV_ITEM_ZB_INFO, sizeof(g_zbInfo),
	                 (u8 *)&g_zbInfo);
}

/*
 * Bring the stack back to a known state, bottom upward: MAC, network, APS,
 * then the keys and the BDB attributes. The order is the dependency order:
 * aps_init has a network layer to register with by the time it runs, and
 * ss_zdoUseKey has a key to select because zb_nwkKeySet ran first.
 */
void zb_reset(void)
{
	tl_zbMacReset();
	tl_zbNwkInit(1);
	aps_init();
	zb_nwkKeySet();
	ss_zdoUseKey(0);
	tl_bdbAttrInit();
}

/*
 * Bring the stack up from cold.
 *
 * Two questions decide everything. The first is whether a factory reset was
 * asked for before the last reboot -- the flag survives in NV precisely so the
 * answer outlives the reset that carries it out. The second is whether there is
 * a saved stack block to load.
 *
 * A failed load is what selects the factory-new path, which is why the
 * branch reads the way it does: nv_flashReadNew reports zero when it found the
 * item. With nothing to restore, the MAC and network layers are told they are
 * starting fresh, the default network key is installed and made active, and the
 * BDB attributes are built. With a block loaded, all of that is already in it
 * and touching the keys would overwrite what was just read.
 *
 * aps_init runs on both paths and after the network layer on both, because it
 * registers with a network layer that has to exist first -- the same dependency
 * order zb_reset above depends on. af_init and zdo_init run last and
 * unconditionally: they are the layers that do not care how the device got here.
 */
void zb_init(void)
{
	if (nv_facrotyNewRstFlagCheck()) {
		nv_resetToFactoryNew();
	}

	/* nv_flashReadNew returns zero when it found and loaded the item. */
	if (zb_info_load() == 0) {
		tl_zbMacInit(0);
		tl_zbNwkInit(0);
		aps_init();
	} else {
		tl_zbMacInit(1);
		tl_zbNwkInit(1);
		aps_init();
		zb_nwkKeySet();
		ss_zdoUseKey(0);
		tl_bdbAttrInit();
	}

	af_init();
	zdo_init();
}

/*
 * Install the network key, generating one if none was configured.
 *
 * The configured key is judged by a single test: is any byte of it non-zero.
 * That is deliberately weaker than checking it against a known-bad value --
 * there is no list of bad keys to check against, and any non-zero key the
 * builder chose is theirs to choose.
 *
 * A generated key is drawn two bytes at a time from the hardware random source.
 * The generator returns thirty-two bits and only sixteen are taken, which costs
 * twice as many calls as it needs to, as Telink's code does; taking the low
 * half of each draw is not weaker than taking all of it.
 *
 * The buffer is cleared before it is filled even though every byte is about to
 * be written. It costs four stores and means that a generator failing to
 * produce anything leaves a key of zeroes rather than whatever was on the
 * stack, which is at least a recognisable failure.
 */
void zb_nwkKeySet(void)
{
	u8 key[NWK_KEY_LEN];
	u8 *pKey;
	u8 i;

	memset(key, 0, sizeof(key));

	/* A configured key is any key with a non-zero byte. */
	for (i = 0; i < NWK_KEY_LEN; i++) {
		if (nwkKeyDefault[i]) {
			pKey = (u8 *)nwkKeyDefault;

			goto configure;
		}
	}

	for (i = 0; i < NWK_KEY_LEN / 2; i++) {
		((u16 *)key)[i] = (u16)drv_u32Rand();
	}

	pKey = key;

	/* Both paths meet here with pKey set differently. */
configure:
	ss_zdoNwkKeyConfigure(pKey, 0, 1);
}

/*
 * Return true when the radio is busy, or the MAC is: not a time to sleep
 * (zb_common.h).
 */
bool tl_stackBusy(void)
{
	if (rf_busyFlag) {
		return 1;
	}

	return tl_zbMacStateBusy() != 0;
}

/*
 * Bring the OS (event) layer up; a wake from retention keeps its state.
 * See os_reset.
 */
void os_init(u8 isRetention)
{
	os_reset(isRetention);
}

/*
 * Reset the OS layer. A cold start rebuilds the event buffers, then the
 * timers, the task queues and the stack's buffer pool, each depending on the
 * one before; either way the one-second clock is made sure to run.
 */
void os_reset(u8 isRetention)
{
	if (!isRetention) {
		ev_buf_init();
		ev_timer_init();
		zb_sched_init();
		tl_zbBufferInit();
	}

	secondClockRun();
}
