/*
 * gp_base.c -- the Green Power proxy base.
 *
 * The proxy side of Zigbee Green Power (Green Power specification, Annex A):
 * the Green Power endpoint's callbacks to the dGP stub (GP-DATA.confirm,
 * GP-DATA.indication and GP-SEC.request), commissioning mode and the
 * temporary switch to a GPD's transmit channel, the derivation of the alias
 * short address a GPD is represented by, and the defence of those aliases
 * against devices that announce the same short address. Received GPDFs are
 * forwarded to the sinks as GP Notifications, or tunnelled to the
 * commissioner as GP Commissioning Notifications.
 *
 * The outlet firmware links only the alias derivation and the
 * device-announce check; the endpoint callbacks serve applications that run
 * the Green Power endpoint.
 *
 * The interface is gp_base.h (the SDK's gp.h); the state defined here, the
 * proxy context and the device-announce hook, is declared in gp_storage.h.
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
#include "zb_storage.h"       /* g_invalid_addr */
#include "sdk_drv_hw.h"
#include "sdk_ev_timer.h"
#include "sdk_gp.h"
#include "sdk_string.h"
#include "gp_context.h"
#include "gp_receive.h"
#include "nwk_addr_conflict.h"
#include "zdp_services.h"
#include "gp_base.h"
#include "gp_storage.h"
#include "gp_ep_cfg.h"   /* zclGpAttr_gppMaxProxyTabEntries */
#include "sdk_nwk.h"
#include "sdk_ev_buffer.h"
#include "sdk_aps.h"            /* APS_SHORT_DSTADDR_WITHEP, APS_SHORT_GROUPADDR_NOEP */
#include "sdk_zb_mac.h"         /* TL_ZB_MAC_CHANNEL_START */
#include "sdk_mac_phy.h"        /* rf_getChannel */
#include "sdk_zcl.h"            /* zcl_seqNum */
#include "gp_transmit.h"
#include "gp_dgp_stub.h"
#include "mac.h"                /* tl_zbMacChannelSet */
#include "zb_buffer_model.h"
#include "zb_task_queue.h"      /* tl_zbTaskPost */
#include "zb_info.h"            /* g_zbInfo */
#include "ss_info_base.h"       /* ss_ib */

/*
 * The highest short address a derived alias may take. Above it lie the
 * broadcast and reserved addresses, which no device may answer to.
 */
#define GP_ALIAS_ADDR_MAX           0xfff6

/*
 * What a green-power device gets when nothing usable can be derived. Seven is
 * the spec's choice and it is arbitrary in the same way any low reserved
 * address would be -- what matters is that it is legal and constant.
 */
#define GP_ALIAS_ADDR_DEFAULT       0x0007

/*
 * How far an unusable high address is pulled down: eight, which is exactly the
 * width of the reserved block above GP_ALIAS_ADDR_MAX, so anything in it lands
 * back inside the legal range.
 */
#define GP_ALIAS_ADDR_BACKOFF       8

/* The alias the conflict status is sent on behalf of. */
#define GP_ALIAS_CONFLICT_SRC_ADDR  0xfffd

/*
 * The random delay is a divisor, not a modulus: a sixteen-bit value over 650
 * is nought to a hundred, and five is the floor.
 */
#define GP_ALIAS_CONFLICT_DELAY_DIV 650
#define GP_ALIAS_CONFLICT_DELAY_MIN 5

/*
 * The SDK's gp_handle_e (dGP_stub.h): the handle a GP Response to a channel
 * request goes out with.
 */
#define GP_HANDLE_CHANNEL_CONFIGURATION     0xBF

/* gpSecKeyType_t (dGP_stub.h). */
#define GP_SEC_KEY_TYPE_NO_KEY                          0x00
#define GP_SEC_KEY_TYPE_NWK_KEY                         0x01
#define GP_SEC_KEY_TYPE_GPD_GROUP_KEY                   0x02
#define GP_SEC_KEY_TYPE_NWK_KEY_DERIVED_GPD_GROUP_KEY   0x03
#define GP_SEC_KEY_TYPE_OUT_OF_THE_BOX_GPD_KEY          0x04
#define GP_SEC_KEY_TYPE_RESERVED_5                      0x05
#define GP_SEC_KEY_TYPE_RESERVED_6                      0x06
#define GP_SEC_KEY_TYPE_DERIVED_INDIVIDUAL_GPD_KEY      0x07

/* The two values of a GPDF's securityKey bit (cGP_stub.h). */
#define GP_SEC_SHARED_KEY                   0
#define GP_SEC_INDIVIDUAL_KEY               1

/* A GP-SEC.request's endpoint that matches every endpoint, or none. */
#define GP_ENDPOINT_NONE                    0x00
#define GP_ENDPOINT_ALL                     0xff

/* A groupcast radius of 0xff means "not set": send with the default. */
#define GP_GROUPCAST_RADIUS_UNSET           0xff

/*
 * A.3.6.3.1, the tunneling delay of a commissioning notification, in ms:
 * Dmin_b or Dmin_u by whether the GPD listens after sending, plus Dlqi by the
 * link quality unless this proxy is the first to forward; with no route the
 * fixed Dmax applies.
 */
#define GPP_DMIN_U                          5
#define GPP_DMIN_B                          32
#define GPP_DLQI_GOOD                       32
#define GPP_DLQI_POOR                       96
#define GPP_DMAX                            100

/* A.3.6.3.1: the RSSI range reported in gppGpdLink, and its encoding. */
#define GPP_GPD_LINK_RSSI_MIN               (-109)
#define GPP_GPD_LINK_RSSI_MAX               8
#define GPP_GPD_LINK_RSSI_OFFSET            110
#define GPP_GPD_LINK_LQI_GOOD               2
#define GPP_GPD_LINK_LQI_POOR               0

/* A.3.5.2.5: the alias sequence numbers of derived-alias groupcasts. */
#define GP_COMM_GROUP_ALIAS_SEQ_OFFSET      9
#define GP_COMM_NOTI_ALIAS_SEQ_OFFSET       12

/*
 * The proxy context: no alias conflict and no commissioner (the unknown
 * short address), the default commissioning window, and a two-second
 * duplicate filter. The device-announce hook starts as
 * gpDeviceAnnounceCkeckCb.
 */
gp_ctx_t g_gpCtx __attribute__((aligned(4))) = {
	.gpAliasConflictAddr = 0xfffe,
	.gpCommissionerAddr = 0xfffe,
	.gpCommissioningWindow = 180,
	.gpDuplicateTimeout = 2
};
u8 (*g_gpDeviceAnnounceCheckCb)(u16 nwkAddr, u8 *pExtAddr) = gpDeviceAnnounceCkeckCb;

/*
 * The alias conflict timer has expired (armed by gpDeviceAnnounceCkeckCb):
 * resolve the conflict. A conflicting alias is resolved by announcing it with
 * the invalid IEEE address and no capabilities. That reads oddly until you
 * see what it is for: a device announcement carrying an unusable address tells
 * the network the short address is spoken for without claiming a real device
 * owns it, which is what makes the conflict stop.
 *
 * Then the alias goes back to 0xfffe -- the unknown short address -- and the
 * pending timer handle clears, so nothing is left pointing at a conflict that
 * has been dealt with. Returning -1 cancels the timer: the resolution happens
 * once.
 */
s32 gpAliasConflictTimeoutCb(void *arg)
{
	u8 extAddr[8];

	memcpy(extAddr, g_invalid_addr, 8);

	zdo_devAnnce(g_gpCtx.gpAliasConflictAddr, extAddr, 0);

	g_gpCtx.gpAliasConflictAddr = NWK_ADDR_UNKNOWN;
	g_gpCtx.aliasConflictTimeoutEvt = 0;

	return -1;
}

/*
 * Derive the short address a green-power device will be impersonated by.
 *
 * A green-power device has no short address of its own -- it never joins -- so
 * the proxy that forwards its frames has to invent one, and every proxy has to
 * invent the *same* one or the network would see the device move. That is why
 * this is a pure function of the device's id and nothing else: no allocation,
 * no table, no state.
 *
 * The id is taken sixteen bits at a time. The low half is used if it is a legal
 * unicast address. Failing that the two halves are exclusive-ored, which mixes
 * in the part that was being ignored rather than picking a nearby number --
 * two devices differing only in their high half would otherwise collide.
 * Failing that too, the low half is nudged into range: zero becomes the
 * default, and anything above the maximum comes down by the width of the
 * reserved block.
 *
 * An application id this function does not know gets the default. There is no
 * id to derive from, and returning something legal keeps the caller simple.
 * It gets there by taking both halves as zero, which fails the first two tests
 * and lands on the zero-becomes-default rule.
 */
u16 gpAliasSrcAddrDerived(u8 appId, gpdId_t gpdId)
{
	u16 low;
	u16 high;
	u16 alias;

	if (appId == GP_APP_ID_SRC_ID) {
		low  = (u16)gpdId.srcId;
		high = (u16)(gpdId.srcId >> 16);
	} else if (appId == GP_APP_ID_GPD) {
		low  = (gpdId.gpdIeeeAddr[1] << 8) + gpdId.gpdIeeeAddr[0];
		high = (gpdId.gpdIeeeAddr[3] << 8) + gpdId.gpdIeeeAddr[2];
	} else {
		/* Nothing to derive from: zero ends at the default below. */
		low  = 0;
		high = 0;
	}

	if (low != 0 && low <= GP_ALIAS_ADDR_MAX) {
		return low;
	}

	alias = low ^ high;

	if (alias != 0 && alias <= GP_ALIAS_ADDR_MAX) {
		return alias;
	}

	if (low == 0) {
		return GP_ALIAS_ADDR_DEFAULT;
	}

	return low - GP_ALIAS_ADDR_BACKOFF;
}

/*
 * A device announce arrived: does it collide with anything green power owns?
 *
 * Two quite different jobs in one walk of the proxy table, and the return
 * value is the same for both -- nonzero means "handled, stop looking".
 *
 * Following a sink that moved. Every proxy entry can list lightweight
 * sinks by IEEE address and short address. A device announcing an IEEE address
 * that matches one of those is that sink with a new short address, so the
 * stored short address is updated in place. That is not a conflict at all; it
 * is the proxy table keeping up, and it happens before any conflict test.
 *
 * Defending an alias. A green power device does not join, so it has no
 * short address of its own -- the proxy invents one, either derived from the
 * GPD id or assigned outright. If a real device announces that same short
 * address, two things now answer to it. The proxy pushes back: it sends a
 * network address conflict status, remembers the alias in g_gpCtx, and starts
 * a timer to resolve it. gpAliasConflictTimeoutCb at the top of this file is
 * what that timer runs.
 *
 * The timer delay is randomised -- a 32-bit random number narrowed to sixteen
 * bits, divided by 650 and offset by five, so five to about a hundred. Two
 * proxies hearing the same announce must not answer together, and the divisor
 * is what spreads them.
 *
 * The first test in the function is the other end of that exchange. An
 * announce carrying `g_invalid_addr` for the alias this device is already
 * resolving is the resolution itself arriving -- from this proxy or another --
 * so the pending timer is cancelled and nothing further is done. Without it a
 * proxy would answer its own announcement and restart the conflict it had just
 * settled.
 *
 * The table is only walked at all when something is in it. Both guards matter:
 * gp_getProxyTabEntryTotalNum is the count of entries in use and
 * zclGpAttr_gppMaxProxyTabEntries is how many there could be, and the walk
 * needs the second while the first says whether to bother.
 */
u8 gpDeviceAnnounceCkeckCb(u16 nwkAddr, u8 *pExtAddr)
{
	gpProxyTabEntry_t *pEntry;
	u8 i;
	u8 j;

	/*
	 * The invalid IEEE address is how a resolved conflict announces itself.
	 * If it is for the alias this device is waiting on, the wait is over.
	 */
	if (memcmp(pExtAddr, g_invalid_addr, 8) == 0) {
		if (g_gpCtx.aliasConflictTimeoutEvt && g_gpCtx.gpAliasConflictAddr == nwkAddr) {
			ev_timer_taskCancel((void **)&g_gpCtx.aliasConflictTimeoutEvt);
		}

		return 1;
	}

	if (!gp_getProxyTabEntryTotalNum()) {
		return 0;
	}

	if (!zclGpAttr_gppMaxProxyTabEntries) {
		return 0;
	}

	for (i = 0; i < zclGpAttr_gppMaxProxyTabEntries; i++) {
		pEntry = &g_gpProxyTab.gpProxyTab[i];

		u8 used = pEntry->used;

		if (!used) {
			continue;
		}

		/* A sink that moved: take its new short address and carry on. */
		for (j = 0; j < pEntry->lwSinkCnt; j++) {
			if (memcmp(pEntry->lightweightSinkAddrList[j].sinkIeeeAddr,
			           pExtAddr, 8) == 0) {
				pEntry->lightweightSinkAddrList[j].sinkNwkAddr = nwkAddr;
			}
		}

		/* A real device on the derived or the assigned alias: defend it. */
		if (gpAliasSrcAddrDerived(pEntry->options.bits.appId,
		                          g_gpProxyTab.gpProxyTab[i].gpdId) == nwkAddr
		    || pEntry->gpdAssignedAlias == nwkAddr) {
			tl_zbNwkAddrConflictStatusSend(GP_ALIAS_CONFLICT_SRC_ADDR,
			                               nwkAddr, 1);

			g_gpCtx.gpAliasConflictAddr = nwkAddr;

			g_gpCtx.aliasConflictTimeoutEvt = ev_timer_taskPost(
			        gpAliasConflictTimeoutCb, 0,
			        (u16)((u16)drv_u32Rand() / GP_ALIAS_CONFLICT_DELAY_DIV
			              + GP_ALIAS_CONFLICT_DELAY_MIN));

			return 1;
		}
	}

	return 0;
}

/* The endpoint's callbacks, registered with the stub by gpStubInit. */
gp_epCb_t gpEpCbs = {
	gpDataCnfPrc,
	gpDataIndPrc,
	gpSecReqPrc,
};

/* Initialise the dGP stub with this endpoint's callbacks (gp.h). */
void gpStubInit(void)
{
	gpStubCbInit(&gpEpCbs);
}

/* Return to the operational channel, cancelling the transmit-channel timer. */
void gpTransmitChannelTimeoutStop(void)
{
	tl_zbMacChannelSet(g_gpCtx.gpOperationalChannel);

	if (g_gpCtx.transmitChannelTimeoutEvt) {
		ev_timer_taskCancel(&g_gpCtx.transmitChannelTimeoutEvt);
	}
}

/*
 * GP-DATA.confirm: once the GP Response to a channel request has gone, the
 * proxy may leave the transmit channel.
 */
void gpDataCnfPrc(gp_data_cnf_t gpDataCnf)
{
	if (gpDataCnf.status == GP_DATA_CNF_STATUS_GPDF_SENDING_FINALIZED &&
	    gpDataCnf.gpepHandle == GP_HANDLE_CHANNEL_CONFIGURATION) {
		gpTransmitChannelTimeoutStop();
	}
}

/*
 * The duplicate-filter window of a received GPDF has passed: free its slot in
 * the security-request table (if it is still in use) and stop the timer.
 */
static s32 gpDuplicateTimeoutCb(void *arg)
{
	gp_data_ind_entry_t *pEntry = (gp_data_ind_entry_t *)arg;

	if (pEntry && pEntry->used) {
		gpDataIndSecReqEntryClear(pEntry);
	}

	return -1;
}

/*
 * Leave commissioning mode (gp.h): forget the commissioner and the mode
 * options, restore the default commissioning window, and drop anything queued
 * for a GPD.
 */
void gpExitCommissioningMode(void)
{
	g_gpCtx.gpCommissioningModeOpt.opts = 0;
	g_gpCtx.gpInCommMode = 0;
	g_gpCtx.gpCommissionerAddr = NWK_ADDR_UNKNOWN;
	g_gpCtx.gpCommissioningWindow = GPP_COMMISSIONING_WINDOW_DEFAULT;

	gpTxQueueFree();
}

/*
 * Hand a copy of a GP-DATA.request, payload included, to the stub (gp.h).
 * The request and its payload are copied into one ZigBee buffer and posted
 * to gpDataReq; with no buffer free the request is dropped.
 */
void gpTranimitGPDF(gp_data_req_t *pGpDataReq)
{
	gp_data_req_t *zbuf = (gp_data_req_t *)zb_buf_allocate();

	if (zbuf) {
		memcpy(zbuf, pGpDataReq, sizeof(gp_data_req_t));

		zbuf->gpdAsdu = 0;
		if (zbuf->gpdAsduLen) {
			zbuf->gpdAsdu = tl_bufInitalloc((zb_buf_t *)zbuf, zbuf->gpdAsduLen);
			memcpy(zbuf->gpdAsdu, pGpDataReq->gpdAsdu, zbuf->gpdAsduLen);
		}

		tl_zbTaskPost(gpDataReq, zbuf);
	}
}

/*
 * The time on the transmit channel is up: return to the operational channel
 * and withdraw the GP Response still queued for the GPD (an empty request
 * through the transmit queue). Stops the timer.
 */
s32 gpTransmitChannelTimeoutCb(void *arg)
{
	gp_data_req_t gpDataReq;

	tl_zbMacChannelSet(g_gpCtx.gpOperationalChannel);

	memset(&gpDataReq, 0, sizeof(gpDataReq));
	gpDataReq.txOptions.useGpTxQueue = 1;
	gpTranimitGPDF(&gpDataReq);

	g_gpCtx.transmitChannelTimeoutEvt = 0;

	return -1;
}

/*
 * Remember the operational channel a GP Response announces and, if the GPD
 * transmits elsewhere, go to that channel for GP_TRANSMIT_CHANNEL_TIMEOUT
 * seconds (gp.h; A.3.9.1 step 8). Nothing changes while a previous switch is
 * still running.
 */
void gpSwitchToTransmitChannel(gpd_channelConfigurationCmd_payload_t channel, u8 tempMasterTxChannel)
{
	if (g_gpCtx.gpOperationalChannel != channel.bits.operationChannel + TL_ZB_MAC_CHANNEL_START) {
		g_gpCtx.gpOperationalChannel = channel.bits.operationChannel + TL_ZB_MAC_CHANNEL_START;
	}

	if (!g_gpCtx.transmitChannelTimeoutEvt) {
		if (tempMasterTxChannel + TL_ZB_MAC_CHANNEL_START != rf_getChannel()) {
			tl_zbMacChannelSet(tempMasterTxChannel + TL_ZB_MAC_CHANNEL_START);

			g_gpCtx.transmitChannelTimeoutEvt = ev_timer_taskPost(gpTransmitChannelTimeoutCb, 0,
			                                                       GP_TRANSMIT_CHANNEL_TIMEOUT * 1000);
		}
	}
}

/*
 * The delay, in ms, before a proxy tunnels a commissioning notification
 * (A.3.6.3.1): Dmin_b when the GPD listens after sending, Dmin_u otherwise;
 * plus Dmax when there is no route, else plus Dlqi unless this proxy is the
 * first to forward.
 */
u8 gppTunnelingDelayGet(u8 rxAfterTx, u8 lqi, u8 firstToForward, u8 noRoute)
{
	u8 dMin = rxAfterTx ? GPP_DMIN_B : GPP_DMIN_U;
	u8 dLqi = lqi ? GPP_DLQI_GOOD : GPP_DLQI_POOR;

	if (noRoute) {
		return dMin + GPP_DMAX;
	}

	if (firstToForward) {
		return dMin;
	}

	return dMin + dLqi;
}

/*
 * The tunneling delay is over: send the commissioning notification held in
 * the event buffer, free the buffer, and stop the timer.
 */
static s32 gpCommissioningNotificationCmdSend(void *arg)
{
	gp_noti_t *pGpNoti = (gp_noti_t *)arg;

	zcl_gp_commissioningNotificationCmd(GREEN_POWER_ENDPOINT, &pGpNoti->dstEpInfo, TRUE, zcl_seqNum++,
	                                    &pGpNoti->gpCommissioningNotificationCmd);

	ev_buf_free(arg);

	return -1;
}

/*
 * Does a GP-SEC.request's security fit what the active proxy entry says the
 * GPD uses (A.3.7.3.1)? The level must match, the frame counter must have
 * moved on, and the key type the frame names must be the kind the entry's
 * key is; an entry without security accepts only unsecured frames.
 */
static inline bool gpSecReqEntryMatch(gpProxyTabEntry_t *pEntry, gp_sec_req_t *pGpSecReq)
{
	u8 keyType;

	if (pEntry->options.bits.secUse) {
		if (pEntry->secOptions.bits.secLevel != pGpSecReq->gpdfSecurityLevel) {
			return FALSE;
		}

		if (pGpSecReq->gpdSecFrameCnt <= pEntry->gpdSecFrameCnt) {
			return FALSE;
		}

		keyType = pEntry->secOptions.bits.secKeyType;

		if (keyType <= GP_SEC_KEY_TYPE_NWK_KEY_DERIVED_GPD_GROUP_KEY && pGpSecReq->gpdfKeyType == GP_SEC_INDIVIDUAL_KEY) {
			return FALSE;
		}

		if (pGpSecReq->gpdfKeyType == GP_SEC_SHARED_KEY &&
		    (keyType == GP_SEC_KEY_TYPE_DERIVED_INDIVIDUAL_GPD_KEY || keyType == GP_SEC_KEY_TYPE_OUT_OF_THE_BOX_GPD_KEY)) {
			return FALSE;
		}

		/* 0b101 and 0b110 are reserved. */
		if (keyType == GP_SEC_KEY_TYPE_RESERVED_5 || keyType == GP_SEC_KEY_TYPE_RESERVED_6) {
			return FALSE;
		}

		return TRUE;
	}

	return (pGpSecReq->gpdfSecurityLevel == GP_SEC_LEVEL_NO_SECURITY);
}

/*
 * GP-SEC.request from the stub (A.3.7.3.1): turn the request, in place, into
 * the GP-SEC.response -- drop a duplicate, find the key the proxy entry (or,
 * with none, the shared key attribute) says to check the frame with, or pass
 * the frame up unprocessed -- and post it back to the stub.
 *
 * A frame is a duplicate when another slot of the security-request table
 * holds the same frame: for an unsecured frame the same MAC sequence number,
 * application id and GPD id; for a secured one the same security frame
 * counter. Without an active proxy entry, a frame is checked with the shared
 * key attribute (outside commissioning mode only if there is no entry at
 * all); with one, gpSecReqEntryMatch must accept it and the key comes from
 * the entry, falling back to the shared key and, for the network key type,
 * to the active network key.
 */
void gpSecReqPrc(void *arg)
{
	gp_sec_req_t gpSecReq;
	gp_sec_rsp_t *pGpSecRsp = (gp_sec_rsp_t *)arg;
	gp_data_ind_entry_t *pEntry;
	gp_data_ind_t *pGpDataInd;
	gpProxyTabEntry_t *pProxyEntry;
	u8 status;
	u8 i;

	gpSecReq = *(gp_sec_req_t *)arg;

	memset(arg, 0, sizeof(gp_sec_rsp_t));
	pGpSecRsp->appId = gpSecReq.appId;
	pGpSecRsp->dgpStubHandle = gpSecReq.dgpStubHandle;
	pGpSecRsp->endpoint = gpSecReq.endpoint;
	memcpy(&pGpSecRsp->gpdId, &gpSecReq.gpdId, sizeof(gpdId_t));
	pGpSecRsp->gpdfSecurityLevel = gpSecReq.gpdfSecurityLevel;
	pGpSecRsp->gpdSecFrameCnt = gpSecReq.gpdSecFrameCnt;

	/* The same frame already waiting under another handle is a duplicate. */
	pEntry = gpDataIndGet(gpSecReq.dgpStubHandle);
	pGpDataInd = pEntry->buf;

	for (i = 0; i < GP_SEC_REQ_TBL_SIZE; i++) {
		if (gpSecReq.gpdfSecurityLevel == GP_SEC_LEVEL_NO_SECURITY) {
			if (pGpDataInd->seqNum == g_gpDataIndSecReqTab[i].buf->seqNum &&
			    pEntry->dGpStubHandle != g_gpDataIndSecReqTab[i].dGpStubHandle &&
			    pGpDataInd->appId == g_gpDataIndSecReqTab[i].buf->appId) {
				if (g_gpDataIndSecReqTab[i].buf->appId == GP_APP_ID_SRC_ID) {
					if (!memcmp(&pGpDataInd->srcId, &g_gpDataIndSecReqTab[i].buf->srcId, SRC_ID_LEN)) {
						break;
					}
				} else if (g_gpDataIndSecReqTab[i].buf->appId == GP_APP_ID_GPD) {
					if (!memcmp(pGpDataInd->srcAddr, g_gpDataIndSecReqTab[i].buf->srcAddr, EXT_ADDR_LEN)) {
						break;
					}
				}
			}
		} else {
			if (pGpDataInd->gpdSecFrameCnt == g_gpDataIndSecReqTab[i].buf->gpdSecFrameCnt &&
			    pEntry->dGpStubHandle != g_gpDataIndSecReqTab[i].dGpStubHandle) {
				break;
			}
		}
	}

	if (i < GP_SEC_REQ_TBL_SIZE) {
		pGpSecRsp->status = GP_SEC_RSP_STATUS_DROP_FRAME;
		tl_zbTaskPost(gpSecRsp, arg);
		return;
	}

	pProxyEntry = gp_getProxyTabByGpdId(gpSecReq.appId, gpSecReq.gpdId);

	if (!pProxyEntry || !pProxyEntry->options.bits.entryActive) {
		if (!pProxyEntry || g_gpCtx.gpInCommMode) {
			/*
			 * No usable entry: an individual key is unknown, a shared one is
			 * the attribute.
			 */
			if (gpSecReq.gpdfKeyType != GP_SEC_SHARED_KEY) {
				pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_OUT_OF_THE_BOX_GPD_KEY;
				status = GP_SEC_RSP_STATUS_PASS_UNPROCESSED;
			} else if (gpSecReq.gpdfSecurityLevel == GP_SEC_LEVEL_NO_SECURITY) {
				memcpy(pGpSecRsp->gpdKey, zclGpAttr_gpSharedSecKey, SEC_KEY_LEN);
				pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_NO_KEY;
				status = GP_SEC_RSP_STATUS_MATCH;
			} else if (!memcmp(zclGpAttr_gpSharedSecKey, g_null_securityKey, SEC_KEY_LEN)) {
				status = GP_SEC_RSP_STATUS_PASS_UNPROCESSED;
			} else {
				memcpy(pGpSecRsp->gpdKey, zclGpAttr_gpSharedSecKey, SEC_KEY_LEN);
				pGpSecRsp->gpdfKeyType = zclGpAttr_gpSharedSecKeyType;
				status = GP_SEC_RSP_STATUS_MATCH;
			}
		} else {
			status = GP_SEC_RSP_STATUS_DROP_FRAME;
		}
	} else {
		if (!gpSecReqEntryMatch(pProxyEntry, &gpSecReq)) {
			if (!g_gpCtx.gpInCommMode) {
				status = GP_SEC_RSP_STATUS_DROP_FRAME;
			} else {
				status = gpSecReq.gpdfSecurityLevel ? GP_SEC_RSP_STATUS_PASS_UNPROCESSED : GP_SEC_RSP_STATUS_MATCH;
			}
		} else {
			status = GP_SEC_RSP_STATUS_MATCH;

			/*
			 * An IEEE-addressed GPD on another endpoint is answered, not
			 * passed up.
			 */
			if (gpSecReq.appId == GP_APP_ID_GPD &&
			    pProxyEntry->endpoint != gpSecReq.endpoint &&
			    gpSecReq.endpoint != GP_ENDPOINT_NONE && gpSecReq.endpoint != GP_ENDPOINT_ALL) {
				status = GP_SEC_RSP_STATUS_TX_THEN_DROP;
			}

			if (gpSecReq.gpdfSecurityLevel != GP_SEC_LEVEL_NO_SECURITY) {
				if (gpSecReq.gpdfKeyType != GP_SEC_SHARED_KEY) {
					if (pProxyEntry->secOptions.bits.secKeyType == GP_SEC_KEY_TYPE_OUT_OF_THE_BOX_GPD_KEY) {
						if (memcmp(pProxyEntry->gpdKey, g_null_securityKey, SEC_KEY_LEN)) {
							memcpy(pGpSecRsp->gpdKey, pProxyEntry->gpdKey, SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_OUT_OF_THE_BOX_GPD_KEY;
						} else {
							status = GP_SEC_RSP_STATUS_DROP_FRAME;
						}
					} else if (pProxyEntry->secOptions.bits.secKeyType == GP_SEC_KEY_TYPE_DERIVED_INDIVIDUAL_GPD_KEY) {
						if (memcmp(pProxyEntry->gpdKey, g_null_securityKey, SEC_KEY_LEN)) {
							memcpy(pGpSecRsp->gpdKey, pProxyEntry->gpdKey, SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_DERIVED_INDIVIDUAL_GPD_KEY;
						} else {
							status = GP_SEC_RSP_STATUS_DROP_FRAME;
						}
					} else {
						status = GP_SEC_RSP_STATUS_DROP_FRAME;
					}
				} else {
					if (pProxyEntry->secOptions.bits.secKeyType == GP_SEC_KEY_TYPE_NWK_KEY) {
						if (memcmp(pProxyEntry->gpdKey, g_null_securityKey, SEC_KEY_LEN)) {
							memcpy(pGpSecRsp->gpdKey, pProxyEntry->gpdKey, SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_NWK_KEY;
						} else if (zclGpAttr_gpSharedSecKeyType == GP_SEC_KEY_TYPE_NWK_KEY) {
							memcpy(pGpSecRsp->gpdKey, zclGpAttr_gpSharedSecKey, SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_NWK_KEY;
						} else if (memcmp(ss_ib.nwkSecurMaterialSet[ss_ib.activeSecureMaterialIndex].key,
						                  g_null_securityKey, SEC_KEY_LEN)) {
							memcpy(pGpSecRsp->gpdKey, ss_ib.nwkSecurMaterialSet[ss_ib.activeSecureMaterialIndex].key,
							       SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_NWK_KEY;
						} else {
							status = GP_SEC_RSP_STATUS_DROP_FRAME;
						}
					} else if (pProxyEntry->secOptions.bits.secKeyType == GP_SEC_KEY_TYPE_GPD_GROUP_KEY) {
						if (memcmp(pProxyEntry->gpdKey, g_null_securityKey, SEC_KEY_LEN)) {
							memcpy(pGpSecRsp->gpdKey, pProxyEntry->gpdKey, SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_GPD_GROUP_KEY;
						} else if (zclGpAttr_gpSharedSecKeyType == GP_SEC_KEY_TYPE_GPD_GROUP_KEY) {
							memcpy(pGpSecRsp->gpdKey, zclGpAttr_gpSharedSecKey, SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_GPD_GROUP_KEY;
						} else {
							status = GP_SEC_RSP_STATUS_DROP_FRAME;
						}
					} else if (pProxyEntry->secOptions.bits.secKeyType == GP_SEC_KEY_TYPE_NWK_KEY_DERIVED_GPD_GROUP_KEY) {
						if (memcmp(pProxyEntry->gpdKey, g_null_securityKey, SEC_KEY_LEN)) {
							memcpy(pGpSecRsp->gpdKey, pProxyEntry->gpdKey, SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_NWK_KEY_DERIVED_GPD_GROUP_KEY;
						} else if (zclGpAttr_gpSharedSecKeyType == GP_SEC_KEY_TYPE_NWK_KEY_DERIVED_GPD_GROUP_KEY) {
							memcpy(pGpSecRsp->gpdKey, zclGpAttr_gpSharedSecKey, SEC_KEY_LEN);
							pGpSecRsp->gpdfKeyType = GP_SEC_KEY_TYPE_NWK_KEY_DERIVED_GPD_GROUP_KEY;
						} else {
							status = GP_SEC_RSP_STATUS_DROP_FRAME;
						}
					} else {
						status = GP_SEC_RSP_STATUS_DROP_FRAME;
					}
				}
			}
		}
	}

	pGpSecRsp->status = status;
	tl_zbTaskPost(gpSecRsp, arg);
}

/*
 * A.3.6.3.1: the GPP-GPD link byte -- the RSSI clamped to its reported range
 * and halved, and a two-level link quality.
 */
static inline u8 gpGppGpdLinkRssiGet(s8 rssi)
{
	if (rssi < GPP_GPD_LINK_RSSI_MIN) {
		rssi = GPP_GPD_LINK_RSSI_MIN;
	}
	if (rssi > GPP_GPD_LINK_RSSI_MAX) {
		rssi = GPP_GPD_LINK_RSSI_MAX;
	}

	return (s8)(rssi + GPP_GPD_LINK_RSSI_OFFSET) / 2;
}

/*
 * GP-DATA.indication from the stub (A.3.5.2.1). Every frame starts its
 * duplicate-filter timer, and nothing is forwarded while the proxy is away on
 * a GPD's transmit channel. In operational mode a frame from a GPD this proxy
 * has an active entry for is forwarded to that entry's sinks as GP
 * Notifications -- unicast to each lightweight sink, groupcast to the derived
 * group and to each commissioned group. In commissioning mode the frame is
 * tunnelled to the commissioner as a GP Commissioning Notification after the
 * tunneling delay, unicast to the commissioner or broadcast to the
 * rx-on-when-idle devices as the commissioning mode options say.
 */
void gpDataIndPrc(void *arg)
{
	gp_data_ind_entry_t *pEntry = (gp_data_ind_entry_t *)arg;
	gp_data_ind_t *pGpDataInd = pEntry->buf;
	gpProxyTabEntry_t *pProxyEntry;
	zcl_gp_notificationCmd_t gpNotiCmd;
	epInfo_t dstEpInfo;
	gp_noti_t *pGpNoti;
	zcl_gp_commissioningNotificationCmd_t *pCmd;
	gpdId_t gpdId;
	u8 lqi;
	u8 i;

	pEntry->timeout = g_gpCtx.gpDuplicateTimeout;
	ev_timer_taskPost(gpDuplicateTimeoutCb, arg, pEntry->timeout * 1000);

	/* Away on a GPD's transmit channel: nothing is forwarded. */
	if (g_gpCtx.transmitChannelTimeoutEvt) {
		return;
	}

	if (!g_gpCtx.gpInCommMode) {
		/* Operational mode. */
		if (!pGpDataInd) {
			return;
		}

		if (pGpDataInd->status == GP_DATA_IND_STATUS_AUTH_FAILURE) {
			return;
		}

		if (pGpDataInd->appId == GP_APP_ID_SRC_ID) {
			if (!pGpDataInd->srcId) {
				return;
			}
		} else if (pGpDataInd->appId == GP_APP_ID_GPD) {
			if (!memcmp(pGpDataInd->srcAddr, g_zero_addr, EXT_ADDR_LEN)) {
				return;
			}
		}

		/* Commissioning success and channel requests are commissioning-only. */
		if (pGpDataInd->gpdCmdId == GP_SUCCESS_COMMAND_ID || pGpDataInd->gpdCmdId == GP_CHANNEL_REQ_COMMAND_ID) {
			return;
		}

		memset(&gpNotiCmd, 0, sizeof(gpNotiCmd));
		memset(&gpdId, 0, sizeof(gpdId));

		switch (pGpDataInd->appId) {
		case GP_APP_ID_SRC_ID:
			gpdId.srcId = pGpDataInd->srcId;
			break;
		case GP_APP_ID_GPD:
			memcpy(gpdId.gpdIeeeAddr, pGpDataInd->srcAddr, EXT_ADDR_LEN);
			break;
		default:
			break;
		}

		pProxyEntry = gp_getProxyTabByGpdId(pGpDataInd->appId, gpdId);
		if (!pProxyEntry) {
			return;
		}

		if (!pProxyEntry->options.bits.inRange) {
			pProxyEntry->options.bits.inRange = 1;
		}

		if (pGpDataInd->status == GP_DATA_IND_STATUS_AUTH_FAILURE ||
		    pGpDataInd->status == GP_DATA_IND_STATUS_UNPROCESSED) {
			return;
		}

		/* An unsecured GPD's sequence number stands in for its frame counter. */
		if (pGpDataInd->gpdfSecurityLevel) {
			pProxyEntry->gpdSecFrameCnt = pGpDataInd->gpdSecFrameCnt;
		} else {
			pProxyEntry->gpdSecFrameCnt = pGpDataInd->seqNum;
		}

		if (pGpDataInd->appId == GP_APP_ID_SRC_ID) {
			gpNotiCmd.options.bits.appId = GP_APP_ID_SRC_ID;
			gpNotiCmd.gpdId.srcId = pGpDataInd->srcId;
		} else if (pGpDataInd->appId == GP_APP_ID_GPD) {
			gpNotiCmd.options.bits.appId = GP_APP_ID_GPD;
			memcpy(gpNotiCmd.gpdId.gpdIeeeAddr, pGpDataInd->srcAddr, EXT_ADDR_LEN);
			gpNotiCmd.endpoint = pGpDataInd->endpoint;
		}

		gpNotiCmd.options.bits.alsoUnicast = pProxyEntry->options.bits.lightWeightUnicastGPS;
		gpNotiCmd.options.bits.alsoDerivedGroup = pProxyEntry->options.bits.derivedGroupGPS;
		gpNotiCmd.options.bits.alsoCommGroup = pProxyEntry->options.bits.commGroupGPS;
		gpNotiCmd.options.bits.secLevel = pProxyEntry->secOptions.bits.secLevel;
		gpNotiCmd.options.bits.secKeyType = pProxyEntry->secOptions.bits.secKeyType;
		gpNotiCmd.options.bits.rxAfterTx = (pGpDataInd->frameType == GP_NWK_FRAME_TYPE_DATA) ?
		                                   pGpDataInd->rxAfterTx : 0;
		gpNotiCmd.options.bits.gpTxQueueFull = 1;
		gpNotiCmd.options.bits.bidirectionalCap = 0;
		gpNotiCmd.options.bits.proxyInfoPresent = 1;
		gpNotiCmd.gpdSecFrameCnt = pGpDataInd->gpdSecFrameCnt;
		gpNotiCmd.gpdCmdID = pGpDataInd->gpdCmdId;
		gpNotiCmd.payloadLen = pGpDataInd->gpdAsduLen;
		if (gpNotiCmd.payloadLen) {
			gpNotiCmd.pGpdCmdPayload = pGpDataInd->gpdAsdu;
		}
		gpNotiCmd.gppShortAddr = g_zbInfo.nwkNib.nwkAddr;
		gpNotiCmd.gppGpdLink.bits.rssi = gpGppGpdLinkRssiGet(pGpDataInd->rssi);
		gpNotiCmd.gppGpdLink.bits.lqi = pGpDataInd->lqi ? GPP_GPD_LINK_LQI_GOOD : GPP_GPD_LINK_LQI_POOR;

		gpProxyTabUpdate();

		/* A (de)commissioning frame gets nothing back from a sink. */
		if (gpNotiCmd.gpdCmdID == GP_COMMISSIONING_COMMAND_ID || gpNotiCmd.gpdCmdID == GP_DECOMMISSIONING_COMMAND_ID) {
			gpNotiCmd.options.bits.rxAfterTx = 0;
		}

		memset(&dstEpInfo, 0, sizeof(dstEpInfo));

		pProxyEntry = gp_getProxyTabByGpdId(gpNotiCmd.options.bits.appId, gpNotiCmd.gpdId);
		if (!pProxyEntry) {
			return;
		}

		dstEpInfo.dstEp = GREEN_POWER_ENDPOINT;
		dstEpInfo.profileId = GP_PROFILE_ID;
		dstEpInfo.radius = (pProxyEntry->groupcastRadius == GP_GROUPCAST_RADIUS_UNSET) ?
		                   0 : pProxyEntry->groupcastRadius;

		if (pProxyEntry->options.bits.lightWeightUnicastGPS) {
			dstEpInfo.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;
			dstEpInfo.useAlias = FALSE;

			for (i = 0; i < pProxyEntry->lwSinkCnt; i++) {
				dstEpInfo.dstAddr.shortAddr = pProxyEntry->lightweightSinkAddrList[i].sinkNwkAddr;
				zcl_gp_notificationCmd(GREEN_POWER_ENDPOINT, &dstEpInfo, TRUE, zcl_seqNum++, &gpNotiCmd);
			}
		}

		if (pProxyEntry->options.bits.derivedGroupGPS) {
			dstEpInfo.dstAddrMode = APS_SHORT_GROUPADDR_NOEP;
			dstEpInfo.dstAddr.shortAddr = gpAliasSrcAddrDerived(pProxyEntry->options.bits.appId, pProxyEntry->gpdId);
			dstEpInfo.useAlias = TRUE;
			if (pProxyEntry->options.bits.assignedAlias) {
				dstEpInfo.aliasSrcAddr = pProxyEntry->gpdAssignedAlias;
			} else {
				dstEpInfo.aliasSrcAddr = gpAliasSrcAddrDerived(pProxyEntry->options.bits.appId, pProxyEntry->gpdId);
			}
			dstEpInfo.aliasSeqNum = pGpDataInd->seqNum;
			zcl_gp_notificationCmd(GREEN_POWER_ENDPOINT, &dstEpInfo, TRUE, zcl_seqNum++, &gpNotiCmd);
		}

		if (pProxyEntry->options.bits.commGroupGPS) {
			dstEpInfo.dstAddrMode = APS_SHORT_GROUPADDR_NOEP;
			dstEpInfo.useAlias = TRUE;
			dstEpInfo.aliasSeqNum = (pGpDataInd->seqNum - GP_COMM_GROUP_ALIAS_SEQ_OFFSET) % 256;

			for (i = 0; i < pProxyEntry->sinkGroupCnt; i++) {
				dstEpInfo.dstAddr.shortAddr = pProxyEntry->sinkGroupList[i].groupId;
				dstEpInfo.aliasSrcAddr = pProxyEntry->sinkGroupList[i].alias;
				zcl_gp_notificationCmd(GREEN_POWER_ENDPOINT, &dstEpInfo, TRUE, zcl_seqNum++, &gpNotiCmd);
			}
		}

		return;
	}

	/* Commissioning mode. */
	if (!pGpDataInd) {
		return;
	}

	if (pGpDataInd->gpdCmdId == GP_CHANNEL_REQ_COMMAND_ID) {
		/*
		 * A channel request comes as a maintenance frame, and the application
		 * may refuse it.
		 */
		if (pGpDataInd->frameType == GP_NWK_FRAME_TYPE_DATA) {
			return;
		}

		if (gpAppCb && gpAppCb->gpChangleChannelReqCb && !gpAppCb->gpChangleChannelReqCb()) {
			return;
		}
	} else if (pGpDataInd->gpdCmdId == GP_COMMISSIONING_REPLY ||
	           pGpDataInd->gpdCmdId == GP_CHANNEL_CONFIGURATION_COMMAND_ID) {
		/* Commands to a GPD, not from one. */
		return;
	} else if (pGpDataInd->gpdCmdId == GP_COMMISSIONING_COMMAND_ID ||
	           pGpDataInd->gpdCmdId == GP_SUCCESS_COMMAND_ID) {
		if (pGpDataInd->autoCommissioning) {
			return;
		}
	}

	if (pGpDataInd->frameType == GP_NWK_FRAME_TYPE_DATA) {
		if (pGpDataInd->appId == GP_APP_ID_SRC_ID) {
			if (!pGpDataInd->srcId) {
				return;
			}
		} else if (pGpDataInd->appId == GP_APP_ID_GPD) {
			if (!memcmp(pGpDataInd->srcAddr, g_zero_addr, EXT_ADDR_LEN)) {
				return;
			}
		}
	}

	pGpNoti = (gp_noti_t *)ev_buf_allocate(sizeof(gp_noti_t));
	if (!pGpNoti) {
		return;
	}
	memset(pGpNoti, 0, sizeof(gp_noti_t));

	pCmd = &pGpNoti->gpCommissioningNotificationCmd;

	if (pGpDataInd->gpdCmdId != GP_CHANNEL_REQ_COMMAND_ID) {
		if (pGpDataInd->appId == GP_APP_ID_SRC_ID) {
			pCmd->options.bits.appId = GP_APP_ID_SRC_ID;
			pCmd->gpdId.srcId = pGpDataInd->srcId;
		} else if (pGpDataInd->appId == GP_APP_ID_GPD) {
			pCmd->options.bits.appId = GP_APP_ID_GPD;
			memcpy(pCmd->gpdId.gpdIeeeAddr, pGpDataInd->srcAddr, EXT_ADDR_LEN);
			pCmd->endpoint = pGpDataInd->endpoint;
		}
	}

	/* A channel request always waits for its answer. */
	if (pGpDataInd->gpdCmdId == GP_CHANNEL_REQ_COMMAND_ID) {
		pCmd->options.bits.rxAfterTx = 1;
	} else {
		pCmd->options.bits.rxAfterTx = pGpDataInd->rxAfterTx;
	}

	pCmd->options.bits.secLevel = pGpDataInd->gpdfSecurityLevel;
	pCmd->options.bits.secKeyType = pGpDataInd->gpdfKeyType;

	if (pGpDataInd->status == GP_DATA_IND_STATUS_AUTH_FAILURE ||
	    pGpDataInd->status == GP_DATA_IND_STATUS_UNPROCESSED) {
		pCmd->options.bits.secPrcFailed = 1;
		pCmd->mic = pGpDataInd->mic;
	} else {
		pCmd->options.bits.secPrcFailed = 0;
		pCmd->mic = 0xffffffff;
	}

	pCmd->options.bits.bidirectionalCap = 0;
	pCmd->options.bits.proxyInfoPresent = 1;
	pCmd->gpdSecFrameCnt = pGpDataInd->gpdSecFrameCnt;
	pCmd->gpdCmdID = pGpDataInd->gpdCmdId;
	pCmd->payloadLen = pGpDataInd->gpdAsduLen;
	if (pCmd->payloadLen) {
		pCmd->pGpdCmdPayload = pGpDataInd->gpdAsdu;
	}
	pCmd->gppShortAddr = g_zbInfo.nwkNib.nwkAddr;
	pCmd->gppGpdLink.bits.rssi = gpGppGpdLinkRssiGet(pGpDataInd->rssi);
	lqi = pGpDataInd->lqi ? GPP_GPD_LINK_LQI_GOOD : GPP_GPD_LINK_LQI_POOR;
	pCmd->gppGpdLink.bits.lqi = lqi;

	pGpNoti->dstEpInfo.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;

	if (g_gpCtx.gpCommissioningModeOpt.bits.unicastCommunication) {
		pGpNoti->dstEpInfo.dstAddr.shortAddr = g_gpCtx.gpCommissionerAddr;
	} else {
		pGpNoti->dstEpInfo.dstAddr.shortAddr = NWK_BROADCAST_RX_ON_WHEN_IDLE;
	}
	pGpNoti->dstEpInfo.dstEp = GREEN_POWER_ENDPOINT;
	pGpNoti->dstEpInfo.profileId = GP_PROFILE_ID;

	/*
	 * Anything but a unicast to the commissioner goes out under the GPD's
	 * alias.
	 */
	if (g_gpCtx.gpCommissioningModeOpt.bits.unicastCommunication &&
	    !ZB_NWK_IS_ADDRESS_BROADCAST(g_gpCtx.gpCommissionerAddr)) {
		pGpNoti->dstEpInfo.useAlias = FALSE;
	} else {
		pGpNoti->dstEpInfo.useAlias = TRUE;
		pGpNoti->dstEpInfo.aliasSrcAddr = gpAliasSrcAddrDerived(pCmd->options.bits.appId, pCmd->gpdId);
		pGpNoti->dstEpInfo.aliasSeqNum = (pGpDataInd->seqNum - GP_COMM_NOTI_ALIAS_SEQ_OFFSET) % 256;
	}

	ev_timer_taskPost(gpCommissioningNotificationCmdSend, pGpNoti,
	                  gppTunnelingDelayGet(pCmd->options.bits.rxAfterTx, lqi, g_gpCtx.firstToForward, 0));
}
