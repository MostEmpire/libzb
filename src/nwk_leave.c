/*
 * nwk_leave.c -- leaving a network, and being told to.
 *
 * The NWK leave procedure (Zigbee spec 3.6.1.10). A device leaves by
 * broadcasting a leave command that names itself by IEEE address; a parent
 * (or the device itself, through the layer above) asks another device to go
 * by unicasting one with the request bit set. This file holds:
 *
 *   tl_zbNwkNlmeLeaveRequestHandler   NLME-LEAVE.request from the layer above
 *   nwkLeaveReqStart, nwkLeaveReqSend, tl_zbNwkSendLeaveReqCmd
 *                                     building and sending the command
 *   nwk_leaveCmdSendCnf, nwk_nlmeLeaveCnf
 *                                     NLME-LEAVE.confirm once it has gone
 *   tl_zbNwkLeaveReqCmdHandler        a received leave command
 *
 * Interface: nwk_leave.h, which also holds the two inline helpers shared
 * with nwk_nlme.c.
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
#include "sdk_zb_common.h"
#include "zb_storage.h"       /* g_zero_addr, g_invalid_addr */
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_string.h"
#include "nwk_cmd.h"
#include "mac_data_primitives.h"
#include "nwk_frame.h"
#include "nwk_addr_map.h"
#include "zb_info.h"
#include "nwk_data.h"
#include "nwk_forward.h"
#include "nwk_hdr.h"
#include "nwk_leave.h"
#include "ss_zdo_security.h"
#include "zb_api_fns.h"
#include "zdo_nwk_manager.h"

#include "nwk_ctx.h"
#include "ss_info_base.h"
#include "sdk_nwk.h"
#include "zb_buffer_model.h"
#include "nwk_handles.h"
#include "nwk_nlme_types.h"
#include "nwk_neighbor.h"

/*
 * nwkCmd_t (nwk_cmd.h) is the command id, three reserved bytes and then a
 * union of every command's payload -- so a one-byte payload sits at +4. The
 * leave payload, nwkCmd_leave_t, is one octet and it is all options. The
 * octet is named as well as its fields because the sender copies it whole
 * onto the air and the builder writes one bit at a time. On the air the
 * command is two octets: the command id and the options.
 */
#define NWK_LEAVE_CMD_SIZE          2

/*
 * NWK_INTERNAL_LEAVE_REQ_CMD_INDIRECT_HANDLE (0xc7, nwk_handles.h): the
 * handle of the leave nwkUnknownEndDevRejoin (nwk_nlme.c) sends to an end
 * device that polled this node without being its child. That device is not
 * in the neighbour or routing tables, so the frame goes through nwk_tx with
 * its indirect argument set -- queued for the device's next poll -- rather
 * than through nwk_fwdPacket, which would look for a route.
 */
#define NWK_LEAVE_SELF_HANDLE       199

/* The command id and its options are two octets; anything shorter is not one. */
#define NWK_LEAVE_CMD_MIN_LEN           2

extern ss_info_base_t ss_ib __attribute__((aligned(4)));   /* this unit sees it 4-aligned */

extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));	/* this unit sees it 4-aligned */

/*
 * Confirm a leave to ZDO (zdo_nlme_leave_confirm_cb), in the request buffer.
 *
 * The buffer that carried the request becomes the confirmation: the departing
 * device's extended address is copied into its first eight bytes and the status
 * follows at +8. Posting it as a task rather than calling the callback keeps
 * the leave off whatever stack decided it.
 */
void nwk_nlmeLeaveCnf(void *pBuf, u8 status, u8 *deviceAddr)
{
	((nlme_leave_cnf_t *)pBuf)->status = status;
	memcpy(pBuf, deviceAddr, 8);

	tl_zbTaskPost(zdo_nlme_leave_confirm_cb, pBuf);
}

/*
 * Report the result of a leave command that has been sent: NLME-LEAVE.confirm
 * in the same buffer, the status taken from byte 9 of the MCPS confirm.
 *
 * The confirmation names the device that left by its IEEE address, so the short
 * address the command went to has to be turned back into one. Three cases, and
 * the two failure cases are deliberately different:
 *
 *   broadcast   -- the address goes to zero. A broadcast leave was not aimed at
 *                  any one device, so there is nobody to name and an all-zero
 *                  address says so.
 *   not mapped  -- the address goes to 0xff repeatedly, the "invalid address"
 *                  marker. Here there *was* a specific device and this node has
 *                  simply forgotten which, which is a different thing to report.
 *   found       -- the mapping is used as it stands.
 *
 * Collapsing the two into one value would lose that distinction, and the
 * application above cannot recover it from anything else in the confirmation.
 *
 * Anything from 0xfff8 up counts as a broadcast (NWK_BROADCAST_MASK,
 * sdk_nwk.h): the mask covers the reserved values as well as the three the
 * specification defines, which is the right reading of "not a single device".
 */
void nwk_leaveCmdSendCnf(void *pBuf, u16 dstAddr)
{
	u8 status = ((u8 *)pBuf)[9];
	u8 extAddr[EXT_ADDR_LEN];

	if ((dstAddr & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK) {
		*(u32 *)&extAddr[0] = 0;
		*(u32 *)&extAddr[4] = 0;
	} else if (zb_address_ieee_by_short_u16(dstAddr, extAddr)) {
		memcpy(extAddr, g_invalid_addr, EXT_ADDR_LEN);
	}

	nwk_nlmeLeaveCnf(pBuf, status, extAddr);
}

/*
 * Send a leave command.
 *
 * Two bytes on the air: the command id and the options octet that says whether
 * the departing device should rejoin and whether its children go with it.
 *
 * Which path it takes depends on the handle. Every leave goes through
 * nwk_fwdPacket, which picks the next hop (a broadcast, a neighbour, or a
 * route), except the one with NWK_LEAVE_SELF_HANDLE: the leave told to an
 * unknown polling end device, which has no entry to route by and is sent
 * through nwk_tx with the destination taken straight from the header and the
 * indirect argument set, to wait for the device's next poll.
 */
void tl_zbNwkSendLeaveReqCmd(zb_buf_t *pBuf, nwk_hdr_t *pNwkHdr,
                             nwkCmd_t *pCmd, u8 handle)
{
	u8 *pPayload = tl_bufInitalloc(pBuf, NWK_LEAVE_CMD_SIZE);

	pPayload[0] = pCmd->cmdId;
	pPayload[1] = pCmd->leave.options;

	pBuf->hdr.handle = handle;

	if (handle == NWK_LEAVE_SELF_HANDLE) {
		nwk_tx(pBuf, pNwkHdr, pNwkHdr->dstAddr, 1, pPayload,
		       NWK_LEAVE_CMD_SIZE);
	} else {
		nwk_fwdPacket(pBuf, pNwkHdr, pPayload, NWK_LEAVE_CMD_SIZE);
	}
}

/*
 * Fill in the network header for a leave command and send it.
 *
 * Everything here is about the frame being originated rather than relayed,
 * which is why the header is built from this node's own identity: its short
 * address as the source, the next sequence number, and -- unusually -- its
 * extended address carried in the header as well.
 *
 * The extended address is the point. A leave says a device is going, and the
 * receiver has to be able to act on that after the short address stops meaning
 * anything, so the frame names the sender the one way that does not expire.
 * That is the `srcIEEEAddr' bit, and it is why the header is eight bytes
 * longer than a data frame's.
 *
 * A radius of one, because a leave only ever travels to the parent or to the
 * child that is leaving. Nothing relays it.
 *
 * Security is asked for only when the network is running secured -- a non-zero
 * security level with all-fresh set -- and even then only if a key is actually
 * preconfigured. Asking for security with no key would fail in the encrypt
 * step and drop the frame, and a leave that cannot be sent is worse than a
 * leave sent in the clear.
 *
 * The header length is measured last, after every field that decides it has
 * been written, and stored where the sender will read it.
 */
void nwkLeaveReqSend(void *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd, u8 handle)
{
	u8 security = nwk_cmdSecurity();

	pNwkHdr->frameControl.frameType = FRAME_TYPE_COMMAND;
	pNwkHdr->frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	pNwkHdr->frameControl.security = security;
	pNwkHdr->frameControl.srcIEEEAddr = 1;

	memcpy(pNwkHdr->srcIeeeAddr, g_zbInfo.macPib.extAddress, 8);

	pNwkHdr->srcAddr = g_zbInfo.nwkNib.nwkAddr;
	pNwkHdr->radius = 1;
	pNwkHdr->seqNum = g_zbInfo.nwkNib.seqNum++;

	pNwkHdr->frameHdrLen = getNwkHdrSize(pNwkHdr);

	tl_zbNwkSendLeaveReqCmd(pBuf, pNwkHdr, pCmd, handle);
}

/*
 * Build the leave command and its header, and hand both to the sender.
 *
 * The three option bits are the whole of what a leave command says, and each
 * comes from somewhere different. Rejoin and remove children come from the
 * request the layer above made -- they are the departing device's business.
 * Request comes from the caller and says which direction this is: set means
 * "you leave", clear means "I am leaving".
 *
 * A broadcast to every receiver-on device has the request bit cleared whatever
 * the caller asked for. Broadcasting an order to leave to everything within
 * earshot is not a thing that can be meant; a broadcast leave is always an
 * announcement.
 *
 * The destination's extended address is looked up and carried in the header
 * when there is one to carry. A unicast leave has a specific device on the
 * other end and naming it by IEEE address is what makes the command survive the
 * short address becoming meaningless -- which, for a leave, it is about to. A
 * broadcast skips the lookup because there is nobody to look up, and a unicast
 * whose address is not known simply goes without.
 *
 * The frame is sent with NWK_INTERNAL_LEAVE_REQ_CMD_HANDLE, whose MCPS
 * confirm nwk_data.c routes to nwk_leaveCmdSendCnf.
 */
void nwkLeaveReqStart(void *pBuf, u32 dstAddr, u32 request)
{
	nlme_leave_req_t *pLeaveReq = pBuf;
	nwk_hdr_t nwkHdr;
	nwkCmd_t  cmd;

	nwkLeaveCmdStart(&nwkHdr, &cmd, dstAddr);

	cmd.leave.rejoin = pLeaveReq->rejoin;
	cmd.leave.removeChildren = pLeaveReq->removeChildren;
	cmd.leave.request = request;

	nwkLeaveCmdFinish(pBuf, &nwkHdr, &cmd, dstAddr,
	                  NWK_INTERNAL_LEAVE_REQ_CMD_HANDLE);
}

/*
 * NLME-LEAVE.request. Decide who is leaving and start the command that says so.
 *
 * The request names a device by IEEE address, and two values mean "me": all
 * zeroes, and this node's own address. Both take the self path, where the frame
 * is broadcast to every receiver-on device rather than sent anywhere in
 * particular -- a device that is leaving has to tell its parent, its children
 * and anything that routes through it, and it no longer has a reliable idea of
 * which of those is which.
 *
 * The rejoin flag is copied into the buffer header on that path, because the
 * layers below need to know whether this leave is a departure or the first half
 * of a rejoin, and the buffer is the only thing that reaches them.
 *
 * Asking somebody *else* to leave needs three things to be true, and each
 * failure is reported differently:
 *
 *   not joined     -- invalid request. This node has no network to remove
 *                     anybody from.
 *   not a neighbour -- unknown device. Leave is a one-hop command; a device
 *                     that is not in the neighbour table cannot be told.
 *   unauthenticated child -- success, and nothing sent. The device never
 *                     finished joining, so there is nothing to undo and nobody
 *                     to tell; the caller asked for it to be gone and it is.
 *
 * The address is copied to the stack first because the confirmation is written
 * back into the same buffer the request arrived in, over the top of it.
 */
void tl_zbNwkNlmeLeaveRequestHandler(void *arg)
{
	nlme_leave_req_t *pLeaveReq = arg;
	tl_zb_normal_neighbor_entry_t *pEntry;
	u8 deviceAddr[EXT_ADDR_LEN];

	memcpy(deviceAddr, pLeaveReq->deviceAddr, EXT_ADDR_LEN);

	if (!memcmp(pLeaveReq->deviceAddr, g_zero_addr, EXT_ADDR_LEN)
	   || !memcmp(pLeaveReq->deviceAddr, g_zbInfo.macPib.extAddress,
	              EXT_ADDR_LEN)) {
		((zb_buf_t *)arg)->hdr.leaveRejoin = pLeaveReq->rejoin ? 1 : 0;

		nwkLeaveReqStart(arg, NWK_BROADCAST_RX_ON_WHEN_IDLE, 0);

		return;
	}

	if (!g_zbNwkCtx.joined) {
		nwk_nlmeLeaveCnf(arg, NWK_STATUS_INVALID_REQUEST, deviceAddr);

		return;
	}

	pEntry = nwk_neTblGetByExtAddr(deviceAddr);

	if (!pEntry) {
		nwk_nlmeLeaveCnf(arg, NWK_STATUS_UNKNOWN_DEVICE, deviceAddr);

		return;
	}

	if (pEntry->relationship == NEIGHBOR_IS_UNAUTH_CHILD) {
		nwk_nlmeLeaveCnf(arg, NWK_STATUS_SUCCESS, deviceAddr);

		return;
	}

	nwkLeaveReqStart(arg, tl_zbshortAddrByIdx(pEntry->addrmapIdx), 1);
}

/*
 * A leave command has arrived. Work out whose leave it is and turn it into the
 * right primitive.
 *
 * Three things have to hold before the command means anything. This node has to
 * be joined -- a leave is about a network membership and there is none. The
 * frame has to be long enough to hold the command id and the options. And the
 * sender's extended address has to be known, because both primitives below
 * name a device by IEEE address and there is no way to invent one.
 *
 * After that the options decide, and the two outcomes are genuinely different
 * primitives rather than two paths to the same one:
 *
 *   a leave indication -- somebody else is going. That is what a command with
 *   the request bit clear says, and it is also what a broadcast says whatever
 *   the request bit claims, because an order to leave broadcast to everything
 *   within earshot cannot have been meant for any one device.
 *
 *   a leave request on this node's own behalf -- this node is going. Two ways
 *   to arrive there. The command asks for children to be removed and it came
 *   from this node's parent, which is a parent taking its subtree with it; or
 *   the command is a request addressed to this node's own short address, which
 *   is somebody with standing asking directly. The second is refused unless the
 *   NIB says leave requests are allowed at all -- that is the attribute that
 *   exists so a device can decline to be evicted.
 *
 * The self-leave is expressed by rewriting the buffer as an NLME-LEAVE.request
 * with an all-zero device address, which is how nwk_leave says "me", and
 * posting it to the handler that would have received one from the layer above.
 * The command arrives and departs as the same buffer either way.
 *
 * A frame that fails one of the checks, or a request this node declines, is
 * freed. nlme_leave_ind_t (nwk_nlme_types.h) is the indication's layout.
 */
void tl_zbNwkLeaveReqCmdHandler(void *pBuf, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd)
{
	nlme_leave_req_t *pLeaveReq = pBuf;
	nlme_leave_ind_t *pLeaveInd = pBuf;
	tl_zb_normal_neighbor_entry_t *pEntry;
	u8 deviceAddr[EXT_ADDR_LEN];
	u16 addrmapIdx;
	u8 rejoin;
	u8 request;
	u8 removeChildren;

	if (!g_zbNwkCtx.joined) {
		zb_buf_free(pBuf);

		return;
	}

	if (((zb_mscp_data_ind_t *)pBuf)->msduLength - pNwkHdr->frameHdrLen
	   <= NWK_LEAVE_CMD_MIN_LEN - 1) {
		zb_buf_free(pBuf);

		return;
	}

	addrmapIdx = 0;

	if (tl_zbExtAddrByShortAddr(pNwkHdr->srcAddr, deviceAddr,
	                           &addrmapIdx) == TL_RETURN_INVALID) {
		zb_buf_free(pBuf);

		return;
	}

	pEntry = nwk_neTblGetByShortAddr(pNwkHdr->srcAddr);

	rejoin = pCmd->leave.rejoin;
	removeChildren = pCmd->leave.removeChildren;
	request = pCmd->leave.request;

	if (!(removeChildren && pEntry
	     && pEntry->relationship == NEIGHBOR_IS_PARENT)) {
		if (!request
		   || (pNwkHdr->dstAddr & NWK_BROADCAST_MASK)
		      == NWK_BROADCAST_MASK) {
			pLeaveInd->rejoin = rejoin;

			memcpy(pLeaveInd->deviceAddr, deviceAddr, EXT_ADDR_LEN);

			tl_zbTaskPost(zdo_nlme_leave_indication_cb, pBuf);

			return;
		}

		if (!g_zbInfo.nwkNib.leaveReqAllowed
		   || pNwkHdr->dstAddr != g_zbInfo.nwkNib.nwkAddr) {
			zb_buf_free(pBuf);

			return;
		}
	}

	memset(pLeaveReq->deviceAddr, 0, EXT_ADDR_LEN);

	pLeaveReq->rejoin = rejoin;
	pLeaveReq->removeChildren = removeChildren;

	tl_zbTaskPost(tl_zbNwkNlmeLeaveRequestHandler, pBuf);
}
