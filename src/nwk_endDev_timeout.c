/*
 * nwk_endDev_timeout.c -- end device timeout negotiation.
 *
 * A Zigbee 2015 (R21) end device tells its parent how long it may stay
 * silent before the parent ages it out, with the End Device Timeout Request
 * command (Zigbee specification 3.4.11); the parent answers with the End
 * Device Timeout Response (3.4.12), which also says which keepalive methods
 * it supports (MAC data polling, or the timeout request itself). This file is
 * the parent's side, plus the NIB setter for the keepalive methods.
 * Interface: nwk_endDev_timeout.h.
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

#include "fw.h"
#include "sdk_string.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"
#include "zb_info.h"
#include "nwk_endDev_timeout.h"
#include "nwk_forward.h"
#include "nwk_hdr.h"
#include "ss_zdo_security.h"

#include "zb_buffer_model.h"
#include "ss_info_base.h"
#include "nwk_handles.h"
#include "sdk_nwk.h"

#include "nwk_neighbor.h"

/* The response payload: command id, status, parent information. */
#define NWK_END_DEV_TIMEOUT_RSP_SIZE    3

/* The response's own status codes, not the NWK status enumeration. */
#define NWK_END_DEV_TIMEOUT_STATUS_SUCCESS          0
#define NWK_END_DEV_TIMEOUT_STATUS_INCORRECT_VALUE  1

/* The End Device Timeout Response command id, 0x0c (the request is 0x0b). */
#define NWK_CMD_END_DEVICE_TIMEOUT_RSP  12

/*
 * The largest legal requested timeout enumeration. Fifteen values, 0 to 14, and
 * the encoding is not linear: nought means ten seconds and every other value n
 * means sixty seconds shifted left by n, so one is two minutes and fourteen is
 * a little over eleven days.
 */
#define NWK_END_DEV_TIMEOUT_ENUM_MAX    14
#define NWK_END_DEV_TIMEOUT_ZERO_SECS   10
#define NWK_END_DEV_TIMEOUT_BASE_SECS   60

/*
 * The two bits of the parent information octet: whether this parent keeps the
 * child alive by MAC data polling, and whether it accepts the timeout request
 * as a keepalive in its own right.
 */
#define NWK_PARENT_INFO_MAC_DATA_POLL_KEEPALIVE     0x01
#define NWK_PARENT_INFO_ED_TIMEOUT_REQ_KEEPALIVE    0x02

/* The response goes one hop, to the child. */
#define NWK_RESPONSE_RADIUS         1

/*
 * The response command as the caller assembles it, not as it goes on the
 * air: the network layer's one command structure (nwk_cmd.h). The three
 * fields that are sent are not contiguous -- the command id is at the front
 * and the two payload bytes are four and five bytes in -- which is why it is
 * copied out field by field rather than sent in place, and why zeroing one
 * clears twenty-seven bytes and not three.
 */
typedef nwkCmd_t nwk_endDevTimeoutRspCmd_t;

/*
 * Send an End Device Timeout Response: the command in `pCmd', in buffer
 * `pBuf' with the header `arg', stamped with buffer handle `handle'.
 *
 * Three bytes on the air: the command id, the status, and the parent
 * information octet that tells the child whether this parent will keep MAC
 * data polling and timeout accounting for it. A child that gets a rejection
 * here has to find another parent, so the status is the whole negotiation.
 *
 * The handle is stamped on the buffer rather than passed down, because
 * nwk_fwdPacket takes the buffer and the confirm comes back with it: the
 * handle is how the caller recognises its own send among the confirms.
 */
void nwkEndDevTimeoutRspCmdSend(zb_buf_t *pBuf, void *arg,
                                nwk_endDevTimeoutRspCmd_t *pCmd, u8 handle)
{
	u8 *pPayload = tl_bufInitalloc(pBuf, NWK_END_DEV_TIMEOUT_RSP_SIZE);

	pPayload[0] = pCmd->cmdId;
	pPayload[1] = pCmd->endDevTimeoutRsp.status;
	pPayload[2] = pCmd->endDevTimeoutRsp.parentInfo;

	pBuf->hdr.handle = handle;

	nwk_fwdPacket(pBuf, arg, pPayload, NWK_END_DEV_TIMEOUT_RSP_SIZE);
}

/*
 * End Device Timeout Request received: an end device has asked how long
 * this parent will hold its state. `pReq' is the parsed request.
 *
 * The request carries two octets and both have to be right: a timeout
 * enumeration of fifteen or more is not a defined value, and the end device
 * configuration field is reserved and must be zero. Either one wrong is
 * answered rather than dropped -- the child is told INCORRECT_VALUE and can try
 * again with something legal, which is a better outcome than a silence it would
 * have to time out on.
 *
 * A request that passes still has to come from a device this node actually has
 * as a child, and an end device at that. Anything else is dropped without a
 * response, because there is nothing to negotiate: a router has no parent's
 * timeout to be granted, and a device with no neighbour entry is not this
 * node's child at all. That is the one path here that frees the buffer, and it
 * frees it precisely because no response is going to be built in it.
 *
 * The granted timeout is written to both the running counter and the
 * configured value. Setting only the configured one would leave the child due
 * to expire on whatever remained of the old count, which for a device that has
 * just asked for a longer timeout is the opposite of what it requested.
 *
 * The response is built in the buffer the request arrived in, which is why the
 * clear comes after the decision and not before: the request's own fields are
 * read right up to the point where the answer is known.
 */
void nwkEndDevTimeoutReqCmdHandler(zb_buf_t *pBuf, nwk_hdr_t *pInHdr,
                                   nwk_endDevTimeoutReqCmd_t *pReq)
{
	nwk_hdr_t nwkHdr;
	nwk_endDevTimeoutRspCmd_t rsp = {0};
	u8 security;

	rsp.cmdId = NWK_CMD_END_DEVICE_TIMEOUT_RSP;

	if (pReq->endDevTimeoutReq.timeout <= NWK_END_DEV_TIMEOUT_ENUM_MAX
	   && pReq->endDevTimeoutReq.configuration == 0) {
		tl_zb_normal_neighbor_entry_t *pEntry =
			nwk_neTblGetByShortAddr(pInHdr->srcAddr);

		if (!pEntry || pEntry->deviceType != NWK_DEVICE_TYPE_ED) {
			zb_buf_free(pBuf);

			return;
		}

		{
			u32 timeout = NWK_END_DEV_TIMEOUT_ZERO_SECS;

			if (pReq->endDevTimeoutReq.timeout) {
				timeout = NWK_END_DEV_TIMEOUT_BASE_SECS
				          << pReq->endDevTimeoutReq.timeout;
			}

			pEntry->timeoutCnt = timeout;
			pEntry->devTimeout = timeout;
		}

		pEntry->endDevCfg = pReq->endDevTimeoutReq.configuration;

		rsp.endDevTimeoutRsp.status = NWK_END_DEV_TIMEOUT_STATUS_SUCCESS;

		/*
		 * A parent that accepts the timeout request itself as a keepalive
		 * says so by passing its own parent information through. One that
		 * does not answers with MAC data polling alone, whatever else its
		 * NIB happens to claim -- promising a keepalive this parent will not
		 * honour would have the child stop polling and be aged out.
		 */
		if (g_zbInfo.nwkNib.parentInfo
		   & NWK_PARENT_INFO_ED_TIMEOUT_REQ_KEEPALIVE) {
			rsp.endDevTimeoutRsp.parentInfo = g_zbInfo.nwkNib.parentInfo;
		} else {
			rsp.endDevTimeoutRsp.parentInfo = NWK_PARENT_INFO_MAC_DATA_POLL_KEEPALIVE;
		}
	} else {
		rsp.endDevTimeoutRsp.status = NWK_END_DEV_TIMEOUT_STATUS_INCORRECT_VALUE;
	}

	zb_buf_clear(pBuf);

	memset(&nwkHdr, 0, sizeof(nwk_hdr_t));

	security = nwk_cmdSecurity();

	nwkHdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	nwkHdr.frameControl.frameType   = FRAME_TYPE_COMMAND;
	nwkHdr.frameControl.security    = security;
	nwkHdr.frameControl.srcIEEEAddr = 1;
	nwkHdr.frameControl.dstIEEEAddr = 1;

	memcpy(nwkHdr.srcIeeeAddr, g_zbInfo.macPib.extAddress, 8);
	memcpy(nwkHdr.dstIeeeAddr, pInHdr->srcIeeeAddr, 8);

	nwkHdr.srcAddr = g_zbInfo.nwkNib.nwkAddr;
	nwkHdr.dstAddr = pInHdr->srcAddr;
	nwkHdr.seqNum  = g_zbInfo.nwkNib.seqNum++;
	nwkHdr.radius  = NWK_RESPONSE_RADIUS;

	nwkHdr.frameHdrLen = getNwkHdrSize(&nwkHdr);

	nwkEndDevTimeoutRspCmdSend(pBuf, &nwkHdr, &rsp,
	                           NWK_INTERNAL_ENDDEVTIMEOUT_RSP_CMD_HANDLE);
}

/*
 * The MAC confirm of an End Device Timeout Response: nothing acts on it, but
 * the buffer still has to be released.
 */
void nwkEndDevTimeoutRspCnfHandler(void *pBuf)
{
	zb_buf_free(pBuf);
}

/* The keepalive message timer, cancelled by keepaliveMsgSendStop. */
ev_timer_event_t *keepaliveMsgSendEvt;

/*
 * Record which keepalive methods (the SDK's keepaliveSupportBit_t) this
 * device's parent supports, in the NIB's parent-information octet.
 */
void nwkEndDevKeepaliveSupport(u8 supportBit)
{
	g_zbInfo.nwkNib.parentInfo = supportBit;
}
