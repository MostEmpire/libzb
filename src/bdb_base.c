/*
 * bdb_base.c -- the stack-side Base Device Behavior helpers.
 *
 * The parts of BDB commissioning (Base Device Behavior spec, chapters 7-8)
 * that live in the stack rather than in the SDK's bdb.c: starting as a
 * router or as a device that was already on a network, recording the
 * channel mask and the interval between scans, configuring the link keys,
 * the factory-new network identity and touchlink, and bringing the outgoing
 * NWK frame counter forward after a reset. The context is bdb_ctx.h's
 * g_bdbCtx; the settings types are in bdb_commission.h.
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
#include "sdk_ev_timer.h"
#include "sdk_drv_nv.h"
#include "sdk_drv_pm.h"
#include "sdk_string.h"
#include "sdk_zcl_zll.h"
#include "aps_ib.h"
#include "sdk_zb_mac.h"

#include "zb_info.h"

#include "nwk_ctx.h"
#include "zb_storage.h"
#include "sdk_nwk.h"
#include "sdk_ss.h"
#include "sdk_mac_pib.h"

#include "nwk_nlme_types.h"     /* nlme_startRouter_req_t */
#include "rf_phy_api.h"
#include "mac.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "sdk_bdb.h"
#include "sdk_zb_config.h"
#include "sdk_mac_phy.h"
#include "ss_info_base.h"
#include "zdo_attributes.h"
#include "bdb_commission.h"
#include "sdk_zb_common.h"      /* REJOIN_SECURITY */
#include "zb_api_fns.h"         /* zb_rejoin_mode_set, zb_rejoinReq */

/*
 * How far the counter is pushed ahead of what was last written to flash. A
 * frame counter that goes backwards after a reset makes every neighbour
 * reject this device's frames as replays, so the saved value has to be
 * ahead of anything that could have been sent since; 1024 frames is the
 * margin Telink chose for that.
 */
#define BDB_OUTGOING_FRAME_CNT_JUMP     1024

/* bdb.h: the touchlink bit of nodeCommissioningCapability. */
#define BDB_NODE_COMMISSION_CAP_TOUCHLINK   (1 << 3)

/* zb_common.h: clear an extended PAN id. */
#define ZB_EXTPANID_ZERO(addr)  (memset((addr), 0, EXT_ADDR_LEN))

/*
 * How far up the channel mask bdb_scanCfg looks: fifteen bit positions
 * starting at eleven, so bits 11 to 25.
 *
 * That is one short of the band. The 2.4 GHz band is channels 11 to 26
 * inclusive, sixteen of them (the SDK's TL_ZB_MAC_CHANNEL_NUM is 16), but
 * Telink's loop runs fifteen times. A mask that includes channel 26 has it
 * scanned and not counted, so the interval between scans comes out one
 * channel short of the time a scan takes. The constant is named for what it
 * does.
 */
#define BDB_SCAN_CHANNEL_BITS       15

/*
 * Added to the computed scan time before it becomes the interval between
 * scans. A scan that is still running when the next one is due would have
 * the two overlap, and the margin keeps them apart on a busy channel where
 * the radio does not hand back the moment the last channel is done.
 */
#define BDB_SCAN_TIME_MARGIN_MS         200

/* security_service.h: a unique link key was preconfigured. */
#define SS_PRECONFIGURED_UNIQUELLINKKEY 0x02

/*
 * Start the router from BDB: post an NLME-START-ROUTER.request.
 *
 * zb_routerStart in zb_api.c builds the same request and differs in a
 * single byte. This one sets both the beacon order and the superframe order
 * to 15, the value meaning "non-beaconing"; the API entry point sets the
 * first and leaves the second zero.
 */
void bdb_routerStart(void)
{
	nlme_startRouter_req_t *pReq = zb_buf_allocate();

	if (!pReq) {
		return;
	}

	pReq->beaconOrder = ZB_TURN_OFF_ORDER;
	pReq->superframeOrder = ZB_TURN_OFF_ORDER;
	pReq->batteryLifeExt = 0;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_START_ROUTER_REQ, pReq);
}

/*
 * Bring the outgoing NWK frame counter back after a reset, or push it
 * forward.
 *
 * Two different resets, and the argument says which. Waking from deep sleep
 * with retention kept the counter, so it is recovered exactly and nothing
 * needs saving: there is no gap to cover. A cold start restarts from
 * whatever flash held, and that value has to jump forward before it is used
 * because frames may have gone out after the last save.
 *
 * The save happens after the jump rather than before, which is the only
 * order that is safe: flash then holds a value no frame has used yet, so a
 * reset between the two leaves the counter ahead rather than behind.
 */
void bdb_outgoingFrameCountUpdate(u8 coldStart)
{
	if (coldStart) {
		ss_ib.outgoingFrameCounter += BDB_OUTGOING_FRAME_CNT_JUMP;

		nv_nwkFrameCountSaveToFlash(ss_ib.outgoingFrameCounter);

		return;
	}

	ss_ib.outgoingFrameCounter = drv_pm_deepSleep_frameCnt_get();
}

/*
 * Set touchlink up, if the application asked for it.
 *
 * Everything here is conditional on one byte, and nothing is undone when it
 * is clear: a device built without touchlink never advertises the
 * capability, never registers the cluster and never sets a key mode.
 *
 * The capability bit is what the rest of BDB reads to decide whether
 * touchlink is worth attempting. It is set before the pieces it describes
 * exist, but by the time anything can look, the registration below has
 * happened. Of g_bdbCtx, only `channel' is written here.
 */
void bdb_touchLinkPreCfg(u8 endpoint, bdb_commissionSetting_t *pSetting,
                         const void *pTouchlinkCb)
{
	if (pSetting->touchlinkEnable) {
		g_zbInfo.bdbAttr.nodeCommissioningCapability =
		    BDB_NODE_COMMISSION_CAP_TOUCHLINK;

		touchlink_keyModeSet(pSetting->linkKey.touchLinkKey.keyType,
		                     pSetting->linkKey.touchLinkKey.key);

		g_bdbCtx.channel = pSetting->touchlinkChannel;

		touchlink_lqiThresholdSet(pSetting->touchlinkLqiThreshold);

		zcl_touchlink_register(endpoint, pTouchlinkCb);
	}
}

/*
 * Record which channels commissioning may use (apsChannelMask), and work
 * out how long a full scan of them takes.
 *
 * The interval between scans is derived rather than configured: it depends
 * on how many channels are in the mask and on the scan duration, and either
 * can change between one commissioning attempt and the next.
 *
 * The scan time per channel follows IEEE 802.15.4: aBaseSuperframeDuration
 * * (2^n + 1) symbols for scan duration n. The n used is the BDB attribute
 * bdbScanDuration, not the `duration' parameter, even though the only caller
 * passes one from the other: the attribute is what a later scan will
 * actually use. The parameter is stored as the NWK scan duration.
 *
 * The arithmetic is int-typed, so the division is signed; nothing here can
 * be negative. See BDB_SCAN_CHANNEL_BITS for why channel 26 is not counted.
 */
void bdb_scanCfg(u32 chanMask, u8 duration)
{
	/* The channel bit under test, shifted along rather than recomputed. */
	u32 bit = 1 << TL_ZB_MAC_CHANNEL_START;
	u8 chanNum = 0;
	u8 i;
	int scanTime;

	aps_ib.aps_channel_mask = chanMask;

	/* Count the channels in the mask, clearing each bit as it is counted. */
	for (i = 0; i < BDB_SCAN_CHANNEL_BITS; i++) {
		if (chanMask & bit) {
			chanNum++;
			chanMask ^= bit;
		}

		bit <<= 1;
	}

	/* The standard's scan time per channel for duration n. */
	scanTime = (ZB_MAC_BASE_SUPERFRAME_DURATION_US << g_zbInfo.bdbAttr.scanDuration)
	           + ZB_MAC_BASE_SUPERFRAME_DURATION_US;

	zdo_cfg_attributes.config_nwk_time_btwn_scans =
		scanTime * chanNum / US_PER_MS + BDB_SCAN_TIME_MARGIN_MS;

	g_zbNwkCtx.scanDuration = duration;
}

/*
 * Put the network identity back to what a factory-new device has.
 *
 * The extended PAN id (apsUseExtendedPANID) goes to zero, which is what "no
 * network chosen" means to everything downstream: a formation will pick one
 * and a join will learn one. The short address and PAN id are copied out of
 * the MAC PIB rather than written as constants, so that whatever the MAC
 * was reset to is what the network layer believes.
 *
 * The radio is only touched when touchlink is enabled. Touchlink
 * commissioning starts by listening on a fixed channel before any network
 * exists, so it needs the receiver up and tuned; a device without it leaves
 * the radio to whatever the join is about to do with it.
 */
void bdb_factoryNewDevCfg(u8 touchLinkEn, u8 chan)
{
	ZB_EXTPANID_ZERO(aps_ib.aps_use_ext_panid);

	g_zbInfo.nwkNib.nwkAddr = g_zbInfo.macPib.shortAddress;
	g_zbInfo.nwkNib.panId   = g_zbInfo.macPib.panId;

	if (touchLinkEn) {
		tl_zbMacChannelSet(chan);

		rf_setTrxState(RF_STATE_RX);
	}
}

/*
 * Choose which trust centre link key this device will join with.
 *
 * A factory-new device takes whatever the application configured, key and
 * type both: it has never joined anything, so the application's choice is
 * the only information there is.
 *
 * A device that is not factory-new has joined before, and then what matters
 * is what it was provisioned with. If a unique link key was preconfigured,
 * the application's key pointer is kept but the type is forced to unique:
 * the key is per-device, so calling it global would have the trust centre
 * look it up under the wrong identity. If nothing was preconfigured, the
 * standard's default global key ("ZigBeeAlliance09") is used, which lets a
 * device that has lost its provisioning still reach a trust centre that
 * will then replace the key.
 *
 * The distributed-network key is set the same way on every path and so is
 * written once at the end.
 */
void bdb_linkKeyCfg(bdb_commissionSetting_t *setting, u8 isFactoryNew)
{
	if (isFactoryNew) {
		ss_ib.tcLinkKeyType = setting->linkKey.tcLinkKey.keyType;
		ss_ib.tcLinkKey     = setting->linkKey.tcLinkKey.key;
	} else if (!(ss_ib.preConfiguredKeyType & SS_PRECONFIGURED_UNIQUELLINKKEY)) {
		ss_ib.tcLinkKeyType = SS_GLOBAL_LINK_KEY;
		ss_ib.tcLinkKey     = (u8 *)tcLinkKeyCentralDefault;
	} else {
		ss_ib.tcLinkKeyType = SS_UNIQUE_LINK_KEY;
		ss_ib.tcLinkKey     = setting->linkKey.tcLinkKey.key;
	}

	ss_ib.distibuteLinkKey = setting->linkKey.distributeLinkKey.key;
}

/*
 * Start as a device that was already on a network (it has a NIB), as the
 * SDK's bdb.c calls it. After a power cycle it rejoins securely on its
 * current channel; otherwise (a reset that kept RAM) it takes itself as
 * joined and authenticated and BDB goes idle.
 */
void bdb_endDeviceStart(u8 repower)
{
	if (!repower) {
		g_zbNwkCtx.joined = 1;
		aps_ib.aps_authenticated = 1;
		aps_ib.aps_use_insecure_join = 0;
		g_bdbCtx.state = BDB_STATE_IDLE;
		return;
	}

	zb_rejoin_mode_set(REJOIN_SECURITY);
	zb_rejoinReq(NLME_REJOIN_METHOD_REJOIN, 1 << g_zbInfo.macPib.phyChannelCur);
}
