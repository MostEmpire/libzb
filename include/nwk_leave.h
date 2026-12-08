/*
 * nwk_leave.h -- interface of nwk_leave.c, the NWK leave procedure.
 *
 * Declares the functions nwk_leave.c exports (NLME-LEAVE.request, the leave
 * command's transmission, its confirm and its receive handler) and two
 * always-inline helpers that build the front and back of every leave command
 * this device sends; nwk_leave.c and nwk_nlme.c use them.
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

#ifndef NWK_LEAVE_H
#define NWK_LEAVE_H

#include "fw.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "nwk_addr_map.h"
#include "sdk_nwk.h"
#include "sdk_string.h"

void nwk_nlmeLeaveCnf(void *pBuf, u8 status, u8 *deviceAddr);
void nwk_leaveCmdSendCnf(void *pBuf, u16 dstAddr);
void nwkLeaveReqSend(void *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd, u8 handle);
void nwkLeaveReqStart(void *pBuf, u32 dstAddr, u32 request);
void tl_zbNwkNlmeLeaveRequestHandler(void *arg);
void tl_zbNwkLeaveReqCmdHandler(void *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd);

/*
 * The start of every leave command this device sends (nwkLeaveReqStart,
 * nwkUnknownEndDevRejoin): header and command cleared, the destination set,
 * its extended address carried when it is a unicast and the address map knows
 * it, and the command id. The option bits are the caller's.
 */
static inline __attribute__((always_inline)) void
nwkLeaveCmdStart(nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd, u32 dstAddr)
{
	memset(pNwkHdr, 0, sizeof(nwk_hdr_t));
	memset(pCmd, 0, sizeof(nwkCmd_t));

	pNwkHdr->dstAddr = dstAddr;

	if ((dstAddr & NWK_BROADCAST_MASK) != NWK_BROADCAST_MASK
	    && !zb_address_ieee_by_short(dstAddr, pNwkHdr->dstIeeeAddr)) {
		pNwkHdr->frameControl.dstIEEEAddr = 1;
	}

	pCmd->cmdId = NWK_CMD_LEAVE;
}

/*
 * The end of it: a leave broadcast to every receiver-on device never asks
 * anyone to leave (it can only announce), so the request bit is cleared for
 * that destination whatever the caller set; then the frame goes to
 * nwkLeaveReqSend with the caller's buffer handle.
 */
static inline __attribute__((always_inline)) void
nwkLeaveCmdFinish(void *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd, u32 dstAddr,
                  u8 handle)
{
	if (dstAddr == NWK_BROADCAST_RX_ON_WHEN_IDLE) {
		pCmd->leave.request = 0;
	}

	nwkLeaveReqSend(pBuf, pNwkHdr, pCmd, handle);
}

#endif /* NWK_LEAVE_H */
