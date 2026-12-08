/*
 * zdp_services.c -- the ZigBee Device Profile: server and client services.
 *
 * The ZDP half of the ZDO (Zigbee spec 2.4): the handlers that answer the
 * ZDP requests arriving on endpoint 0 (NWK_addr_req, IEEE_addr_req, the
 * node/power/simple/active-endpoint descriptor requests, Match_Desc_req,
 * System_Server_Discovery_req, Bind/Unbind_req, End_Device_Bind_req,
 * Mgmt_Bind_req, Mgmt_Lqi_req, Mgmt_Leave_req, Mgmt_Permit_Joining_req,
 * Mgmt_NWK_Update_req, Device_annce and Parent_annce), and the client side
 * that builds and sends requests (zdo_send_req, zdp_data_send) and routes
 * the responses back to the callbacks waiting on their transaction sequence
 * numbers. Also here: the device announcement sent after joining, the
 * Parent_annce a router sends for its end-device children, and the
 * channel-change and energy-scan steps of frequency agility.
 *
 * Interface: zdp_services.h and zdp_address.h; the working state is
 * zdp_runtime.h's, the request layouts zdp_types.h's.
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
#include "zb_storage.h"       /* g_zero_addr, g_invalid_addr */
#include "sdk_af.h"
#include "sdk_drv_hw.h"
#include "sdk_ev_buffer.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "sdk_zb_config.h"
#include "af_data.h"
#include "zdp_types.h"
#include "aps_ib.h"
#include "aps_binding.h"
#include "nwk_addr_conflict.h"
#include "nwk_addr_map.h"       /* zb_addrForNeighbor_t */
#include "nwk_routing_find.h"
#include "zb_initialize.h"
#include "zdo_cb_register.h"
#include "zdp_address.h"
#include "zdp_services.h"

#include "zb_info.h"
#include "mac.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "gp_storage.h"     /* g_gpDeviceAnnounceCheckCb */
#include "ss_info_base.h"
#include "zdo_callbacks.h"
#include "zdo_nwk_manager.h"
#include "zdp_runtime.h"
#include "sdk_nwk.h"
#include "sdk_zdo.h"
#include "sdk_zdp.h"
#include "sdk_aps.h"
#include "sdk_zb_mac.h"
#include "af_profiles.h"         /* ZDO_EP, WILDCARD_PROFILE_ID */
#include "nwk_neighbor.h"
#include "af_simple_descriptor.h"
#include "mac_scan.h"
#include "af_types.h"
#include "nwk_nlme_types.h"

/* How long an address response waits before it is sent. */
#define ZDO_ADDR_RSP_DELAY_MS   200

/* A Parent_annce_rsp waits 1000 ms plus 0..31 steps of 50 ms. */
#define ZDO_PARENT_ANNCE_RSP_BASE_MS    1000
#define ZDO_PARENT_ANNCE_RSP_STEP_MS    50
#define ZDO_PARENT_ANNCE_RSP_STEPS_MASK 31

/* ZDP status codes (zdo_api.h's zdo_status_t). */
#define ZDP_SUCCESS                 0x00
#define ZDP_INVALID_EP              0x82
#define ZDO_TIMEOUT                 0x85
#define ZDP_NO_MATCH                0x86
#define ZDO_NO_ENTRY                0x88

/* End_Device_Bind_rsp: a response cluster is its request with bit 15 set. */
#define ZDP_END_DEVICE_BIND_RSP     0x8020

/* Sequence number and status, and nothing else. */
#define ZDP_END_DEVICE_BIND_RSP_LEN 2

/*
 * Endpoint zero is the device object and 255 is the broadcast endpoint, so
 * neither can be an end of a binding. One to 254 is the whole usable range.
 */
#define ZDP_ENDPOINT_MAX            254

/*
 * How long the first device of an end-device bind waits for a partner before
 * being told nobody came.
 */
#define ZDO_END_DEVICE_BIND_TIMEOUT_MS  20000

/* Device_annce: sequence, short address, IEEE address, capability. */
#define ZDP_DEVICE_ANNCE_LEN        12

/* More ZDP status codes (zdo_api.h's zdo_status_t). */
#define ZDO_INVALID_EP                  0x82
#define ZDO_NOT_SUPPORTED               0x84
#define ZDO_TABLE_FULL                  0x8c

/* Bind_req/Unbind_req address mode for an extended destination address. */
#define ZDP_ADDR_MODE_EXT           3

/* Bind_req/Unbind_req bodies: group destination, extended destination. */
#define ZDP_BIND_REQ_LEN_SHORT      14
#define ZDP_BIND_REQ_LEN_EXT        21

/* Bind and unbind cluster ids, requests and responses. */
#define ZDP_BIND_REQ                0x0021
#define ZDP_UNBIND_REQ              0x0022
#define ZDP_BIND_RSP                0x8021
#define ZDP_UNBIND_RSP              0x8022

/* Bind_rsp/Unbind_rsp: sequence number and status, and nothing else. */
#define ZDP_BIND_RSP_LEN            2

/* Endpoint 0 is the ZDO and 255 is broadcast: a binding may name 1 to 254. */
#define AF_ENDPOINT_MAX                 254

#define ZDP_MGMT_BIND_RSP           0x8033

/*
 * Mgmt_Bind_rsp's five header bytes -- sequence number, status, the number
 * of bindings the table holds, the index this response starts at, and how
 * many records follow.
 */
#define ZDP_MGMT_BIND_RSP_HDR_LEN   5

/*
 * At most two records per Mgmt_Bind_rsp, which is not a ZDP limit but this
 * firmware's. The allocation is sized for exactly that.
 */
#define ZDP_MGMT_BIND_RSP_MAX_RECS  2

/*
 * A binding record is one of two lengths and the destination address mode
 * says which: a group destination is two bytes and has no endpoint, a long
 * one is eight bytes and carries one.
 */
#define ZDP_BIND_RECORD_LEN_GROUP   14
#define ZDP_BIND_RECORD_LEN_LONG    21

#define ZDP_MGMT_BIND_RSP_LEN_MAX   (ZDP_MGMT_BIND_RSP_HDR_LEN \
                                     + ZDP_MGMT_BIND_RSP_MAX_RECS \
                                       * ZDP_BIND_RECORD_LEN_LONG)

/*
 * The address modes ZDP puts on the wire, which are not the ones the binding
 * table stores. The table says zero for a group and one for a long address;
 * ZDP says one and three.
 */
#define ZDP_BIND_ADDR_MODE_GROUP    1
#define ZDP_BIND_ADDR_MODE_LONG     3

/*
 * The top of the short address space, 0xfff8 upwards, is the broadcast
 * range: every one of those addresses is a broadcast of some scope.
 */
#define ZB_ADDR_BROADCAST_MASK      0xfff8

/* Parent_annce_rsp. */
#define ZDP_PARENT_ANNCE_RSP            0x801f

/*
 * The most children a Parent_annce may list. A request claiming more than
 * this is refused outright rather than truncated.
 */
#define ZDP_PARENT_ANNCE_MAX_CHILDREN   10

/*
 * The most a Parent_annce_rsp can carry, which is smaller. Sequence number,
 * status and count, then eight bytes per child: nine of them is 75 bytes,
 * which is what the payload is allocated for.
 */
#define ZDP_PARENT_ANNCE_RSP_HDR_LEN    3
#define ZDP_PARENT_ANNCE_RSP_MAX_KEPT   9
#define ZDP_PARENT_ANNCE_RSP_LEN_MAX    (ZDP_PARENT_ANNCE_RSP_HDR_LEN \
                                         + ZDP_PARENT_ANNCE_RSP_MAX_KEPT \
                                           * EXT_ADDR_LEN)

/* The three descriptor requests zdo_descriptorsIndicate answers. */
#define ZDP_NODE_DESC_REQ           0x0002
#define ZDP_POWER_DESC_REQ          0x0003
#define ZDP_SIMPLE_DESC_REQ         0x0004

/* A response cluster is its request with bit 15 set. */
#define ZDP_RSP_CLUSTER_FLAG        0x8000

/* ZDP status codes used by the descriptor responses (zdo_api.h). */
#define ZDP_INV_REQUESTTYPE         0x80
#define ZDP_DEVICE_NOT_FOUND        0x81
#define ZDP_NOT_ACTIVE              0x83

/*
 * Endpoints one to 240 are the application range and 242 is green power.
 * Endpoint zero is the device object, which has no simple descriptor of its
 * own, and 241 and 243 upward are reserved.
 */
#define ZDP_APP_ENDPOINT_MAX        240
#define ZDP_GP_ENDPOINT             242

/*
 * Big enough for the longest of the three descriptor answers. A simple
 * descriptor with a full cluster list is what sets it, and nothing checks
 * against it again -- the descriptor this device carries is far smaller.
 */
#define ZDP_DESC_RSP_LEN_MAX        52

/* System_Server_Discovery_rsp: sequence number, status, the matched mask. */
#define ZDP_SYS_SERVER_DISCOVERY_RSP    0x8015
#define ZDP_SYS_SERVER_DISC_RSP_LEN     4

#define ZDP_MGMT_NWK_UPDATE_NOTIFY      0x8038

/*
 * Mgmt_NWK_Update_notify header: sequence number, status, the channels
 * scanned, two counters and the count of energy readings that follow.
 */
#define ZDP_NWK_UPDATE_NOTIFY_HDR_LEN   11

/* Mgmt_Permit_Joining_rsp: sequence number and status, and nothing else. */
#define ZDP_MGMT_PERMIT_JOINING_RSP     0x8036
#define ZDP_MGMT_PERMIT_JOIN_RSP_LEN    2

/* Parent_annce: up to ten children, after the sequence number and count. */
#define ZDP_PARENT_ANNCE                0x001f
#define ZDP_PARENT_ANNCE_HDR_LEN        2

/* Radius zero would mean the stack default; four is what the ZDP asks for. */
#define ZDP_REQ_RADIUS              4

/* zdo_req_t.dstAddrLong: how the caller has written the destination. */
#define ZDO_REQ_DST_SHORT           0
#define ZDO_REQ_DST_LONG            1

/* nwk_neighbor.h's device type of an end device. */
#define NEIGHBOR_DEV_TYPE_END_DEVICE    2

#define ZDP_MATCH_DESC_REQ              0x0006
#define ZDP_MGMT_NWK_UPDATE_REQ         0x0038

/*
 * The two scan durations of a Mgmt_NWK_Update_req that are not durations.
 * Anything up to five is a real energy scan; 0xfe orders a channel change and
 * 0xff a change of network manager.
 */
#define ZDP_NWK_UPDATE_SCAN_MAX         5
#define ZDP_NWK_UPDATE_CHANGE_CHANNEL   0xfe
#define ZDP_NWK_UPDATE_SET_MANAGER      0xff

/*
 * How long the sender of a channel change waits before following its own
 * order onto the new channel. Long enough for the frame to have been relayed
 * everywhere it needs to go, since a device that moved first would not be
 * there to relay it.
 */
#define ZDP_CHANNEL_CHANGE_DELAY_MS     460

/* Active_EP_rsp: sequence number, status, the address, the endpoint count. */
#define ZDP_ACTIVE_EP_RSP               0x8005
#define ZDP_ACTIVE_EP_RSP_HDR_LEN       5

/* zb_af.h's device type of an end device. */
#define AF_DEV_TYPE_END_DEVICE          2

/* Mgmt_Leave_rsp: sequence number and status, and nothing else. */
#define ZDP_MGMT_LEAVE_RSP              0x8034
#define ZDP_MGMT_LEAVE_RSP_LEN          2

/* zdo_api.h's NOT_AUTHORIZED status. */
#define ZDO_NOT_AUTHORIZED              0x8d

/* aps_api.h: the frame arrived with APS-layer security applied. */
#define SECURITY_IN_APSLAYER            0x01

/*
 * How long an accepted Mgmt_Leave_req waits before the network layer is told
 * to do it. Long enough for the response to have gone out -- a device that
 * left first would never send the answer saying that it would.
 */
#define ZDO_MGMT_LEAVE_DELAY_MS         100

/* Mgmt_NWK_Update_rsp: sequence number and status, and nothing else. */
#define ZDP_MGMT_NWK_UPDATE_RSP         0x8038
#define ZDP_MGMT_NWK_UPDATE_RSP_LEN     2

/*
 * nwk.h: the lowest of the five broadcast addresses, so anything below it is
 * a source that can be answered.
 */
#define NWK_BROADCAST_LOW_POWER_ROUTER  0xfffb

/*
 * zdo_api.h. What the accept-channel policy returns when it does not care:
 * zero because nothing was configured, or all ones as an explicit "any".
 */
#define ZDO_ACCEPT_ANY_NWK_UPDATE_CHANNEL   0xff

/*
 * How long this device waits before following a channel-change order. A
 * tenth of what the sender of that order waits: the sender has to stay put
 * long enough for its own frame to be relayed everywhere.
 */
#define ZDO_CHANNEL_CHANGE_ACT_DELAY_MS 46

/* How long the first energy scan of a Mgmt_NWK_Update_req waits. */
#define ZDO_ED_SCAN_START_DELAY_MS      200

#define ZDP_MGMT_LQI_RSP            0x8031

/*
 * Mgmt_Lqi_rsp: status, entries, start index and count, after the sequence
 * number; then at most two records. Two is what fits: 5 + 2 * 22 = 49 bytes,
 * the size the buffer is carved at.
 */
#define ZDP_MGMT_LQI_RSP_HDR_LEN    5
#define ZDP_MGMT_LQI_RSP_MAX_RECS   2
#define ZDP_MGMT_LQI_RSP_LEN_MAX    (ZDP_MGMT_LQI_RSP_HDR_LEN \
                                     + ZDP_MGMT_LQI_RSP_MAX_RECS \
                                       * sizeof(zdp_neighbor_tbl_lst_t))

/* zdp.h: permit-joining status unknown. */
#define ZDP_PERMIT_JOINING_UNKNOWN  2

/* Match_Desc_rsp: sequence number, status, the address, the match count. */
#define ZDP_MATCH_DESC_RSP              0x8006
#define ZDP_MATCH_DESC_RSP_HDR_LEN      5

#define END_DEVICE_BIND_REQ_CLID        0x0020

/*
 * End_Device_Bind_req's fixed part: sequence number, target, IEEE address,
 * endpoint, profile, the two counts.
 */
#define ZDP_END_DEVICE_BIND_REQ_FIXED   16

/* IEEE_addr_rsp and NWK_addr_rsp. */
#define ZDP_IEEE_ADDR_RSP 0x8001
#define ZDP_NWK_ADDR_RSP 0x8000

/*
 * The address responses are allocated at 26 bytes, or 57 when the child
 * list is cut to its limit of fifteen addresses.
 */
#define ADDR_RSP_ALLOCATION_BASE 26
#define ADDR_RSP_CHILD_LIMIT 15

/*
 * The ZDP state, zero-filled at boot: the pending network-update request,
 * the ZDP callback list and the end-device binding context with its timer.
 *
 * zdp_cbl is defined under a second C name that carries the symbol name
 * zdp_cbl, so this unit's code reaches the table only through the header's
 * extern declaration. The object, its section and its symbol are the same
 * either way.
 */
zdo_nwkUpdateReq_t zdo_nur __attribute__((aligned(4)));
zdp_cb_entry_t zdp_cbl_object[ZDP_CB_LIST_NUM] __asm__("zdp_cbl") __attribute__((aligned(4)));
ed_binding_ctx_t ed_binding_ctx __attribute__((aligned(4)));
ev_timer_event_t *zdo_bind_timer_event;

/*
 * Alignment views: this unit sees these objects 4-aligned although their
 * packed types have alignment 1, so word-sized fields are accessed whole.
 * zdo_nur's channel mask at +0 is loaded as a word, as is ed_binding_ctx's
 * parked buffer pointer. Of ss_ib (ss_info_base.h) this file reads only
 * trust_center_address.
 */
extern zdo_nwkUpdateReq_t zdo_nur __attribute__((aligned(4)));
extern zdp_cb_entry_t zdp_cbl[ZDP_CB_LIST_NUM] __attribute__((aligned(4)));
extern ed_binding_ctx_t ed_binding_ctx __attribute__((aligned(4)));
extern ss_info_base_t ss_ib __attribute__((aligned(4)));

/*
 * A NWK_addr_req (Zigbee spec 2.4.3.1.1) has arrived: answer it 200 ms
 * later, from zdo_nwkAddrReqDelayCb.
 *
 * Neither this function nor zdo_ieeeAddrIndicate answers the request it is
 * given. Each posts a timer for 200 milliseconds and hands the request to
 * it. An address request is frequently a broadcast that every device able to
 * answer will answer; the delay is fixed, not randomised, so it does not
 * spread the responses apart, but it moves them all off the tail of the
 * broadcast itself.
 */
void zdo_nwkAddrIndicate(void *pReq)
{
	ev_timer_taskPost(zdo_nwkAddrReqDelayCb, pReq, ZDO_ADDR_RSP_DELAY_MS);
}

/* The IEEE_addr_req counterpart, answered by zdo_ieeeAddrReqDelayCb. */
void zdo_ieeeAddrIndicate(void *pReq)
{
	ev_timer_taskPost(zdo_ieeeAddrReqDelayCb, pReq, ZDO_ADDR_RSP_DELAY_MS);
}

/*
 * The worker behind zdo_end_device_bind_cb and zdo_end_device_unbind_cb,
 * defined further down. It is static, so `bind' is passed unnarrowed.
 */
static void zdo_bind_unbind_after_toggle__clone0(u8 bind, void *pCb);

/*
 * End-device bind and unbind steps, distinguished by the worker's first
 * argument: zero unbinds, one binds. Each also passes its own address, which
 * lets the shared worker report back to whichever of the two started it.
 * This one is the unbind half.
 */
void zdo_end_device_unbind_cb(void)
{
	zdo_bind_unbind_after_toggle__clone0(0, zdo_end_device_unbind_cb);
}

/* The bind half: see zdo_end_device_unbind_cb. */
void zdo_end_device_bind_cb(void)
{
	zdo_bind_unbind_after_toggle__clone0(1, zdo_end_device_bind_cb);
}

/*
 * Timer callback for an accepted Mgmt_Leave_req: post the prepared
 * NLME-LEAVE.request down to the network layer (queue TL_Q_HIGH2NWK).
 * Returns -1, which stops the timer that ran this.
 */
s32 zdoMgmtLeaveCmdProcessCb(void *pReq)
{
	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_LEAVE_REQ, pReq);

	return -1;
}

/*
 * Arm the parent announcement: a countdown of ten to nineteen seconds, drawn
 * from the hardware random generator.
 *
 * The jitter is the point. Every router that has just joined would otherwise
 * announce its children at the same moment, so the specification asks for a
 * spread (the Parent_annce jitter, Zigbee spec 2.4.3.1.12) -- modulo ten,
 * offset by ten, so the wait is never zero and never long.
 */
void zdo_apsParentAnnceTimerStart(void)
{
	aps_ib.aps_parent_announce_timer = (u8)drv_u32Rand() % 10 + 10;
}

/*
 * Announce this device (Device_annce): its short address, its IEEE address
 * and its MAC capability. The addresses come from the MAC PIB; the
 * capability mask is asked for rather than stored because it is derived from
 * configuration that can change.
 */
void zdo_device_announce_send(void)
{
	zdo_devAnnce(g_zbInfo.macPib.shortAddress, g_zbInfo.macPib.extAddress,
	             af_nodeMacCapabilityGet());
}

/*
 * One second of the parent-announce countdown that zdo_apsParentAnnceTimerStart
 * set to ten-to-nineteen. Zero means idle, so the first test is not a
 * redundant guard against the second -- it is what stops the counter wrapping
 * to 255 and announcing again four minutes later.
 */
void apsParentAnncePeriodic(void)
{
	if (aps_ib.aps_parent_announce_timer == 0) {
		return;
	}

	if (--aps_ib.aps_parent_announce_timer == 0) {
		zdo_parent_announce_send();
	}
}

/*
 * Answer a Parent_annce, but not immediately.
 *
 * Every router that has children of the announcing device is expected to
 * respond, so an unjittered reply would put every one of them on the air at the
 * same moment. The delay is 1000 milliseconds plus a random 0 to 1550 in steps
 * of 50, which spreads the responses over a second and a half.
 *
 * The step of 50 is what makes this cheap: five bits of the random word times
 * fifty, added to a base of a thousand. No division and no modulo.
 */
void zdo_parentAnnounceIndicate(void *arg)
{
	ev_timer_taskPost(zdo_parentAnnounceIndicateDelay, arg,
	                  (u8)(drv_u32Rand() & ZDO_PARENT_ANNCE_RSP_STEPS_MASK)
	                  * ZDO_PARENT_ANNCE_RSP_STEP_MS
	                  + ZDO_PARENT_ANNCE_RSP_BASE_MS);
}

/*
 * The channel change delay has run out; move the radio and forget the old
 * channel's statistics.
 *
 * The transmit counters have to go to zero with the channel. They are the
 * NIB's txTotal and txFail, which the next Mgmt_NWK_Update_notify reports as
 * TotalTransmissions and TransmissionFailures (frequency agility), and their
 * purpose is to say how badly the current channel is performing -- carrying
 * failures across a change would blame the new channel for the old one's
 * interference.
 *
 * The new channel is saved rather than left in RAM, because a device that
 * reboots after a channel change has to come back on the channel the network
 * moved to, not the one it joined on.
 *
 * Returning -1 stops the timer: this is a one-shot delay, not a period.
 */
s32 zdo_change_channel_cb(void *arg)
{
	u8 channel = (u8)(u32)arg;

	tl_zbMacChannelSet(channel);

	g_zbInfo.macPib.phyChannelCur = channel;

	g_zbInfo.nwkNib.txTotal = 0;
	g_zbInfo.nwkNib.txFail = 0;

	/*
	 * zb_info_save takes no argument; the task queue calls everything with
	 * one, hence the cast.
	 */
	tl_zbTaskPost((void (*)(void *))zb_info_save, 0);

	return -1;
}

/*
 * Run one energy scan of the set the network manager asked for.
 *
 * The count is decremented before the scan rather than after, and the
 * decrement is guarded so it cannot wrap. That ordering is what makes the last
 * scan work: the caller re-arms this timer while a scan is outstanding, so a
 * count decremented on completion would let one extra scan through.
 *
 * Only the channel mask and the duration are copied into the request. The
 * count, the update id and the manager's address stay behind because they
 * belong to the Mgmt_NWK_Update exchange, not to the scan -- the report that
 * goes back to the manager is assembled from zdo_nur again once the scans are
 * done.
 *
 * Returning -1 stops the timer; the scan confirm re-arms it if more are due.
 */
s32 zdo_start_ed_scan(void *arg)
{
	nlme_edScan_req_t *pReq = arg;

	if (zdo_nur.scanCount) {
		zdo_nur.scanCount--;
	}

	/*
	 * Copied byte for byte: an NLME-ED-SCAN.request is the channel mask and
	 * the duration, in that order, and those are the first five bytes of the
	 * Mgmt_NWK_Update_req that asked for the scan.
	 */
	{
		u8 *pDst = (u8 *)pReq;
		const u8 *pSrc = (const u8 *)&zdo_nur;

		pDst[0] = pSrc[0];
		pDst[1] = pSrc[1];
		pDst[2] = pSrc[2];
		pDst[3] = pSrc[3];
		pDst[4] = pSrc[4];
	}

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_ED_SCAN_REQ, pReq);

	return -1;
}

/*
 * A ZDP response has come back; hand it to whoever asked for it.
 *
 * Requests are matched by transaction sequence number, which is the only thing
 * that ties a response to its request -- two device-announce lookups to
 * different targets are the same cluster and differ in nothing else.
 *
 * The slot is released whether or not it held a callback. A registration with a
 * null callback is a caller that wanted the sequence number reserved but has
 * nothing to run on the answer; leaving it in use would leak the slot, and with
 * only four of them that is four requests away from breaking.
 *
 * An unmatched response falls off the end and is dropped without comment. That
 * is the common case for a duplicate or a late answer whose slot has already
 * been reused, and neither is worth reporting.
 */
void zdp_cb_process(u16 tsn, void *buf)
{
	u32 i;

	for (i = 0; i < ZDP_CB_LIST_NUM; i++) {
		if (zdp_cbl[i].used && zdp_cbl[i].tsn == tsn) {
			if (zdp_cbl[i].cb) {
				zdp_cbl[i].cb(buf);
			}

			zdp_cbl[i].used = 0;

			return;
		}
	}
}

/*
 * The pending-response entry waiting for this transaction sequence number,
 * or null if there is none.
 */
zdp_cb_entry_t *zdo_cb_exist(u16 tsn)
{
	u8 i;

	for (i = 0; i < ZDP_CB_LIST_NUM; i++) {
		if (zdp_cbl[i].used && zdp_cbl[i].tsn == tsn) {
			return &zdp_cbl[i];
		}
	}

	return 0;
}

/*
 * A device has answered an address request (NWK_addr_rsp or IEEE_addr_rsp);
 * remember the pair in the address map.
 *
 * Both halves are copied out of the frame before either is used, because the
 * frame is not aligned and the response is read as bytes. The status is copied
 * first and on its own: a failed lookup carries no addresses to copy, and the
 * two memcpys below would be reading whatever the sender put there.
 *
 * The buffer is not freed. This is a notify, not a handler -- whoever asked for
 * the address owns the response and will free it when it has finished with it.
 *
 * The index the map hands back is written but not read. There is nowhere for it
 * to go: this function learned the pair from an unsolicited answer and has no
 * caller waiting on where it landed.
 */
void zdo_remoteAddrNotify(void *pBuf)
{
	aps_data_ind_t *pInd = pBuf;
	u8 *pAsdu = pInd->asdu;
	zdo_nwk_addr_resp_t resp;
	u16 idx;

	/* The response is walked: status, IEEE address, short address. */
	u8 *p = pAsdu + 1;

	resp.status = *p++;

	if (resp.status != ZDO_SUCCESS) {
		return;
	}

	memcpy(resp.ieee_addr_remote, p, sizeof(resp.ieee_addr_remote));
	p += sizeof(resp.ieee_addr_remote);
	memcpy(&resp.nwk_addr_remote, p, sizeof(resp.nwk_addr_remote));

	idx = 0;

	tl_zbNwkAddrMapAdd(resp.nwk_addr_remote, resp.ieee_addr_remote, &idx);
}

/*
 * Bind or unbind, whichever the last lookup says is missing.
 *
 * The response's status byte is the whole decision: a lookup that came back
 * ZDO_NO_ENTRY means the pair is not bound, so bind it; anything else means it
 * is, so unbind it. That is what makes this a toggle -- the two end devices
 * that started it pressed the same button, and which direction that means
 * depends only on what is already in the binding table.
 *
 * The status sits at asdu[1] because asdu[0] is the transaction sequence
 * number that every ZDP frame carries.
 */
void zdo_bind_toggle_cb(void *arg)
{
	aps_data_ind_t *pInd = arg;

	u8    bind;
	void *pCb;

	if (pInd->asdu[1] == ZDO_NO_ENTRY) {
		bind = 1;
		pCb  = zdo_end_device_bind_cb;
	} else {
		bind = 0;
		pCb  = zdo_end_device_unbind_cb;
	}

	zdo_bind_unbind_after_toggle__clone0(bind, pCb);
}

/*
 * Answer an End_Device_Bind_req (End_Device_Bind_rsp) with this status and
 * transaction sequence number, unicast to dstAddr.
 *
 * The response is carved out of the same buffer the request arrived in, and
 * that buffer is freed here rather than by the sender: zdo_send_req copies what
 * it needs into the transmit path, so ownership never leaves this function.
 *
 * The payload length is written into the request block before the allocation as
 * well as being passed to it. The two have to agree, and the block is what the
 * send reads.
 *
 * The three scalars are passed as u32; only their low byte (status, seqNum)
 * or halfword (dstAddr) is stored.
 */
void zdo_end_device_bind_resp_send(void *pBuf, u32 status, u32 seqNum, u32 dstAddr)
{
	zdo_req_t req;
	u8 *pPayload;

	memset(&req, 0, sizeof(req));

	req.payloadLen = ZDP_END_DEVICE_BIND_RSP_LEN;

	pPayload = tl_bufInitalloc(pBuf, ZDP_END_DEVICE_BIND_RSP_LEN);

	req.pPayload = pPayload;

	pPayload[0] = seqNum;
	pPayload[1] = status;

	req.clusterId = ZDP_END_DEVICE_BIND_RSP;
	req.pBuf      = pBuf;

	req.pCb = 0;
	req.dstAddrLong = 0;

	req.dstAddr = dstAddr;

	zdo_send_req(&req);

	zb_buf_free(req.pBuf);
}

/*
 * Nobody arrived to bind with, so tell the one who did that it timed out.
 *
 * The timer is handed the parked request, so the answer (ZDO_TIMEOUT) is
 * built in that request's buffer and goes to its sender with its sequence
 * number: that is the request still owed an answer.
 *
 * The whole context is cleared afterwards rather than just the buffer pointer.
 * A half-cleared rendezvous is worse than none: the next device to ask would
 * match against a partner that has already been told the deal is off.
 *
 * Returning -1 stops the timer. It fires once per rendezvous and the rendezvous
 * is over.
 */
s32 zdo_end_device_bind_timeout_cb(void *arg)
{
	aps_data_ind_t *pInd = arg;

	zdo_end_device_bind_resp_send(ed_binding_ctx.pBuf, ZDO_TIMEOUT,
	                              pInd->asdu[0], pInd->src_short_addr);

	memset(&ed_binding_ctx, 0, sizeof(ed_binding_ctx));

	zdo_bind_timer_event = 0;

	return -1;
}

/*
 * The cluster matcher for end-device bind, defined further down. It is
 * static, so its byte arguments arrive already extended.
 */
static void zdo_cluster_list_match_process__clone1(u8 srcCnt, u8 *pSrcList,
                                                   u8 dstCnt, u8 *pDstList);

/*
 * zdp.h, the End_Device_Bind_req payload, which starts one byte into the ASDU
 * because the ZDP transaction sequence number comes first.
 *
 * The two cluster lists are sixteen-bit ids but are carried here as bytes: they
 * are variable length, the second one starts wherever the first ends, and
 * zdo_cluster_list_match_process takes byte pointers. Giving them a u16 type
 * would claim an alignment the wire does not have.
 */
typedef struct {
	u16 bindingTarget;          /* +0  */
	u8  srcIeeeAddr[8];         /* +2  */
	u8  srcEndpoint;            /* +10 */
	u16 profileId;              /* +11 */
	u8  numInClusters;          /* +13 */
	u8  inClusterList[1];       /* +14 */
} zdp_end_device_bind_req_t;

/*
 * Two devices ask to be bound to each other; this is where they are matched.
 *
 * End device binding is a rendezvous. A device sends End_Device_Bind_req -- in
 * practice because somebody pressed a button on it -- and whoever asks next
 * within the timeout is the other end. The first request is parked in
 * `ed_binding_ctx' with a twenty-second timer against it and answered later;
 * the second one arrives here and finds it waiting.
 *
 * What gets bound is the intersection of the two cluster lists, crossed over:
 * the outputs of one device against the inputs of the other, both ways round.
 * Both matches accumulate into the same list in the context, and the count from
 * the first is remembered as `firstSrcCnt' so that the toggle action afterwards
 * can tell which end of the list belongs to which device. An empty
 * intersection is a failure and both devices are told so.
 *
 * Nothing is freed on any path here. The parked buffer belongs to the
 * context until the context is cleared, and the buffer this call arrived in
 * is handed to zdo_end_device_bind_resp_send, which builds the answer inside
 * it.
 *
 * The endpoint check reads the wrong byte. The range it tests is one to 254,
 * the usable endpoint range, and a failure answers ZDP_INVALID_EP; but the
 * byte it reads is at ASDU offset nine, where the source endpoint of an
 * End_Device_Bind_req is at offset eleven -- offset nine is the seventh byte
 * of the eight-byte IEEE address. So a request whose IEEE address has 0x00 or
 * 0xff in that position is refused as though its endpoint were invalid, and
 * a request that really carries endpoint zero or 255 is accepted. This is
 * the behaviour of Telink's library, kept as it is.
 *
 * The invalid-endpoint path answers twice, the same way the no-match path
 * does, because the two share a tail -- and on that path the second answer
 * is built in ed_binding_ctx.pBuf, which is null when nothing has been
 * parked. The context is then cleared, dropping any parked request without
 * cancelling its timer.
 */
void zdo_endDeviceBindIndicate(void *arg)
{
	aps_data_ind_t            *pInd = (aps_data_ind_t *)arg;
	aps_data_ind_t            *pPend;
	zdp_end_device_bind_req_t *pReq;
	zdp_end_device_bind_req_t *pPendReq;
	u8                        *pAsdu;
	u8                        *pPendAsdu;
	u8                        *pOutList;
	u8                        *pPendOutList;
	u8                         status;
	u8                         seqNum;
	u8                         pendSeqNum;
	u16                        addr;
	u16                        pendAddr;
	u8                         ep;
	u8                         pendEp;
	u8                         numOut;
	u8                         pendNumOut;
	u8                         pendNumIn;

	pAsdu = pInd->asdu;
	pReq  = (zdp_end_device_bind_req_t *)(pAsdu + 1);

	if ((u8)(pAsdu[9] - 1) > (u8)(ZDP_ENDPOINT_MAX - 1)) {
		status     = ZDP_INVALID_EP;
		seqNum     = 0;
		/*
		 * No particular request is answered: the response goes to 0xffff,
		 * the broadcast address.
		 */
		addr       = NWK_ADDR_NONE;
		pendSeqNum = 0;
		pendAddr   = NWK_ADDR_NONE;
	} else if (!ed_binding_ctx.pBuf) {
		/*
		 * Nobody is waiting, so this request becomes the one that waits.
		 * The timer is cancelled first in case one is somehow still
		 * armed with no request behind it.
		 */
		if (zdo_bind_timer_event) {
			ev_timer_taskCancel(&zdo_bind_timer_event);
		}

		zdo_bind_timer_event =
		        ev_timer_taskPost(zdo_end_device_bind_timeout_cb, pInd,
		                          ZDO_END_DEVICE_BIND_TIMEOUT_MS);

		ed_binding_ctx.pBuf = pInd;

		return;
	} else {
		if (zdo_bind_timer_event) {
			ev_timer_taskCancel(&zdo_bind_timer_event);
		}

		pPend = (aps_data_ind_t *)ed_binding_ctx.pBuf;

		seqNum = pAsdu[0];
		ep     = pReq->srcEndpoint;
		addr   = pInd->src_short_addr;

		pPendAsdu  = pPend->asdu;
		pPendReq   = (zdp_end_device_bind_req_t *)(pPendAsdu + 1);
		pendSeqNum = pPendAsdu[0];
		pendEp     = pPendReq->srcEndpoint;
		pendAddr   = pPend->src_short_addr;

		status = ZDP_NO_MATCH;

		if (pPendReq->profileId == pReq->profileId) {
			pOutList = pReq->inClusterList
			           + pReq->numInClusters * 2;
			numOut   = *pOutList;

			pPendOutList = pPendReq->inClusterList
			               + pPendReq->numInClusters * 2;
			pendNumIn    = pPendReq->numInClusters;
			pendNumOut   = *pPendOutList;

			ed_binding_ctx.matchedCnt = 0;

			zdo_cluster_list_match_process__clone1(
			        pendNumOut, pPendOutList + 1,
			        pReq->numInClusters, pReq->inClusterList);

			ed_binding_ctx.firstSrcCnt = ed_binding_ctx.matchedCnt;

			zdo_cluster_list_match_process__clone1(
			        numOut, pOutList + 1,
			        pendNumIn, pPendReq->inClusterList);

			ed_binding_ctx.secondSrcCnt =
			        (u8)(ed_binding_ctx.matchedCnt
			             - ed_binding_ctx.firstSrcCnt);

			if (ed_binding_ctx.matchedCnt) {
				ed_binding_ctx.addr1 = pendAddr;
				ed_binding_ctx.ep1   = pendEp;
				ed_binding_ctx.addr2 = addr;
				ed_binding_ctx.ep2   = ep;

				tl_zbTaskPost(zdo_bind_toggle_action, 0);

				zdo_end_device_bind_resp_send(pInd, ZDP_SUCCESS,
				                              seqNum, addr);
				zdo_end_device_bind_resp_send(ed_binding_ctx.pBuf,
				                              ZDP_SUCCESS,
				                              pendSeqNum, pendAddr);

				return;
			}
		}
	}

	zdo_end_device_bind_resp_send(pInd, status, seqNum, addr);
	zdo_end_device_bind_resp_send(ed_binding_ctx.pBuf, status,
	                              pendSeqNum, pendAddr);

	memset(&ed_binding_ctx, 0, sizeof(ed_binding_ctx));
}

/*
 * The ZDP transaction sequence counter: one number for every request this
 * device originates, so a response can be matched to what asked for it. It
 * lives in its own section, .bss.zdp_txSeqNo, which the firmware's linker
 * script places by name.
 */
static u8 zdp_txSeqNo;

/*
 * Announce this device's addresses to the network (Device_annce, Zigbee
 * spec 2.4.3.1.11), broadcast to all devices with their receiver on: the
 * announcement is for the neighbours that can hear it now; one asleep will
 * learn the address when it next asks.
 *
 * Sent when the pair changes -- on joining, and whenever a short address is
 * reassigned -- because every other device's address map is a cache with no way
 * to know it has gone stale. The announcement is the invalidation.
 *
 * It carries both addresses precisely so a recipient can correct a mapping
 * it already holds: the IEEE address identifies the device unambiguously and
 * the short address is the part that may have changed.
 *
 * A failed allocation drops the announcement silently. There is nothing useful
 * to do about it -- the caller has no buffer either -- and the address will be
 * corrected the next time anything asks.
 *
 * The payload is the sequence number, the short address, the IEEE address
 * and the capability byte, written through a walking pointer.
 */
void zdo_devAnnce(u16 nwkAddr, u8 *pExtAddr, u8 capability)
{
	zdo_req_t req;
	u8 *pPayload;
	u8 *pBuf;
	u8  seqNum;

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		return;
	}

	memset(&req, 0, sizeof(req));

	req.payloadLen = ZDP_DEVICE_ANNCE_LEN;
	req.pBuf       = pBuf;

	pPayload = tl_bufInitalloc(pBuf, ZDP_DEVICE_ANNCE_LEN);

	req.pPayload = pPayload;

	seqNum = zdp_txSeqNo++;

	req.seqNum = seqNum;

	*pPayload++ = seqNum;
	pPayload[0] = (u8)nwkAddr;
	pPayload[1] = (u8)(nwkAddr >> 8);
	pPayload += 2;

	memcpy(pPayload, pExtAddr, 8);
	pPayload += 8;

	*pPayload++ = capability;

	req.pCb         = 0;
	req.clusterId   = DEVICE_ANNCE_CLID;
	req.dstAddrLong = 0;
	req.dstAddr     = NWK_BROADCAST_RX_ON_WHEN_IDLE;

	zdo_send_req(&req);

	zb_buf_free(req.pBuf);
}

/*
 * A Parent_annce_rsp has arrived: another router has claimed children that
 * are now its own, so drop them from here.
 *
 * Parent announce exists because a device can rejoin through a different router
 * without the old one ever finding out: the child simply stops being heard from.
 * The new parent broadcasts the list, and every other router that still thinks
 * it holds one of those children lets go.
 *
 * Each address is looked up in the neighbour table and, if present, removed from
 * both the address map and the table. The order matters for the same reason it
 * did in zdo_nlmeForgetDev -- the map record is found through the entry, so the
 * entry has to outlive the lookup that uses it.
 *
 * The relationship written into the deletion record is `child', not whatever
 * the entry said. That is the relationship being ended -- the record names
 * what is being removed, and only a child of this router can be taken away by
 * somebody else announcing it.
 *
 * A non-zero status or an empty list is not an error and does nothing.
 */
void zdo_parentAnnounceNotify(void *arg)
{
	aps_data_ind_t *pInd = arg;
	zb_addrForNeighbor_t addrForNeighbor;
	u8 *pExtAddr;
	u8  count;
	u8  i;

	count = pInd->asdu[2];

	if (pInd->asdu[1] != ZDO_SUCCESS) {
		return;
	}

	if (!count) {
		return;
	}

	pExtAddr = &pInd->asdu[3];

	for (i = 0; i < count; i++) {
		tl_zb_normal_neighbor_entry_t *pEntry = nwk_neTblGetByExtAddr(&pExtAddr[i * 8]);

		if (pEntry) {
			addrForNeighbor.shortAddr =
				tl_zbshortAddrByIdx(pEntry->addrmapIdx);

			tl_zbExtAddrByIdx(pEntry->addrmapIdx, addrForNeighbor.extAddr);

			addrForNeighbor.relationship = NEIGHBOR_IS_CHILD;

			nwk_nodeAddrInfoDelete(&addrForNeighbor);

			tl_zbNeighborTableDelete(pEntry);
		}

	}
}

/*
 * zdp.h. The body of a Bind_req or Unbind_req, as it goes on the air. The
 * destination is the only variable part: a group address is two bytes and
 * needs no endpoint, an extended address is eight and does.
 *
 * The cluster identifier is two bytes and not a halfword, as in aps_me.c's
 * view of this structure: it sits at an odd offset and is written as two
 * byte stores.
 */
typedef struct {
	u8  srcAddr[8];             /* +0  */
	u8  srcEndpoint;            /* +8  */
	u8  cid16_l;                /* +9  */
	u8  cid16_h;                /* +10 */
	u8  dstAddrMode;            /* +11 */
	u8  dstAddr[8];             /* +12 */
	u8  dstEndpoint;            /* +20 */
} zdo_bindReq_t;               /* 21 */

/*
 * Build and send a Bind_req or an Unbind_req (Zigbee spec 2.4.3.2.2 and
 * 2.4.3.2.3): bind non-zero sends Bind_req, zero Unbind_req. Returns
 * ZDO_INSUFFICIENT_SPACE when no buffer is free, otherwise 0.
 *
 * One function for both, because the two commands are the same frame with a
 * different cluster id.
 *
 * The body is copied whole rather than field by field, and its length is the
 * only thing the destination addressing mode changes. The sequence number goes
 * in front of it, which is why the length is incremented after the copy rather
 * than being written as fourteen-plus-one.
 *
 * The request block belongs to the caller and is filled in here, not cleared:
 * whatever else it carries was put there deliberately.
 */
u8 zdo_bind_unbind_req(zdo_bindReq_t *pBindReq, zdo_req_t *pReq, u8 bind)
{
	u8 *pPayload;
	u8 *pBuf;
	u8  seqNum;
	u8  len;

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		return ZDO_INSUFFICIENT_SPACE;
	}

	pReq->pBuf = pBuf;

	pPayload = tl_bufInitalloc(pBuf, ZDP_BIND_REQ_LEN_EXT);

	pReq->pPayload = pPayload;

	seqNum = zdp_txSeqNo++;

	pReq->seqNum = seqNum;

	*pPayload++ = seqNum;

	if (pBindReq->dstAddrMode == ZDP_ADDR_MODE_EXT) {
		pReq->payloadLen = ZDP_BIND_REQ_LEN_EXT;

		len = ZDP_BIND_REQ_LEN_EXT;
	} else {
		pReq->payloadLen = ZDP_BIND_REQ_LEN_SHORT;

		len = ZDP_BIND_REQ_LEN_SHORT;
	}

	memcpy(pPayload, pBindReq, len);

	pReq->payloadLen++;

	/*
	 * A set flag selects Bind_req, a clear one Unbind_req -- the sense
	 * zdo_end_device_bind_cb passes.
	 */
	pReq->clusterId = bind ? ZDP_BIND_REQ : ZDP_UNBIND_REQ;

	zdo_send_req(pReq);

	zb_buf_free(pReq->pBuf);

	return 0;
}

/*
 * Collect the clusters two devices have in common (end-device bind).
 *
 * End-device binding matches one device out-clusters against the other
 * in-clusters, and every identifier that appears in both is a binding that can
 * be made. This walks the first list and, for each identifier, searches the
 * second; a hit is appended to the shared context and the search stops, because
 * a cluster listed twice is still one binding.
 *
 * Both lists are pairs of bytes rather than halfwords -- they come straight out
 * of a received frame, where nothing is aligned -- so each identifier is
 * assembled from its two bytes. The collected list in the context is a proper
 * halfword array.
 *
 * The context is not a parameter: this is a specialised copy of the matcher
 * (the name keeps the __clone1 suffix GCC gave it) with ed_binding_ctx built
 * in, since every caller passed that one.
 *
 * Nothing bounds the collected list against its sixteen slots. The lists come
 * from a frame and the frame is trusted.
 *
 * The byte offsets into the lists are u8 and wrap at 256.
 */
static void zdo_cluster_list_match_process__clone1(u8 srcCnt, u8 *pSrcList,
                                                   u8 dstCnt, u8 *pDstList)
{
	u16 clusterId;
	u8  srcOff;
	u8  dstOff;
	u8  i;
	u8  j;

	for (i = 0; i < srcCnt; i++) {
		srcOff = i * 2;

		clusterId = pSrcList[srcOff] + (pSrcList[srcOff + 1] << 8);

		for (j = 0, dstOff = 0; j < dstCnt; j++, dstOff += 2) {
			if ((u16)(pDstList[dstOff] + (pDstList[dstOff + 1] << 8)) == clusterId) {
				ed_binding_ctx.matchedCluster[ed_binding_ctx.matchedCnt]
					= clusterId;

				ed_binding_ctx.matchedCnt++;

				break;
			}
		}
	}
}

/*
 * Validate a bind or unbind request and, if it stands up, carry it out
 * through the APSME (APSME-BIND/UNBIND.request). Returns the ZDP status for
 * the response.
 *
 * The source has to be this device. A bind request names the source device
 * by its extended address, and one naming anybody else is asking this device to
 * create a binding it has no business holding -- so the address is compared
 * against our own before anything else is looked at, and a mismatch is refused
 * as unsupported rather than as invalid, because the request is well formed and
 * simply not ours to honour.
 *
 * Then the addressing, and the two legal modes are checked differently. A
 * group destination has no endpoint, so only the source endpoint is
 * range-checked. An extended destination has one, and it must be non-zero.
 * Any other mode is refused. The endpoint range is written as a wrapping
 * subtraction -- endpoint minus one, taken as a byte, must be under 254 --
 * which rejects both 0 and 255 in one comparison.
 *
 * A request that survives all that is checked against the endpoints this device
 * actually has: a binding on a cluster nothing here implements would never
 * deliver anything.
 *
 * The two directions disagree about what to do with a failed check. An
 * unbind reports the check failure as it stands (ZDO_INVALID_EP, or
 * ZDO_NO_ENTRY when no local endpoint has the cluster). A bind collapses
 * every failure to ZDO_INVALID_EP.
 *
 * The APS statuses are translated on the way out: APS_STATUS_INVALID_BINDING
 * from an unbind becomes ZDO_NO_ENTRY, APS_STATUS_TABLE_FULL from a bind
 * becomes ZDO_TABLE_FULL, and any other failure becomes ZDO_NOT_SUPPORTED.
 */
u8 zdo_apsmeBindUnBind(u8 bind, aps_me_bind_req_t *pReq)
{
	u16 clusterId;
	u8 srcEp;
	u8 dstEp;
	u8 mode;
	u8 status;
	u8 apsStatus;

	if (memcmp(pReq, g_zbInfo.macPib.extAddress, 8) != 0) {
		return ZDO_NOT_SUPPORTED;
	}

	clusterId = pReq->cid16_l + (pReq->cid16_h << 8);
	srcEp     = pReq->src_ep;
	dstEp     = pReq->dst_ep;
	mode      = pReq->dst_addr_mode;

	/*
	 * Outside group mode, only mode 3 (extended address with endpoint) is
	 * accepted: 0, 2 and anything above 3 are refused.
	 */
	if ((mode == APS_SHORT_GROUPADDR_NOEP && (u8)(srcEp - 1) > AF_ENDPOINT_MAX - 1)
	   || (mode != APS_SHORT_GROUPADDR_NOEP
	       && ((u8)(srcEp - 1) > AF_ENDPOINT_MAX - 1 || dstEp == 0
	           || mode == APS_DSTADDR_EP_NOTPRESETNT
	           || mode == APS_SHORT_DSTADDR_WITHEP
	           || mode > APS_LONG_DSTADDR_WITHEP))) {
		status = ZDO_INVALID_EP;
	} else {
		status = af_clusterMatchedLocal(clusterId, srcEp) ? 0 : ZDO_NO_ENTRY;
	}

	if (!bind) {
		if (status) {
			return status;
		}

		apsStatus = aps_me_unbind_req(pReq);

		if (apsStatus == 0) {
			return status;
		}

		if (apsStatus == APS_STATUS_INVALID_BINDING) {
			return ZDO_NO_ENTRY;
		}

		return ZDO_NOT_SUPPORTED;
	}

	if (status) {
		return ZDO_INVALID_EP;
	}

	apsStatus = aps_me_bind_req(pReq);

	if (apsStatus == 0) {
		return status;
	}

	if (apsStatus == APS_STATUS_TABLE_FULL) {
		return ZDO_TABLE_FULL;
	}

	return ZDO_NOT_SUPPORTED;
}

/*
 * Answer a Bind_req or an Unbind_req with a Bind_rsp or Unbind_rsp.
 *
 * One function for both, because the two differ in three bytes. The request
 * bodies are identical, the work is the same call with a flag, and the response
 * differs only in which cluster it is sent under. Splitting them would duplicate
 * everything below the first four lines.
 *
 * The request is copied off the frame before anything is built, because what
 * gets built goes back into the same buffer. The copy is the whole payload after
 * the transaction sequence number, and its length comes from the indication
 * rather than from the structure -- a short frame copies less and a long one
 * copies what it has, which is the receiver problem and not this one.
 *
 * The sequence number is taken first and separately, because it is the one byte
 * of the request that has to come back in the response.
 *
 * An unrecognised cluster would still get an answer, with the response
 * cluster left zero; this function is only reached through the ZDP dispatch,
 * which matched one of the two clusters to get here.
 *
 * The response payload is carved out of the received buffer, and that buffer is
 * freed here rather than by the sender -- zdo_send_req copies what it needs, so
 * ownership never leaves this function.
 *
 * Two fields are cleared twice, once by the block clear and once by hand.
 */
void zdo_bindOrUnbindIndicate(void *arg)
{
	aps_data_ind_t *pInd = arg;
	aps_me_bind_req_t req;
	zdo_req_t rsp;
	u8 *pPayload;
	u8  seqNum;
	u8  bind;
	u8  status;

	seqNum = pInd->asdu[0];

	memcpy(&req, pInd->asdu + 1, pInd->asduLength - 1);

	memset(&rsp, 0, sizeof(rsp));

	bind = 0;

	if (pInd->cluster_id == ZDP_BIND_REQ) {
		rsp.clusterId = ZDP_BIND_RSP;

		bind = 1;
	} else if (pInd->cluster_id == ZDP_UNBIND_REQ) {
		rsp.clusterId = ZDP_UNBIND_RSP;
	}

	status = zdo_apsmeBindUnBind(bind, &req);

	rsp.payloadLen = ZDP_BIND_RSP_LEN;

	pPayload = tl_bufInitalloc(pInd, ZDP_BIND_RSP_LEN);

	rsp.pPayload = pPayload;

	pPayload[0] = seqNum;
	pPayload[1] = status;

	rsp.pBuf = pInd;
	rsp.pCb = 0;
	rsp.dstAddrLong = 0;
	rsp.dstAddr = pInd->src_short_addr;

	zdo_send_req(&rsp);

	zb_buf_free(rsp.pBuf);
}

/*
 * zdp.h. One record of the binding table list a Mgmt_Bind_rsp carries.
 * Twenty-one bytes at most; the cluster id at +9 is not aligned -- this is a
 * wire format.
 */
typedef struct {
	u8  srcAddr[8];             /* +0  */
	u8  srcEndpoint;            /* +8  */
	u16 clusterId;              /* +9  */
	u8  dstAddrMode;            /* +11 */
	union {
		u16 dstGroupAddr;   /* +12 */
		struct {
			u8 dstExtAddr[8];   /* +12 */
			u8 dstEndpoint;     /* +20 */
		};
	};
} zdp_bind_record_t;           /* 21 */

/*
 * Answer a Mgmt_Bind_req (Zigbee spec 2.4.3.3.4): read the binding table
 * back out to whoever asked, in a Mgmt_Bind_rsp.
 *
 * A broadcast request is dropped without a response, which is the first
 * thing this does and the only place the buffer is freed without one being
 * sent. There is nowhere to answer a broadcast, and answering the broadcast
 * address itself would put the whole table on the air.
 *
 * The response is built in the request buffer, which is why the allocation
 * takes it as its first argument and why the free at the end is of the same
 * buffer the request arrived in.
 *
 * The table is reached through two separate objects. aps_bindingTblGet
 * hands back the table, whose rows carry the source and destination halves
 * of every binding; bindTblMapListGet hands back a flat list of index pairs
 * (boundTblMapList_t, aps_api.h), two bytes each, saying which source row is
 * bound to which destination row. A binding is a pair, not a row. The map
 * list is asked for once per iteration.
 *
 * Row indices are bounded by the table's capacity, APS_BINDING_TABLE_SIZE,
 * not by its used count: used rows are not required to be contiguous. A pair
 * naming a row past the capacity is skipped, and the skip still consumes one
 * of the records this response was going to carry. The count written into
 * the header was decided before the walk, so a response can declare two
 * records and carry one. The length is accumulated from what is actually
 * written and is therefore right either way.
 *
 * At most two records go into one response (ZDP_MGMT_BIND_RSP_MAX_RECS), so
 * a client reads a longer table by asking repeatedly with a rising start
 * index.
 */
void zdo_mgmtBindIndicate(void *arg)
{
	aps_data_ind_t      *pInd = (aps_data_ind_t *)arg;
	aps_binding_table_t *pBindTbl;
	zdo_req_t            rsp;
	zdp_bind_record_t    record;
	u8                  *pPayload;
	u8                  *pCursor;
	u8                   seqNum;
	u8                   startIndex;
	u8                   totalEntries;
	u8                   listCount;
	u8                   remaining;
	u8                   recordLen;
	u8                   listLen;
	u8                   i;
	u8                   idx;

	seqNum     = pInd->asdu[0];
	startIndex = pInd->asdu[1];

	if ((pInd->dst_addr & ZB_ADDR_BROADCAST_MASK) == ZB_ADDR_BROADCAST_MASK) {
		zb_buf_free(pInd);

		return;
	}

	memset(&rsp, 0, sizeof(rsp));

	pBindTbl     = aps_bindingTblGet();
	totalEntries = pBindTbl->bound_cnt;

	pPayload = tl_bufInitalloc(pInd, ZDP_MGMT_BIND_RSP_LEN_MAX);

	rsp.pPayload = pPayload;

	pPayload[0] = seqNum;
	pPayload[1] = ZDO_SUCCESS;
	pPayload[2] = totalEntries;
	pPayload[3] = startIndex;

	if (startIndex >= totalEntries) {
		pPayload[4] = 0;

		listLen = ZDP_MGMT_BIND_RSP_HDR_LEN;
	} else {
		remaining = (u8)(totalEntries - startIndex);

		if (remaining > 1) {
			listCount = ZDP_MGMT_BIND_RSP_MAX_RECS;
		} else {
			listCount = remaining;
		}

		pPayload[4] = listCount;

		if (!listCount) {
			listLen = ZDP_MGMT_BIND_RSP_HDR_LEN;
		} else {
			pCursor = pPayload + ZDP_MGMT_BIND_RSP_HDR_LEN;
			listLen = 0;

			for (i = 0, idx = startIndex; i < listCount; i++, idx++) {
				boundTblMapList_t *pMap = bindTblMapListGet();
				u8 srcIdx = pMap[idx].srcTblIdx;
				u8 dstIdx = pMap[idx].dstTblIdx;

				if (srcIdx >= APS_BINDING_TABLE_SIZE) {
					continue;
				}

				if (dstIdx >= APS_BINDING_TABLE_SIZE) {
					continue;
				}

				record.srcEndpoint =
				        pBindTbl->table[srcIdx].src_table.src_ep;
				record.clusterId =
				        pBindTbl->table[srcIdx].src_table.cluster_id;

				tl_zbExtAddrByIdx(
				        pBindTbl->table[srcIdx].src_table.src_addr_ref,
				        record.srcAddr);

				if (pBindTbl->table[dstIdx].dst_table.dst_addr_mode
				   == APS_BIND_DST_ADDR_LONG) {
					record.dstAddrMode = ZDP_BIND_ADDR_MODE_LONG;

					tl_zbExtAddrByIdx(
					        pBindTbl->table[dstIdx].dst_table
					                .long_addr.dst_addr,
					        record.dstExtAddr);

					record.dstEndpoint =
					        pBindTbl->table[dstIdx].dst_table
					                .long_addr.dst_end;

					recordLen = ZDP_BIND_RECORD_LEN_LONG;
				} else {
					record.dstAddrMode = ZDP_BIND_ADDR_MODE_GROUP;

					record.dstGroupAddr =
					        pBindTbl->table[dstIdx].dst_table.group_addr;

					recordLen = ZDP_BIND_RECORD_LEN_GROUP;
				}

				memcpy(pCursor, &record, recordLen);

				pCursor += recordLen;
				listLen  = (u8)(listLen + recordLen);
			}

			listLen = (u8)(listLen + ZDP_MGMT_BIND_RSP_HDR_LEN);
		}
	}

	rsp.clusterId   = ZDP_MGMT_BIND_RSP;
	rsp.payloadLen  = listLen;
	rsp.pBuf        = pInd;
	rsp.dstAddrLong = 0;
	rsp.dstAddr     = pInd->src_short_addr;

	zdo_send_req(&rsp);

	zb_buf_free(rsp.pBuf);
}

/* zdp.h's Parent_annce request: the child count and where the list is. */
typedef struct {
	u8  numberOfChildren;       /* +0  */
	u8 *childInfo;              /* +1  */
} zdo_parent_annce_req_t;      /* 5 */

/*
 * Answer a Parent_annce (Zigbee spec 2.4.3.1.12) with a Parent_annce_rsp:
 * say which of the children another router is claiming are still ours.
 * Posted as a timer callback by zdo_parentAnnounceIndicate.
 *
 * A router that has just restarted announces the children it believes it has.
 * Every other router checks that list against its own end-device children, and
 * anything it still has is a conflict -- the child cannot have two parents,
 * and the one that answers is the one that has heard from it more recently. The
 * response is the list of addresses this device is keeping.
 *
 * Run from a timer rather than from the indication, which is why it returns
 * minus one to stop and zero to be called again. Zero means there was more to
 * say than fitted: a response carries at most nine addresses, so when more
 * than nine matched, the request buffer is rewritten in place with what is left
 * over and kept alive for the next pass. Every other path frees it and stops.
 *
 * The announced list is copied into a buffer of its own before anything
 * else: the walk below rewrites the request in place as it goes, so the list
 * it is comparing against has to live somewhere the rewriting cannot reach.
 * The walk advances its own cursor (pWalk), so the copy is freed from its
 * start.
 *
 * A response is only sent if something matched. Silence is the correct
 * answer to a parent announcement about children this device does not have,
 * and it keeps a restart from drawing a reply out of every router in range.
 *
 * Each of the four early exits frees what has been allocated by then.
 *
 * The overflow rewrite looks wrong: when more children match than fit in one
 * response, the leftover count is written to the request at +1 and the
 * leftover address is written at element (matched - kept) rather than
 * (matched - kept - 1), so the first element of the rewritten list keeps
 * whatever was there before. With a count of one, the address the next pass
 * reads is the stale element zero and not the one just written. This is the
 * behaviour of Telink's library, kept as it is.
 */
s32 zdo_parentAnnounceIndicateDelay(void *arg)
{
	aps_data_ind_t *pInd = (aps_data_ind_t *)arg;
	zdo_req_t       rsp;
	u8             *pAsdu;
	u8             *pAnnounced;
	u8             *pWalk;
	u8             *pPayload;
	u8             *pCursor;
	u8             *pCount;
	void                          *pBuf;
	tl_zb_normal_neighbor_entry_t *pNbr;
	u8              extAddr[EXT_ADDR_LEN];
	zdo_parent_annce_req_t         parentAnnce;
	s8              remaining;
	s8              numChildren;
	u8              matched;
	u8              kept;

	pAsdu       = pInd->asdu;

	/*
	 * The request as zdp.h has it. Filled and never read again -- the walk
	 * below works on the asdu directly.
	 */
	memset(&parentAnnce, 0, sizeof(parentAnnce));
	parentAnnce.numberOfChildren = pAsdu[1];

	numChildren = (s8)parentAnnce.numberOfChildren;
	remaining   = numChildren;

	if (numChildren > ZDP_PARENT_ANNCE_MAX_CHILDREN) {
		zb_buf_free(pInd);

		return -1;
	}

	memset(&rsp, 0, sizeof(zdo_req_t));

	pAnnounced = ev_buf_allocate((u16)(numChildren * EXT_ADDR_LEN));

	if (!pAnnounced) {
		zb_buf_free(pInd);

		return -1;
	}

	memcpy(pAnnounced, pAsdu + 2, (u32)(numChildren * EXT_ADDR_LEN));

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		ev_buf_free(pAnnounced);
		zb_buf_free(pInd);

		return -1;
	}

	pPayload = tl_bufInitalloc(pBuf, ZDP_PARENT_ANNCE_RSP_LEN_MAX);

	rsp.pPayload = pPayload;

	pPayload[0] = pAsdu[0];
	pPayload[1] = ZDO_SUCCESS;

	pCount  = pPayload + 2;
	pCursor = pPayload + ZDP_PARENT_ANNCE_RSP_HDR_LEN;

	if (numChildren <= 0) {
		*pCount = 0;

		ev_buf_free(pAnnounced);
		zb_buf_free(pInd);
		zb_buf_free(pBuf);

		return -1;
	}

	matched = 0;
	kept    = 0;
	pWalk   = pAnnounced;

	while (1) {
		pNbr = tl_zbNeighborTabSearchForChildEndDev(0);

		while (pNbr) {
			tl_zbExtAddrByIdx(pNbr->addrmapIdx, extAddr);

			if (!memcmp(extAddr, pWalk, EXT_ADDR_LEN)) {
				break;
			}

			pNbr = tl_zbNeighborTabSearchForChildEndDev(pNbr);
		}

		if (pNbr) {
			matched = (u8)(matched + 1);

			if (kept <= ZDP_PARENT_ANNCE_RSP_MAX_KEPT - 1) {
				kept = (u8)(kept + 1);

				memcpy(pCursor, extAddr, EXT_ADDR_LEN);

				pCursor += EXT_ADDR_LEN;
			}

			/*
			 * More matched than fitted. What is left over is
			 * written back into the request, which is the buffer
			 * the next pass will read.
			 */
			if (kept < matched) {
				pAsdu[1] = (u8)(matched - kept);

				memcpy(pAsdu + 2
				       + (matched - kept) * EXT_ADDR_LEN,
				       extAddr, EXT_ADDR_LEN);
			}
		}

		remaining--;

		if (remaining <= 0) {
			break;
		}

		pWalk += EXT_ADDR_LEN;
	}

	*pCount = kept;

	ev_buf_free(pAnnounced);

	if (!kept) {
		zb_buf_free(pInd);
		zb_buf_free(pBuf);

		return -1;
	}

	rsp.clusterId   = ZDP_PARENT_ANNCE_RSP;
	rsp.payloadLen  = (u8)(kept * EXT_ADDR_LEN
	                       + ZDP_PARENT_ANNCE_RSP_HDR_LEN);
	rsp.pCb         = 0;
	rsp.pBuf        = pBuf;
	rsp.dstAddrLong = 0;
	rsp.dstAddr     = pInd->src_short_addr;

	zdo_send_req(&rsp);

	zb_buf_free(rsp.pBuf);

	if (kept >= matched) {
		zb_buf_free(pInd);

		return -1;
	}

	return 0;
}

/*
 * Answer Node_Desc_req, Power_Desc_req and Simple_Desc_req (Zigbee spec
 * 2.4.3.1.3 to 2.4.3.1.5) -- one handler for
 * the three, because they differ only in which descriptor gets appended.
 *
 * Every one of them carries the address it is asking about, and the first thing
 * decided is whether that is this device. A descriptor request about somebody
 * else is refused here rather than forwarded: a router says the device was
 * not found, and an end device says the request type is wrong, because an end
 * device has no business answering for anyone. The address is echoed back
 * either way, since the asker matches the response by it.
 *
 * A broadcast request is dropped without an answer. There is nowhere to send
 * one, and a descriptor is not something to put on the air unasked.
 *
 * Simple_Desc_req is the only one with an endpoint to validate, and the
 * valid set is not a simple range: one to 240 is the application range, 242 is
 * green power, and everything else -- endpoint zero, 241, and 243 upward -- is
 * refused as an invalid endpoint. An endpoint that is valid but has nothing
 * registered on it is a different answer again, NOT_ACTIVE, and the two are
 * kept apart because they tell the asker different things.
 *
 * All three failure answers for that cluster still carry the length byte the
 * response format requires, set to zero.
 *
 * The response cluster is the request's with bit 15 set
 * (ZDP_RSP_CLUSTER_FLAG).
 */
void zdo_descriptorsIndicate(void *arg)
{
	aps_data_ind_t         *pInd = (aps_data_ind_t *)arg;
	zdo_req_t               rsp;
	af_simple_descriptor_t *pSimpleDesc;
	u8                     *pAsdu;
	u8                     *pReq;
	u8                     *pPayload;
	u8                     *pCursor;
	u8                     *pLen;
	u16                     nwkAddrOfInterest;
	u8                      seqNum;
	u8                      endpoint;
	u8                      len;

	pAsdu  = pInd->asdu;
	seqNum = pAsdu[0];

	if ((pInd->dst_addr & ZB_ADDR_BROADCAST_MASK) == ZB_ADDR_BROADCAST_MASK) {
		zb_buf_free(pInd);

		return;
	}

	pReq = pAsdu + 1;

	nwkAddrOfInterest = (u16)(pReq[0] + (pReq[1] << 8));

	memset(&rsp, 0, sizeof(rsp));

	pPayload = tl_bufInitalloc(pInd, ZDP_DESC_RSP_LEN_MAX);

	rsp.pPayload = pPayload;

	pPayload[0] = seqNum;
	pCursor     = pPayload + 1;

	if (g_zbInfo.nwkNib.nwkAddr != nwkAddrOfInterest) {
		if (af_nodeDevTypeGet() == NWK_DEVICE_TYPE_ED) {
			*pCursor++ = ZDP_INV_REQUESTTYPE;
		} else {
			*pCursor++ = ZDP_DEVICE_NOT_FOUND;
		}

		pCursor[0] = (u8)nwkAddrOfInterest;
		pCursor[1] = (u8)(nwkAddrOfInterest >> 8);
		pCursor   += 2;

		if (pInd->cluster_id == ZDP_SIMPLE_DESC_REQ) {
			*pCursor++ = 0;
		}
	} else if (pInd->cluster_id == ZDP_NODE_DESC_REQ) {
		pPayload[1] = ZDO_SUCCESS;

		pCursor[1] = (u8)nwkAddrOfInterest;
		pCursor[2] = (u8)(nwkAddrOfInterest >> 8);

		af_nodeDescriptorCopy((node_descriptor_t *)(pPayload + 4));

		pCursor += 3 + sizeof(node_descriptor_t);
	} else if (pInd->cluster_id == ZDP_POWER_DESC_REQ) {
		pPayload[1] = ZDO_SUCCESS;

		pCursor[1] = (u8)nwkAddrOfInterest;
		pCursor[2] = (u8)(nwkAddrOfInterest >> 8);

		af_powerDescriptorCopy((power_descriptor_t *)(pPayload + 4));

		pCursor = pPayload + 4 + sizeof(power_descriptor_t);
	} else if (pInd->cluster_id == ZDP_SIMPLE_DESC_REQ) {
		endpoint = pReq[2];

		if (endpoint == 0
		   || (endpoint > ZDP_APP_ENDPOINT_MAX
		       && endpoint != ZDP_GP_ENDPOINT)) {
			pPayload[1] = ZDP_INVALID_EP;

			pCursor[1] = (u8)nwkAddrOfInterest;
			pCursor[2] = (u8)(nwkAddrOfInterest >> 8);
			pCursor[3] = 0;
			pCursor   += 4;
		} else {
			pSimpleDesc = af_simpleDescGet(endpoint);

			if (!pSimpleDesc) {
				pPayload[1] = ZDP_NOT_ACTIVE;

				pCursor[1] = (u8)nwkAddrOfInterest;
				pCursor[2] = (u8)(nwkAddrOfInterest >> 8);
				pCursor[3] = 0;
				pCursor   += 4;
			} else {
				pPayload[1] = ZDO_SUCCESS;

				pCursor[1] = (u8)nwkAddrOfInterest;
				pCursor[2] = (u8)(nwkAddrOfInterest >> 8);

				pLen     = pCursor + 3;
				pCursor += 4;

				/*
				 * The length byte is written from the return
				 * value and the cursor stepped by the same
				 * number, so the two cannot disagree about how
				 * much was copied.
				 */
				len      = af_simpleDescriptorCopy(pCursor,
				                                   pSimpleDesc);
				pCursor += len;
				pLen[0]  = len;
			}
		}
	}

	rsp.clusterId   = pInd->cluster_id | ZDP_RSP_CLUSTER_FLAG;
	rsp.payloadLen  = (u8)(pCursor - rsp.pPayload);
	rsp.pCb         = 0;
	rsp.pBuf        = pInd;
	rsp.dstAddrLong = 0;
	rsp.dstAddr     = pInd->src_short_addr;

	zdo_send_req(&rsp);

	zb_buf_free(rsp.pBuf);
}

/*
 * Answer a System_Server_Discovery_req (Zigbee spec 2.4.3.1.13), or say
 * nothing at all.
 *
 * The request carries a mask of the services the asker is looking for, and the
 * answer is the intersection with what this device offers (the node
 * descriptor's server mask). A device that
 * offers none of them does not reply -- and that is the whole point of the
 * request being a broadcast: every device that could help answers, and the rest
 * stay silent instead of flooding the asker with empty responses.
 *
 * The intersection is written back into the local copy of the node descriptor
 * rather than into a separate variable; the copy is this function's own and
 * about to be discarded.
 *
 * The response payload is carved out of the received buffer and that buffer is
 * freed here, the same ownership rule the rest of this file follows.
 */
void zdo_SysServerDiscoveryIndiate(void *arg)
{
	aps_data_ind_t *pInd = arg;
	node_descriptor_t nodeDesc;
	zdo_req_t rsp;
	u8 *pPayload;
	u16 wanted;
	u8  seqNum;

	seqNum = pInd->asdu[0];

	wanted = (pInd->asdu[2] << 8) + pInd->asdu[1];

	af_nodeDescriptorCopy(&nodeDesc);

	nodeDesc.server_mask &= wanted;

	if (nodeDesc.server_mask != 0) {
		memset(&rsp, 0, sizeof(rsp));

		rsp.payloadLen = ZDP_SYS_SERVER_DISC_RSP_LEN;

		pPayload = tl_bufInitalloc(pInd, ZDP_SYS_SERVER_DISC_RSP_LEN);

		rsp.pPayload = pPayload;

		*pPayload++ = seqNum;
		*pPayload++ = ZDO_SUCCESS;
		*pPayload++ = nodeDesc.server_mask;
		*pPayload++ = nodeDesc.server_mask >> 8;

		rsp.clusterId = ZDP_SYS_SERVER_DISCOVERY_RSP;
		rsp.pCb = 0;
		rsp.pBuf = pInd;
		rsp.dstAddrLong = 0;
		rsp.dstAddr = pInd->src_short_addr;

		zdo_send_req(&rsp);

		zb_buf_free(rsp.pBuf);

		return;
	}

	zb_buf_free(pInd);
}

/*
 * The two ends of an end-device binding request, from the rendezvous context:
 * device 1 is the source when `firstIsSrc', device 2 otherwise. Both
 * extended addresses come from the address map, and the request frame goes
 * to the source device, which holds the binding table entry.
 */
static inline __attribute__((always_inline)) void
zdo_edBindPairSet(zdo_bindReq_t *pBindReq, zdo_req_t *pReq, u16 *pIdx,
                  u8 firstIsSrc)
{
	if (firstIsSrc) {
		pBindReq->srcEndpoint = ed_binding_ctx.ep1;

		tl_zbExtAddrByShortAddr(ed_binding_ctx.addr1, pBindReq->srcAddr, pIdx);
		tl_zbExtAddrByShortAddr(ed_binding_ctx.addr2, pBindReq->dstAddr, pIdx);

		pBindReq->dstEndpoint = ed_binding_ctx.ep2;

		pReq->dstAddr = ed_binding_ctx.addr1;
	} else {
		pBindReq->srcEndpoint = ed_binding_ctx.ep2;

		tl_zbExtAddrByShortAddr(ed_binding_ctx.addr2, pBindReq->srcAddr, pIdx);
		tl_zbExtAddrByShortAddr(ed_binding_ctx.addr1, pBindReq->dstAddr, pIdx);

		pBindReq->dstEndpoint = ed_binding_ctx.ep1;

		pReq->dstAddr = ed_binding_ctx.addr2;
	}
}

/*
 * End-device bind toggle: ask whether the matched pair is already bound, so
 * that the answer can decide which way to toggle it.
 *
 * The request is an Unbind_req (zdo_bind_unbind_req with bind = 0), sent to
 * the source device with zdo_bind_toggle_cb waiting for the response. If the
 * pair was bound, the Unbind_req itself removes the binding; if it was not,
 * the answer is ZDO_NO_ENTRY and the callback goes on to bind it.
 *
 * Which of the two devices is the source is decided once and read here. An
 * end-device binding runs from the device that has the cluster as an output to
 * the one that has it as an input, and the rendezvous recorded which side that
 * was. Both arms of zdo_edBindPairSet are the same four assignments with the
 * two devices exchanged, which is why the flag is a flag and not two code
 * paths that drifted.
 *
 * The addresses go on the air as extended, so each short address is looked
 * up in the address map on the way into the request. The destination of the
 * request frame itself is the source device, because that is who holds the
 * binding table entry being asked about.
 *
 * Only the first matched cluster is handled per pass. The rest are dealt with
 * by the callback chain, which comes back here once the current one is settled.
 *
 * A request that cannot be sent for want of a buffer re-posts this function
 * rather than failing: the pair has already been matched and the work is still
 * owed, so the only thing to do is come back when there is room.
 */
void zdo_bind_toggle_action(void *arg)
{
	zdo_bindReq_t bindReq;
	zdo_req_t req;
	u16 idx;

	memset(&bindReq, 0, sizeof(bindReq));
	memset(&req, 0, sizeof(req));

	zdo_edBindPairSet(&bindReq, &req, &idx, ed_binding_ctx.firstSrcCnt);

	bindReq.dstAddrMode = APS_LONG_DSTADDR_WITHEP;
	bindReq.cid16_l = ed_binding_ctx.matchedCluster[0];
	bindReq.cid16_h = ed_binding_ctx.matchedCluster[0] >> 8;

	req.dstAddrLong = 0;
	req.pCb = zdo_bind_toggle_cb;

	if (zdo_bind_unbind_req(&bindReq, &req, 0) == ZDO_INSUFFICIENT_SPACE) {
		tl_zbTaskPost(zdo_bind_toggle_action, 0);
	}
}

/*
 * Report the result of an energy scan to the network manager that asked for
 * it, in a Mgmt_NWK_Update_notify.
 *
 * The scan result is copied off the buffer whole before anything is built,
 * because the notify is built back into that same buffer -- as
 * aps_indPrimBuild does. Two hundred and twenty-four bytes, the scan confirm
 * as the network layer hands it over; the copy extends 16 bytes beyond the
 * 208-byte buffer it is read from.
 *
 * Everything in the header comes from somewhere else. The sequence number and
 * the destination come from the request record this device has been working
 * through; the channel mask comes from there too, because the notify reports
 * what was asked for rather than what the scan happened to cover. Only the
 * status and the readings come from the scan itself.
 *
 * The two transmission counters (the NIB's txTotal and txFail) are copied a
 * byte at a time, low half first.
 *
 * The loop writes one reading too many. The buffer is asked for eleven bytes
 * plus the count, the loop runs from zero to and including the count, and
 * the length that goes out is measured from where the writing stopped -- so
 * a notify carries one byte more than it reserved and says so in its own
 * length field. This is the behaviour of Telink's library, kept as it is.
 */
void zdo_nwkUpdateNotifyRespSend(void *arg)
{
	zb_mac_mlme_scan_conf_t scan;
	zdo_req_t rsp;
	u8 *pOut;
	u32 chans;
	u8  cnt;
	u8  i;

	memcpy(&scan, arg, sizeof(scan));

	memset(&rsp, 0, sizeof(rsp));

	cnt = scan.resultListSize;

	pOut = tl_bufInitalloc(arg, cnt + ZDP_NWK_UPDATE_NOTIFY_HDR_LEN);

	rsp.pPayload = pOut;

	*pOut++ = zdo_nur.seqNum;
	*pOut++ = scan.status;
	chans = zdo_nur.scanChannels;
	pOut[0] = chans;
	pOut[1] = chans >> 8;
	pOut[2] = chans >> 16;
	pOut[3] = chans >> 24;
	pOut += 4;
	pOut[0] = g_zbInfo.nwkNib.txTotal;
	pOut[1] = g_zbInfo.nwkNib.txTotal >> 8;
	pOut += 2;
	pOut[0] = g_zbInfo.nwkNib.txFail;
	pOut[1] = g_zbInfo.nwkNib.txFail >> 8;
	pOut += 2;
	*pOut++ = cnt;

	for (i = 0; i <= cnt; i++) {
		/*
		 * The inclusive loop can read past energyDetectList[16], so the
		 * bytes are taken from the complete 216-byte result union.
		 */
		*pOut++ = ((const u8 *)&scan.resultList)[i];
	}

	rsp.clusterId = ZDP_MGMT_NWK_UPDATE_NOTIFY;
	rsp.payloadLen = pOut - rsp.pPayload;
	rsp.pBuf = arg;
	rsp.dstAddrLong = 0;
	rsp.dstAddr = zdo_nur.nwkManagerAddr;

	zdo_send_req(&rsp);

	zb_buf_free(rsp.pBuf);
}

/* nwk.h's NLME-PERMIT-JOINING.request: one byte, the duration. */
typedef struct {
	u8 permitDuration;
} nlme_permitJoining_req_t;

/*
 * Act on a Mgmt_Permit_Joining_req (Zigbee spec 2.4.3.3.7).
 *
 * A broadcast gets no answer. The request is normally sent to every router
 * at once, and every one of them replying would be a storm for no purpose --
 * whoever opened the network is not waiting to hear from each device
 * individually. A unicast request is a question and does get an answer.
 *
 * The response is built in a fresh buffer rather than in the received one,
 * which is the opposite of the other handlers in this file and is deliberate:
 * the received buffer is about to be handed to the network layer as the
 * permit-join request itself, so it cannot also carry the reply. A buffer that
 * cannot be had costs the whole indication -- the received buffer is released
 * and the permit-join never happens.
 *
 * The received buffer is then rewritten in place into the request going down.
 * The duration is stored over the first byte of the indication and the buffer is
 * posted to the network layer, whose permit-join request is exactly one byte
 * long. Nothing else of the indication is needed by then.
 *
 * The application is told last, and through a pointer to a local copy of the
 * duration rather than to the buffer -- the buffer now belongs to the network
 * layer. That copy is what makes the value survive the send.
 */
void zdo_mgmtPermitJoinIndicate(void *arg)
{
	aps_data_ind_t *pInd = arg;
	zdo_req_t rsp;
	u8 *pPayload;
	void *pBuf;
	nlme_permitJoining_req_t permitJoin;
	u8  seqNum;

	seqNum = pInd->asdu[0];
	permitJoin.permitDuration = pInd->asdu[1];

	if ((pInd->dst_addr & NWK_BROADCAST_MASK)
	   != NWK_BROADCAST_MASK) {
		memset(&rsp, 0, sizeof(rsp));

		rsp.payloadLen = ZDP_MGMT_PERMIT_JOIN_RSP_LEN;

		pBuf = zb_buf_allocate();

		if (!pBuf) {
			zb_buf_free(pInd);

			return;
		}

		rsp.pBuf = pBuf;

		pPayload = tl_bufInitalloc(pBuf, ZDP_MGMT_PERMIT_JOIN_RSP_LEN);

		rsp.pPayload = pPayload;

		pPayload[0] = seqNum;
		pPayload[1] = ZDO_SUCCESS;

		rsp.clusterId = ZDP_MGMT_PERMIT_JOINING_RSP;
		rsp.dstAddrLong = 0;
		rsp.dstAddr = pInd->src_short_addr;

		zdo_send_req(&rsp);

		zb_buf_free(rsp.pBuf);
	}

	((nlme_permitJoining_req_t *)pInd)->permitDuration =
		permitJoin.permitDuration;

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLME_PERMIT_JOINING_REQ, pInd);

	if (zdoAppIndCbLst && zdoAppIndCbLst->zdpPermitJoinIndCb) {
		zdoAppIndCbLst->zdpPermitJoinIndCb(&permitJoin);
	}
}

/*
 * Bind or unbind one matched cluster, and come back for the next: bind
 * non-zero sends a Bind_req, zero an Unbind_req, with pCb (one of
 * zdo_end_device_bind_cb and zdo_end_device_unbind_cb) waiting for the
 * response so that the chain continues.
 *
 * This is where the end-device binding actually happens. zdo_bind_toggle_action
 * probed, zdo_bind_toggle_cb decided which direction, and this does it -- once
 * per call, taking the clusters off the top of the matched list and stopping
 * when the list runs out.
 *
 * Which device is the source is decided per cluster and not once for the pair.
 * The matched list is ordered with the first device's clusters ahead of the
 * second's, and the split is recorded as a count, so the cluster being
 * handled belongs to the first device exactly when its index is below that
 * count.
 *
 * An unbind with one cluster left stops without unbinding it, where a bind
 * in the same position would go ahead: the test is on the direction as well
 * as the count. This is the behaviour of Telink's library, kept as it is.
 *
 * The context is cleared whenever the work is finished, by either route, and
 * that clear is what releases the rendezvous for the next pair of devices.
 */
static void zdo_bind_unbind_after_toggle__clone0(u8 bind, void *pCb)
{
	zdo_bindReq_t bindReq;
	zdo_req_t req;
	u16 idx;
	u16 clusterId;
	u8  cnt;

	cnt = ed_binding_ctx.matchedCnt;

	if (!bind && cnt == 1) {
		ed_binding_ctx.matchedCnt = 0;
	} else {
		memset(&bindReq, 0, sizeof(bindReq));
		memset(&req, 0, sizeof(req));

		if (cnt) {
			goto build;
		}
	}

	memset(&ed_binding_ctx, 0, sizeof(ed_binding_ctx));

	return;

build:
	zdo_edBindPairSet(&bindReq, &req, &idx, ed_binding_ctx.firstSrcCnt >= cnt);

	ed_binding_ctx.matchedCnt--;

	clusterId = ed_binding_ctx.matchedCluster[ed_binding_ctx.matchedCnt];

	bindReq.cid16_l = clusterId;
	bindReq.cid16_h = clusterId >> 8;

	bindReq.dstAddrMode = APS_LONG_DSTADDR_WITHEP;

	req.dstAddrLong = 0;
	req.pCb = pCb;

	zdo_bind_unbind_req(&bindReq, &req, bind);
}

/*
 * The walk position and the backlog of zdo_parent_announce_send, both kept
 * between calls. A Parent_annce that does not fit in one frame is continued
 * by the next call rather than started again, so the neighbour-table cursor
 * has to survive and so does the number of children still to mention.
 *
 * Telink's library has them as statics inside that function. Their sections
 * carry the names GCC gives function-scope statics (.bss.ent.8994,
 * .bss.remainChildListNum.8995), which the firmware's linker script places by
 * name; the names are set explicitly here.
 */
static tl_zb_normal_neighbor_entry_t *ent
	__attribute__((section(".bss.ent.8994")));
static u8 remainChildListNum
	__attribute__((section(".bss.remainChildListNum.8995")));

/*
 * Tell the routers which end devices this device is parenting (Parent_annce,
 * Zigbee spec 2.4.3.1.12).
 *
 * The list is sent ten at a time. A frame holds ten addresses, so a device
 * with more children sends several frames: this one takes ten off the front,
 * records how many are left, and arms a timer to come back for the rest. The
 * neighbour-table cursor is a static for the same reason -- the next call has to
 * carry on from where this one stopped, not start again and repeat the first ten
 * for ever.
 *
 * A backlog of zero means this is the start of a round, and the child count is
 * asked for afresh. Nothing to announce ends it there.
 *
 * The count is written into the payload twice, once from what was intended
 * and once from what was actually found. The walk can come up short -- a child
 * can leave between the count being taken and the addresses being read -- and
 * the second write is what makes the frame describe itself correctly. It also
 * clears the backlog, because a walk that ran out has nothing left to continue.
 *
 * The frame goes to all routers rather than to a particular one: a parent
 * announce exists so that any router holding a stale binding or address entry
 * for one of these children can correct it, and which router that is is not
 * knowable from here.
 */
void zdo_parent_announce_send(void)
{
	zdo_req_t req;
	void *pBuf;
	u8 *pOut;
	u8 *pAddr;
	u8  cnt;
	u8  sent;
	u8  payloadLen;
	u8  seqNum;

	cnt = remainChildListNum;

	if (cnt == 0) {
		cnt = tl_zbNeighborTableChildEDNumGet();
	}

	if (cnt >= ZDP_PARENT_ANNCE_MAX_CHILDREN) {
		cnt -= ZDP_PARENT_ANNCE_MAX_CHILDREN;

		remainChildListNum = cnt;

		cnt = ZDP_PARENT_ANNCE_MAX_CHILDREN;
	} else {
		remainChildListNum = 0;

		if (likely(cnt == 0)) {
			return;
		}
	}

	pBuf = zb_buf_allocate();

	if (!pBuf) {
		return;
	}

	memset(&req, 0, sizeof(req));

	payloadLen = cnt * 8 + ZDP_PARENT_ANNCE_HDR_LEN;

	req.payloadLen = payloadLen;
	req.pBuf = pBuf;

	pOut = tl_bufInitalloc(pBuf, payloadLen);

	req.pPayload = pOut;

	seqNum = zdp_txSeqNo++;

	req.seqNum = seqNum;

	pOut[0] = seqNum;
	pOut[1] = cnt;

	pAddr = pOut + ZDP_PARENT_ANNCE_HDR_LEN;

	for (sent = 0; sent < cnt; sent++) {
		ent = tl_zbNeighborTabSearchForChildEndDev(ent);

		if (!ent) {
			remainChildListNum = 0;

			break;
		}

		tl_zbExtAddrByIdx(ent->addrmapIdx, pAddr);

		pAddr += 8;
	}

	pOut[1] = sent;

	req.pCb = 0;
	req.clusterId = ZDP_PARENT_ANNCE;
	req.dstAddrLong = 0;
	req.dstAddr = NWK_BROADCAST_ROUTER_COORDINATOR;

	zdo_send_req(&req);

	zb_buf_free(req.pBuf);

	if (remainChildListNum) {
		zdo_apsParentAnnceTimerStart();
	}
}

/* The round-robin write index into zdp_cbl. */
static u8 zdpCblWptr;

/*
 * Send a ZDP frame, and remember who is waiting for the answer.
 *
 * Everything in this file funnels through here. The caller fills in a request
 * block -- payload, length, cluster, destination -- and this turns it into the
 * endpoint-addressed send the application framework wants, on endpoint zero,
 * which is what makes it ZDP rather than application traffic.
 *
 * A device announce for somebody else goes out under an alias. A router
 * relaying the announce of a child that cannot speak for itself must not appear
 * to be the announcing device, so the frame carries the child address as its
 * alias source. The check is on the address inside the payload against this
 * device's own: equal means the announce is ours and needs no alias, and
 * anything else is being relayed. Only Device_annce is treated this way,
 * because it is the only ZDP frame whose meaning depends on who it appears to
 * come from.
 *
 * The response callback is remembered only if there is one. A request that
 * expects no answer -- every response this file sends, for instance -- leaves
 * the slot untouched, which is what keeps four slots enough. A request that
 * does expect one takes the next slot round-robin, so a fifth outstanding
 * request overwrites the oldest rather than being refused.
 *
 * The sequence number written into the slot is the one the caller put in the
 * request block -- the frame carries it in its payload, where the caller
 * already put it, and the slot has to match what comes back.
 *
 * Frames go out with APS acknowledgement requested. An extended destination
 * (dstAddrLong 1) is copied whole but still sent with the short-address
 * mode; any other dstAddrLong value leaves the destination unset.
 */
void zdo_send_req(zdo_req_t *pReq)
{
	epInfo_t epInfo;
	u16 clusterId;
	u16 annceAddr;
	u8  apsCnt;
	u8  seqNum;
	u8  idx;

	apsCnt = 0;

	clusterId = pReq->clusterId;

	memset(&epInfo, 0, sizeof(epInfo));

	epInfo.txOptions = APS_TX_OPT_ACK_TX;

	if (pReq->dstAddrLong == ZDO_REQ_DST_SHORT) {
		epInfo.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;
		epInfo.dstAddr.shortAddr = pReq->dstAddr;
	} else if (pReq->dstAddrLong == ZDO_REQ_DST_LONG) {
		epInfo.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;

		memcpy(epInfo.dstAddr.extAddr, pReq->dstExtAddr, 8);
	}

	if (clusterId == DEVICE_ANNCE_CLID) {
		annceAddr = pReq->pPayload[1] + (pReq->pPayload[2] << 8);

		if (annceAddr != g_zbInfo.nwkNib.nwkAddr) {
			epInfo.useAlias = 1;
			epInfo.aliasSrcAddr = annceAddr;
			epInfo.aliasSeqNum = 0;
		}
	}

	af_dataSend(ZDO_EP, &epInfo, clusterId, pReq->payloadLen,
	            pReq->pPayload, &apsCnt);

	if (pReq->pCb) {
		seqNum = pReq->seqNum;

		idx = zdpCblWptr++ & (ZDP_CB_LIST_NUM - 1);

		zdp_cbl[idx].tsn = seqNum;
		zdp_cbl[idx].cb = pReq->pCb;
		zdp_cbl[idx].unusedRegistrationMarker = 1;
		zdp_cbl[idx].used = 1;
	}
}

/* zdp.h. The body of a Device_annce, exactly as it arrives. */
typedef struct {
	u16 nwkAddr;                /* +0  */
	u8  ieeeAddr[8];            /* +2  */
	u8  capability;             /* +10 */
} zdo_deviceAnnce_t;           /* 11 */

/*
 * A device has announced itself. Record where it is now, and undo whatever it
 * used to be.
 *
 * The announcement is copied off the frame first, eleven bytes of address,
 * extended address and capability, because the frame is released before the
 * application is told and the application is handed the copy.
 *
 * Two things can claim the announce before the ordinary path. An address
 * conflict is one -- two devices holding the same short address is a network
 * problem and is dealt with elsewhere, so a detector that says it has handled it
 * ends this. A green-power proxy is another, if one has registered a hook and
 * recognises the device. Neither is an error; both mean the announce was not
 * really about a device joining.
 *
 * A child that has changed its short address has to be retired first. If the
 * announcing device is already in the neighbour table as an end device, and the
 * address it is announcing is not the one the frame came from, then the entry is
 * stale: its stored address information is deleted and the neighbour entry with
 * it, so that the new mapping does not have to fight the old one. The record
 * handed to the delete carries the relationship and nothing else -- what reaches
 * non-volatile storage is "this child is gone", not a snapshot of a device that
 * is about to reappear under a different address.
 *
 * Then the ordinary path: the mapping is added, any route whose destination was
 * the announced address is dropped -- a route to an address that has just moved
 * is worse than no route -- and the application is told.
 */
void zdo_deviceAnnounceIndicate(void *arg)
{
	aps_data_ind_t *pInd = arg;
	tl_zb_normal_neighbor_entry_t *pEntry;
	zdo_deviceAnnce_t annce;
	zb_addrForNeighbor_t addrInfo;
	u16 idx;

	memcpy(&annce, pInd->asdu + 1, sizeof(annce));

	if (tl_zbNwkAddrConflictDetect(pInd, annce.nwkAddr, annce.ieeeAddr) == 1) {
		return;
	}

	if (g_gpDeviceAnnounceCheckCb
	   && g_gpDeviceAnnounceCheckCb(annce.nwkAddr, annce.ieeeAddr)) {
		zb_buf_free(pInd);

		return;
	}

	pEntry = nwk_neTblGetByExtAddr(annce.ieeeAddr);

	if (pEntry && pEntry->deviceType == NEIGHBOR_DEV_TYPE_END_DEVICE
	   && pInd->srcMacAddr != annce.nwkAddr) {
		memset(&addrInfo, 0, sizeof(addrInfo));

		addrInfo.relationship = NEIGHBOR_IS_CHILD;
		addrInfo.shortAddr = tl_zbshortAddrByIdx(pEntry->addrmapIdx);

		tl_zbExtAddrByIdx(pEntry->addrmapIdx, addrInfo.extAddr);

		nwk_nodeAddrInfoDelete(&addrInfo);
		tl_zbNeighborTableDelete(pEntry);
	}

	tl_zbNwkAddrMapAdd(annce.nwkAddr, annce.ieeeAddr, &idx);

	nwkRoutingTabEntryDstDel(annce.nwkAddr);

	zb_buf_free(pInd);

	if (zdoAppIndCbLst && zdoAppIndCbLst->zdpDevAnnounceIndCb) {
		zdoAppIndCbLst->zdpDevAnnounceIndCb(&annce);
	}
}

/*
 * Build the payload of an outgoing ZDP request and send it. Returns
 * ZDO_INSUFFICIENT_SPACE when no buffer is free, otherwise 0.
 *
 * Every request goes out with a fresh transaction sequence number in its
 * first byte, and the same number is left in the request block so that
 * zdo_send_req can file it against whoever is waiting for the answer. The rest
 * of the payload is the caller's body copied in behind it, which is all most
 * requests need.
 *
 * Two clusters need more than a copy. A Match_Desc_req carries two cluster
 * lists whose lengths are themselves in the body, so the payload has to be
 * assembled: the fixed part, the input count, the input list, the output count
 * and the output list, in that order. The caller keeps both lists end to end
 * behind the counts, so the output list starts where the input list stopped.
 *
 * A Mgmt_NWK_Update_req carries a scan duration that is not always a
 * duration. Up to five it is a real energy scan and the byte after it is how
 * many times to repeat. The two reserved values are orders rather than
 * requests: 0xff changes which device manages the network and carries its
 * address, and 0xfe changes the channel. Both increment the network update
 * identifier, because a device that ignores an update with an id it has
 * already seen must be able to tell this one apart.
 *
 * The channel change is the interesting one. The sender does not move when it
 * sends the order -- it arms a timer and moves later, because a device that
 * moved immediately would not be on the old channel to relay its own
 * instruction to everyone else.
 *
 * The payload buffer is released as soon as the send returns. zdo_send_req
 * copies what it needs into the transmit path, so ownership never leaves here.
 */
u8 zdp_data_send(void *pBody, u8 len, zdo_req_t *pReq)
{
	zdo_match_descriptor_req_t *pMatch = pBody;
	zdo_nwkUpdateReq_t *pUpd = pBody;
	u8 *pBodyBytes = pBody;
	u8 *pOut;
	u8 *pCluster;
	u8  seqNum;
	u8  channel;

	pOut = ev_buf_allocate(len);

	if (!pOut) {
		return ZDO_INSUFFICIENT_SPACE;
	}

	seqNum = zdp_txSeqNo++;

	pReq->seqNum = seqNum;
	pReq->pPayload = pOut;
	pReq->payloadLen = len;

	pOut[0] = seqNum;

	if (pReq->clusterId == ZDP_MATCH_DESC_REQ) {
		memcpy(pOut + 1, pBody, 4);

		pOut[5] = pMatch->num_in_clusters;

		pCluster = pOut + 6;

		memcpy(pCluster, pMatch->cluster_list,
		       pMatch->num_in_clusters * 2);

		pCluster += pMatch->num_in_clusters * 2;

		pCluster[0] = pMatch->num_out_clusters;

		memcpy(pCluster + 1,
		       (u8 *)pMatch->cluster_list + pMatch->num_in_clusters * 2,
		       pMatch->num_out_clusters * 2);
	} else if (pReq->clusterId == ZDP_MGMT_NWK_UPDATE_REQ) {
		memcpy(pOut + 1, pBody, 5);

		if (pUpd->scanDuration <= ZDP_NWK_UPDATE_SCAN_MAX) {
			pOut[6] = pUpd->scanCount;
		} else if (pUpd->scanDuration == ZDP_NWK_UPDATE_SET_MANAGER) {
			pOut[6] = ++g_zbInfo.nwkNib.updateId;
			pOut[7] = pBodyBytes[6];
			pOut[8] = pBodyBytes[7];
		} else if (pUpd->scanDuration
		         == ZDP_NWK_UPDATE_CHANGE_CHANNEL) {
			channel = zdo_channel_page2num(pUpd->scanChannels);

			pOut[6] = ++g_zbInfo.nwkNib.updateId;

			ev_timer_taskPost(zdo_change_channel_cb,
			                  (void *)(u32)channel,
			                  ZDP_CHANNEL_CHANGE_DELAY_MS);
		}
	} else {
		memcpy(pOut + 1, pBody, len - 1);
	}

	zdo_send_req(pReq);

	ev_buf_free(pOut);

	return 0;
}

/*
 * Answer an Active_EP_req (Zigbee spec 2.4.3.1.6) with an Active_EP_rsp:
 * which endpoints does this device have.
 *
 * A broadcast gets no answer, the same rule the permit-join handler follows
 * and for the same reason -- the question is about one device, so a broadcast of
 * it would have every device on the network reply at once.
 *
 * The request names the device it is asking about, and it is not always this
 * one. A router may be asked about a child, and this firmware does not answer
 * for anybody else -- but the refusal depends on what this device is. A
 * router or coordinator says the device was not found, which is a statement
 * about its own tables. An end device says the request was invalid, which is a
 * statement about itself: an end device parents nobody, so a question about
 * another device was never a sensible thing to send it.
 *
 * The payload is sized before it is filled, from the endpoint count, and the
 * length that goes out is measured from where the writing stopped -- so the
 * refusal path, which writes a count of zero and no list, reports five bytes
 * while the answer reports five plus one per endpoint.
 *
 * The address is echoed back in both cases. A response that did not say which
 * device it was about would be useless to a requester with more than one
 * question outstanding.
 */
void zdo_activeEpIndicate(void *arg)
{
	aps_data_ind_t *pInd = arg;
	af_endpoint_descriptor_t *pEpDesc;
	zdo_req_t rsp;
	u8 *pOut;
	u8 *pEnd;
	u8 *p;
	u16 nwkAddrOfInterest;
	u8  seqNum;
	u8  epNum;
	u8  i;

	seqNum = pInd->asdu[0];

	if ((pInd->dst_addr & NWK_BROADCAST_MASK)
	   == NWK_BROADCAST_MASK) {
		zb_buf_free(pInd);

		return;
	}

	nwkAddrOfInterest = pInd->asdu[1] + (pInd->asdu[2] << 8);

	memset(&rsp, 0, sizeof(rsp));

	epNum = af_availableEpNumGet();

	pOut = tl_bufInitalloc(pInd, epNum + ZDP_ACTIVE_EP_RSP_HDR_LEN);

	rsp.pPayload = pOut;

	p = pOut;
	*p++ = seqNum;

	if (g_zbInfo.macPib.shortAddress != nwkAddrOfInterest) {
		if (af_nodeDevTypeGet() == AF_DEV_TYPE_END_DEVICE) {
			p[0] = ZDO_INVALID_REQUEST;
			p[1] = nwkAddrOfInterest;
			p[2] = nwkAddrOfInterest >> 8;
			p[3] = 0;
		} else {
			p[0] = ZDO_DEVICE_NOT_FOUND;
			p[1] = nwkAddrOfInterest;
			p[2] = nwkAddrOfInterest >> 8;
			p[3] = 0;
		}

		pEnd = pOut + ZDP_ACTIVE_EP_RSP_HDR_LEN;
	} else {
		p[0] = ZDO_SUCCESS;
		p[1] = nwkAddrOfInterest;
		p[2] = nwkAddrOfInterest >> 8;
		p[3] = epNum;

		pEnd = pOut + ZDP_ACTIVE_EP_RSP_HDR_LEN;

		pEpDesc = af_epDescriptorGet();

		if (epNum) {
			for (i = 0; i < epNum; i++) {
				*pEnd++ = pEpDesc[i].ep;
			}
		}
	}

	rsp.clusterId = ZDP_ACTIVE_EP_RSP;
	rsp.payloadLen = pEnd - rsp.pPayload;
	rsp.pCb = 0;
	rsp.pBuf = pInd;
	rsp.dstAddrLong = 0;
	rsp.dstAddr = pInd->src_short_addr;

	zdo_send_req(&rsp);

	zb_buf_free(rsp.pBuf);
}

/* zdp.h's Mgmt_Leave_req body: the address, then one octet of flags. */
typedef struct {
	u8 device_addr[8];          /* +0  */
	u8 reserved        : 6;     /* +8  */
	u8 remove_children : 1;
	u8 rejoin          : 1;
} zdo_mgmt_leave_req_t;        /* 9 */

/*
 * Answer a Mgmt_Leave_req (Zigbee spec 2.4.3.3.5) with a Mgmt_Leave_rsp, and
 * if it is allowed, act on it.
 *
 * The request names the device that is to leave, and an all-zero address
 * means the receiver itself -- that is the specification's way of saying "you",
 * and this device's own IEEE address means the same thing said the long way.
 * Either is granted without further checking, because a device may always be
 * told to leave the network it is on.
 *
 * Any other address has to be a child this router can actually remove, so
 * the neighbour table is consulted. The test is on the device type and not on
 * the relationship: only an end device is removed on somebody else's say-so. A
 * router in the table is a peer, and a peer is not this device's to evict.
 *
 * The refusal when the device is not in the table, or is in it but not an
 * end device, is NWK_STATUS_UNKNOWN_DEVICE, 0xc8, which is not a ZDP status
 * at all -- the ZDP set stops at 0x8f. It is the network layer's code for the
 * same idea, and it goes into the ZDP response byte unchanged.
 *
 * The security test overrides both answers. When the application asks for it,
 * a leave request that did not arrive under APS-layer encryption is refused as
 * not authorised -- and that check runs last, so it overrides even a request
 * that would otherwise have been granted. Being allowed to leave and being
 * allowed to ask are separate questions, and this is the second one.
 *
 * A broadcast gets no response and is only freed. The status is still
 * computed and still decides whether the leave happens, so a broadcast leave
 * request is obeyed silently.
 *
 * The leave itself is deferred. A fresh buffer carries the address and the two
 * unpacked flags to a timer, because the response has to be transmitted before
 * this device stops being on the network to transmit it.
 */
void zdo_mgmtLeaveIndicate(void *arg)
{
	aps_data_ind_t *pInd = arg;
	tl_zb_normal_neighbor_entry_t *pEntry;
	nlme_leave_req_t *pLeaveReq;
	zdo_mgmt_leave_req_t leaveReq;
	zdo_req_t rsp;
	u8 *pOut;
	u32 dstAddr;
	u16 srcAddr;
	u8  seqNum;
	u8  status;

	seqNum = pInd->asdu[0];

	memcpy(&leaveReq, &pInd->asdu[1], sizeof(leaveReq));

	dstAddr = pInd->dst_addr & NWK_BROADCAST_MASK;

	status = ZDO_SUCCESS;

	if (memcmp(leaveReq.device_addr, g_zero_addr, 8)
	   && memcmp(leaveReq.device_addr, g_zbInfo.macPib.extAddress, 8)) {
		pEntry = nwk_neTblGetByExtAddr(leaveReq.device_addr);

		if (!pEntry || pEntry->deviceType != NWK_DEVICE_TYPE_ED) {
			status = NWK_STATUS_UNKNOWN_DEVICE;
		}
	}

	if (zdo_af_get_mgmtLeave_use_aps_sec()
	   && !(pInd->security_status & SECURITY_IN_APSLAYER)) {
		status = ZDO_NOT_AUTHORIZED;
	}

	if (dstAddr != NWK_BROADCAST_MASK) {
		srcAddr = pInd->src_short_addr;

		memset(&rsp, 0, sizeof(rsp));

		pOut = tl_bufInitalloc(pInd, ZDP_MGMT_LEAVE_RSP_LEN);

		rsp.pPayload = pOut;

		pOut[0] = seqNum;
		pOut[1] = status;

		rsp.pBuf = pInd;
		rsp.payloadLen = ZDP_MGMT_LEAVE_RSP_LEN;
		rsp.clusterId = ZDP_MGMT_LEAVE_RSP;
		rsp.dstAddrLong = 0;
		rsp.dstAddr = srcAddr;

		zdo_send_req(&rsp);

		zb_buf_free(rsp.pBuf);
	} else {
		zb_buf_free(pInd);
	}

	if (status != ZDO_SUCCESS) {
		return;
	}

	pLeaveReq = zb_buf_allocate();

	if (!pLeaveReq) {
		return;
	}

	memcpy(pLeaveReq->deviceAddr, leaveReq.device_addr, 8);

	pLeaveReq->removeChildren = leaveReq.remove_children;
	pLeaveReq->rejoin = leaveReq.rejoin;

	ev_timer_taskPost(zdoMgmtLeaveCmdProcessCb, pLeaveReq,
	                  ZDO_MGMT_LEAVE_DELAY_MS);
}

/* zdp.h's Mgmt_NWK_Update_req body: eight octets, the last three conditional. */
typedef struct {
	u32 scanChannels;           /* +0  */
	u8  scanDuration;           /* +4  */
	/*
	 * One byte with two meanings, and the duration above says which. For a
	 * real scan it is how many scans to run; for either of the two orders it
	 * is the network update identifier that stamps them.
	 */
	union {
		u8 scanCount;       /* +5  */
		u8 nwkUpdateId;
	};
	u16 nwkManagerAddr;         /* +6  */
} zdo_mgmt_nwk_update_req_t;   /* 8 */

/*
 * Act on a Mgmt_NWK_Update_req (Zigbee spec 2.4.3.3.9).
 *
 * The scan duration is the opcode. Up to five it is a real duration and
 * this is a request to measure the channels and report back; 0xfe and 0xff are
 * not durations at all but orders, to change channel and to change who manages
 * the network. Anything else is refused.
 *
 * A channel change is checked twice before it is obeyed. The application gets
 * the first say through its accept-channel policy -- zero or 0xff mean it will
 * take any channel, and any other value names the only channel it will move
 * to -- and a policy that says no ends the frame silently, with no response
 * at all. The second check is the band itself, and a channel outside it is
 * answered, with an invalid-request status: that is a malformed frame rather
 * than a refused one. An accepted change takes the frame's update identifier
 * into the NIB and moves after ZDO_CHANNEL_CHANGE_ACT_DELAY_MS.
 *
 * The policy is read three times rather than once into a local; it is a
 * variable the application may write at any time, and nothing here depends
 * on the three reads agreeing.
 *
 * Changing the network manager also takes the channel mask that came with it,
 * and the address is only accepted when there is no trust centre or when the
 * address is zero. On a centralised network the trust centre is the manager,
 * so the only change this device will take from the air is one that clears the
 * manager rather than one that points it somewhere new. This path returns
 * without freeing the indication buffer.
 *
 * A scan request is recorded rather than performed. The channels, the duration
 * and the count go into the working record with the requester's address and
 * sequence number, the pending flag is raised so the scan confirmation knows
 * somebody is waiting, and the first scan is posted to a timer -- which is also
 * what makes the buffer the timer's and not this function's to free.
 *
 * The refusal at the end (ZDO_INVALID_REQUEST in a Mgmt_NWK_Update_rsp) is
 * not sent to a broadcast address. It is reached from three places: an
 * unrecognised duration, a scan count above five, and an out-of-band
 * channel. The buffer is not freed when the source is a broadcast address.
 */
void zdo_mgmNwkUpdateIndicate(void *arg)
{
	aps_data_ind_t *pInd = arg;
	zdo_mgmt_nwk_update_req_t *pReq;
	zdo_req_t rsp;
	u8 *pOut;
	u32 scanChannels;
	u16 nwkManagerAddr;
	u8  seqNum;
	u8  scanDuration;
	/*
	 * Read once and used under both of its names -- the number of scans to
	 * run, and on the channel-change path the network update identifier.
	 */
	u8  scanCount;
	u32 channel;

	seqNum = pInd->asdu[0];

	pReq = (zdo_mgmt_nwk_update_req_t *)&pInd->asdu[1];

	scanChannels = pReq->scanChannels;
	scanDuration = pReq->scanDuration;
	scanCount = pReq->scanCount;
	nwkManagerAddr = pReq->nwkManagerAddr;

	if (scanDuration == ZDP_NWK_UPDATE_CHANGE_CHANNEL) {
		channel = zdo_channel_page2num(scanChannels);

		if (zdo_af_get_accept_nwk_update_channel() != 0
		   && zdo_af_get_accept_nwk_update_channel()
		      != ZDO_ACCEPT_ANY_NWK_UPDATE_CHANNEL
		   && zdo_af_get_accept_nwk_update_channel() != channel) {
			zb_buf_free(pInd);

			return;
		}

		if (channel >= TL_ZB_MAC_CHANNEL_START
		   && channel <= TL_ZB_MAC_CHANNEL_STOP) {
			g_zbInfo.nwkNib.updateId = scanCount;

			ev_timer_taskPost(zdo_change_channel_cb,
			                  (void *)(u32)channel,
			                  ZDO_CHANNEL_CHANGE_ACT_DELAY_MS);

			zb_buf_free(pInd);

			return;
		}
	} else if (scanDuration == ZDP_NWK_UPDATE_SET_MANAGER) {
		aps_ib.aps_channel_mask = scanChannels;

		if (memcmp(ss_ib.trust_center_address, g_invalid_addr, 8) == 0
		   || nwkManagerAddr == 0) {
			g_zbInfo.nwkNib.managerAddr = nwkManagerAddr;
		}

		return;
	} else if (scanDuration <= ZDP_NWK_UPDATE_SCAN_MAX) {
		if (scanCount <= ZDP_NWK_UPDATE_SCAN_MAX) {
			zdo_nur.scanChannels = scanChannels;
			zdo_nur.scanDuration = scanDuration;
			zdo_nur.scanCount = scanCount;
			zdo_nur.nwkManagerAddr = pInd->src_short_addr;
			zdo_nur.seqNum = seqNum;

			zdo_mgmt_nwk_flag |= ZDO_MGMT_NWK_UPDATE_PENDING;

			ev_timer_taskPost(zdo_start_ed_scan, pInd,
			                  ZDO_ED_SCAN_START_DELAY_MS);

			return;
		}
	}

	if (pInd->src_short_addr < NWK_BROADCAST_LOW_POWER_ROUTER) {
		memset(&rsp, 0, sizeof(rsp));

		rsp.payloadLen = ZDP_MGMT_NWK_UPDATE_RSP_LEN;

		pOut = tl_bufInitalloc(pInd, ZDP_MGMT_NWK_UPDATE_RSP_LEN);

		rsp.pPayload = pOut;

		pOut[0] = seqNum;
		pOut[1] = ZDO_INVALID_REQUEST;

		rsp.dstAddrLong = 0;
		rsp.dstAddr = pInd->src_short_addr;
		rsp.pBuf = pInd;
		rsp.clusterId = ZDP_MGMT_NWK_UPDATE_RSP;

		zdo_send_req(&rsp);

		zb_buf_free(rsp.pBuf);
	}
}

/*
 * zdp.h's neighbor table list record: one neighbour as a Mgmt_Lqi_rsp
 * carries it. The bit widths are the ZDP wire format's, not the neighbour
 * table's: the table keeps deviceType in three bits and rxOnWhileIdle in
 * one, the record in two and two.
 */
typedef struct {
	u8  extPanId[8];            /* +0  */
	u8  extAddr[8];             /* +8  */
	u16 networkAddr;            /* +16 */
	u8  deviceType    : 2;      /* +18 */
	u8  rxOnWhenIdle  : 2;
	u8  relationship  : 3;
	u8  reserved1     : 1;
	u8  permitJoining : 2;      /* +19 */
	u8  reserved2     : 6;
	u8  depth;                  /* +20 */
	u8  lqi;                    /* +21 */
} zdp_neighbor_tbl_lst_t;      /* 22 */

/*
 * Answer a Mgmt_Lqi_req (Zigbee spec 2.4.3.3.2) with a Mgmt_Lqi_rsp: report
 * this device's neighbour table, a page at a time.
 *
 * A request sent to a broadcast address is dropped unanswered, as every
 * management request in this file is -- a whole network answering one
 * broadcast would flood it.
 *
 * The page is `startIndex' entries in and at most two long. The index counts
 * used entries, not table slots, so a hole in the table does not shift what a
 * requester paging through it sees; `seen' is that count and it advances past
 * every used entry, including the ones copied out.
 *
 * Each record is built in one scratch copy that is cleared once, before the
 * walk. Every field that differs between records is rewritten each time --
 * including the two reserved fields and the permit-joining state, which this
 * stack does not track per neighbour and reports as "unknown" -- so nothing
 * stale can leak from one record into the next. The extended PAN id is the
 * same for all of them and is set once.
 *
 * The response payload is written through a running pointer and its length is
 * wherever that pointer ends, which is how a short page comes out short.
 */
void zdo_mgmtLqiIndictate(void *arg)
{
	aps_data_ind_t                *pInd = (aps_data_ind_t *)arg;
	tl_zb_normal_neighbor_entry_t *pEntry;
	zdo_req_t                      rsp;
	zdp_neighbor_tbl_lst_t         record;
	u8                            *p;
	u8                             seqNum;
	u8                             startIndex;
	u8                             totalEntries;
	u8                             listCount;
	u8                             seen;
	u8                             num;
	u8                             i;
	u16                            addrmapIdx;

	seqNum     = pInd->asdu[0];
	startIndex = pInd->asdu[1];

	if ((pInd->dst_addr & ZB_ADDR_BROADCAST_MASK) == ZB_ADDR_BROADCAST_MASK) {
		zb_buf_free(pInd);

		return;
	}

	memset(&rsp, 0, sizeof(rsp));
	memset(&record, 0, sizeof(record));

	rsp.pPayload = tl_bufInitalloc(pInd, ZDP_MGMT_LQI_RSP_LEN_MAX);

	p = rsp.pPayload;
	*p++ = seqNum;
	*p++ = ZDO_SUCCESS;
	totalEntries = tl_zbNeighborTableNumGet();
	*p++ = totalEntries;
	*p++ = startIndex;

	if (totalEntries >= startIndex && totalEntries) {
		listCount = (totalEntries - startIndex > ZDP_MGMT_LQI_RSP_MAX_RECS)
		            ? ZDP_MGMT_LQI_RSP_MAX_RECS : totalEntries - startIndex;
	} else {
		listCount = 0;
	}

	*p++ = listCount;

	memcpy(record.extPanId, g_zbInfo.nwkNib.extPANId, 8);

	if (listCount) {
		seen = 0;
		num  = 0;

		for (i = 0; i < TL_ZB_NEIGHBOR_TABLE_SIZE; i++) {
			pEntry = &g_zb_neighborTbl.neighborTbl[i];

			if (!pEntry->used) {
				continue;
			}

			if (seen >= startIndex) {
				addrmapIdx = pEntry->addrmapIdx;

				tl_zbExtAddrByIdx(addrmapIdx, record.extAddr);
				record.networkAddr = tl_zbshortAddrByIdx(addrmapIdx);

				record.deviceType    = pEntry->deviceType;
				record.rxOnWhenIdle  = pEntry->rxOnWhileIdle;
				record.relationship  = pEntry->relationship;
				record.reserved1     = 0;
				record.permitJoining = ZDP_PERMIT_JOINING_UNKNOWN;
				record.reserved2     = 0;
				record.depth         = pEntry->depth;
				record.lqi           = pEntry->lqi;

				memcpy(p, &record, sizeof(zdp_neighbor_tbl_lst_t));
				p += sizeof(zdp_neighbor_tbl_lst_t);

				num++;
				if (num >= listCount) {
					break;
				}
			}

			seen++;
		}
	}

	rsp.payloadLen  = p - rsp.pPayload;
	rsp.pBuf        = pInd;
	rsp.clusterId   = ZDP_MGMT_LQI_RSP;
	rsp.dstAddrLong = 0;
	rsp.dstAddr     = pInd->src_short_addr;

	zdo_send_req(&rsp);

	zb_buf_free(rsp.pBuf);
}

/*
 * zdp.h's Match_Desc_rsp, exactly as it goes on the air. (The request,
 * zdo_match_descriptor_req_t, is in zdp_types.h.)
 */
typedef struct {
	u8  seq_num;                /* +0  */
	u8  status;                 /* +1  */
	u16 nwk_addr_interest;      /* +2  */
	u8  matchLen;               /* +4  */
	u8  matchList[MAX_REQUESTED_CLUSTER_NUMBER];           /* +5 */
} zdo_match_descriptor_resp_t; /* 13 */

/*
 * Answer a Match_Desc_req (Zigbee spec 2.4.3.1.7) with a Match_Desc_rsp:
 * which of this device's endpoints speak any of these clusters.
 *
 * The request is decoded into a local record first, because its buffer is
 * about to be reused for the answer. The two counts bound the copy: an input
 * list of more than sixteen clusters, or two lists of more than sixteen
 * between them, is malformed and the indication is dropped without a reply.
 * The sum is compared signed, as an int. The output-list copy is bounded by
 * the array as well as by the count -- the second test can never fire once
 * the sum has passed.
 *
 * Whether the request arrived as a broadcast is worked out before the request
 * is decoded, from the indication's own destination: only a short-addressed
 * frame to one of the broadcast addresses counts.
 *
 * The request names the device it is asking about. Anything but this device
 * or a broadcast address is refused, and the refusal depends on what this
 * device is, exactly as in zdo_activeEpIndicate above: an end device says the
 * request was invalid, a router that the device was not found. The refusal
 * echoes the address it was asked about and carries no matches.
 *
 * Otherwise every endpoint is tried in turn. Its profile must be the one asked
 * about, or the request must use the wildcard profile (WILDCARD_PROFILE_ID,
 * af_profiles.h). Then any cluster of
 * its input list that the request's input list names, or any cluster of its
 * output list that the request's output list names, selects it. An endpoint
 * is listed once however many clusters match, and the list holds eight: the
 * capacity test comes before the duplicate test, so a ninth match of any kind,
 * even one already listed, ends the walk there and the response goes out with
 * the eight it has.
 *
 * The descriptor's cluster lists are read a byte at a time and assembled
 * as low + (high << 8).
 *
 * Two empty request lists select nothing. Only a broadcast that matched
 * nothing goes unanswered -- a unicast always gets a reply, with a count of
 * zero if need be, so the requester is not left waiting.
 */
void zdo_matchDescriptorIndicate(void *arg)
{
	aps_data_ind_t              *pInd = arg;
	zdo_match_descriptor_req_t   req;
	zdo_match_descriptor_resp_t  matchRsp;
	zdo_req_t                    rsp;
	af_endpoint_descriptor_t    *pEpDesc;
	af_simple_descriptor_t      *pSimpleDesc;
	const u8                    *p;
	const u8                    *pList;
	u16                          clusterId;
	u16                          nwkAddr;
	u8                           seqNum;
	u8                           status;
	u8                           broadcast;
	u8                           epNum;
	u8                           i;
	u8                           j;
	u8                           k;

	seqNum = pInd->asdu[0];
	p = pInd->asdu + 1;

	memset(&req, 0, sizeof(req));

	broadcast = (pInd->dst_addr_mode == APS_SHORT_DSTADDR_WITHEP)
	            && ((pInd->dst_addr & NWK_BROADCAST_MASK)
	                == NWK_BROADCAST_MASK);

	req.nwk_addr_interest = p[0] + (p[1] << 8);
	p += 2;
	req.profile_id = p[0] + (p[1] << 8);
	p += 2;
	req.num_in_clusters = *p++;

	if (req.num_in_clusters > ZDP_MATCH_DESC_MAX_CLUSTERS) {
		zb_buf_free(pInd);

		return;
	}

	for (i = 0; i < req.num_in_clusters; i++) {
		req.cluster_list[i] = p[0] + (p[1] << 8);
		p += 2;
	}

	req.num_out_clusters = *p++;

	if (req.num_in_clusters + req.num_out_clusters
	   > ZDP_MATCH_DESC_MAX_CLUSTERS) {
		goto discard;
	}

	for (i = req.num_in_clusters;
	    i < req.num_in_clusters + req.num_out_clusters
	    && i < ZDP_MATCH_DESC_MAX_CLUSTERS;
	    i++) {
		req.cluster_list[i] = p[0] + (p[1] << 8);
		p += 2;
	}

	memset(&rsp, 0, sizeof(rsp));
	rsp.dstAddr = pInd->src_short_addr;

	memset(&matchRsp, 0, sizeof(matchRsp));

	if (req.nwk_addr_interest != g_zbInfo.macPib.shortAddress
	   && (req.nwk_addr_interest & NWK_BROADCAST_MASK)
	      != NWK_BROADCAST_MASK) {
		status = (af_nodeDevTypeGet() == AF_DEV_TYPE_END_DEVICE)
		         ? ZDO_INVALID_REQUEST : ZDO_DEVICE_NOT_FOUND;

		nwkAddr = req.nwk_addr_interest;
	} else {
		if (req.num_in_clusters || req.num_out_clusters) {
			epNum   = af_availableEpNumGet();
			pEpDesc = af_epDescriptorGet();

			for (i = 0; i < epNum; i++, pEpDesc++) {
				pSimpleDesc = pEpDesc->correspond_simple_desc;

				if (pSimpleDesc->app_profile_id != req.profile_id
				   && req.profile_id != WILDCARD_PROFILE_ID) {
					continue;
				}

				if (req.num_in_clusters) {
					pList = (const u8 *)pSimpleDesc->app_in_cluster_lst;

					for (j = 0; j < pSimpleDesc->app_in_cluster_count; j++) {
						clusterId = pList[2 * j] + (pList[2 * j + 1] << 8);

						for (k = 0; k < req.num_in_clusters; k++) {
							if (clusterId == req.cluster_list[k]) {
								goto matched;
							}
						}
					}
				}

				if (req.num_out_clusters) {
					pList = (const u8 *)pSimpleDesc->app_out_cluster_lst;

					for (j = 0; j < pSimpleDesc->app_out_cluster_count; j++) {
						clusterId = pList[2 * j] + (pList[2 * j + 1] << 8);

						for (k = 0; k < req.num_out_clusters; k++) {
							if (clusterId == req.cluster_list[req.num_in_clusters + k]) {
								goto matched;
							}
						}
					}
				}

				continue;

matched:
				if (matchRsp.matchLen >= MAX_REQUESTED_CLUSTER_NUMBER) {
					break;
				}

				for (j = 0; j < matchRsp.matchLen; j++) {
					if (matchRsp.matchList[j] == pSimpleDesc->endpoint) {
						break;
					}
				}

				if (j == matchRsp.matchLen) {
					matchRsp.matchList[matchRsp.matchLen++] = pSimpleDesc->endpoint;
				}
			}
		}

		if (!matchRsp.matchLen && broadcast) {
			goto discard;
		}

		status  = ZDO_SUCCESS;
		nwkAddr = g_zbInfo.macPib.shortAddress;
	}

	matchRsp.nwk_addr_interest = nwkAddr;
	matchRsp.seq_num           = seqNum;
	matchRsp.status            = status;

	rsp.payloadLen = ZDP_MATCH_DESC_RSP_HDR_LEN + matchRsp.matchLen;
	rsp.pPayload   = tl_bufInitalloc(pInd, rsp.payloadLen);

	memcpy(rsp.pPayload, &matchRsp, rsp.payloadLen);

	rsp.clusterId   = ZDP_MATCH_DESC_RSP;
	rsp.pCb         = 0;
	rsp.pBuf        = pInd;
	rsp.dstAddrLong = 0;

	zdo_send_req(&rsp);

	zb_buf_free(rsp.pBuf);

	return;

discard:
	zb_buf_free(pInd);
}

/*
 * Send an End_Device_Bind_req (zb_zdoEndDeviceBindReq). Unlike the requests
 * zdp_data_send builds, the payload goes in a pool buffer the request block
 * owns, laid out field by field, with only the counts' worth of each cluster
 * list. The buffer is released once zdo_send_req has taken what it needs.
 * Returns ZDO_INSUFFICIENT_SPACE when no buffer is free, otherwise 0.
 */
u8 zdo_end_device_bind_req(zdo_edBindReq_t *req, zdo_req_t *zzr)
{
	u8 inClusterLen = req->num_in_clusters * 2;
	u8 outClusterLen = req->num_out_clusters * 2;
	u8 len = ZDP_END_DEVICE_BIND_REQ_FIXED + inClusterLen + outClusterLen;
	u8 *ptr;
	u8 seqNum;
	zb_buf_t *zbuff;

	zzr->payloadLen = len;

	zbuff = zb_buf_allocate();
	if (!zbuff) {
		return ZDO_INSUFFICIENT_SPACE;
	}

	zzr->pBuf = zbuff;
	ptr = tl_bufInitalloc(zbuff, len);
	zzr->pPayload = ptr;

	seqNum = zdp_txSeqNo++;
	zzr->seqNum = seqNum;

	ptr[0] = seqNum;
	ptr[1] = (u8)req->binding_target;
	ptr[2] = (u8)(req->binding_target >> 8);
	memcpy(ptr + 3, req->src_ext_addr, EXT_ADDR_LEN);
	ptr[11] = req->src_endpoint;
	ptr[12] = (u8)req->profile_id;
	ptr[13] = (u8)(req->profile_id >> 8);
	ptr[14] = req->num_in_clusters;
	ptr += 15;

	memcpy(ptr, req->in_cluster_lst, inClusterLen);
	ptr += inClusterLen;

	ptr[0] = req->num_out_clusters;
	memcpy(ptr + 1, req->out_cluster_lst, outClusterLen);

	zzr->clusterId = END_DEVICE_BIND_REQ_CLID;

	zdo_send_req(zzr);

	zb_buf_free(zzr->pBuf);

	return ZDO_SUCCESS;
}

/*
 * The delayed address responses.
 *
 * zdo_nwkAddrIndicate and zdo_ieeeAddrIndicate post these two timer
 * callbacks. Each reuses the request buffer for the response, sends it and
 * releases the buffer; a request that fails and arrived as a broadcast is
 * released without a response. Both return -1, so the timer runs once.
 */

/*
 * Answer an IEEE_addr_req (Zigbee spec 2.4.3.1.2) with an IEEE_addr_rsp.
 *
 * The request is answered when the address of interest is this device or a
 * neighbour whose device type is end device (its relationship is not
 * tested); then a request type other than 0 (single) or 1 (extended) gets
 * ZDO_INVALID_REQUEST. Any other address gets ZDO_DEVICE_NOT_FOUND.
 *
 * A single-address request looks the IEEE address up in the address map. An
 * extended request answered for a known end device still describes this
 * node and its children: this device's own addresses, then -- on a
 * coordinator or router -- up to fifteen of its end-device children.
 *
 * The child walk counts each child before comparing the count with the start
 * index, so start indices 0 and 1 both begin with the first child, and it
 * tests the output limit only after a child has been written. The count
 * byte of the extended response is the number of addresses written, not the
 * total number of children.
 */
s32 zdo_ieeeAddrReqDelayCb(void *arg)
{
	aps_data_ind_t *ind = arg;
	u8 seq = ind->asdu[0];
	zdo_ieee_addr_req_t *req = (zdo_ieee_addr_req_t *)(ind->asdu + 1);
	u16 address = req->nwk_addr_interest;
	u8 requestType = req->req_type;
	u8 startIndex = req->start_index;
	zdo_req_t response;
	u8 extended[8];
	u16 mapIndex;
	tl_zb_normal_neighbor_entry_t *entry;
	u8 status, childCount = 0, limit = 0;
	u8 allocation = ADDR_RSP_ALLOCATION_BASE;
	u8 *payload, *end;
	u8 visited, written;

	memset(&response, 0, sizeof(response));
	memcpy(extended, g_invalid_addr, 8);
	entry = nwk_neTblGetByShortAddr(address);
	if (address == g_zbInfo.nwkNib.nwkAddr || (entry && entry->deviceType == 2)) {
		status = requestType <= 1 ? ZDO_SUCCESS : ZDO_INVALID_REQUEST;
	} else {
		status = ZDO_DEVICE_NOT_FOUND;
	}
	if (status && (ind->dst_addr & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK) {
		zb_buf_free(ind);
		return -1;
	}
	if (requestType == 0) {
		if (!status) tl_zbExtAddrByShortAddr(address, extended, &mapIndex);
	} else if (requestType == 1) {
		if (!status) {
			memcpy(extended, g_zbInfo.macPib.extAddress, 8);
			address = g_zbInfo.macPib.shortAddress;
			if (af_nodeDevTypeGet() == 0 || af_nodeDevTypeGet() == 1) {
				childCount = tl_zbNeighborTableChildEDNumGet();
				if (childCount && childCount > startIndex) {
					limit = childCount - startIndex;
					if (limit * 2 > 30) {
						limit = ADDR_RSP_CHILD_LIMIT;
						allocation = 57;
					} else {
						allocation = ADDR_RSP_ALLOCATION_BASE + limit * 2;
					}
				}
			}
		}
	} else {
		tl_zbExtAddrByShortAddr(address, extended, &mapIndex);
	}
	payload = tl_bufInitalloc(ind, allocation);
	response.pPayload = payload;
	payload[0] = seq;
	payload[1] = status;
	memcpy(payload + 2, extended, 8);
	payload[10] = address;
	payload[11] = address >> 8;
	end = payload + 12;
	if (af_nodeDevTypeGet() == 0 || af_nodeDevTypeGet() == 1) {
		if (!status && requestType == 1) {
			if (childCount) {
				end[1] = startIndex;
				end += 2;
				entry = tl_zbNeighborTabSearchForChildEndDev(0);
				written = 0;
				visited = 0;
				while (entry) {
					visited++;
					if (visited >= startIndex) {
						end[0] = tl_zbshortAddrByIdx(entry->addrmapIdx);
						end[1] = tl_zbshortAddrByIdx(entry->addrmapIdx) >> 8;
						end += 2;
						written++;
					}
					if (written >= limit) break;
					entry = tl_zbNeighborTabSearchForChildEndDev(entry);
				}
				payload[12] = written;
			} else {
                *end++ = childCount;
			}
		}
	}
	response.clusterId = ZDP_IEEE_ADDR_RSP;
	response.payloadLen = end - response.pPayload;
	response.pCb = 0;
	response.pBuf = ind;
	response.dstAddrLong = 0;
	response.dstAddr = ind->src_short_addr;
	zdo_send_req(&response);
	zb_buf_free(response.pBuf);
	return -1;
}

/*
 * Answer an NWK_addr_req (Zigbee spec 2.4.3.1.1) with an NWK_addr_rsp, by
 * the same rules as zdo_ieeeAddrReqDelayCb with the roles of the two
 * addresses exchanged.
 *
 * The ten-byte request (zdo_nwk_addr_req_t, zdp_types.h) is copied out
 * before any lookup or buffer reuse. On a failed map lookup the short
 * address in the response stays 0xffff. As above, an extended successful
 * answer uses this node's own addresses, even when the query matched an
 * end-device neighbour.
 */
s32 zdo_nwkAddrReqDelayCb(void *arg)
{
	aps_data_ind_t *ind = arg;
	u8 seq = ind->asdu[0];
	zdo_nwk_addr_req_t request;
	zdo_req_t response;
	u16 address = 0xffff, mapIndex;
	u8 extended[8];
	tl_zb_normal_neighbor_entry_t *entry;
	u8 status, childCount = 0, limit = 0;
	u8 allocation = ADDR_RSP_ALLOCATION_BASE;
	u8 *payload, *end;
	u8 visited, written;

	memcpy(&request, ind->asdu + 1, sizeof(request));
	memset(&response, 0, sizeof(response));
	entry = nwk_neTblGetByExtAddr(request.ieee_addr_interest);
	if (!memcmp(request.ieee_addr_interest, g_zbInfo.macPib.extAddress, 8)
       || (entry && entry->deviceType == 2)) {
		status = request.req_type <= 1 ? ZDO_SUCCESS : ZDO_INVALID_REQUEST;
	} else {
		status = ZDO_DEVICE_NOT_FOUND;
	}
	if (status && (ind->dst_addr & NWK_BROADCAST_MASK) == NWK_BROADCAST_MASK) {
		zb_buf_free(ind);
		return -1;
	}
	memcpy(extended, request.ieee_addr_interest, 8);
	if (request.req_type == 0) {
		if (!status) tl_zbShortAddrByExtAddr(&address, request.ieee_addr_interest, &mapIndex);
	} else if (request.req_type == 1) {
		if (!status) {
			memcpy(extended, g_zbInfo.macPib.extAddress, 8);
			address = g_zbInfo.macPib.shortAddress;
			if (af_nodeDevTypeGet() == 0 || af_nodeDevTypeGet() == 1) {
				childCount = tl_zbNeighborTableChildEDNumGet();
				if (childCount && childCount > request.start_index) {
					limit = childCount - request.start_index;
					if (limit * 2 > 30) {
						limit = ADDR_RSP_CHILD_LIMIT;
						allocation = 57;
					} else {
						allocation = ADDR_RSP_ALLOCATION_BASE + limit * 2;
					}
				}
			}
		}
	} else {
		tl_zbShortAddrByExtAddr(&address, request.ieee_addr_interest, &mapIndex);
	}
	payload = tl_bufInitalloc(ind, allocation);
	response.pPayload = payload;
	payload[0] = seq;
	payload[1] = status;
	memcpy(payload + 2, extended, 8);
	payload[10] = address;
	payload[11] = address >> 8;
	end = payload + 12;
	if (af_nodeDevTypeGet() == 0 || af_nodeDevTypeGet() == 1) {
		if (!status && request.req_type == 1) {
			if (childCount) {
				end[1] = request.start_index;
				end += 2;
				entry = tl_zbNeighborTabSearchForChildEndDev(0);
				written = 0;
				visited = 0;
				while (entry) {
					visited++;
					if (visited >= request.start_index) {
						end[0] = tl_zbshortAddrByIdx(entry->addrmapIdx);
						end[1] = tl_zbshortAddrByIdx(entry->addrmapIdx) >> 8;
						end += 2;
						written++;
					}
					if (written >= limit) break;
					entry = tl_zbNeighborTabSearchForChildEndDev(entry);
				}
				payload[12] = written;
			} else {
                *end++ = childCount;
			}
		}
	}
	response.clusterId = ZDP_NWK_ADDR_RSP;
	response.payloadLen = end - response.pPayload;
	response.pCb = 0;
	response.pBuf = ind;
	response.dstAddrLong = 0;
	response.dstAddr = ind->src_short_addr;
	zdo_send_req(&response);
	zb_buf_free(response.pBuf);
	return -1;
}
