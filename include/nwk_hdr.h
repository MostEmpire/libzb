/*
 * nwk_hdr.h -- building, parsing and sending NWK headers.
 *
 * Declares the header functions defined in nwk.c -- the header size, the
 * parser and the builder, and the two ways of sending a network status
 * command -- and provides the helpers every NWK command builder in libzb
 * shares: the security bit of a command this device originates, the frame
 * control of a command, and the rest of its header (NWK_CMD_HDR_FILL).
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

#ifndef NWK_HDR_H
#define NWK_HDR_H

#include "fw.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "sdk_nwk.h"
#include "sdk_string.h"
#include "ss_info_base.h"
#include "ss_zdo_security.h"
#include "zb_info.h"

/*
 * Fill in the rest of a NWK command header whose frame control
 * nwk_cmdFrameCtrlSet (below) has set: this device's extended address from
 * the MAC PIB, the two short addresses and the radius the caller chose, the
 * next NWK sequence number, and the header length that all of it adds up to.
 *
 * A macro and not an inline function, so that each address and the radius
 * (usually read from the NIB or the PIB) is evaluated just before it is
 * stored, after the extended address has been copied.
 */
#define NWK_CMD_HDR_FILL(pNwkHdr, dst, src, rad)								   \
	do {																		   \
		memcpy((pNwkHdr)->srcIeeeAddr,											   \
		       g_zbInfo.macPib.extAddress, 8);									   \
		(pNwkHdr)->dstAddr = (dst);												   \
		(pNwkHdr)->srcAddr = (src);												   \
		(pNwkHdr)->radius = (rad);												   \
		(pNwkHdr)->seqNum = g_zbInfo.nwkNib.seqNum++;							   \
		(pNwkHdr)->frameHdrLen = getNwkHdrSize(pNwkHdr);						   \
	} while (0)

u8 getNwkHdrSize(nwk_hdr_t *pNwkHdr);
void tl_zbNwkSendNwkStatusCmd(void *arg, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd,
                              u8 handle);
u8 *nwkHdrBuilder(u8 *pBuf, nwk_hdr_t *pNwkHdr);
u8 nwkHdrParse(nwk_hdr_t *pNwkHdr, u8 *pMsdu);

/*
 * The request my_tl_zbNwkSendNwkStatusCmd reads from the front of its buffer:
 * the command id and status code, which IEEE addresses the header carries,
 * where it goes, the buffer handle, and the rest of the command payload.
 */
typedef struct {
	u8  cmdId;                  /* +0  */
	u8  statusCode;             /* +1  */
	u8  srcIeeeAddrEn;          /* +2  */
	u8  dstIeeeAddrEn;          /* +3  */
	u8  dstIeeeAddr[8];         /* +4  */
	u16 dstAddr;                /* +12 */
	u8  handle;                 /* +14 */
	u8  payloadLen;             /* +15 */
	u8  payload[];              /* +16 */
} nwk_statusCmdReq_t;

void my_tl_zbNwkSendNwkStatusCmd(void *arg);

/*
 * The security bit of a NWK command this device originates: set only when
 * all frames are secured, a security level is configured and a network key
 * is in place. Every command builder in libzb tests the same three things.
 */
static inline __attribute__((always_inline)) u8 nwk_cmdSecurity(void)
{
	u8 security = 0;

	if (ss_ib.secureAllFresh && ss_ib.securityLevel) {
		if (ss_keyPreconfigured()) {
			security = 1;
		} else {
			security = 0;
		}
	}

	return security;
}

/*
 * The frame control of a NWK command that carries this device's extended
 * source address and no destination one, the shape most commands take.
 */
static inline __attribute__((always_inline)) void
nwk_cmdFrameCtrlSet(nwk_hdr_t *pNwkHdr, u8 security)
{
	pNwkHdr->frameControl.frameType = FRAME_TYPE_COMMAND;
	pNwkHdr->frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	pNwkHdr->frameControl.srcIEEEAddr = 1;
	pNwkHdr->frameControl.dstIEEEAddr = 0;
	pNwkHdr->frameControl.security = security;
}

#endif /* NWK_HDR_H */
