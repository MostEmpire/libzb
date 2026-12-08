/*
 * zdo_attributes.h -- the ZDO configuration and startup attributes.
 *
 * zdo_attrCfg_t is the SDK's ZDO configuration structure (zigbee/zdo/
 * zdo_api.h): poll rate, scan parameters, permit-join duration, rejoin and
 * backoff settings, and the Mgmt_NWK_Update / key-rotation policy flags. With
 * the packed TC32 build it is 23 bytes. zdo.c holds the live copy,
 * zdo_cfg_attributes, which zdo_init fills from zdoCfgAttrDefault, and exports
 * one accessor per field (zdo_cb_register.h).
 *
 * zdo_startup_attr_t is the set of commissioning-cluster startup attributes
 * that zdo_startupAttrCfg applies to the APS information base.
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

#ifndef ZDO_ATTRIBUTES_H
#define ZDO_ATTRIBUTES_H
#include "fw.h"

/*
 * The ZDO configuration (zdo_api.h). The defaults (zdoCfgAttrDefault) are
 * poll rate 0, 100 ms between scans, one scan attempt, joining disabled, a
 * parent-link retry threshold of 5, fast rejoin off, and a 30 s rejoin
 * backoff capped at 90 s.
 */
typedef struct {
	u32 config_nwk_indirectPollRate;        /* +0  ms */
	u16 config_nwk_time_btwn_scans;         /* +4  ms */
	u8  config_nwk_scan_attempts;           /* +6  */
	u8  config_permit_join_duration;        /* +7  0 disables, 0xff forever */
	u8  config_parent_link_retry_threshold; /* +8  */
	u8  config_rejoin_times;                /* +9  0 disables fast rejoin */
	u16 config_rejoin_duration;             /* +10 seconds */
	u16 config_rejoin_backoff_time;         /* +12 seconds */
	u16 config_max_rejoin_backoff_time;     /* +14 seconds */
	u16 config_rejoin_backoff_iteration;    /* +16 */
	u16 config_accept_nwk_update_pan_id;    /* +18 */
	u8  config_accept_nwk_update_channel;   /* +20 */
	u8  config_mgmt_leave_use_aps_sec;      /* +21 */
	u8  config_use_tc_sec_on_nwk_key_rotation; /* +22 */
} zdo_attrCfg_t;

/* The startup attributes zdo_startupAttrCfg applies (zdo_api.h). */
typedef struct {
	u8  nwkExtendedPANID[8];                /* +0  */
	u8  apsUseExtendedPANID[8];             /* +8  */
	u32 apsChannelMask;                     /* +16 */
	u8  apsDesignatedCoordinator;           /* +20 */
	u8  apsUseInsecureJoin;                 /* +21 */
} zdo_startup_attr_t;                      /* 22 */

/*
 * Defined in libzb/zdo.c; zdo_init installs zdoCfgAttrDefault at run time.
 * zdo.c reads it through an aligned(4) view of its own; bdb_base.c, which
 * stores the u16 at +4 as two bytes, does not.
 */
extern zdo_attrCfg_t zdo_cfg_attributes;
#endif /* ZDO_ATTRIBUTES_H */
