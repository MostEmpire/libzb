/*
 * nwk_data.c -- the network layer's data service: sending, forwarding and
 * receiving NWK frames.
 *
 * The NLDE (network layer data entity, Zigbee specification 3.2.1) carries
 * APS frames between devices. This file holds both directions:
 *
 *   - down: the NLDE-DATA request (tl_zbNwkNldeDataRequestHandler) builds a
 *     NWK header and hands the frame to nwk_fwdPacket, which routes it --
 *     broadcast with a broadcast transaction record and passive
 *     acknowledgement, along a source route, directly to a neighbour, or via
 *     the routing table, starting route discovery when there is no route --
 *     and nwk_tx, which writes the header in front of the payload, applies
 *     NWK security and passes the frame to the MAC (MCPS-DATA.request);
 *   - the MAC's MCPS-DATA confirm, which updates the link and route failure
 *     counts, starts route maintenance when a next hop keeps failing, and
 *     routes the confirm to whichever command or request sent the frame;
 *   - up: the MCPS-DATA indication (tl_zbMacMcpsDataIndicationHandler)
 *     validates and decrypts a received frame, suppresses broadcast
 *     duplicates, and then delivers it (NLDE-DATA.indication), relays it, or
 *     parses and dispatches a NWK command;
 *   - inter-PAN frames, which bypass the network layer in both directions.
 *
 * Interface: nwk_data.h, nwk_forward.h and nwk_receive.h.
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
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_aps_group.h"
#include "sdk_string.h"
#include "aps_rx.h"
#include "aps_tx.h"
#include "nwk_frame.h"
#include "nwk_forward_types.h"
#include "nwk_pending.h"
#include "nwk_primitives.h"
#include "sys_diags.h"
#include "nwk_data.h"
#include "nwk_endDev_timeout.h"
#include "nwk_forward.h"
#include "nwk_hdr.h"
#include "nwk_join.h"
#include "nwk_leave.h"
#include "nwk_panid_conflict.h"
#include "nwk_pend.h"
#include "nwk_routing.h"
#include "nwk_routing_find.h"
#include "ss_nwk_crypto.h"
#include "sdk_zb_mac.h"

#include "zb_info.h"

#include "nwk_ctx.h"
#include "ss_info_base.h"
#include "nwk_neighbor.h"
#include "sdk_zb_config.h"
#include "sdk_zcl_zll.h"
#include "nwk_handles.h"
#include "sdk_nwk.h"
#include "nwk_nlme_types.h"
#include "mac_data_primitives.h"
#include "mac_request.h"
#include "mac_data.h"
#include "zb_buffer_model.h"
#include "sdk_ev.h"
#include "sdk_ev_buffer.h"
#include "sdk_ev_timer.h"
#include "nwk_broadcast.h"
#include "nwk_discovery.h"
#include "nwk_brc.h"
#include "nwk_route_disc.h"
#include "nwk_cmd.h"
#include "nwk_addr_map.h"
#include "nwk_link_status.h"
#include "nwk_main.h"
#include "nwk_receive.h"
#include "nwk_report.h"
#include "nwk_routing_entry.h"
#include "gp_cgp_data.h"

/*
 * The two address modes an NLDE indication can carry, numbered as the APS
 * indication numbers them: a group address, or a short one.
 */
#define NLDE_GROUP_ADDRESS          1
#define NLDE_SHORT_ADDRESS          2

/* The inter-PAN NWK header: just the two bytes of frame control. */
#define NWK_INTERPAN_HDR_LEN        2

/*
 * The status confirmed when NWK security fails on transmit, and the MAC
 * status used to refuse a frame from a device that is not joined (the SDK's
 * nwk.h and tl_zb_mac.h).
 */
#define NWK_STATUS_DECRYPT_ERROR                0xd4
#define MAC_STA_BAD_STATE                       0x19

/*
 * Handles at or above this belong to the network layer itself rather than to a
 * request from above, so a rejected one is dropped instead of confirmed --
 * there is nobody waiting on it.
 */
#define NWK_HANDLE_INTERNAL_FIRST       192

/* The APS addressing mode for a group, which goes out as a multicast. */
#define NWK_ADDR_MODE_GROUP             1

/* The multicast mode: whether the multicast is sent by a member of the group. */
#define NWK_MCAST_MODE_NONMEMBER        0
#define NWK_MCAST_MODE_MEMBER           1

/* The NLME state in which a rejoin request waits for its response. */
#define NWK_STATE_REJOIN_WAIT		   7

/* NLDE-DATA.confirm statuses of the forwarding path (the SDK's nwk.h). */
#define NWK_STATUS_NO_ROUTE_AVAILABLE 0xd1
#define NWK_STATUS_BROADCAST_TABLE_FULL 0xd2

/*
 * NWK command identifiers (Zigbee specification 3.4; the SDK's nwk.h) that
 * sdk_nwk.h does not define.
 */
#define NWK_CMD_ROUTE_REQUEST           0x01
#define NWK_CMD_ROUTE_REPLY             0x02
#define NWK_CMD_ROUTE_RECORD            0x05
#define NWK_CMD_REJOIN_REQUEST          0x06
#define NWK_CMD_LINK_STATUS             0x08
#define NWK_CMD_NETWORK_REPORT          0x09
#define NWK_CMD_NETWORK_UPDATE          0x0a
#define NWK_CMD_ENDDEVTIMEOUT_REQUEST   0x0b

/* Is `a' one of the broadcast addresses, 0xfff8 to 0xffff? */
#define NWK_IS_BROADCAST(a) (((a) & 0xfff8) == 0xfff8)

/* The hook that sees every NLDE data indication; none at boot. */
void (*g_nwkDataIndCb)(void *arg);

extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));	/* this unit sees it 4-aligned */

/*
 * Parse the NWK command in `payload' (`len' bytes: the command identifier and
 * its fields, Zigbee specification 3.4) into *pCmd. Returns 0, or 1 when the
 * payload is shorter than the command's fields, in which case the frame is
 * malformed and nothing beyond the bytes present has been read.
 *
 * Each command's length is checked before its fields are read, including the
 * variable parts that a count in the payload announces: the destination IEEE
 * address of a route request, the two IEEE addresses of a route reply, the
 * relay list of a route record (two bytes per relay), the entries of a link
 * status (three bytes each) and the PAN ids of a network report (two bytes
 * each). The handlers then read those lists through the parsed pointers and
 * counts without going past the frame.
 *
 * A route reply (3.4.2) carries the originator's IEEE address after the path
 * cost when its options say so, and the responder's after that, also when
 * the options say so: the responder's address is at offset 8 when the
 * originator's is absent and at offset 16 when it is present.
 *
 * An unknown command identifier is not parsed here; the dispatch drops it.
 */
static u8 nwkCmdParse(nwkCmd_t *pCmd, const u8 *payload, u8 len)
{
	u8 need;

	if (!len) {
		return 1;
	}

	pCmd->cmdId = payload[0];

	switch (pCmd->cmdId) {
	case NWK_CMD_ROUTE_REQUEST:
		if (len < 6) {
			return 1;
		}
		pCmd->rreq.opts = payload[1];
		if (pCmd->rreq.bf.dstIeeeAddrPresent && len < 6 + 8) {
			return 1;
		}
		pCmd->rreq.routeReqId = payload[2];
		pCmd->rreq.dstAddr = payload[3] + (payload[4] << 8);
		pCmd->rreq.pathCost = payload[5];
		if (pCmd->rreq.bf.dstIeeeAddrPresent) {
			memcpy(pCmd->rreq.dstIeeeAddr, payload + 6, 8);
		}
		break;
	case NWK_CMD_ROUTE_REPLY:
		if (len < 8) {
			return 1;
		}
		pCmd->rrep.opts = payload[1];
		need = 8;
		if (pCmd->rrep.bf.originatorIeeeAddrPresent) {
			need += 8;
		}
		if (pCmd->rrep.bf.responderIeeeAddrPresent) {
			need += 8;
		}
		if (len < need) {
			return 1;
		}
		pCmd->rrep.routeReqId = payload[2];
		pCmd->rrep.originatorAddr = payload[3] + (payload[4] << 8);
		pCmd->rrep.responderAddr = payload[5] + (payload[6] << 8);
		pCmd->rrep.pathCost = payload[7];
		need = 8;
		if (pCmd->rrep.bf.originatorIeeeAddrPresent) {
			memcpy(pCmd->rrep.originatorIeeeAddr, payload + need, 8);
			need += 8;
		}
		if (pCmd->rrep.bf.responderIeeeAddrPresent) {
			memcpy(pCmd->rrep.responderIeeeAddr, payload + need, 8);
		}
		break;
	case NWK_CMD_NETWORK_STATUS:
		if (len < 4) {
			return 1;
		}
		pCmd->nwkStatus.statusCode = payload[1];
		pCmd->nwkStatus.dstAddr = payload[2] + (payload[3] << 8);
		break;
	case NWK_CMD_LEAVE:
		if (len < 2) {
			return 1;
		}
		pCmd->leave.options = payload[1];
		break;
	case NWK_CMD_ROUTE_RECORD:
		if (len < 2 || len < 2 + 2 * payload[1]) {
			return 1;
		}
		pCmd->rrec.relayCnt = payload[1];
		pCmd->rrec.relayList = (u8 *)payload + 2;
		break;
	case NWK_CMD_REJOIN_REQUEST:
		if (len < 2) {
			return 1;
		}
		pCmd->rejoinReq.capability = payload[1];
		break;
	case NWK_CMD_REJOIN_RESPONSE:
		if (len < 4) {
			return 1;
		}
		pCmd->rejoinResp.nwkAddr = payload[1] + (payload[2] << 8);
		pCmd->rejoinResp.status = payload[3];
		break;
	case NWK_CMD_LINK_STATUS:
		if (len < 2) {
			return 1;
		}
		pCmd->linkStatus.options = payload[1];
		if (len < 2 + 3 * pCmd->linkStatus.bf.entryCount) {
			return 1;
		}
		pCmd->linkStatus.entries = (nwk_linkStatusEntry_t *)(payload + 2);
		break;
	case NWK_CMD_NETWORK_REPORT:
		if (len < 10) {
			return 1;
		}
		pCmd->nwkReport.options = payload[1];
		if (len < 10 + 2 * pCmd->nwkReport.bf.reportInfoCnt) {
			return 1;
		}
		memcpy(pCmd->nwkReport.epid, payload + 2, 8);
		pCmd->nwkReport.panIds = (u8 *)payload + 10;
		break;
	case NWK_CMD_NETWORK_UPDATE:
		if (len < 13) {
			return 1;
		}
		pCmd->nwkUpdate.options = payload[1];
		memcpy(pCmd->nwkUpdate.epid, payload + 2, 8);
		pCmd->nwkUpdate.updateId = payload[10];
		pCmd->nwkUpdate.newPanId = payload[11] + (payload[12] << 8);
		break;
	case NWK_CMD_ENDDEVTIMEOUT_REQUEST:
		if (len < 3) {
			return 1;
		}
		pCmd->endDevTimeoutReq.timeout = payload[1];
		pCmd->endDevTimeoutReq.configuration = payload[2];
		break;
	}

	return 0;
}

/*
 * Hand an inter-PAN frame to the application layer.
 *
 * Inter-PAN frames carry no network header and belong to no network, so there
 * is nothing for the network layer to route or decrypt. This posts the frame
 * straight to aps_interPanDataIndCb as a task rather than calling it, which
 * moves the work out of the receive path and onto the event loop.
 */
void tl_zbMacInterPanDataHandle(void *pData)
{
	tl_zbTaskPost(aps_interPanDataIndCb, pData);
}

/*
 * NLDE-DATA.confirm: write the handle and the status into the buffer that
 * carried the request (as nlde_data_cnf_t, nwk_nlme_types.h) and post the
 * buffer to the APS callback as a task rather than calling it directly -- the
 * same deferral tl_zbMacInterPanDataHandle uses above, and for the same
 * reason: this runs on the transmit path.
 */
void nwkNldeDataCnf(void *pBuf, u8 status, u8 nsduHandle)
{
	((nlde_data_cnf_t *)pBuf)->nsduHandle = nsduHandle;
	((nlde_data_cnf_t *)pBuf)->status = status;

	tl_zbTaskPost(aps_nwk_data_confirm_cb, pBuf);
}

/*
 * NLDE-DATA.indication. A frame has come up from the MAC and its network header
 * is parsed; turn the MAC indication into a network one, in place, and pass it
 * on.
 *
 * In place again, and again the two structures share nothing: the MAC record is
 * 44 bytes and the network one is 18, so the smaller is built on the stack and
 * copied over the front of the larger. Everything the network layer wanted out
 * of the MAC record is read before that copy happens.
 *
 * The payload is what is left after the network header, which is why both the
 * pointer and the length are the MAC ones adjusted by the header length the
 * parser measured. Neither the MAC nor the parser could have computed that on
 * its own -- one knows the frame and the other knows the header.
 *
 * The address mode comes from the multicast flag, and it is the only thing in
 * the frame control that decides it: a multicast frame carries a group address
 * and everything else carries a short one.
 *
 * The receive time is zeroed first and only filled in if the NIB says to keep
 * one. `nwkTimeStamp` is an attribute precisely so a build that does not need
 * timestamps does not pay for them, and leaving the field zero is what the
 * absence looks like to whoever reads it next.
 *
 * The indication then goes two ways. A callback the application may have
 * registered sees it first, synchronously, so it can watch every frame; then it
 * is posted to the APS layer as a task rather than called, which is the same
 * deferral tl_zbMacInterPanDataHandle makes above and for the same reason -- this
 * runs on the receive path.
 */
void nwkNldeDataInd(void *arg, nwk_hdr_t *pNwkHdr)
{
	zb_mscp_data_ind_t *pMacDataInd = arg;
	nlde_data_ind_t nldeDataInd;

	nldeDataInd.rxTime = 0;

	nldeDataInd.dstAddrMode = pNwkHdr->frameControl.multicastFlg
	                          ? NLDE_GROUP_ADDRESS : NLDE_SHORT_ADDRESS;

	nldeDataInd.dstAddr = pNwkHdr->dstAddr;
	nldeDataInd.srcAddr = pNwkHdr->srcAddr;

	nldeDataInd.nsduLen = pMacDataInd->msduLength - pNwkHdr->frameHdrLen;
	nldeDataInd.nsdu = pMacDataInd->msdu + pNwkHdr->frameHdrLen;

	nldeDataInd.lqi = pMacDataInd->mpduLinkQuality;
	nldeDataInd.srcMacAddr = pMacDataInd->srcAddr.addr.shortAddr;

	if (g_zbInfo.nwkNib.timeStamp) {
		nldeDataInd.rxTime = pMacDataInd->timestamp;
	}

	nldeDataInd.securityUse = pNwkHdr->frameControl.security;

	memcpy(arg, &nldeDataInd, sizeof(nlde_data_ind_t));

	if (g_nwkDataIndCb) {
		g_nwkDataIndCb(pMacDataInd);
	}

	tl_zbTaskPost(aps_nwk_data_indication_cb, pMacDataInd);
}

/*
 * Send an inter-PAN frame: build the MAC request in place over the network one
 * and hand it to the MAC.
 *
 * An inter-PAN frame has no network header beyond two bytes of frame control,
 * because there is no network to route it through -- that is the whole point of
 * inter-PAN, and it is how touchlink talks to a device that has not joined
 * anything yet. So the two bytes are built here and written into the space
 * immediately before the payload, which the caller left for exactly this, and
 * the MAC payload starts two bytes earlier and is two bytes longer than what
 * came in.
 *
 * The source address mode is always extended. A device sending inter-PAN may not
 * have a short address at all, and the receiver has no network in which to
 * resolve one.
 *
 * The destination PAN is the broadcast PAN unless the touchlink layer has
 * arranged otherwise. It does that with two variables and this is where they are
 * consumed: a PAN id to answer into (dstPanID, aps_rx.h), and a one-shot flag
 * (deviceInfoRsp, sdk_zcl_zll.h) saying that the frame
 * being sent is the answer. The flag is cleared here, so the arrangement covers
 * exactly one frame and the next one broadcasts again.
 *
 * The destination address then splits the same way. Addressed to a specific
 * device -- an extended address, which is the only kind inter-PAN has -- the
 * frame is acknowledged and carries that address. Otherwise it goes to the
 * broadcast short address and is not acknowledged: nothing that hears it is
 * obliged to say so.
 */
void tl_zbNwkInterPanDataReq(void *arg)
{
	nlde_data_req_t *pNldeDataReq = arg;
	zb_mscp_data_req_t macDataReq;
	nwkFrameCtrl_t nwkFrameCtrl;

	memset(&macDataReq, 0, sizeof(zb_mscp_data_req_t));
	memset(&nwkFrameCtrl, 0, sizeof(nwkFrameCtrl_t));

	nwkFrameCtrl.frameType = FRAME_TYPE_INTERPAN;
	nwkFrameCtrl.protocolVer = ZB_PROTOCOL_VERSION;

	macDataReq.msdu = pNldeDataReq->nsdu - NWK_INTERPAN_HDR_LEN;
	macDataReq.msduLength = pNldeDataReq->nsduLen + NWK_INTERPAN_HDR_LEN;

	memcpy(macDataReq.msdu, &nwkFrameCtrl, NWK_INTERPAN_HDR_LEN);

	macDataReq.srcAddr.addrMode = ZB_ADDR_64BIT_DEV;
	macDataReq.dstAddr.addrMode = pNldeDataReq->addrMode;

	if (dstPanID && deviceInfoRsp) {
		deviceInfoRsp = 0;

		macDataReq.dstPanId = dstPanID;
	} else {
		macDataReq.dstPanId = 0xffff;
	}

	macDataReq.msduHandle = pNldeDataReq->ndsuHandle;

	if (pNldeDataReq->addrMode == ZB_ADDR_64BIT_DEV) {
		macDataReq.txOptions = MAC_TX_OPTION_ACKNOWLEDGED_BIT;

		memcpy(macDataReq.dstAddr.addr.extAddr, pNldeDataReq->ieeAddr, 8);
	} else {
		macDataReq.dstAddr.addr.shortAddr = 0xffff;
	}

	memcpy(arg, &macDataReq, sizeof(zb_mscp_data_req_t));

	tl_zbMacMcpsDataRequestProc(arg);
}

/*
 * Put a network header in front of a payload and give the frame to the MAC
 * (MCPS-DATA.request), to `dstAddr' as the next hop, indirectly (held for a
 * sleeping child's poll) when `indirect' is set.
 *
 * The header is built backwards into the caller's buffer: the payload is
 * already sitting where it will be transmitted, the header size is measured
 * first, and the header is written into exactly that many bytes before it. That
 * is why the caller passes a pointer to the payload rather than to the frame --
 * only this function knows how long the header will be, because only it has the
 * parsed header to measure.
 *
 * The MAC request is then built over the front of the same buffer, which is why
 * the buffer handle is read before the clear: it becomes the MAC handle, and
 * everything that was at the front of the buffer is gone a moment later.
 *
 * Both address modes are short. A network-layer frame is between two devices
 * that are on the network, so both have short addresses by definition.
 *
 * Acknowledgement is asked for unless the destination is the reserved broadcast
 * address, which nothing acknowledges. Indirect transmission is asked for when
 * the caller says so -- that is for a sleepy child, where the frame waits until
 * the child polls rather than going out now.
 *
 * A frame may only leave if this node is joined, and there are exactly two
 * exceptions, both of which are how a node that is not joined talks about that
 * fact: a rejoin request, which is how it gets joined, and a leave request,
 * which is how it says it is going. Anything else is refused with a bad-state
 * confirmation rather than sent. (The likely() on the two exceptions only
 * guides block placement.)
 *
 * Security is applied last, after the whole frame exists, because the network
 * header is part of what is authenticated. A failure there is confirmed as a
 * decrypt error and counted; a success is counted too, and those two counters
 * are the diagnostic cluster view of this function.
 */
void nwk_tx(void *arg, nwk_hdr_t *pNwkHdr, u16 dstAddr, u8 indirect,
            u8 *pNsdu, u8 nsduLen)
{
	zb_buf_t *pBuf = arg;
	zb_mscp_data_req_t *pMacDataReq = arg;
	u8 nsduHandle = pBuf->hdr.handle;
	u8 *pMsdu;

	pNwkHdr->frameHdrLen = getNwkHdrSize(pNwkHdr);

	pMsdu = pNsdu - pNwkHdr->frameHdrLen;

	nwkHdrBuilder(pMsdu, pNwkHdr);

	memset(pMacDataReq, 0, sizeof(zb_mscp_data_req_t));

	pMacDataReq->srcAddr.addrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
	pMacDataReq->dstAddr.addrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;

	pMacDataReq->dstAddr.addr.shortAddr = dstAddr;
	pMacDataReq->dstPanId = g_zbInfo.macPib.panId;

	pMacDataReq->msduLength = pNwkHdr->frameHdrLen + nsduLen;
	pMacDataReq->msdu = pMsdu;
	pMacDataReq->msduHandle = nsduHandle;

	if (dstAddr != NWK_BROADCAST_ALL_DEVICES) {
		pMacDataReq->txOptions = MAC_TX_OPTION_ACKNOWLEDGED_BIT;
	}

	if (indirect) {
		pMacDataReq->txOptions |= MAC_TX_OPTION_INDIRECT_TRANSMISSION_BIT;
	}

	if (g_zbNwkCtx.joined
	   || likely(nsduHandle == NWK_INTERNAL_REJOIN_REQ_CMD_HANDLE
	             || nsduHandle == NWK_INTERNAL_LEAVE_REQ_CMD_HANDLE)) {
		if (pNwkHdr->frameControl.security
		   && ss_nwkSecureFrame(pMacDataReq, pNwkHdr->frameHdrLen)) {
			g_sysDiags.nwkTxEnDecryptFail++;

			tl_zbMacMcpsDataRequestSendConfirm(pMacDataReq,
			                                   NWK_STATUS_DECRYPT_ERROR);

			return;
		}

		g_sysDiags.nwkTxCnt++;

		tl_zbMacMcpsDataRequestProc(pMacDataReq);
	} else {
		tl_zbMacMcpsDataRequestSendConfirm(pMacDataReq, MAC_STA_BAD_STATE);
	}
}

/*
 * Send one NLDE-DATA.request: build the network header for it and hand it to
 * whichever transmit path its destination calls for.
 *
 * A request is refused outright unless this device is joined and idle. The
 * refusal is a confirm rather than a drop -- somebody is waiting on it -- but
 * only for handles below the internal range, because a request the network
 * layer raised itself has no caller to confirm to and is simply freed.
 *
 * A request addressed to this device is also refused, with a different
 * status, because the network layer has no loopback: a frame for this device
 * never goes near the radio and there is nothing here that could deliver it.
 *
 * The header is assembled from the request and from three pieces of state that
 * the request does not carry: the protocol version, the sequence number, and
 * the radius when the caller did not name one -- which defaults to twice the
 * maximum depth of the network, the longest path a frame could need.
 *
 * Security is the AND of two things. The caller has to ask for it and the
 * network has to have a security level configured; either one alone leaves the
 * frame in the clear, so a caller cannot turn security on in a network that
 * has none.
 *
 * A group destination becomes a multicast, and whether this device is a
 * member of that group decides the multicast mode -- which in turn decides
 * which radius the receivers count down. A broadcast destination has its route
 * discovery flag cleared, because there is no route to discover to all of them.
 *
 * The last split is between the two transmit paths: a unicast that the caller
 * asked to skip routing for goes straight out, and everything else goes through
 * the forwarding path that will find or discover a route.
 *
 * A request may name an alias source address and sequence number (useAlias,
 * used by Green Power proxies), which then replace this device's own.
 */
void tl_zbNwkNldeDataRequestHandler(void *arg)
{
	nlde_data_req_t *pReq = (nlde_data_req_t *)arg;
	nwk_hdr_t        hdr;
	u8              *pNsdu;
	u16              dstAddr;
	u8               handle;
	u8               secure;

	if (!g_zbNwkCtx.joined || g_zbNwkCtx.user_state) {
		handle = pReq->ndsuHandle;

		if (handle >= NWK_HANDLE_INTERNAL_FIRST) {
			zb_buf_free(pReq);
		} else {
			nwkNldeDataCnf(pReq, NWK_STATUS_INVALID_REQUEST, handle);
		}

		return;
	}

	memset(&hdr, 0, sizeof(nwk_hdr_t));

	handle = pReq->ndsuHandle;

	if (pReq->dstAddr == g_zbInfo.nwkNib.nwkAddr) {
		nwkNldeDataCnf(pReq, NWK_STATUS_INVALID_PARAMETER, handle);

		return;
	}

	((zb_buf_t *)pReq)->hdr.handle = handle;

	hdr.frameControl.protocolVer = ZB_PROTOCOL_VERSION;
	hdr.frameControl.discRoute   = pReq->discoverRoute;
	hdr.frameControl.multicastFlg =
	        (pReq->addrMode == NWK_ADDR_MODE_GROUP) ? 1 : 0;

	secure = 0;

	if (pReq->securityEnable) {
		secure = ss_ib.securityLevel ? 1 : 0;
	}

	hdr.frameControl.security = secure;

	hdr.dstAddr = pReq->dstAddr;

	if (pReq->useAlias) {
		hdr.srcAddr = pReq->aliasSrcAddr;
	} else {
		hdr.srcAddr = g_zbInfo.nwkNib.nwkAddr;
	}

	hdr.radius = pReq->radius;

	if (!hdr.radius) {
		hdr.radius = (u8)(g_zbInfo.nwkNib.maxDepth * 2);
	}

	if (pReq->useAlias) {
		hdr.seqNum = pReq->aliasSeqNum;
	} else {
		hdr.seqNum = g_zbInfo.nwkNib.seqNum++;
	}

	if (hdr.frameControl.multicastFlg) {
		if (aps_group_search_by_addr(pReq->dstAddr)) {
			hdr.mcastControl.multicastMode = NWK_MCAST_MODE_MEMBER;
		} else {
			hdr.mcastControl.multicastMode =
			        NWK_MCAST_MODE_NONMEMBER;
		}

		hdr.mcastControl.nonmemberRadius    = pReq->nonmemberRadius;
		hdr.mcastControl.maxNonmemberRadius = pReq->nonmemberRadius;

		dstAddr = hdr.dstAddr;
	} else {
		dstAddr = hdr.dstAddr;
	}

	if ((dstAddr & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK) {
		hdr.frameControl.discRoute = 0;
	}

	pNsdu = pReq->nsdu;

	if (pReq->unicastSkipRouting
	   && (dstAddr & NWK_BROADCAST_MASK) != NWK_BROADCAST_MASK) {
		nwk_tx(pReq, &hdr, dstAddr, 0, pNsdu, pReq->nsduLen);
	} else {
		nwk_fwdPacket(pReq, &hdr, pNsdu, pReq->nsduLen);
	}
}

/*
 * MCPS-DATA.confirm: the MAC has finished with a frame this layer sent; work
 * out what that means.
 *
 * Two jobs, in this order. First the link quality bookkeeping, which only
 * applies to a unicast: a broadcast has no single peer whose link could be
 * judged, so it skips straight to the dispatch. Then the handle dispatch,
 * which is what actually does something about the confirm.
 *
 * The confirm is copied out of the buffer before anything else, because the
 * buffer is handed on to the dispatch and several of those handlers write over
 * it. The frame itself survives as a pointer in the confirm, and parsing the
 * network header back out of it is how this layer knows which of its own frames
 * it is being told about.
 *
 * A neighbour is judged on every unicast confirm. A success averages the
 * measured link quality into what is already recorded and clears both the
 * failure count and the age, because the peer has just proved it is there. A
 * failure to acknowledge counts against it, and once the count reaches the
 * threshold (NWKC_TRANSFAILURE_CNT_THRESHOLD) the recorded quality is halved
 * -- not zeroed, since one bad patch is not the same as a dead neighbour.
 *
 * A route is judged the same way and separately, by a failure counter in
 * the high half of its status byte, and when that reaches the threshold route
 * maintenance is told which next hop failed so it can look for another.
 *
 * An end device is exempt from all of it -- the route half as well as the
 * neighbour half. A sleeping end device misses acknowledgements as a matter
 * of course, and the route to it is not what failed; counting those misses
 * against the route and calling route maintenance on them would make the
 * router tear down and rediscover a route that was never broken, on every
 * polling gap.
 *
 * The two are deliberately not one test. A neighbour can be unreachable while
 * the route through it is fine for other traffic, and the reverse.
 */
void tl_zbMacMcpsDataConfirmHandler(void *arg)
{
	zb_mscp_data_conf_t cnf;
	nwk_hdr_t hdr;
	nwk_txDataPendEntry_t *pPend;
	nwk_routingTabEntry_t *pRoute;
	tl_zb_normal_neighbor_entry_t *pNbr;
	u8 handle;
	u8 routeFailed;

	memset(&cnf, 0, sizeof(zb_mscp_data_conf_t));

	memcpy(&cnf, arg, sizeof(zb_mscp_data_conf_t));

	nwkHdrParse(&hdr, cnf.msdu);

	if ((hdr.dstAddr & NWK_BROADCAST_MASK) != NWK_BROADCAST_MASK) {
		/* The confirm fields the bookkeeping reads, taken once. */
		u16 dstShortAddr = cnf.dstShortAddr;
		u8  status = cnf.status;
		u8  lqi = cnf.lqi;

		pPend = nwkTxDataPendTabEntryFind(hdr.srcAddr, hdr.dstAddr,
		                                  cnf.msduHandle, hdr.seqNum);

		if (pPend) {
			nwkTxDataPendTabEntryClear(pPend);
		}

		pNbr = nwk_neTblGetByShortAddr(dstShortAddr);

		/* An end device is exempt from all of it; see above. */
		if (!pNbr || pNbr->deviceType != NWK_DEVICE_TYPE_ED) {
			routeFailed = 0;

			if (pNbr) {
				if (status == MAC_SUCCESS) {
					pNbr->lqi = (u8)((pNbr->lqi + lqi) >> 1);
					pNbr->transFailure = 0;
					pNbr->age = 0;
				} else if (status == MAC_STA_NO_ACK) {
					if (pNbr->transFailure++ >= NWKC_TRANSFAILURE_CNT_THRESHOLD) {
						pNbr->lqi = (u8)(pNbr->lqi >> 1);

						if (hdr.frameControl.srcRoute) {
							pNbr->transFailure = 0;
							routeFailed = 1;
						}
					}
				}
			}

			pRoute = nwkRoutingTabEntryDstActiveGet(hdr.dstAddr);

			if (pRoute) {
				if (status == MAC_SUCCESS) {
					pRoute->transFail = 0;
				} else if (status == MAC_STA_NO_ACK) {
					if (pRoute->transFail++
					   >= NWKC_TRANSFAILURE_CNT_THRESHOLD) {
						pRoute->transFail = 0;
						routeFailed = 1;
					}
				}
			} else if (!pNbr && hdr.frameControl.srcRoute) {
				routeFailed = 1;
			}

			if (routeFailed && status == MAC_STA_NO_ACK) {
				nwkRouteMaintenance(&hdr, dstShortAddr);
			}
		}
	}

	handle = cnf.msduHandle;

	/*
	 * The handle dispatch. Handles below NWK_INTERNAL_NSDU_HANDLE came from
	 * the layer above and are confirmed back to it. Of the network layer's
	 * own, the rejoin request starts the rejoin response timeout when the
	 * NLME is waiting for one, the leave request and rejoin response go to
	 * their confirm handlers, a PAN id update that went out starts using the
	 * new PAN id, and the end device timeout response goes to its handler;
	 * the rest only need the buffer freed. The tests are in Telink's order,
	 * not numeric.
	 */
	if (handle < NWK_INTERNAL_NSDU_HANDLE) {
		nwkNldeDataCnf(arg, cnf.status, handle);

		return;
	}

	/* Sent, buffer finished with, nothing waiting on the confirm. */
	if (handle == NWK_INTERNAL_NSDU_HANDLE) {
		zb_buf_free(arg);

		return;
	}

	if (handle == NWK_INTERNAL_DATA_RECEIVED_HANDLE) {
		zb_buf_free(arg);

		return;
	}

	if (handle == NWK_INTERNAL_REJOIN_REQ_CMD_HANDLE) {
		zb_buf_free(arg);

		if (g_zbNwkCtx.state == NWK_STATE_REJOIN_WAIT) {
			tl_zbNwkRejoinRespTimeoutStart();
		}

		return;
	}

	if (handle == NWK_INTERNAL_LEAVE_REQ_CMD_HANDLE) {
		nwk_leaveCmdSendCnf(arg, hdr.dstAddr);

		return;
	}

	if (handle == NWK_INTERNAL_LEAVE_REQ_CMD_INDIRECT_HANDLE) {
		zb_buf_free(arg);

		return;
	}

	if (handle == NWK_INTERNAL_NETWORK_REPORT_CMD_HANDLE) {
		zb_buf_free(arg);

		return;
	}

	if (handle == NWK_INTERNAL_NETWORK_UPDATE_CMD_PAN_ID_UPDATE_HANDLE) {
		zb_buf_free(arg);

		if (cnf.status == MAC_SUCCESS) {
			tl_zbNwkPanidConflictSetPanidStart();
		}

		return;
	}

	if (handle == NWK_INTERNAL_REJOIN_RESP_CMD_HANDLE) {
		tl_zbMcpsRejoinRespCnfHandler(arg, cnf.status, hdr.dstAddr);

		return;
	}

	if (handle == NWK_INTERNAL_ROUTE_REPLY_CMD_HANDLE) {
		zb_buf_free(arg);

		return;
	}

	if (handle == NWK_INTERNAL_ENDDEVTIMEOUT_RSP_CMD_HANDLE) {
		nwkEndDevTimeoutRspCnfHandler(arg);

		return;
	}

	/* A handle nobody has accounted for lands here by the same route. */
	zb_buf_free(arg);
}

/*
 * Set by tl_edBrcDataSkipParentSet: whether an end device's own broadcasts
 * should not be relayed back through its parent.
 */
bool g_edBrcSkipParent;

/* Register the hook that sees every NLDE data indication. */
void tl_nwkDataIndRegister(nwkDataIndCb_t cb)
{
	g_nwkDataIndCb = cb;
}

/*
 * Set whether an end device's own broadcasts should skip its parent
 * (g_edBrcSkipParent).
 */
void tl_edBrcDataSkipParentSet(bool skip)
{
	g_edBrcSkipParent = skip;
}

/*
 * Forward a NWK frame: send the frame in `arg' (header `pNwkHdr', payload
 * `pPayload' of `len' bytes) one hop on towards its destination. Used both for
 * frames this device originates and for frames it relays.
 *
 * Buffer handles: NWK_INTERNAL_NSDU_HANDLE marks a frame being relayed; any
 * other handle is a new transmission. A new data frame, and the network
 * layer's own PAN id update and leave request commands, are first recorded
 * in the pending-transmission table, so that they can wait for route
 * discovery or be retried as a broadcast.
 *
 *   - Broadcasts (0xfff8 and up) go out at once to the MAC broadcast address.
 *     Route requests and link status (command ids 1 and 8) and this device's
 *     own one-hop broadcasts go without a broadcast transaction record. A new
 *     broadcast gets one, or joins the one already there; a relayed broadcast
 *     with no record is dropped. Its first transmission arms passive
 *     acknowledgement and, for 0xffff, the relay to sleeping children; with
 *     no timer free, the retries are given up and the frame is sent once.
 *   - A source-routed frame goes to the next relay in its subframe; on the
 *     last hop (relay index zero), indirectly if the destination sleeps.
 *   - Otherwise a neighbour that is the destination is sent to directly
 *     (indirectly if it sleeps), else the routing table's next hop is used.
 *     A many-to-one route that wants a route record has one sent first
 *     (route record initiation) when this device originated the frame or
 *     its end-device child did. With no route, discovery is started if the
 *     frame allows it and the frame waits in the pending table.
 *   - When nothing works the frame is dropped: confirmed with
 *     NWK_STATUS_NO_ROUTE_AVAILABLE (or NWK_STATUS_BROADCAST_TABLE_FULL) if it
 *     came from the layer above, freed if it is the network layer's own.
 *
 * A missing buffer, a zero radius, an unused buffer or a pending record that
 * already owns this buffer post an exception instead.
 */
void nwk_fwdPacket(void *arg, nwk_hdr_t *pNwkHdr, u8 *pPayload, u8 len)
{
	zb_buf_t *pBuf = arg;
	nwk_txDataPendEntry_t *pending = 0;
	u8 handle;
	u8 newTransmission;
	u16 nextHop;
	u8 indirect = 0;
	nwk_brcTransEntry_t *broadcast;
	u8 routeFound;

	if (!pBuf) {
		sys_exceptionPost(644, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION);
		return;
	}
	handle = pBuf->hdr.handle;
	if (!pNwkHdr->radius) {
		sys_exceptionPost(661, SYS_EXCEPTTION_ZB_NWK_ROUTE_TABLE);
		return;
	}
	if (!pBuf->hdr.used) {
		sys_exceptionPost(666, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION);
		return;
	}
	newTransmission = handle != NWK_INTERNAL_NSDU_HANDLE;
	if ((pNwkHdr->frameControl.frameType == 0 && handle != NWK_INTERNAL_NSDU_HANDLE)
	   || (pNwkHdr->frameControl.frameType == 1
		   && (handle == NWK_INTERNAL_NETWORK_UPDATE_CMD_PAN_ID_UPDATE_HANDLE
			   || handle == NWK_INTERNAL_LEAVE_REQ_CMD_HANDLE))) {
		pending = nwkTxDataPendTabEntryAdd(pBuf, pNwkHdr, pPayload, len, handle);
		/*
		 * Telink's library reads the record's srcBuf even when the add
		 * failed and the pointer is null; that reads flash word zero, which is
		 * never a pool buffer address, so the test is false either way. The
		 * null guard gives the same result without the null dereference.
		 */
		if (pending && pending->srcBuf == pBuf) {
			sys_exceptionPost(678, SYS_EXCEPTTION_ZB_NWK_ROUTE_TABLE);
		}
	}

	if ((pNwkHdr->dstAddr & 0xfff8) == 0xfff8) {
		goto broadcast_packet;
	}

	if (pNwkHdr->frameControl.srcRoute) {
		nextHop = nwkSrcRouteReplayNextHop(pNwkHdr);
		if (!pNwkHdr->srcRouteSubframe.relayIdx) {
			tl_zb_normal_neighbor_entry_t *neighbor = nwk_neTblGetByShortAddr(nextHop);
			if (neighbor) {
				if (neighbor->rxOnWhileIdle) {
					indirect = 0;
				} else {
					indirect = 1;
				}
			}
		}
	} else {
		tl_zb_normal_neighbor_entry_t *neighbor = nwkVaildNeighborToFwd(pNwkHdr->dstAddr);
		nwk_routingTabEntry_t *route;
		if (neighbor) {
			route = nwkRoutingTabGetNextHop(pNwkHdr);
		} else if (!(route = nwkRoutingTabGetNextHop(pNwkHdr))) {
			if (!pNwkHdr->frameControl.discRoute) {
				goto no_route;
			}
			if (!pending) {
				goto report_no_route;
			}
			if (nwkTxDataRouteDiscStart(pNwkHdr)) {
				goto no_route;
			}
			zb_buf_free(pBuf);
			/* Successful discovery guarantees the table entry exists. */
			nwk_routeDiscEntry_t *discovery = nwkRouteDiscEntryDstFind(pNwkHdr->dstAddr);
			pending->bf.needRouteDisc = 1;
			pending->routeReqId = discovery->routeReqId;
			return;
		}
		routeFound = (route != 0);
		if (routeFound && pNwkHdr->frameControl.frameType == 0
		   && route->manyToOne && route->routeRecordRequired) {
			tl_zb_normal_neighbor_entry_t *source = nwk_neTblGetByShortAddr(pNwkHdr->srcAddr);
			if (pNwkHdr->srcAddr == g_zbInfo.nwkNib.nwkAddr
			   || (source && source->deviceType == 2 && source->relationship == 1)) {
				nwkRouteRecordInitiation(pNwkHdr->srcAddr, pNwkHdr->dstAddr);
				if (!route->noRouteCache) {
					route->routeRecordRequired = 0;
				}
			}
		}
		if (neighbor) {
			indirect = !neighbor->rxOnWhileIdle;
			nextHop = pNwkHdr->dstAddr;
		} else if (routeFound) {
			nextHop = route->nextHopAddr;
		} else {
			goto no_route;
		}
	}
	if (nextHop == NWK_ADDR_UNKNOWN) {
		goto no_route;
	}
	goto transmit;

broadcast_packet:
	if (pNwkHdr->frameControl.frameType == 1
	   && (pPayload[0] == 8 || pPayload[0] == 1)) {
		goto send_broadcast;
	}
	if (pNwkHdr->srcAddr == g_zbInfo.nwkNib.nwkAddr && pNwkHdr->radius == 1) {
		nwkTxDataPendTabEntryClear(pending);
		goto send_broadcast;
	}
	broadcast = nwkBrcTransEntryFind(pNwkHdr->srcAddr, pNwkHdr->seqNum);
	if (broadcast) {
		if (newTransmission) {
			broadcast->entry = pending;
		} else {
			pending = broadcast->entry;
		}
	} else {
		if (handle == NWK_INTERNAL_NSDU_HANDLE) {
			zb_buf_free(pBuf);
			return;
		}
		broadcast = nwkBrcTransEntryCreate(pending, pNwkHdr->srcAddr, pNwkHdr->seqNum);
		if (!broadcast) {
			nwkTxDataPendTabEntryClear(pending);
			if (handle < NWK_INTERNAL_NSDU_HANDLE) {
				nwkNldeDataCnf(pBuf, NWK_STATUS_BROADCAST_TABLE_FULL, handle);
			} else {
				zb_buf_free(pBuf);
			}
			return;
		}
		pending = broadcast->entry;
	}
	if (pending && !broadcast->retryTimer) {
		if (ev_timer_enough()) {
			if (pNwkHdr->dstAddr == NWK_BROADCAST_ALL_DEVICES && !broadcast->retries) {
				nwkBrcMsgAllEndDevStart(broadcast);
			}
			nwkBrcMsgPassiveAckTimeoutStart(broadcast);
		} else {
			if (broadcast->passiveAckAddr) {
				ev_buf_free((u8 *)broadcast->passiveAckAddr);
				broadcast->passiveAckAddr = 0;
			}
			nwkTxDataPendTabEntryClear(broadcast->entry);
			broadcast->entry = 0;
		}
	}
send_broadcast:
	nextHop = MAC_SHORT_ADDR_BROADCAST;
	indirect = 0;
transmit:
	nwk_tx(pBuf, pNwkHdr, nextHop, indirect, pPayload, len);
	return;
no_route:
	if (pending) {
		nwkTxDataPendTabEntryClear(pending);
	}
report_no_route:
	if (handle < NWK_INTERNAL_NSDU_HANDLE) {
		nwkNldeDataCnf(pBuf, NWK_STATUS_NO_ROUTE_AVAILABLE, handle);
	} else {
		zb_buf_free(pBuf);
	}
}

/*
 * MCPS-DATA.indication: a frame has arrived from the MAC. Deliver it, relay
 * it, or act on the NWK command it carries.
 *
 * In order:
 *   - a frame to PAN 0xffff is Green Power (protocol version 3, posted to the
 *     GP layer) or inter-PAN (version 2, frame type 3); anything else to that
 *     PAN is dropped, as is everything while the user state is 3;
 *   - the NWK header is parsed; a device that is neither joined nor in an
 *     NLME procedure accepts only inter-PAN frames;
 *   - validation (failures counted in packetValidateDropCount): protocol
 *     version 2, not the reserved frame type, radius left; a broadcast must
 *     be one this device belongs to; a unicast must not claim this device as
 *     its source, and a source-routed one must pass the relay filter; a frame
 *     flagged end-device-initiator must come from an end-device neighbour;
 *   - NWK security is removed (ss_nwkDecryptFrame takes the buffer on
 *     failure), the radius is decremented and the 4-byte MIC dropped from the
 *     length;
 *   - a command frame is parsed into nwkCmd_t by nwkCmdParse, which checks
 *     the payload length of each command before reading its fields; a
 *     command too short for them is dropped as invalid;
 *   - once joined in a secured network, an unsecured data frame, or an
 *     unsecured command other than a rejoin request, is dropped;
 *   - broadcast duplicates: a broadcast already in the transaction table only
 *     records the sender as a passive acknowledgement; a new one gets a
 *     record (unless it is a route request or link status, or has no radius
 *     left);
 *   - a secured frame's sender is entered in the address map from the source
 *     address in the auxiliary security header (except for leave and rejoin
 *     response commands, which go straight to the dispatch);
 *   - a data frame is delivered when it is addressed to this device or is a
 *     broadcast (which is also relayed after its jitter), and otherwise
 *     forwarded, dropping a route whose next hop is the device it came from;
 *   - a command goes to its handler, which owns the buffer from then on.
 *     A route request from this device itself is dropped.
 */
void tl_zbMacMcpsDataIndicationHandler(void *arg)
{
	zb_mscp_data_ind_t *ind = arg;
	u16 macSender = ind->srcAddr.addr.shortAddr;
	nwk_hdr_t hdr = {0};
	nwkCmd_t cmd = {0};
	nwk_brcTransEntry_t *broadcast = 0;
	u8 frameLen, hdrLen, frameType;
	u8 *payload;

	if (ind->dstPanId == 0xffff) {
		u8 control = ind->msdu[0];
		if (((control >> 2) & 15) == 3) {
			tl_zbTaskPost(cGp_mcpsDataInd, arg);
			return;
		}
		if (((control >> 2) & 15) != 2 || (control & 3) != 3) {
			goto discard;
		}
	}
	if (g_zbNwkCtx.user_state == 3) {
		goto discard;
	}
	hdr.frameHdrLen = nwkHdrParse(&hdr, ind->msdu);
	if (ind->msduLength <= hdr.frameHdrLen) {
		goto discard;
	}
	if (!g_zbNwkCtx.joined && !g_zbNwkCtx.state) {
		if (hdr.frameControl.frameType != 3) {
			goto discard;
		}
	}
	if (hdr.frameControl.frameType == 3) {
		tl_zbMacInterPanDataHandle(arg);
		return;
	}
	if (hdr.frameControl.protocolVer != 2 || hdr.frameControl.frameType == 2
	   || !hdr.radius) {
		goto invalid;
	}
	if (NWK_IS_BROADCAST(hdr.dstAddr)) {
		if (!nwkBrcCheckDevMatch(hdr.dstAddr)) {
			goto invalid;
		}
	} else {
		if (hdr.srcAddr == g_zbInfo.nwkNib.nwkAddr) {
			goto invalid;
		}
		if (hdr.frameControl.srcRoute && nwkSourceRoutePacketRelayFilter(&hdr)) {
			goto invalid;
		}
	}
	if (hdr.frameControl.endDevInitiator) {
		tl_zb_normal_neighbor_entry_t *neighbor = nwk_neTblGetByShortAddr(hdr.srcAddr);
		if (!neighbor || neighbor->deviceType != 2) {
			goto invalid;
		}
		hdr.frameControl.endDevInitiator = 0;
	}
	if (hdr.frameControl.security) {
		if (ss_nwkDecryptFrame(arg, hdr.frameHdrLen, ind->msduLength, ind->msdu,
							 &hdr, ind->mpduLinkQuality)) {
			return;
		}
	}
	hdr.radius--;
	ind->msduLength -= hdr.frameControl.security ? 4 : 0;
	frameLen = ind->msduLength;
	hdrLen = hdr.frameHdrLen;
	payload = ind->msdu + hdrLen;
	((zb_buf_t *)arg)->hdr.handle = 193;

	if (hdr.frameControl.frameType == 1
	   && nwkCmdParse(&cmd, payload, frameLen - hdrLen)) {
		goto invalid;
	}
	if (g_zbNwkCtx.joined && ss_ib.securityLevel && !hdr.frameControl.security) {
		if (hdr.frameControl.frameType == 0
		   || (hdr.frameControl.frameType == 1 && cmd.cmdId != 6)) {
			goto discard;
		}
	}
	if (NWK_IS_BROADCAST(hdr.dstAddr)) {
		broadcast = nwkBrcTransEntryFind(hdr.srcAddr, hdr.seqNum);
		if (broadcast) {
			nwkBrcMsgAddSender(broadcast, macSender);
			goto discard;
		}
		if (NWK_IS_BROADCAST(hdr.dstAddr) && hdr.radius) {
			if (hdr.frameControl.frameType != 1 || (cmd.cmdId != 1 && cmd.cmdId != 8)) {
				broadcast = nwkBrcTransEntryCreate(0, hdr.srcAddr, hdr.seqNum);
				if (!broadcast) {
					goto discard;
				}
				nwkBrcMsgAddSender(broadcast, macSender);
			}
		}
	}
	frameType = hdr.frameControl.frameType;
	if (hdr.frameControl.security) {
		u8 auxHeader[14];
		u16 index;
		if (frameType) {
			if (frameType != 1) {
				return;
			}
			if (cmd.cmdId == 4 || cmd.cmdId == 7) {
				goto command;
			}
		}
		memcpy(auxHeader, payload - 14, 14);
		tl_zbNwkAddrMapAdd(macSender, auxHeader + 5, &index);
		frameType = hdr.frameControl.frameType;
	}
	if (frameType == 0) {
		u8 payloadLen = frameLen - hdrLen;
		nwk_routingTabEntry_t *route;
		if (NWK_IS_BROADCAST(hdr.dstAddr)) {
			if (hdr.radius) {
				if (nwkBrcTimerStart(arg, &hdr, payload, payloadLen)) {
					nwkBrcTransTabEntryClear(broadcast);
					goto discard;
				}
				if (!NWK_IS_BROADCAST(hdr.dstAddr)) {
					goto unicast;
				}
			}
			goto deliver;
		}
unicast:
		if (hdr.dstAddr == g_zbInfo.nwkNib.nwkAddr) {
deliver:
			nwkNldeDataInd(arg, &hdr);
			return;
		}
		if (!hdr.radius) {
			goto discard;
		}
		g_sysDiags.relayedUcast++;
		route = nwkRoutingTabEntryDstActiveGet(hdr.dstAddr);
		if (route && route->nextHopAddr == macSender) {
			nwkRoutingTabEntryClear(route);
		}
		nwk_fwdPacket(arg, &hdr, payload, payloadLen);
		return;
	}
	if (frameType != 1) {
		return;
	}
command:
	switch (cmd.cmdId) {
	case 1:
		if (hdr.srcAddr == g_zbInfo.nwkNib.nwkAddr) {
			goto discard;
		}
		nwkRouteReqCmdHandler(arg, &hdr, &cmd); break;
	case 2: nwkRouteReplyCmdHandler(arg, &hdr, &cmd); break;
	case 3: tl_zbNwkStatusCmdHandler(arg, &hdr, &cmd); break;
	case 4: tl_zbNwkLeaveReqCmdHandler(arg, &hdr, &cmd); break;
	case 5: nwkRouteRecordCmdHandler(arg, &hdr, &cmd); break;
	case 6: tl_zbNwkRejoinReqCmdHandler(arg, &hdr, &cmd); break;
	case 7: tl_zbNwkRejoinRespCmdHandler(arg, &hdr, &cmd); break;
	case 8: tl_zbNwkLinkStatusCmdHandler(arg, &hdr, &cmd); break;
	case 9: tl_zbNwkReportCmdHandler(arg, &hdr, &cmd); break;
	case 10: tl_zbNwkNetworkUpdateCmdHandler(arg, &hdr, &cmd); break;
	case 11: nwkEndDevTimeoutReqCmdHandler(arg, &hdr, &cmd); break;
	default: goto discard;
	}
	return;
invalid:
	g_sysDiags.packetValidateDropCount++;
discard:
	zb_buf_free(arg);
}
