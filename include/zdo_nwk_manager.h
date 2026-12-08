/*
 * zdo_nwk_manager.h -- the ZDO network manager's state and entry points.
 *
 * zdo_nwk_manager.c is the part of ZDO that drives the network layer through
 * the NLME primitives: network discovery and join, rejoin with backoff,
 * router start, permit join, leave, reset, sync/polling, energy scan and the
 * status indications. Its timers and counters are g_zdo_nwk_manager, declared
 * here together with the Mgmt_NWK flag byte and the prototypes of every
 * non-static function of that file (the NLME confirm and indication handlers
 * the network layer posts to, and the requests the rest of the stack issues).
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

#ifndef ZDO_NWK_MANAGER_H
#define ZDO_NWK_MANAGER_H
#include "fw.h"

typedef struct {
	/*
	 * The trust-centre authentication timer, and the buffer it will report
	 * through: zdo_nlme_join_confirm parks the join confirm in
	 * authCheckCnfBuf and arms this timer with zdo_auth_check_timer_cb,
	 * which clears both on the way out.
	 */
	void *authCheckTimerEvt;    /* +0  */
	/*
	 * The poll timer, posted, re-armed and cancelled by zdo_set_pollRate.
	 */
	void *pollTimerEvt;         /* +4  */
	void *discoveryTimerEvt;    /* +8  the retry timer between discovery
	                             *     attempts; cancelled through its own
	                             *     address so the handle clears too */
	void *backoffTimerEvt;      /* +12 */
	void *authCheckCnfBuf;      /* +16 */
	u16   backoffTime;          /* +20 */
	u16   backoffIteration;     /* +22 */
	u8    rejoinTimes;          /* +24 */
	u8    unusedAfterRejoinTimes; /* +25, only zeroed by sync/join/leave in this router */
	u8    discoveryAttempts;    /* +26 how many network discoveries have been
	                             *     issued; zdo_nwk_disc_req_auto increments
	                             *     it and the discovery confirm resets it */
} zdo_nwk_manager_t;

/*
 * Defined in libzb/zdo_nwk_manager.c, which reads it through an aligned(4)
 * view of its own.
 */
extern zdo_nwk_manager_t g_zdo_nwk_manager;

/*
 * Defined in libzb/zdo_nwk_manager.c. Bit 0 is ZDO_MGMT_NWK_UPDATE_PENDING
 * (zdo_nwk_manager.c, zdp_services.c); the security units use bit 2,
 * ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN, for an unrelated purpose -- two uses
 * of one byte.
 */
extern u8 zdo_mgmt_nwk_flag;
#define ZDO_MGMT_NWK_UPDATE_PENDING             0x01
#define ZDO_MGMT_NWK_KEY_SWITCH_NEEDS_REJOIN    0x04

#include "nwk_nlme_types.h"

/* Functions defined in libzb/zdo_nwk_manager.c. */
void zdo_nlme_direct_join_confirm(void *pBuf);
void zdo_permit_join_confirm(void *pBuf);
s32 pollRateCb(void *arg);
u8 zdo_nlme_permit_join(u8 duration);
u8 zdo_syncReq(void);       /* takes no argument, as in the SDK's riscv build */
void zdo_nlme_ed_scan_confirm(void *pBuf);
void zdo_reset_confirm_cb(void *pBuf);
void zdo_nlme_start_router_confirm(void *arg);
void zdo_network_formation_confirm(void *arg);
void zdo_rejoin_backoff_timer_start(void);
void zdo_nlme_sync_confirm(void *arg);
void zdo_nlme_join_indication(void *arg);
void zdo_nlme_network_discovery_confirm_cb(void *arg);
void zdo_nlme_status_indication(void *pBuf);
void zdo_nlme_leave_confirm_cb(void *arg);
s32 zdo_selfLeaveProcess(void *arg);
void zdo_nlme_leave_indication_cb(void *arg);
u8 zdo_nwk_rejoin_req(rejoinNwk_method_t method, u32 chm);
void zdo_nlme_join_confirm(void *arg);
void zdo_startup_complete(void *arg);
s32 zdo_rejoin_backOff_cb(void *arg);
void zdo_nwk_candidateAssociateJoinStart(void *arg);

#endif /* ZDO_NWK_MANAGER_H */
