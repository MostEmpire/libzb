/*
 * aps.c -- the APS layer's receive-side dispatch, counters and start-up.
 *
 * The parts of the APS layer (Zigbee spec 2.2) that are neither the data
 * service nor binding: parsing the APS header of a received frame, routing
 * received APS commands to the security handlers, queueing group-addressed
 * frames and delivering them to each endpoint in the group one task at a
 * time, the APS frame counter and request handle, initialisation, and two
 * small request helpers. Interface: aps_rx.h (receive side) and aps_tx.h
 * (counters, initialisation, route discovery); the group queue is
 * aps_runtime.h's.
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
#include "af_data.h"
#include "aps_rx.h"     /* aps_hdr_t and this layer's receive-side prototypes */
#include "zb_info.h"
#include "ss_apsSecurityME.h"
#include "ss_aps_security.h"
#include "ss_zdo_security.h"

#include "zb_buffer_model.h"
#include "aps_cmd.h"
#include "aps_runtime.h"
#include "aps_indication.h"
#include "aps_frame_ctrl.h"
#include "sdk_drv_hw.h"
#include "aps_binding.h"
#include "aps_tx.h"
#include "sdk_aps.h"
#include "sdk_nwk.h"
#include "nwk_nlme_types.h"

/*
 * The group-message queue, four slots deep.
 *
 * It holds buffer indices, not pointers: one byte each instead of four. The
 * index is recovered from the pointer by subtracting the pool base and
 * dividing by the 208-byte stride.
 *
 * Read and write positions are free-running bytes masked on use, so the
 * queue is full at three of four rather than four: the fourth slot is what
 * keeps `write == read' meaning empty.
 */
#define APS_GROUP_Q_MASK            (APS_GROUP_Q_NUM - 1)

/* An index of 0xff is not a buffer; the queue uses it to mean nothing here. */
#define APS_GROUP_Q_EMPTY           0xff

/* Request handles run 0..63; see aps_get_handle. */
#define APS_HANDLE_MASK   0x3f

/* zb_bufPool names g_mPool's buffer array in this object. */
ZB_BUF_POOL_ALIAS();

/*
 * The layer's state, zero-filled at boot: the APS frame counter (the SDK's
 * private aps_counter_value), the request handle, and the group queue. The
 * group table's entry counter is not here: the SDK's aps_group.c owns it.
 */
u8 aps_counter;
u8 aps_handle;
aps_group_q_t aps_group_q __attribute__((aligned(4)));

/*
 * A frame addressed to a group has arrived. Park it and let the task loop
 * fan it out.
 *
 * Delivery is deferred because a group frame goes to every endpoint that is
 * a member of that group, and each of those handlers may send. Doing that
 * from the receive path would nest the whole APS layer inside itself;
 * queueing turns it into one task that runs when the current one is
 * finished.
 *
 * A full queue drops the frame rather than blocking. There is nowhere to
 * block to, since this runs under the network layer's delivery, and a group
 * frame is unacknowledged, so dropping it is what the protocol already
 * allows.
 *
 * The buffer's handle byte is cleared: aps_deliver_group_msg uses it as the
 * position in the group's endpoint list.
 */
void aps_process_group_addressed_packet(void *pBuf)
{
	if (((aps_group_q.wIdx - aps_group_q.rIdx) & APS_GROUP_Q_MASK)
	   == APS_GROUP_Q_MASK) {
		zb_buf_free(pBuf);

		return;
	}

	aps_group_q.bufIdx[aps_group_q.wIdx & APS_GROUP_Q_MASK] =
	    (u8)((zb_buf_t *)pBuf - zb_bufPool);
	aps_group_q.wIdx++;

	((zb_buf_t *)pBuf)->hdr.handle = 0;

	tl_zbTaskPost(aps_deliver_group_msg, 0);
}

/*
 * Route a received APS command (Zigbee spec 4.4.10) to whoever handles it.
 *
 * A command whose source address is this device's own is dropped before
 * anything else. Nothing legitimate arrives that way: it means the frame
 * came back round, or something is replaying this device's own traffic.
 *
 * Three of the eight commands this stack knows about have no handler and
 * are dropped with everything unrecognised: update-device, request-key and
 * verify-key are commands a trust centre answers, and this is router
 * firmware.
 *
 * Remove-device has conditions of its own, both about who is allowed to
 * send it. A distributed network has no trust centre, so nobody may order a
 * removal; and the frame has to have been APS-secured, because
 * network-layer security alone only proves the sender is on the network,
 * not that it is the trust centre.
 *
 * The handlers that are called take the buffer and free it themselves;
 * every other path frees it here.
 */
void aps_command_handle(void *arg)
{
	aps_data_ind_t *pInd = arg;

	if (pInd->src_short_addr != g_zbInfo.macPib.shortAddress) {
		switch (pInd->asdu[0]) {
		case APS_CMD_TRANSPORT_KEY:
			ss_apsTransportKeyCmdHandle(pInd);
			return;

		case APS_CMD_REMOVE_DEVICE:
			if (!ss_securityModeIsDistributed() && pInd->securedInApsLayer) {
				ss_apsRemoveDeviceCmdHandle(pInd);
				return;
			}
			break;

		case APS_CMD_SWITCH_KEY:
			ss_apsSwitchKeyCmdHandle(pInd);
			return;

		case APS_CMD_TUNNEL:
			ss_apsTunnelCmdHandle(pInd);
			return;

		case APS_CMD_CONFIRM_KEY:
			ss_apsConfirmKeyCmdHandle(pInd);
			return;

		case APS_CMD_UPDATE_DEVICE:
		case APS_CMD_REQUEST_KEY:
		case APS_CMD_VERIFY_KEY:
		default:
			break;
		}
	}

	zb_buf_free(pInd);
}

/*
 * Parse an APS header (Zigbee spec 2.2.5.1) into *pHdr and return its
 * length.
 *
 * The length is the return value because an APS header is variable and
 * which fields are present is decided entirely by the frame control byte.
 * The caller needs the payload, and the payload starts where this stops.
 *
 * The structure is cleared first and then only the fields this frame
 * carries are written, so a caller can read any field without knowing the
 * frame type: an absent one reads as zero.
 *
 * Three shapes, in the order the frame control decides them. An inter-PAN
 * frame has no endpoints or counter at all, just the cluster and profile
 * identifiers. An acknowledgement in the short format, and any command,
 * carry nothing but the counter. Everything else is a data frame (or a full
 * acknowledgement), and there the delivery mode chooses between a
 * destination endpoint and a group address before the identifiers, source
 * endpoint and counter that all of them share. The indirect delivery mode,
 * withdrawn from the specification, is not tested for and is parsed as
 * the group shape.
 *
 * The extended header is read last and only when its bit is set, and its
 * third byte only for an acknowledgement: the ack bitfield says which
 * blocks of a fragmented transfer's window arrived.
 */
u8 aps_hdr_parse(u8 *pFrame, aps_hdr_t *pHdr)
{
	u8 *p;
	u8  fc;
	u8  frameType;
	u8  deliveryMode;

	memset(pHdr, 0, sizeof(aps_hdr_t));

	fc = pFrame[0];
	pHdr->frameControl = fc;

	p = pFrame + 1;

	frameType = fc & APS_FC_FRAME_TYPE_MASK;

	/* The likely()/unlikely() hints here and below mark the common path. */
	if (unlikely(frameType == APS_FRAME_TYPE_INTERPAN)) {
		pHdr->clusterId = p[0] + (p[1] << 8);
		p += 2;
		pHdr->profileId = p[0] + (p[1] << 8);
		p += 2;
	} else if (unlikely((fc & APS_FC_ACK_FORMAT) || frameType == APS_FRAME_TYPE_CMD)) {
		pHdr->apsCounter = *p++;
	} else {
		deliveryMode = fc & APS_FC_DELIVERY_MODE_MASK;

		if (deliveryMode == APS_DELIVERY_UNICAST
		   || deliveryMode == APS_DELIVERY_BROADCAST) {
			pHdr->dstEndpoint = *p++;
		} else {
			/* APS_DELIVERY_GROUP, and APS_DELIVERY_INDIRECT with it. */
			pHdr->groupId = p[0] + (p[1] << 8);
			p += 2;
		}

		pHdr->clusterId = p[0] + (p[1] << 8);
		p += 2;
		pHdr->profileId = p[0] + (p[1] << 8);
		p += 2;

		pHdr->srcEndpoint = *p++;
		pHdr->apsCounter  = *p++;

		if (likely((fc & APS_FC_EXT_HEADER) != 0)) {
			pHdr->blockControl = *p++;
			pHdr->blockNumber  = *p++;

			if (likely(frameType == APS_FRAME_TYPE_ACK)) {
				pHdr->ackBitfield = *p++;
			}
		}
	}

	return (u8)(p - pFrame);
}

/*
 * Deliver the current group frame to one endpoint, then hand back to the
 * task loop.
 *
 * One endpoint per run is the design. A group frame goes to every endpoint
 * in the group (the SDK's group table, aps_group_ep_info_get), and each
 * delivery may itself send; running them all here would nest the layer
 * inside itself as deeply as the group is wide. So the position within the
 * endpoint list lives in the queued buffer's handle byte -- free, because a
 * received frame has no request to confirm against -- and each run picks up
 * where the last one left off.
 *
 * The frame is copied rather than delivered in place, because the endpoint
 * that receives it owns the buffer afterwards and may hold or free it,
 * while the queued original still has endpoints left to visit. The copy's
 * payload pointer is re-based: `asdu' points into the buffer it was parsed
 * from, so it moves by the same distance from the start.
 *
 * The spare buffer is the argument. When the task is posted from the
 * receive path there is none, so the first thing this does is take one; if
 * the pool is empty it re-posts itself and tries again later rather than
 * dropping the frame.
 *
 * A group with no member endpoints, or whose list has been walked to the
 * end, is dropped here, and then the queue is checked again, because
 * nothing was delivered and nobody else will restart the task.
 */
void aps_deliver_group_msg(void *arg)
{
	zb_buf_t *pBuf = arg;
	zb_buf_t *pCur;
	u8 *pEpList;
	u8  epCnt;
	u8  epIdx;
	u8  bufIdx;

	if (!pBuf) {
		pBuf = zb_buf_allocate();

		if (!pBuf) {
			tl_zbTaskPost(aps_deliver_group_msg, 0);

			return;
		}
	}

	pCur = aps_group_q.pCurBuf;

	if (!pCur) {
		bufIdx = APS_GROUP_Q_EMPTY;

		if (aps_group_q.rIdx != aps_group_q.wIdx) {
			bufIdx = aps_group_q.bufIdx[aps_group_q.rIdx & APS_GROUP_Q_MASK];

			aps_group_q.rIdx++;
		}

		if (bufIdx == APS_GROUP_Q_EMPTY) {
			aps_group_q.pCurBuf = 0;

			zb_buf_free(pBuf);

			return;
		}

		pCur = &g_mPool.pool[bufIdx];

		aps_group_q.pCurBuf = pCur;
	}

	epCnt = 0;

	pEpList = aps_group_ep_info_get(((aps_data_ind_t *)pCur)->dst_addr, &epCnt);

	if (!pEpList || aps_group_q.pCurBuf->hdr.handle >= epCnt) {
		zb_buf_free(aps_group_q.pCurBuf);

		aps_group_q.pCurBuf = 0;

		zb_buf_free(pBuf);

		if (aps_group_q.rIdx != aps_group_q.wIdx) {
			tl_zbTaskPost(aps_deliver_group_msg, 0);
		}

		return;
	}

	memcpy(pBuf, aps_group_q.pCurBuf, ZB_BUF_COPY_LEN);

	pBuf->hdr.handle = 0;

	((aps_data_ind_t *)pBuf)->asdu =
	    (u8 *)pBuf + (((aps_data_ind_t *)pCur)->asdu - (u8 *)pCur);

	epIdx = aps_group_q.pCurBuf->hdr.handle;

	((aps_data_ind_t *)pBuf)->dst_ep = pEpList[epIdx];

	aps_group_q.pCurBuf->hdr.handle = epIdx + 1;

	tl_zbTaskPost(af_aps_data_entry, pBuf);

	if (aps_group_q.pCurBuf->hdr.handle < epCnt) {
		tl_zbTaskPost(aps_deliver_group_msg, 0);

		return;
	}

	zb_buf_free(aps_group_q.pCurBuf);

	aps_group_q.pCurBuf = 0;
}

/*
 * A route discovery confirm carries nothing anyone wants; free the buffer,
 * which is the whole message.
 */
void aps_route_discovery_confirm(void *pBuf)
{
	zb_buf_free(pBuf);
}

/*
 * Return the next APS frame counter.
 *
 * Both of the layer's counters post-increment: the value handed out is the
 * one before the increment. Neither is guarded, because both are only
 * reached from the stack's own task context. This one hands out the whole
 * byte and wraps at 256, as an APS counter does.
 */
u8 aps_get_counter_value(void)
{
	return aps_counter++;
}

/*
 * Return the counter the last frame went out with: the one
 * aps_get_counter_value handed out most recently.
 */
u8 aps_get_current_counter_value(void)
{
	return aps_counter - 1;
}

/*
 * Return the next APS request handle, post-incremented and masked to six
 * bits, so handles run 0..63. A handle only has to stay unique among the
 * requests outstanding at once.
 */
u8 aps_get_handle(void)
{
	return aps_handle++ & APS_HANDLE_MASK;
}

/*
 * Initialise the APS layer and its management entity.
 *
 * The frame counter starts at a random value; the request handle starts at
 * zero. The APS counter goes out on the air, and a device that always began
 * at zero would announce that it had just reset; a handle is local.
 */
void aps_init(void)
{
	aps_counter = drv_u32Rand();
	aps_handle = 0;

	aps_me_init();
}

/*
 * Copy an NLME-ROUTE-DISCOVERY.request into a buffer and post it to the
 * NWK layer: the request the public API (zb_routeRequest) makes. Returns
 * APS_STATUS_TABLE_FULL when the pool is empty. Not linked by this
 * firmware.
 */
u8 aps_route_disc_req(void *pRouteDiscReq)
{
	u8 *pBuf = zb_buf_allocate();

	if (!pBuf) {
		return APS_STATUS_TABLE_FULL;
	}

	memcpy(pBuf, pRouteDiscReq, sizeof(nlme_routeDisc_req_t));

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_ROUTE_DISCOVERY_REQ, pBuf);

	return APS_STATUS_SUCCESS;
}

/*
 * Allocate a buffer and a payload of len bytes inside it; both come back
 * through the pointers. Returns APS_STATUS_TABLE_FULL when the pool is
 * empty. Not linked by this firmware.
 */
u8 aps_txBufInit(void **ppBuf, u8 **ppPayload, u8 len)
{
	void *pBuf = zb_buf_allocate();

	if (!pBuf) {
		return APS_STATUS_TABLE_FULL;
	}

	*ppBuf = pBuf;
	*ppPayload = tl_bufInitalloc(pBuf, len);

	return APS_STATUS_SUCCESS;
}
