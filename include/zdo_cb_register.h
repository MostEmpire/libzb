/*
 * zdo_cb_register.h -- the ZDO configuration interface of zdo.c.
 *
 * Prototypes for the non-static functions of libzb/zdo.c: callback-table
 * registration, ZDO initialisation, the per-field getters and setters of the
 * ZDO configuration attributes (zdo_attributes.h; declared by the SDK in
 * zigbee/zdo/zdo_api.h), the channel-mask helper and the startup-attribute
 * hook. Every unit that calls one of them includes this header rather than
 * declaring it.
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

#ifndef ZDO_CB_REGISTER_H
#define ZDO_CB_REGISTER_H

#include "fw.h"
#include "zdo_attributes.h"   /* zdo_startup_attr_t */

void zdo_zdpCbTblRegister(void *pCbTbl);
void zdo_touchLinkCbRegister(void *pCb);
u32 zdo_af_get_syn_rate(void);
void zdo_af_set_syn_rate(u32 rate);
u8 zdo_af_get_rejoin_times(void);
u16 zdo_af_get_rejoin_duration(void);
u16 zdo_af_get_rejoin_backoff_time(void);
u16 zdo_af_get_max_rejoin_backoff_time(void);
u16 zdo_af_get_rejoin_backoff_iteration(void);
u16 zdo_af_get_accept_nwk_update_pan_id(void);
u8 zdo_af_get_accept_nwk_update_channel(void);
u8 zdo_af_get_mgmtLeave_use_aps_sec(void);
u8 zdo_af_get_use_tc_sec_on_nwk_key_rotation(void);
u8 zdo_af_get_scan_attempts(void);
u16 zdo_af_get_nwk_time_btwn_scans(void);
void zdo_init(void);
u8 zdo_channel_page2num(u32 channelMask);

/* The remaining accessors declared by zdo_api.h, which the firmware does not call. */
u8 zdo_af_get_link_retry_threshold(void);
void zdo_af_set_link_retry_threshold(u8 threshold);
void zdo_af_set_rejoin_times(u8 times);
void zdo_af_set_rejoin_duration(u16 duration);
void zdo_af_set_rejoin_backoff_time(u16 interval);
void zdo_af_set_max_rejoin_backoff_time(u16 interval);
void zdo_af_set_rejoin_backoff_iteration(u16 iteration);
void zdo_af_set_scan_attempts(u8 attempts);
u8 zdo_af_get_permit_join_duration(void);
void zdo_af_set_accept_nwk_update_pan_id(u16 panId);
void zdo_af_set_accept_nwk_update_channel(u8 channel);
void zdo_af_set_mgmtLeave_use_aps_sec(bool enable);
void zdo_af_set_use_tc_sec_on_nwk_key_rotation(bool enable);
void zdo_startupAttrCfg(zdo_startup_attr_t *pAttr);

#endif /* ZDO_CB_REGISTER_H */
