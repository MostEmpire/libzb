/*
 * zdo.c -- ZDO configuration: callback registration and the configuration
 * attributes.
 *
 * Holds the ZDO configuration attributes (zdo_cfg_attributes, zdo_attrCfg_t
 * in zdo_attributes.h) and the application's callback tables
 * (zdo_callbacks.h), and provides the library-boundary functions around them:
 * zdo_zdpCbTblRegister and zdo_touchLinkCbRegister, one getter or setter per
 * configuration field, zdo_init (which brings up ZDP and installs the
 * defaults), zdo_channel_page2num and zdo_startupAttrCfg. The accessors are
 * functions rather than macros because the application links against these
 * names and never sees the structure behind them. Interface:
 * zdo_cb_register.h.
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
#include "sdk_string.h"
#include "sdk_zdp.h"
#include "sdk_zb_mac.h"      /* TL_ZB_MAC_CHANNEL_START */
#include "zdo_attributes.h"
#include "zdo_callbacks.h"
#include "zdo_cb_register.h"
#include "sdk_zb_config.h"
#include "zb_storage.h"       /* g_zero_addr, EXT_PANID_LEN */
#include "zb_info.h"
#include "aps_ib.h"

/* One past the highest 2.4 GHz channel (26). */
#define ZB_CHANNEL_PAST_LAST    27

/*
 * The ZDO state, zero-filled at boot: zdo_init installs the configuration
 * defaults at run time.
 *
 * The configuration (zdo_attrCfg_t, zdo_attributes.h) is the SDK's structure
 * from zdo_api.h. Its defaults, zdoCfgAttrDefault, are poll rate 0, 100 ms
 * between scans, one scan attempt, joining disabled, a parent-link retry
 * threshold of 5 (the SDK's documented default), and fast rejoin switched off
 * with a 30 s backoff capped at 90 s. config_nwk_indirectPollRate at +0 is
 * the value the zdo_af_get/set_syn_rate accessors expose.
 */
zdo_attrCfg_t zdo_cfg_attributes __attribute__((aligned(4)));
zdo_appIndCb_t *zdoAppIndCbLst;
zdo_touchLinkCb_t *zdoTouchLinkCb;

/*
 * This unit sees zdo_cfg_attributes 4-aligned. -fpack-struct gives the type
 * alignment 1, so without this view the u32 at +0 would be read a byte at a
 * time instead of with a single word load, and the halfword fields with
 * byte accesses.
 */
extern zdo_attrCfg_t zdo_cfg_attributes __attribute__((aligned(4)));   /* alignment view: this unit sees it 4-aligned */

/* Register the application's ZDO callback table (zdo_appIndCb_t). */
void zdo_zdpCbTblRegister(void *pCbTbl)
{
	zdoAppIndCbLst = pCbTbl;
}

/* Register the touchlink commissioning hook (zdo_touchLinkCb_t). */
void zdo_touchLinkCbRegister(void *pCb)
{
	zdoTouchLinkCb = pCb;
}

/* Return the indirect poll rate in milliseconds. */
u32 zdo_af_get_syn_rate(void)
{
	return zdo_cfg_attributes.config_nwk_indirectPollRate;
}

/* Set the indirect poll rate in milliseconds. */
void zdo_af_set_syn_rate(u32 rate)
{
	zdo_cfg_attributes.config_nwk_indirectPollRate = rate;
}

/* Return how many fast rejoin attempts are made (0: fast rejoin disabled). */
u8 zdo_af_get_rejoin_times(void)
{
	return zdo_cfg_attributes.config_rejoin_times;
}

/* Return the rejoin duration in seconds. */
u16 zdo_af_get_rejoin_duration(void)
{
	return zdo_cfg_attributes.config_rejoin_duration;
}

/* Return the initial rejoin backoff time in seconds. */
u16 zdo_af_get_rejoin_backoff_time(void)
{
	return zdo_cfg_attributes.config_rejoin_backoff_time;
}

/* Return the cap on the rejoin backoff time in seconds. */
u16 zdo_af_get_max_rejoin_backoff_time(void)
{
	return zdo_cfg_attributes.config_max_rejoin_backoff_time;
}

/* Return the number of rejoin backoff iterations. */
u16 zdo_af_get_rejoin_backoff_iteration(void)
{
	return zdo_cfg_attributes.config_rejoin_backoff_iteration;
}

/* Return the PAN id accepted in a Mgmt_NWK_Update PAN id change. */
u16 zdo_af_get_accept_nwk_update_pan_id(void)
{
	return zdo_cfg_attributes.config_accept_nwk_update_pan_id;
}

/* Return the channel accepted in a Mgmt_NWK_Update channel change. */
u8 zdo_af_get_accept_nwk_update_channel(void)
{
	return zdo_cfg_attributes.config_accept_nwk_update_channel;
}

/* Return whether Mgmt_Leave requests must be APS-secured. */
u8 zdo_af_get_mgmtLeave_use_aps_sec(void)
{
	return zdo_cfg_attributes.config_mgmt_leave_use_aps_sec;
}

/* Return whether a network key rotation must come with trust-centre security. */
u8 zdo_af_get_use_tc_sec_on_nwk_key_rotation(void)
{
	return zdo_cfg_attributes.config_use_tc_sec_on_nwk_key_rotation;
}

/* Return how many network-discovery scans a join attempt makes. */
u8 zdo_af_get_scan_attempts(void)
{
	return zdo_cfg_attributes.config_nwk_scan_attempts;
}

/* Return the time between network-discovery scans in milliseconds. */
u16 zdo_af_get_nwk_time_btwn_scans(void)
{
	return zdo_cfg_attributes.config_nwk_time_btwn_scans;
}

/*
 * Initialise ZDO: bring up the ZDP dispatch tables, then copy the
 * configuration defaults (23 bytes) over the live attributes.
 */
void zdo_init(void)
{
	zdp_init();

	memcpy(&zdo_cfg_attributes, &zdoCfgAttrDefault, sizeof(zdo_attrCfg_t));
}

/*
 * Return the lowest enabled channel in a channel mask, or 27 when no channel
 * from 11 up is set.
 *
 * 27 is one past the highest Zigbee channel rather than an error code, so a
 * caller that uses the result without checking lands outside the band
 * instead of on channel 0.
 */
u8 zdo_channel_page2num(u32 channelMask)
{
	u8 ch;

	for (ch = TL_ZB_MAC_CHANNEL_START; ch != ZB_CHANNEL_PAST_LAST; ch++) {
		if ((channelMask >> ch) & 1) {
			break;
		}
	}

	return ch;
}

/*
 * The remaining accessors declared by zdo_api.h, which the firmware itself
 * does not call. Each is one load or store of a zdo_cfg_attributes field.
 */

/* Return how many failed transmissions to the parent count as a lost link. */
u8 zdo_af_get_link_retry_threshold(void)
{
	return zdo_cfg_attributes.config_parent_link_retry_threshold;
}

/* Set the parent-link retry threshold. */
void zdo_af_set_link_retry_threshold(u8 threshold)
{
	zdo_cfg_attributes.config_parent_link_retry_threshold = threshold;
}

/* Set how many fast rejoin attempts are made (0 disables fast rejoin). */
void zdo_af_set_rejoin_times(u8 times)
{
	zdo_cfg_attributes.config_rejoin_times = times;
}

/* Set the rejoin duration in seconds. */
void zdo_af_set_rejoin_duration(u16 duration)
{
	zdo_cfg_attributes.config_rejoin_duration = duration;
}

/* Set the initial rejoin backoff time in seconds. */
void zdo_af_set_rejoin_backoff_time(u16 interval)
{
	zdo_cfg_attributes.config_rejoin_backoff_time = interval;
}

/* Set the cap on the rejoin backoff time in seconds. */
void zdo_af_set_max_rejoin_backoff_time(u16 interval)
{
	zdo_cfg_attributes.config_max_rejoin_backoff_time = interval;
}

/* Set the number of rejoin backoff iterations. */
void zdo_af_set_rejoin_backoff_iteration(u16 iteration)
{
	zdo_cfg_attributes.config_rejoin_backoff_iteration = iteration;
}

/* Set how many network-discovery scans a join attempt makes. */
void zdo_af_set_scan_attempts(u8 attempts)
{
	zdo_cfg_attributes.config_nwk_scan_attempts = attempts;
}

/* Return the permit-join duration (0 disables joining, 0xff allows it forever). */
u8 zdo_af_get_permit_join_duration(void)
{
	return zdo_cfg_attributes.config_permit_join_duration;
}

/* Set the PAN id accepted in a Mgmt_NWK_Update PAN id change. */
void zdo_af_set_accept_nwk_update_pan_id(u16 panId)
{
	zdo_cfg_attributes.config_accept_nwk_update_pan_id = panId;
}

/* Set the channel accepted in a Mgmt_NWK_Update channel change. */
void zdo_af_set_accept_nwk_update_channel(u8 channel)
{
	zdo_cfg_attributes.config_accept_nwk_update_channel = channel;
}

/* Set whether Mgmt_Leave requests must be APS-secured. */
void zdo_af_set_mgmtLeave_use_aps_sec(bool enable)
{
	zdo_cfg_attributes.config_mgmt_leave_use_aps_sec = enable;
}

/* Set whether a network key rotation must come with trust-centre security. */
void zdo_af_set_use_tc_sec_on_nwk_key_rotation(bool enable)
{
	zdo_cfg_attributes.config_use_tc_sec_on_nwk_key_rotation = enable;
}

/*
 * Apply the commissioning cluster's startup attributes to the APS IB. While
 * the NIB has no extended PAN id, the one to use and the designated-
 * coordinator flag are taken; the channel mask and the insecure-join flag
 * always are. nwkExtendedPANID is not applied here.
 */
void zdo_startupAttrCfg(zdo_startup_attr_t *pAttr)
{
	if (!memcmp(g_zbInfo.nwkNib.extPANId, g_zero_addr, EXT_PANID_LEN)) {
		memcpy(aps_ib.aps_use_ext_panid, pAttr->apsUseExtendedPANID, EXT_PANID_LEN);
		aps_ib.aps_designated_coordinator = pAttr->apsDesignatedCoordinator;
	}

	aps_ib.aps_channel_mask = pAttr->apsChannelMask;
	aps_ib.aps_use_insecure_join = pAttr->apsUseInsecureJoin;
}
