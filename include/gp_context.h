/*
 * gp_context.h -- the Green Power proxy context.
 *
 * The SDK's gp.h context, gp_ctx_t, and the commissioning mode options of a
 * GP Proxy Commissioning Mode command (zcl_greenPower.h; Green Power
 * specification A.3.3.5.3): the proxy's timers, the alias it is defending,
 * the commissioner it reports to, and whether it is in commissioning mode.
 * The context itself, g_gpCtx, is defined in gp_base.c and declared in
 * gp_storage.h.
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

#ifndef GP_CONTEXT_H
#define GP_CONTEXT_H
#include "ev_timer_model.h"

/* The options of a GP Proxy Commissioning Mode command. */
typedef union {
	u8 opts;
	struct {
		u8 action : 1;
		u8 commWindowPresent : 1;
		u8 exitMode : 2;
		u8 channelPresent : 1;
		u8 unicastCommunication : 1;
		u8 reserved : 2;
	} bits;
} gpProxyCommModeOpt_t;

typedef struct {
	ev_timer_event_t *transmitChannelTimeoutEvt;     /* +0 */
	ev_timer_event_t *aliasConflictTimeoutEvt;       /* +4 */
	ev_timer_event_t *commissioningWindowTimeoutEvt; /* +8 */
	u16 gpAliasConflictAddr;                        /* +12 */
	u16 gpCommissionerAddr;                         /* +14 */
	u16 gpCommissioningWindow;                      /* +16, seconds */
	gpProxyCommModeOpt_t gpCommissioningModeOpt;     /* +18 */
	u8 gpInCommMode;                                /* +19 */
	u8 gpDuplicateTimeout;                          /* +20, seconds */
	u8 gpOperationalChannel;                        /* +21 */
	bool firstToForward;                            /* +22 */
} gp_ctx_t;                                       /* 23 */

#endif /* GP_CONTEXT_H */
