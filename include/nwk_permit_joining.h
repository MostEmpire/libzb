/*
 * nwk_permit_joining.h -- interface of nwk_permit_joining.c.
 *
 * Declares the NLME-PERMIT-JOINING.request handler, the query of whether
 * joining is currently permitted, and the timer that closes the permit-join
 * window, all defined in nwk_permit_joining.c.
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

#ifndef NWK_PERMIT_JOINING_H
#define NWK_PERMIT_JOINING_H

#include "fw.h"
#include "ev_timer_model.h"

/* Defined in nwk_permit_joining.c: the permit-joining duration timer. */
extern ev_timer_event_t *permitJoinTimerEvt;

void tl_zbNwkNlmePermitJoiningRequestHandler(void *arg);
bool nwkPermitJoinEn(void);

#endif /* NWK_PERMIT_JOINING_H */
