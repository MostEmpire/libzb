/*
 * zdo_callbacks.h -- the application's ZDO callback tables.
 *
 * zdo_appIndCb_t is the SDK's ten-slot table of application callbacks
 * (zigbee/zdo/zdo_api.h) through which ZDO reports device start, reset,
 * device announce, leave, Mgmt_NWK_Update, permit join and NLME-SYNC events.
 * The application registers it with zdo_zdpCbTblRegister; this router leaves
 * the two coordinator-only slots null. zdo_touchLinkCb_t is the touchlink
 * commissioning hook registered with zdo_touchLinkCbRegister. Both pointers
 * live in zdo.c.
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

#ifndef ZDO_CALLBACKS_H
#define ZDO_CALLBACKS_H
#include "fw.h"

typedef struct {
	void (*zdpStartDevCnfCb)(void *arg);      /* +0 */
	void (*zdpResetCnfCb)(void *arg);         /* +4 */
	void (*zdpDevAnnounceIndCb)(void *arg);   /* +8 */
	void (*zdpLeaveIndCb)(void *arg);         /* +12 */
	void (*zdpLeaveCnfCb)(void *arg);         /* +16 */
	u8 (*zdpNwkUpdateIndCb)(void *arg);       /* +20, exactly 1 accepts the update */
	void (*zdpPermitJoinIndCb)(void *arg);    /* +24 */
	void (*zdoNlmeSyncCnfCb)(void *arg);      /* +28 */
	u8 (*zdoTcJoinIndCb)(void *arg);          /* +32, coordinator only */
	void (*ssTcFrameCntReachedCb)(void);     /* +36, coordinator only */
} zdo_appIndCb_t;                            /* 40 */

typedef struct {
	u8 (*leaveCnfCb)(void *arg);             /* nonzero consumes the event */
} zdo_touchLinkCb_t;                         /* 4 */

/*
 * Defined in libzb/zdo.c: the registered application and touchlink callback
 * tables.
 */
extern zdo_appIndCb_t *zdoAppIndCbLst;
extern zdo_touchLinkCb_t *zdoTouchLinkCb;
#endif /* ZDO_CALLBACKS_H */
