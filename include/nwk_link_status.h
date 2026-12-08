/*
 * nwk_link_status.h -- interface of the link status functions in nwk.c.
 *
 * A router broadcasts a link status command every nwkLinkStatusPeriod so that
 * its neighbours can keep their incoming and outgoing link costs current
 * (Zigbee specification, "Link Status Messages"). The periodic timer, the
 * send and the receive handler live in nwk.c; this header declares them and
 * the objects they share.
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

#ifndef NWK_LINK_STATUS_H
#define NWK_LINK_STATUS_H

#include "fw.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "ev_timer_model.h"

/*
 * Defined in nwk.c. Seconds remaining until the next link status, and the
 * one-shot that carries out the send. `T_DBG_linkStatus' is a debug counter
 * -- the T_DBG_ prefix is the SDK's convention for one -- that is incremented
 * and never read.
 */
extern u8 nwkLinkStatusCounter;
extern volatile u8 T_DBG_linkStatus;
extern ev_timer_event_t *linkStTimer;

void tl_zbNwkLinkStatusStop(void);
void tl_zbNwkLinkStatusStart(void);
void nwk_linkStPeriodic(void);
void tl_zbNwkSendLinkStatus(void);
void tl_zbNwkLinkStatusCmdHandler(void *pBuf, nwk_hdr_t *pNwkHdr,
                                  nwkCmd_t *pCmd);

#endif /* NWK_LINK_STATUS_H */
