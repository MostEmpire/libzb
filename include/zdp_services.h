/*
 * zdp_services.h -- the ZDP services' exported functions.
 *
 * Prototypes for the non-static functions of zdp_services.c: sending ZDP
 * requests and responses (zdo_send_req, zdp_data_send), device and parent
 * announcements, the APSME bind/unbind entry point, end-device bind, and the
 * Mgmt_NWK_Update notify response. Every unit that calls one of them
 * includes this header rather than declaring the function itself. The
 * request layouts are in zdp_types.h.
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

#ifndef ZDP_SERVICES_H
#define ZDP_SERVICES_H

#include "fw.h"
#include "aps_binding.h"
#include "zdp_types.h"

void zdo_apsParentAnnceTimerStart(void);
void zdo_device_announce_send(void);
void apsParentAnncePeriodic(void);
void zdo_bind_toggle_cb(void *arg);
void zdo_end_device_bind_resp_send(void *pBuf, u32 status, u32 seqNum,
                                   u32 dstAddr);
void zdo_devAnnce(u16 nwkAddr, u8 *pExtAddr, u8 capability);
u8 zdo_apsmeBindUnBind(u8 bind, aps_me_bind_req_t *pReq);
s32 zdo_parentAnnounceIndicateDelay(void *arg);
void zdo_bind_toggle_action(void *arg);
void zdo_nwkUpdateNotifyRespSend(void *arg);
void zdo_parent_announce_send(void);
void zdo_send_req(zdo_req_t *pReq);
/*
 * Returns a status. Several of zb_api.c's requests discard it;
 * zb_mgmtPermitJoinReq hands it straight back to its caller.
 */
u8 zdp_data_send(void *pBody, u8 len, zdo_req_t *pReq);
u8 zdo_end_device_bind_req(zdo_edBindReq_t *pReq, zdo_req_t *pZdoReq);

#endif /* ZDP_SERVICES_H */
