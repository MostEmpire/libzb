/*
 * zb_api.c -- the stack's public convenience API.
 *
 * The functions of the SDK's zigbee/zbapi/zb_api.h that applications call
 * instead of the layer primitives: device state queries and setters, start,
 * formation, discovery, join, rejoin, leave and factory reset, permit
 * joining, the APSME security requests, and the ZDP client requests
 * (address, descriptor, bind and management requests), each built in a
 * request descriptor and sent through zdp_data_send. Most are a field
 * access, a call to the layer that does the work, or a request copied into
 * a pool buffer and posted to that layer's queue. Interface: zb_api_fns.h
 * for the functions the firmware calls; zb_address_ieee_by_short is
 * nwk_addr_map.h's.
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
#include "zb_storage.h"       /* g_zero_addr */
#include "sdk_drv_nv.h"
#include "sdk_string.h"
#include "aps_binding.h"
#include "nwk_addr_map.h"
#include "zb_info.h"
#include "ss_aps_security.h"
#include "zb_api_fns.h"
#include "zb_initialize.h"
#include "zdo_cb_register.h"
#include "zdo_nwk_manager.h"
#include "zdp_services.h"
#include "sdk_zb_mac.h"

#include "nwk_ctx.h"
#include "sdk_nwk.h"

/* This unit sees the NWK context 4-aligned. */
extern nwk_ctx_t g_zbNwkCtx __attribute__((aligned(4)));
#include "nwk_nlme_types.h"
#include "mac.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "zdo_callbacks.h"
#include "aps_ib.h"             /* aps_pib_attributes_t */
#include "zdp_types.h"
#include "sdk_af.h"
#include "sdk_bdb.h"
#include "sdk_zdp.h"
#include "sdk_aps.h"
#include "aps_tx.h"
#include "ss_info_base.h"
#include "ss_zdo_types.h"
#include "ss_apsSecurityME.h"
#include "ss_zdo_security.h"
#include "nwk_neighbor.h"
#include "nwk_primitives.h"
#include "mac_scan.h"
#include "ss_sec_ctrl.h"     /* SS_SECUR_NWK_KEY */
#include "zdp_runtime.h"     /* zdo_nwkUpdateReq_t */
#include "sdk_zdo.h"

/*
 * Failure statuses of the request builders when there is no buffer. 10 is
 * not ZDO_INSUFFICIENT_SPACE (0x8a), which the zdo_* entry points in
 * zdo_nwk_manager.c return for the same condition: two layers, two status
 * spaces. The SDK does not name the value.
 */
#define ZB_NLME_LEAVE_NO_BUFFER     10
#define ZB_APSME_REQUEST_KEY_NO_BUFFER  10
#define ZB_NWK_DIRECT_JOIN_NO_BUFFER    10
#define ZB_NLME_DISC_NO_BUFFER          10

/* Valid channels are TL_ZB_MAC_CHANNEL_START (11) to 11 + 15 = 26. */
#define ZB_CHANNEL_SPAN         15

/* zb_rejoin_mode_set's mode for a secure rejoin (REJOIN_SECURITY). */
#define ZB_REJOIN_MODE_SECURE       1

/*
 * ZDP cluster identifiers of the client requests (Zigbee spec 2.4.3), and
 * the payload lengths passed to zdp_data_send. zdp_data_send's second
 * argument is the payload length on the air, transaction sequence number
 * included; Match_Desc_req's is computed from its cluster counts.
 */
#define ZDP_CLUSTER_NWK_ADDR_REQ        0x0000
#define ZDP_CLUSTER_IEEE_ADDR_REQ       0x0001
#define ZDP_CLUSTER_NODE_DESC_REQ       0x0002
#define ZDP_CLUSTER_SIMPLE_DESC_REQ     0x0004
#define ZDP_CLUSTER_MATCH_DESC_REQ      0x0006
#define ZDP_CLUSTER_MGMT_PERMIT_JOIN_REQ    0x0036

#define ZDP_LEN_NWK_ADDR_REQ            11
#define ZDP_LEN_IEEE_ADDR_REQ           5
#define ZDP_LEN_NODE_DESC_REQ           3
#define ZDP_LEN_SIMPLE_DESC_REQ         4
#define ZDP_LEN_MATCH_DESC_FIXED        7
#define ZDP_LEN_MGMT_PERMIT_JOIN_REQ        3
#define ZDP_LEN_POWER_DESC_REQ          3
#define ZDP_LEN_ACTIVE_EP_REQ           3
#define ZDP_LEN_COMPLEX_DESC_REQ        3
#define ZDP_LEN_USER_DESC_REQ           3
#define ZDP_LEN_SYSTEM_SERVER_DISC_REQ  3
#define ZDP_LEN_MGMT_LQI_REQ            2
#define ZDP_LEN_MGMT_BIND_REQ           2
#define ZDP_LEN_MGMT_LEAVE_REQ          10
#define ZDP_LEN_BIND_REQ_GROUP          15
#define ZDP_LEN_BIND_REQ_EXT            22

/*
 * Mgmt_NWK_Update_req lengths by scan duration: an energy scan carries a
 * scan count, a channel change (0xfe) the update id, a manager change
 * (0xff) the update id and the manager's address.
 */
#define ZDP_NWK_UPDATE_SCAN_DURATION_MAX    5
#define ZDP_NWK_UPDATE_CHANNEL_CHANGE       0xfe
#define ZDP_NWK_UPDATE_MANAGER_CHANGE       0xff
#define ZDP_LEN_MGMT_NWK_UPDATE_SCAN        7
#define ZDP_LEN_MGMT_NWK_UPDATE_MANAGER     9
#define ZDP_LEN_MGMT_NWK_UPDATE_BASE        6

/* zb_common.h: compare and copy extended PAN ids. */
#define ZB_EXTPANID_CMP(one, two)   ((u8)!memcmp((one), (two), EXT_PANID_LEN))
#define ZB_EXTPANID_COPY(dst, src)  (memcpy((dst), (src), EXT_PANID_LEN))

/* zb_common.h: RET_ILLEGAL_REQUEST. */
#define RET_ILLEGAL_REQUEST             0x32

/* security_service.h, ss_preconfiguredKey_e: a network key is configured. */
#define SS_PRECONFIGURED_NWKKEY             0x04

/* Start the ZDO's parent announce timer (Zigbee 3.0 Parent_annce). */
void zb_zdoSendParentAnnce(void)
{
	zdo_apsParentAnnceTimerStart();
}

/* Register the application's ZDP callback table. */
void zb_zdoCbRegister(void *pCbTbl)
{
	zdo_zdpCbTblRegister(pCbTbl);
}

/*
 * Return whether the device is factory new: a flag of the network context.
 * "Factory new" and "joined" are not opposites: a device that has left a
 * network is neither.
 */
u8 zb_isDeviceFactoryNew(void)
{
	return g_zbNwkCtx.is_factory_new;
}

/* Return whether the device is joined to a network. */
u8 zb_isDeviceJoinedNwk(void)
{
	return g_zbNwkCtx.joined;
}

/*
 * Rejoin the network by `method' on the channels of `channelMask'
 * (NLME-JOIN.request with rejoin). Returns the ZDO's status.
 */
u8 zb_rejoinReq(u8 method, u32 channelMask)
{
	return zdo_nwk_rejoin_req(method, channelMask);
}

/* Open the local join window for `duration' seconds (0 closes it). */
void zb_nlmePermitJoiningRequest(u8 duration)
{
	zdo_nlme_permit_join(duration);
}

/*
 * Return whether the binding table has an entry for this cluster on this
 * source endpoint. The first argument is a cluster id (the SDK's prototype
 * names it nwkAddr); both callers (zcl_reporting.c, app_time_sync.c) pass
 * one.
 */
u8 zb_bindingTblSearched(u16 clusterId, u8 endpoint)
{
	return aps_bindingTblMatched(clusterId, endpoint);
}

/*
 * Look up the extended address for a network address in the address map;
 * returns the lookup's status. The same code as nwk_addr_map.c's
 * zb_address_ieee_by_short, which this firmware's callers use, so this copy
 * is not linked; it exists for applications that call the public API name.
 */
u8 zb_getExtAddrByNwkAddr(u16 nwkAddr, u8 *pExtAddr)
{
	u16 index;

	return tl_zbExtAddrByShortAddr(nwkAddr, pExtAddr, &index);
}


/*
 * Start the router: post an NLME-START-ROUTER.request. Unlike
 * bdb_routerStart (bdb_base.c), which sets both orders to 15, this leaves
 * the superframe order at zero.
 */
void zb_routerStart(void)
{
	nlme_startRouter_req_t *pReq = zb_buf_allocate();

	if (!pReq) {
		return;
	}

	pReq->beaconOrder = ZB_TURN_OFF_ORDER;
	pReq->superframeOrder = 0;
	pReq->batteryLifeExt = 0;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_START_ROUTER_REQ, pReq);
}

/*
 * Move to another channel and remember it. The range test is one unsigned
 * comparison after subtracting the first channel, so a value below 11 wraps
 * to something large and is rejected by the same test that rejects one
 * above 26.
 *
 * Saving is posted as a task rather than done here, because this can be
 * called from the network layer and a flash write is not something to do on
 * that stack. zb_info_save takes no argument; the task queue calls every
 * task through a one-argument callback type, hence the cast.
 */
void zdo_nlmeChannelShift(u8 channel)
{
	if ((u8)(channel - TL_ZB_MAC_CHANNEL_START) > ZB_CHANNEL_SPAN) {
		return;
	}

	tl_zbMacChannelSet(channel);

	tl_zbTaskPost((void (*)(void *))zb_info_save, 0);
}

/*
 * Hand an NLME-LEAVE.request down to the network layer. Ten bytes are
 * copied, sizeof(nlme_leave_req_t); the SDK declares this as
 * `u8 zb_nlmeLeaveReq(nlme_leave_req_t *req)'. Returns 0, or
 * ZB_NLME_LEAVE_NO_BUFFER.
 */
u8 zb_nlmeLeaveReq(void *pReq)
{
	u8 *pBuf = zb_buf_allocate();

	if (!pBuf) {
		return ZB_NLME_LEAVE_NO_BUFFER;
	}

	memcpy(pBuf, pReq, 10);

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_LEAVE_REQ, pBuf);

	return 0;
}

/*
 * Choose how this device rejoins, by setting two flags of the APS
 * information base (apsUseInsecureJoin and the authenticated flag).
 *
 * Mode 1 turns insecure join off and leaves the authenticated flag alone.
 * Anything else turns it on and clears authenticated, which is the pair a
 * device needs when it is about to rejoin a network it can no longer prove
 * membership of.
 *
 * The asymmetry is the point: switching to secure rejoin only has to withdraw
 * permission, while switching away from it has to withdraw the claim of
 * authentication as well. Granting a capability and dropping an assertion are
 * not the same number of steps.
 */
void zb_rejoin_mode_set(u8 mode)
{
	if (mode == ZB_REJOIN_MODE_SECURE) {
		aps_ib.aps_use_insecure_join = 0;

		return;
	}

	aps_ib.aps_use_insecure_join = 1;
	aps_ib.aps_authenticated = 0;
}

/*
 * Ask for a key (APSME-REQUEST-KEY.request). Eighteen bytes of request are
 * copied into a buffer and the work is posted to the security layer, the
 * same shape as zb_nlmeLeaveReq. Returns 0, or 10 when there is no buffer.
 */
u8 zb_apsmeRequestKeyReq(void *pReq)
{
	u8 *pBuf = zb_buf_allocate();

	if (!pBuf) {
		return ZB_APSME_REQUEST_KEY_NO_BUFFER;
	}

	memcpy(pBuf, pReq, 18);

	tl_zbTaskPost(ss_apsmeRequestKeyReq, pBuf);

	return 0;
}

/*
 * Return the APS channel mask (apsChannelMask). The AIB is not assumed
 * aligned here, so the word is read a byte at a time.
 */
u32 zb_apsChannelMaskGet(void)
{
	return aps_ib.aps_channel_mask;
}

/*
 * Join a device directly, without it having asked (NLME-DIRECT-JOIN.request).
 *
 * The SDK declares this taking the request by value, so its eleven bytes
 * arrive in the argument registers and are spilled to the stack before
 * being copied into the buffer.
 *
 * Returns 0, or 10 when there is no buffer and the request is not made.
 */
u8 zb_nwkDirectJoin(nlme_directJoin_req_t req)
{
	u8 *pBuf = zb_buf_allocate();

	if (!pBuf) {
		return ZB_NWK_DIRECT_JOIN_NO_BUFFER;
	}

	memcpy(pBuf, &req, sizeof(req));

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_DIRECT_JOIN_REQ, pBuf);

	return 0;
}

/*
 * zdp_data_send (zdp_services.h) returns a status. The void requests below
 * discard it; the others hand it back to their caller.
 */

/*
 * The body every ZDP client request here shares: a zeroed request descriptor
 * for this destination, cluster and response callback, the payload of `len'
 * bytes sent through zdp_data_send, and the sequence number it assigned
 * copied to *pSeqNo (zero if the send could not get a buffer). Returns
 * zdp_data_send's status.
 *
 * The 25-byte descriptor (zdo_req_t) is built on the stack and passed to
 * zdp_data_send, which writes the assigned sequence number into it. On
 * allocation failure it leaves the initial zero there, and that zero is
 * still written to *pSeqNo.
 */
static inline __attribute__((always_inline)) u8
zb_zdpReqSend(u16 dstNwkAddr, u16 clusterId, void *pReq, u8 len, u8 *pSeqNo,
              void *indCb)
{
	zdo_req_t ctx;
	u8 status;

	memset(&ctx, 0, sizeof(ctx));

	ctx.dstAddr = dstNwkAddr;
	ctx.clusterId = clusterId;
	ctx.pCb = indCb;

	status = zdp_data_send(pReq, len, &ctx);

	*pSeqNo = ctx.seqNum;

	return status;
}

/* Send IEEE_addr_req: ask a device for its IEEE address. */
void zb_zdoIeeeAddrReq(u16 dstNwkAddr, void *pReq, u8 *pSeqNo, void *indCb)
{
	zb_zdpReqSend(dstNwkAddr, ZDP_CLUSTER_IEEE_ADDR_REQ, pReq,
	              ZDP_LEN_IEEE_ADDR_REQ, pSeqNo, indCb);
}

/*
 * Send NWK_addr_req: ask the network which short address belongs to an
 * extended one. The same request as zb_zdoIeeeAddrReq with a different
 * cluster and payload length.
 */
void zb_zdoNwkAddrReq(u16 dstNwkAddr, void *pReq, u8 *pSeqNo, void *indCb)
{
	zb_zdpReqSend(dstNwkAddr, ZDP_CLUSTER_NWK_ADDR_REQ, pReq,
	              ZDP_LEN_NWK_ADDR_REQ, pSeqNo, indCb);
}

/*
 * Send Simple_Desc_req: ask an endpoint to describe itself. Two bytes of
 * address and one of endpoint, so a fixed payload of four with the sequence
 * number in front.
 */
void zb_zdoSimpleDescReq(u16 dstNwkAddr, void *pReq, u8 *pSeqNo, void *indCb)
{
	zb_zdpReqSend(dstNwkAddr, ZDP_CLUSTER_SIMPLE_DESC_REQ, pReq,
	              ZDP_LEN_SIMPLE_DESC_REQ, pSeqNo, indCb);
}

/*
 * Send Node_Desc_req: ask a device to describe itself. The address of
 * interest is the whole request.
 */
void zb_zdoNodeDescReq(u16 dstNwkAddr, void *pReq, u8 *pSeqNo, void *indCb)
{
	zb_zdpReqSend(dstNwkAddr, ZDP_CLUSTER_NODE_DESC_REQ, pReq,
	              ZDP_LEN_NODE_DESC_REQ, pSeqNo, indCb);
}

/*
 * Send Match_Desc_req: ask who supports a given set of clusters.
 *
 * The payload length is not a constant: two cluster lists of caller-chosen
 * length ride along, so it is 7 + 2 * (numInClusters + numOutClusters),
 * computed after the descriptor is set up.
 */
void zb_zdoMatchDescReq(u16 dstNwkAddr, zdo_match_descriptor_req_t *pReq, u8 *pSeqNo,
                        void *indCb)
{
	zdo_req_t ctx;

	memset(&ctx, 0, sizeof(ctx));

	ctx.dstAddr = dstNwkAddr;
	ctx.clusterId = ZDP_CLUSTER_MATCH_DESC_REQ;
	ctx.pCb = indCb;

	zdp_data_send(pReq,
	              ZDP_LEN_MATCH_DESC_FIXED
	              + 2 * (pReq->num_in_clusters + pReq->num_out_clusters),
	              &ctx);

	*pSeqNo = ctx.seqNum;
}

/*
 * Return the device to its out-of-the-box state.
 *
 * Which of the two things happens depends on whether it is on a network. A
 * device that is already factory new has nothing to leave, so the flash is
 * cleared directly and the application is told it succeeded. A device that has
 * joined must leave first: clearing the flash underneath a live network would
 * leave its parent holding a child entry for an address that no longer answers,
 * and the neighbours would keep routing through it until their own ageing
 * caught up.
 *
 * On the leave path the notification is posted only if the request was
 * accepted. A rejected request means the device is still on the network and
 * nothing has been reset, so telling the application otherwise would be a lie;
 * the leave confirmation is what carries the outcome instead.
 *
 * The leave request is all zero: an all-zero address means "this device
 * itself", with no rejoin and children kept.
 *
 * The status is posted as the task argument rather than through any
 * structure, so one byte is the whole message; the value one on the direct
 * path is read as "succeeded" by zb_factoryResetNotify.
 */
void zb_factoryReset(void)
{
	u8 factoryNew = g_zbNwkCtx.is_factory_new;
	u8 status;

	if (!factoryNew) {
		nlme_leave_req_t req;

		memset(req.deviceAddr, 0, sizeof(req.deviceAddr));

		req.removeChildren = 0;
		req.rejoin = 0;

		status = zb_nlmeLeaveReq(&req);
	} else {
		nv_resetToFactoryNew();

		status = 1;
	}

	if (status) {
		tl_zbTaskPost(zb_factoryResetNotify, (void *)(u32)status);
	}
}

/*
 * Ask the network layer to look for networks (NLME-NETWORK-DISCOVERY.request),
 * on behalf of the application. Returns 0, or 10 when there is no buffer.
 *
 * The request is copied into a stack buffer because the caller's copy is its
 * own -- tl_zbPrimitivePost queues a pointer and returns, and the network layer
 * reads it later.
 *
 * The state is written into the shared context rather than into the
 * request, because it is not a property of this discovery: it is what the
 * network layer will report itself as doing while the scan runs, and the
 * confirm handler reads it back to know which caller to answer.
 */
u8 zb_nwkDiscReq(nlme_nwkDisc_req_t *pReq, u8 state)
{
	nlme_nwkDisc_req_t *pBuf = zb_buf_allocate();

	if (!pBuf) {
		return ZB_NLME_DISC_NO_BUFFER;
	}

	pBuf->scanChannels = pReq->scanChannels;
	pBuf->scanDuration = pReq->scanDuration;

	g_zbNwkCtx.state = state;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_NWK_DISCOVERY_REQ, pBuf);

	return 0;
}

/*
 * Tell the application a factory reset finished.
 *
 * Reported as a leave confirm (nlme_leave_cnf_t), not as a reset of its
 * own: from the application's side a factory
 * reset and a leave end the same way -- this device is no longer on a network
 * -- and giving them one notification means the application needs one path to
 * handle it.
 *
 * The device address is zeroed, which is this stack's way of saying "the device
 * reporting"; zdo_nlme_leave_confirm_cb reads the same convention on the way
 * in.
 *
 * Anything other than success becomes NWK_STATUS_INVALID_REQUEST. There is only
 * one way for this to go right and the caller does not get to say which way it
 * went wrong.
 */
void zb_factoryResetNotify(void *arg)
{
	/* The status arrives in the task argument; see zb_factoryReset. */
	u8 success = (u8)(u32)arg;

	nlme_leave_cnf_t cnf;

	memset(cnf.deviceAddr, 0, sizeof(cnf.deviceAddr));

	cnf.status = (success == TRUE) ? NWK_STATUS_SUCCESS
	                               : NWK_STATUS_INVALID_REQUEST;

	if (zdoAppIndCbLst && zdoAppIndCbLst->zdpLeaveCnfCb) {
		zdoAppIndCbLst->zdpLeaveCnfCb(&cnf);
	}
}

/*
 * Ask the network layer to form a network (NLME-NETWORK-FORMATION.request).
 * Returns RET_OK, or RET_NO_MEMORY when there is no buffer.
 *
 * The request is posted rather than performed: forming means an energy scan
 * across every channel in the mask followed by an active scan, which takes
 * seconds, so this returns as soon as the primitive is queued and the answer
 * comes back as a formation confirm.
 *
 * A configured extended PAN id is copied into the NIB first, and only if the
 * application actually set one. Zero means "no preference" and must not be
 * copied, because the NIB may already hold an id from an earlier attempt that
 * is still the right answer -- overwriting it with zero would have the
 * formation invent a new network where it should have rejoined its own.
 *
 * Beacon and superframe orders are both fifteen: this stack forms non-beacon
 * networks only, and fifteen in both is how that is said.
 *
 * The distributed network address is deliberately not written. This is a
 * centralised formation, so the field has no meaning, and the network layer
 * reads it only when distributedNetwork is set -- which is cleared here.
 */
u8 zb_nwkFormation(u32 scanChannels, u8 scanDuration)
{
	nlme_nwkFormation_req_t *pReq = zb_buf_allocate();

	if (!pReq) {
		return RET_NO_MEMORY;
	}

	if (!ZB_EXTPANID_CMP(aps_ib.aps_use_ext_panid, g_zero_addr)) {
		ZB_EXTPANID_COPY(g_zbInfo.nwkNib.extPANId, aps_ib.aps_use_ext_panid);
	}

	pReq->scanChannels    = scanChannels;
	pReq->scanDuration    = scanDuration;
	pReq->beaconOrder     = ZB_TURN_OFF_ORDER;
	pReq->superframeOrder = ZB_TURN_OFF_ORDER;
	pReq->batteryLifeExt  = 0;
	pReq->distributedNetwork = 0;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_NWK_FORMATION_REQ, pReq);

	return RET_OK;
}

/* Mgmt_Permit_Joining_req's payload (zdp.h): two octets on the air. */
typedef struct {
	u8 permit_duration;         /* +0 */
	u8 trust_center_significance; /* +1 */
} zdo_mgmt_permit_join_req_t;


/*
 * Build and send Mgmt_Permit_Joining_req in *ctx and return zdp_data_send's
 * status; the assigned sequence number goes to *seqNo. The payload is two
 * octets and the length passed is three: zdp_data_send counts the
 * transaction sequence number it prepends.
 *
 * Inline, so that zb_mgmtPermitJoinReq's two send paths (with and without
 * a callback) each get a copy specialised for their callback.
 */
static inline u8 zdo_mgmtPermitJoinSend(u16 dstNwkAddr, u8 permitJoinDuration,
                                        u8 tcSignificance, u8 *seqNo,
                                        void *indCb, zdo_req_t *ctx)
{
	zdo_mgmt_permit_join_req_t req;
	u8 status;

	req.permit_duration = permitJoinDuration;
	req.trust_center_significance = tcSignificance;

	memset(ctx, 0, sizeof(*ctx));

	ctx->dstAddr   = dstNwkAddr;
	ctx->clusterId = ZDP_CLUSTER_MGMT_PERMIT_JOIN_REQ;
	ctx->pCb       = indCb;

	status = zdp_data_send(&req, ZDP_LEN_MGMT_PERMIT_JOIN_REQ, ctx);

	*seqNo = ctx->seqNum;

	return status;
}

/*
 * Open or close the join window, here or somewhere else
 * (Mgmt_Permit_Joining_req, Zigbee spec 2.4.3.3.7).
 *
 * Three destinations and three different amounts of work. Addressed to this
 * device, there is nothing to send: the request is performed locally and the
 * NLME's own status is returned, and no sequence number is written back because
 * no ZDP transaction ever existed.
 *
 * Addressed to a broadcast, the local network layer is told as well as the
 * air, because this device is one of the routers the broadcast is aimed at and
 * would otherwise be the only one not to act on it. The indication callback is
 * dropped on that path -- a broadcast has no single responder to wait for, so a
 * callback registered against it would never be called and would hold its
 * context forever.
 *
 * Addressed to one device, it is an ordinary unicast ZDP request and the
 * callback is kept.
 *
 * The broadcast test (ZB_NWK_IS_ADDRESS_BROADCAST) masks rather than
 * comparing against 0xfffb..0xffff, so it also catches 0xfff8 to 0xfffa,
 * addresses the standard reserves.
 */
u8 zb_mgmtPermitJoinReq(u16 dstNwkAddr, u8 permitJoinDuration,
                        u8 tcSignificance, u8 *seqNo, void *indCb)
{
	/* The two mutually exclusive send paths share one request descriptor. */
	zdo_req_t ctx;

	if (dstNwkAddr == g_zbInfo.nwkNib.nwkAddr) {
		return zdo_nlme_permit_join(permitJoinDuration);
	}

	if (ZB_NWK_IS_ADDRESS_BROADCAST(dstNwkAddr)) {
		zdo_nlme_permit_join(permitJoinDuration);

		return zdo_mgmtPermitJoinSend(dstNwkAddr, permitJoinDuration,
		                              tcSignificance, seqNo, 0, &ctx);
	}

	return zdo_mgmtPermitJoinSend(dstNwkAddr, permitJoinDuration,
	                              tcSignificance, seqNo, indCb, &ctx);
}

/*
 * The rest of the API, not linked by this firmware. Almost all of it is
 * one call or one field: an accessor on the NIB, the MAC PIB or the network
 * context, a request copied into a pool buffer and posted to the layer that
 * serves it, or a ZDP request sent through zb_zdpReqSend.
 */

/* Mark the device factory new, or not. */
void zb_deviceFactoryNewSet(bool new)
{
	g_zbNwkCtx.is_factory_new = new;
}

/* Return whether the MAC answers association requests (macAssociationPermit). */
bool zb_getMacAssocPermit(void)
{
	return g_zbInfo.macPib.associationPermit;
}

/* Set whether NLDE-DATA requests may discover routes. */
void zb_nldeDataDiscoverRouteSet(bool enable)
{
	g_zbNwkCtx.discoverRoute = enable;
}

/* Return whether NLDE-DATA requests may discover routes. */
bool zb_nldeDataDiscoverRouteGet(void)
{
	return g_zbNwkCtx.discoverRoute;
}

/* Set the extended PAN id to join (apsUseExtendedPANID; zero: any). */
void zb_apsExtPanidSet(u8 *panId)
{
	memcpy(aps_ib.aps_use_ext_panid, panId, EXT_PANID_LEN);
}

/* Return the node's logical device type (coordinator, router, end device). */
u8 zb_getDeviceType(void)
{
	return af_nodeDevTypeGet();
}

/* Copy this device's IEEE address to extAddr. */
void zb_getLocalExtAddr(u8 *extAddr)
{
	memcpy(extAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);
}

/* Return this device's network address. */
u16 zb_getLocalShortAddr(void)
{
	return g_zbInfo.macPib.shortAddress;
}

/* Return the parent's network address. */
u16 zb_getParentShortAddr(void)
{
	return tl_zbNeighborParentShortAddrGet();
}

/*
 * Look up the network address for an extended address in the address map;
 * returns the lookup's status. The address-map index is not wanted.
 */
u8 zb_getNwkAddrByExtAddr(u8 *extAddr, u16 *nwkAddr)
{
	u16 idx;

	return tl_zbShortAddrByExtAddr(nwkAddr, extAddr, &idx);
}

/* Set the period of the NWK link status command, in seconds. */
void zb_nlmeSetLinkStsPeriod(u8 periodInSec)
{
	g_zbInfo.nwkNib.linkStatusPeriod = periodInSec;
}

/* Ask the ZDO to poll the parent once (end devices). */
void zb_endDeviceSyncReq(void)
{
	zdo_syncReq();
}

/* Return the poll rate. A router does not poll: the rate is zero. */
u32 zb_getPollRate(void)
{
	return 0;
}

/*
 * Start an active scan of the given channels for the application,
 * posted straight to the MAC; the additional-neighbour table that collects
 * the beacons is emptied first, and the NLME goes back to idle. Returns
 * RET_OK, or RET_NO_MEMORY when there is no buffer.
 */
u8 zb_mlmeScanRequest(u32 scanChannels)
{
	zb_mac_mlme_scan_req_t *pScan;

	tl_zbAdditionNeighborReset();

	pScan = zb_buf_allocate();
	if (!pScan) {
		return RET_NO_MEMORY;
	}

	pScan->channelPage = 0;
	pScan->scanChannels = scanChannels;
	pScan->scanType = ACTIVE_SCAN;
	pScan->scanDuration = g_zbNwkCtx.scanDuration;

	tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_SCAN_REQ, pScan);

	g_zbNwkCtx.state = NLME_STATE_IDLE;

	return RET_OK;
}

/*
 * Join by association a network found by an earlier scan: tune
 * to its channel and post an NLME-JOIN.request naming it. Returns RET_OK,
 * or RET_NO_MEMORY when there is no buffer.
 */
u8 zb_nwkAssociateJoinRequest(u8 channel, u8 *extPanId)
{
	nlme_join_req_t *pReq;

	tl_zbMacChannelSet(channel);

	pReq = zb_buf_allocate();
	if (!pReq) {
		return RET_NO_MEMORY;
	}

	memset(pReq, 0, sizeof(nlme_join_req_t));
	memcpy(pReq->extPANId, extPanId, EXT_PANID_LEN);
	pReq->capabilityInfo = af_nodeMacCapabilityGet();
	pReq->rejoinNwk = NLME_REJOIN_METHOD_ASSOCIATION;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_JOIN_REQ, pReq);

	return RET_OK;
}

/*
 * Copy a security request of len bytes into a buffer and post `task' to
 * run it. Returns RET_NO_MEMORY if there is no buffer, else RET_OK. The
 * three APSME requests below are this with their own request and task.
 */
static inline __attribute__((always_inline)) u8
zb_ssReqPost(tl_zb_callback_t task, void *pReq, u32 len)
{
	u8 *pBuf = zb_buf_allocate();

	if (!pBuf) {
		return RET_NO_MEMORY;
	}

	memcpy(pBuf, pReq, len);

	tl_zbTaskPost(task, pBuf);

	return RET_OK;
}

/* APSME-REMOVE-DEVICE.request, run by ss_apsmeRemoveDeviceReq. */
u8 zb_apsmeRemoveDevReq(ss_apsmeRemoveDeviceReq_t *pRemoveDevReq)
{
	return zb_ssReqPost(ss_apsmeRemoveDeviceReq, pRemoveDevReq,
	                    sizeof(ss_apsmeRemoveDeviceReq_t));
}

/* APSME-TRANSPORT-KEY.request, run by ss_apsmeTransportKeyReq. */
u8 zb_apsmeTransportKeyReq(ss_apsmeTransportKeyReq_t *pTransportKeyReq)
{
	return zb_ssReqPost(ss_apsmeTransportKeyReq, pTransportKeyReq,
	                    sizeof(ss_apsmeTransportKeyReq_t));
}

/* APSME-SWITCH-KEY.request, run by ss_apsmeSwitchKeyReq. */
u8 zb_apsmeSwitchKeyReq(ss_apsmeSwitchKeyReq_t *pSwitchKeyReq)
{
	return zb_ssReqPost(ss_apsmeSwitchKeyReq, pSwitchKeyReq,
	                    sizeof(ss_apsmeSwitchKeyReq_t));
}

/*
 * Update the network key. Only a trust centre does that; this router build
 * refuses the request with RET_ILLEGAL_REQUEST.
 */
u8 zb_tcUpdateNwkKey(void *pTcUpdateNwkKey)
{
	return RET_ILLEGAL_REQUEST;
}

/* Start a route discovery (NLME-ROUTE-DISCOVERY.request). */
u8 zb_routeRequest(void *pRouteDiscReq)
{
	return aps_route_disc_req(pRouteDiscReq);
}

/* Broadcast a Device_annce for this device. Returns ZDO_SUCCESS. */
u8 zb_zdoSendDevAnnance(void)
{
	zdo_device_announce_send();

	return ZDO_SUCCESS;
}

/* Register the application's MAC indication callbacks. */
void zb_macCbRegister(mac_appIndCb_t *cb)
{
	mac_appIndCbRegister(cb);
}

/*
 * Back to factory new: a device on a network leaves it first
 * (zb_factoryReset), one that is not is reset through BDB directly.
 */
void zb_resetDevice2FN(void)
{
	if (g_zbNwkCtx.joined) {
		zb_factoryReset();
	} else {
		tl_bdbReset2FN();
	}
}

/*
 * Install a network's parameters directly, without joining:
 * channel, PAN id and short address in both the MAC PIB and the NIB, the
 * extended PAN id (also taken as the trust centre's address), the network key
 * as key 0, and the device is no longer factory new.
 */
void zb_joinAFixedNetwork(u8 channel, u16 panId, u16 shortAddr, u8 *extPanId, u8 *nwkKey)
{
	tl_zbMacChannelSet(channel);

	g_zbInfo.macPib.shortAddress = shortAddr;
	g_zbInfo.nwkNib.nwkAddr = shortAddr;
	g_zbInfo.macPib.panId = panId;
	g_zbInfo.nwkNib.panId = panId;
	memcpy(g_zbInfo.nwkNib.extPANId, extPanId, EXT_PANID_LEN);
	memcpy(g_zbInfo.nwkNib.ieeeAddr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);

	ss_ib.activeSecureMaterialIndex = 0;
	memcpy(ss_ib.trust_center_address, extPanId, EXT_ADDR_LEN);
	memcpy(ss_ib.nwkSecurMaterialSet[0].key, nwkKey, sizeof(ss_ib.nwkSecurMaterialSet[0].key));

	g_zbNwkCtx.is_factory_new = 0;
}

/*
 * Rejoin the network with this extended PAN id, insecurely and
 * unauthenticated, on the APS channel mask.
 */
void zb_extPanIdRejoin(u8 *extPanId)
{
	memcpy(aps_ib.aps_use_ext_panid, extPanId, EXT_PANID_LEN);

	g_zbNwkCtx.is_factory_new = 0;

	aps_ib.aps_use_insecure_join = 1;
	aps_ib.aps_authenticated = 0;

	zdo_nwk_rejoin_req(NLME_REJOIN_METHOD_REJOIN, aps_ib.aps_channel_mask);
}

/*
 * Pre-configure the network key, factory-new devices only. With
 * enTransKey clear the device counts as authenticated as soon as it is
 * associated, without waiting for a transport-key.
 */
void zb_preConfigNwkKey(u8 *nwkKey, bool enTransKey)
{
	/* The flag is narrowed to a bool, as zb_isDeviceFactoryNew's result. */
	bool factoryNew = g_zbNwkCtx.is_factory_new;

	if (!factoryNew) {
		return;
	}

	ss_zdoNwkKeyConfigure(nwkKey, 0, SS_SECUR_NWK_KEY);
	ss_zdoUseKey(0);

	if (!enTransKey) {
		aps_ib.aps_authenticated = 1;
	}

	ss_ib.preConfiguredKeyType |= SS_PRECONFIGURED_NWKKEY;
}

/* Send Power_Desc_req: the same shape as zb_zdoNodeDescReq. */
u8 zb_zdoPowerDescReq(u16 dstNwkAddr, void *pReq, u8 *seqNo, void *indCb)
{
	return zb_zdpReqSend(dstNwkAddr, POWER_DESC_REQ_CLID, pReq,
	                     ZDP_LEN_POWER_DESC_REQ, seqNo, indCb);
}

/* Send Active_EP_req: ask which endpoints a device has. */
u8 zb_zdoActiveEpReq(u16 dstNwkAddr, void *pReq, u8 *seqNo, void *indCb)
{
	return zb_zdpReqSend(dstNwkAddr, ACTIVE_EP_REQ_CLID, pReq,
	                     ZDP_LEN_ACTIVE_EP_REQ, seqNo, indCb);
}

/* Send Complex_Desc_req. */
u8 zb_zdoComplexDescReq(u16 dstNwkAddr, void *pReq, u8 *seqNo, void *indCb)
{
	return zb_zdpReqSend(dstNwkAddr, COMPLEX_DESC_REQ_CLID, pReq,
	                     ZDP_LEN_COMPLEX_DESC_REQ, seqNo, indCb);
}

/* Send User_Desc_req. */
u8 zb_zdoUserDescReq(u16 dstNwkAddr, void *pReq, u8 *seqNo, void *indCb)
{
	return zb_zdpReqSend(dstNwkAddr, USER_DESC_REQ_CLID, pReq,
	                     ZDP_LEN_USER_DESC_REQ, seqNo, indCb);
}

/*
 * Send System_Server_Discovery_req, broadcast to every device with its
 * receiver on: who offers these services?
 */
u8 zb_zdoSystemServerDiscoveryReq(u16 serverMask, u8 *seqNo, void *indCb)
{
	u8 status;
	zdo_req_t ctx;
	zdo_system_server_discovery_req_t req;

	req.server_mask = serverMask;
	memset(&ctx, 0, sizeof(ctx));

	ctx.dstAddr = NWK_BROADCAST_RX_ON_WHEN_IDLE;
	ctx.pCb = indCb;
	ctx.clusterId = SYSTEM_SERVER_DISCOVERY_REQ_CLID;

	status = zdp_data_send(&req, ZDP_LEN_SYSTEM_SERVER_DISC_REQ, &ctx);

	*seqNo = ctx.seqNum;

	return status;
}

/*
 * Send Bind_req or Unbind_req. A request whose source is this device is
 * carried out locally; otherwise it goes to the source device, which must be
 * in the address map (ZDO_DEVICE_NOT_FOUND otherwise).
 */
u8 zb_zdoBindUnbindReq(bool isBinding, aps_me_bind_req_t *pReq, u8 *seqNo, void *indCb)
{
	zdo_req_t ctx;
	u16 dstAddr;
	u16 idx;

	memset(&ctx, 0, sizeof(ctx));

	if (!memcmp(pReq->ext_src_addr, g_zbInfo.macPib.extAddress, EXT_ADDR_LEN)) {
		return zdo_apsmeBindUnBind(isBinding, pReq);
	}

	if (tl_zbShortAddrByExtAddr(&dstAddr, pReq->ext_src_addr, &idx) == TL_RETURN_INVALID) {
		return ZDO_DEVICE_NOT_FOUND;
	}

	ctx.dstAddrLong = 0;
	ctx.dstAddr = dstAddr;
	ctx.clusterId = isBinding ? BIND_REQ_CLID : UNBIND_REQ_CLID;
	ctx.pCb = indCb;

	u8 status = zdp_data_send(pReq,
	                          (pReq->dst_addr_mode == APS_LONG_DSTADDR_WITHEP) ?
	                          ZDP_LEN_BIND_REQ_EXT : ZDP_LEN_BIND_REQ_GROUP,
	                          &ctx);

	*seqNo = ctx.seqNum;

	return status;
}

/*
 * Send End_Device_Bind_req through zdo_end_device_bind_req, with the
 * response callback; the sequence number it used goes to *seqNo.
 */
u8 zb_zdoEndDeviceBindReq(zdo_edBindReq_t *pReq, u8 *seqNo, void *indCb)
{
	zdo_req_t ctx;
	u8 status;

	memset(&ctx, 0, sizeof(ctx));

	ctx.pCb = indCb;

	status = zdo_end_device_bind_req(pReq, &ctx);

	*seqNo = ctx.seqNum;

	return status;
}

/* Send Mgmt_Leave_req. */
u8 zb_mgmtLeaveReq(u16 dstNwkAddr, void *pReq, u8 *seqNo, void *indCb)
{
	return zb_zdpReqSend(dstNwkAddr, MGMT_LEAVE_REQ_CLID, pReq,
	                     ZDP_LEN_MGMT_LEAVE_REQ, seqNo, indCb);
}

/*
 * Mgmt_NWK_Update_req to dstNwkAddr, with no response callback. The payload
 * length follows the scan duration: an energy scan (0..5) carries the scan
 * count, a network manager change (0xff) the update id and manager address,
 * a channel change (0xfe) the update id; anything else the base six bytes.
 * Written out rather than through zb_zdpReqSend: no callback and a
 * computed length.
 */
u8 zb_mgmtNwkUpdateReq(u16 dstNwkAddr, zdo_nwkUpdateReq_t *pReq, u8 *seqNo)
{
	zdo_req_t ctx;
	u8 len = ZDP_LEN_MGMT_NWK_UPDATE_BASE;
	u8 status;

	memset(&ctx, 0, sizeof(ctx));

	ctx.clusterId = MGMT_NWK_UPDATE_REQ_CLID;
	ctx.dstAddr = dstNwkAddr;

	if (pReq->scanDuration <= ZDP_NWK_UPDATE_SCAN_DURATION_MAX) {
		len = ZDP_LEN_MGMT_NWK_UPDATE_SCAN;
	} else if (pReq->scanDuration == ZDP_NWK_UPDATE_MANAGER_CHANGE) {
		len = ZDP_LEN_MGMT_NWK_UPDATE_MANAGER;
	} else if (pReq->scanDuration == ZDP_NWK_UPDATE_CHANNEL_CHANGE) {
		len++;              /* the update id */
	}

	status = zdp_data_send(pReq, len, &ctx);

	*seqNo = ctx.seqNum;

	return status;
}

/* Send Mgmt_Lqi_req: ask a router for its neighbour table. */
u8 zb_mgmtLqiReq(u16 dstNwkAddr, void *pReq, u8 *seqNo, void *indCb)
{
	return zb_zdpReqSend(dstNwkAddr, MGMT_LQI_REQ_CLID, pReq,
	                     ZDP_LEN_MGMT_LQI_REQ, seqNo, indCb);
}

/* Send Mgmt_Bind_req: ask a device for its binding table. */
u8 zb_mgmtBindReq(u16 dstNwkAddr, void *pReq, u8 *seqNo, void *indCb)
{
	return zb_zdpReqSend(dstNwkAddr, MGMT_BIND_REQ_CLID, pReq,
	                     ZDP_LEN_MGMT_BIND_REQ, seqNo, indCb);
}

/*
 * Set the end-device poll rate. Empty on a router, which never
 * polls a parent: the SDK's sample applications call it whatever the device
 * type, so it has to exist and to link, and the end-device builds of the same
 * SDK have a real implementation behind the name.
 */
void zb_setPollRate(u32 newRate)
{
}

/*
 * Set the APS channel mask; apsSetChnMsk keeps only 2.4 GHz channels and
 * returns the status. This is the library's default and it is weak: this
 * firmware overrides it with its own definition, which sets the mask with
 * a direct store and returns nothing (src/lib/aps_channel.c), while a
 * project that defines none gets this one.
 */
__attribute__((weak)) u8 zb_apsChannelMaskSet(u32 mask)
{
	return apsSetChnMsk(mask);
}
