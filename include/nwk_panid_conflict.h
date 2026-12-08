/*
 * nwk_panid_conflict.h -- interface of nwk_panid_conflict.c, PAN identifier
 * conflict detection and resolution.
 *
 * Declares the functions nwk_panid_conflict.c exports: conflict detection
 * from received beacons, the network report and network update commands
 * (Zigbee spec 3.4.9 and 3.4.10), and the timer that moves the device onto
 * the new PAN identifier.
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

#ifndef NWK_PANID_CONFLICT_H
#define NWK_PANID_CONFLICT_H

#include "fw.h"
#include "nwk_frame.h"
#include "ev_timer_model.h"

/* Defined in nwk_panid_conflict.c: the PAN id change timer. */
extern ev_timer_event_t *panidConflictTimerEvt;

void tl_zbNwkNetworkUpdateCmdHandler(void *arg, nwk_hdr_t *pNwkHdr, void *pCmd);
void tl_zbNwkPanidConflictProcess(void *pBuf);
/*
 * The third argument is the command structure (nwkCmd_t), not a payload: the
 * function reads cmdId at +0 and the report payload at +4.
 */
void nwkReportCmdSend(void *pBuf, nwk_hdr_t *pNwkHdr, void *arg, u8 handle);
void tl_zbNwkPanidConflictSetPanidStart(void);
u8 tl_zbNwkPanidConflictDetect(u16 panId, u8 *pExtPanId);
void nwkUpdateCmdHandler(void *arg, nwk_hdr_t *pNwkHdr, void *cmd);
/*
 * Takes the parsed command, not the wire payload: it reads a pointer at +12
 * and an option byte at +16, which a raw payload does not have.
 */
void nwkReportCmdHandler(void *pBuf, void *cmd);
void tl_zbNwkReportForPanidConflict(void *pBuf);

#endif /* NWK_PANID_CONFLICT_H */
