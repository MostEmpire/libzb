/*
 * nwk_endDev_timeout.h -- end device timeout negotiation.
 *
 * Declares what nwk_endDev_timeout.c provides: a parent's handling of the
 * End Device Timeout Request command and its response (Zigbee
 * specification 3.4.11 and 3.4.12), with which a Zigbee 2015 end device
 * tells its parent how long it may stay silent before the parent forgets
 * it, and the keepalive method the parent advertises.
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

#ifndef NWK_ENDDEV_TIMEOUT_H
#define NWK_ENDDEV_TIMEOUT_H

#include "fw.h"
#include "zb_buffer_model.h"
#include "nwk_cmd.h"
#include "ev_timer_model.h"
#include "nwk_frame.h"

void nwkEndDevTimeoutReqCmdHandler(zb_buf_t *pBuf, nwk_hdr_t *pInHdr,
                                   nwk_endDevTimeoutReqCmd_t *pReq);
void nwkEndDevTimeoutRspCnfHandler(void *pBuf);
void nwkEndDevKeepaliveSupport(u8 supportBit);

/* The keepalive message timer (the SDK's keepaliveMsgSendStop cancels it). */
extern ev_timer_event_t *keepaliveMsgSendEvt;

#endif /* NWK_ENDDEV_TIMEOUT_H */
