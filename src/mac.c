/*
 * mac.c -- the IEEE 802.15.4 MAC task.
 *
 * The top level of the MAC: initialisation and reset, the MAC PIB and the
 * one value derived from it, the radio channel, the MAC task that runs one
 * request from NWK per call, the routing of transmit confirms by transmit
 * handle, the application's MAC event hooks, and the receive dispatch that
 * hands each frame from the PHY to the data, command or beacon path. It
 * owns the MAC context g_zbMacCtx and the two dispatch tables.
 *
 * Interface: mac.h; the dispatch tables are declared in mac_dispatch.h, the
 * context in zb_mac_ctx.h and the receive types in mac_receive.h.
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
#include "sdk_drv_hw.h"
#include "sdk_mac_phy.h"
#include "sdk_mac_pib.h"
#include "sdk_string.h"
#include "mac_dispatch.h"
#include "zb_mac_ctx.h"
#include "mac_tx.h"

extern tl_zb_mac_ctx_t g_zbMacCtx __attribute__((aligned(4)));	/* this unit's word-aligned view */

#include "zb_info.h"
#include "mac.h"
#include "mac_associate.h"
#include "mac_cr_coordinator.h"
#include "mac_data.h"
#include "mac_indirect_data.h"
#include "mac_mlme.h"
#include "mac_trx.h"
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "sdk_zb_config.h"
#include "mac_state_data.h"   /* macAppIndCb */
#include "mac_receive.h"
#include "sys_diags.h"
#include "mac_scan.h"
#include "sdk_zb_mac.h"

/*
 * IEEE 802.15.4-2006 constants of the 2.4 GHz O-QPSK PHY, in symbols:
 * aUnitBackoffPeriod (7.4.1), aTurnaroundTime (6.4.1), phySHRDuration (four
 * preamble octets and the SFD, 6.4.2), phySymbolsPerOctet and
 * aMaxPHYPacketSize.
 */
#define MAC_UNIT_BACKOFF_PERIOD_SYMBOLS 20
#define MAC_PHY_TURNAROUND_SYMBOLS      12
#define MAC_PHY_SHR_DURATION_SYMBOLS    10
#define MAC_PHY_SYMBOLS_PER_OCTET       2
#define MAC_PHY_MAX_PACKET_SIZE         127

/*
 * macAckWaitDuration (7.4.2): aUnitBackoffPeriod + aTurnaroundTime +
 * phySHRDuration + 6 * phySymbolsPerOctet, 54 symbols (864 us).
 */
#define MAC_ACK_WAIT_DURATION_SYMBOLS (MAC_UNIT_BACKOFF_PERIOD_SYMBOLS \
	+ MAC_PHY_TURNAROUND_SYMBOLS + MAC_PHY_SHR_DURATION_SYMBOLS \
	+ 6 * MAC_PHY_SYMBOLS_PER_OCTET)

/*
 * phyMaxFrameDuration (6.4.2): phySHRDuration + (aMaxPHYPacketSize + 1) *
 * phySymbolsPerOctet, 266 symbols.
 */
#define MAC_PHY_MAX_FRAME_DURATION_SYMBOLS (MAC_PHY_SHR_DURATION_SYMBOLS \
	+ (MAC_PHY_MAX_PACKET_SIZE + 1) * MAC_PHY_SYMBOLS_PER_OCTET)

/*
 * The MAC context and the application's MAC event hooks, zero-filled at
 * boot. The context is word-aligned: tl_zbMacInit stores the transmit
 * buffer pointer into it as a single word.
 */
tl_zb_mac_ctx_t g_zbMacCtx __attribute__((aligned(4)));
mac_appIndCb_t *macAppIndCb;

/*
 * The two dispatch tables (mac_dispatch.h): received MAC commands by command
 * id, and requests from NWK by primitive id. Each entry is five bytes
 * packed, so the handler pointers are unaligned.
 */
const mac_mlmeEventFromPhy_t g_zbMacMlmeEventFromPhyTbl[MAC_MLME_EVENT_FROM_PHY_NUM]
__attribute__((aligned(4))) = {
	{MAC_CMD_ASSOCIATION_REQUEST, tl_zbMlmeCmdAssociateReqRecvd},
	{MAC_CMD_BEACON_REQUEST, tl_zbMlmeCmdBeaconReqRecvd},
	{MAC_CMD_ASSOCIATION_RESPONSE, tl_zbMlmeCmdAssociateRespRecvd},
	{MAC_CMD_DISASSOCIATION_NOTIFICATION, tl_zbMlmeCmdDisassociateNotifyRecvd},
	{MAC_CMD_DATA_REQUEST, tl_zbMlmeCmdDataReqRecvd},
	{MAC_CMD_ORPHAN_NOTIFICATION, tl_zbMlmeCmdOrphanNotifyRecvd},
	{MAC_CMD_COORDINATOR_REALIGNMENT, tl_zbMlmeCmdCoordRealignRecvd},
};

const mac_event_handler_t g_zbMacEventFromNwkTbl[MAC_EVENT_FROM_NWK_NUM]
__attribute__((aligned(4))) = {
	{MAC_MLME_ASSOCIATE_REQ, tl_zbMacAssociateRequestHandler},
	{MAC_MLME_ASSOCIATE_RES, tl_zbMacAssociateResponseHandler},
	{MAC_MLME_ORPHAN_RES, tl_zbMacOrphanResponseHandler},
	{MAC_MLME_POLL_REQ, tl_zbMacPollRequestHandler},
	{MAC_MLME_RESET_REQ, tl_zbMacResetRequestHandler},
	{MAC_MLME_SCAN_REQ, tl_zbMacScanRequestHandler},
	{MAC_MLME_START_REQ, tl_zbMacStartRequestHandler},
	{MAC_MLME_DISASSOCIATE_REQ, tl_zbMacDisassociateRequestHandler},
};

/*
 * macMaxFrameTotalWaitTime (IEEE 802.15.4-2006, 7.4.2) for these CSMA-CA
 * attributes, in symbols:
 *
 *     (sum of 2^(macMinBE + k) for k = 0..m-1
 *      + (2^macMaxBE - 1) * (macMaxCSMABackoffs - m)) * aUnitBackoffPeriod
 *     + phyMaxFrameDuration
 *
 * where m is the smaller of macMaxBE - macMinBE and macMaxCSMABackoffs: the
 * worst case of CSMA-CA, every backoff the longest its exponent allows, the
 * exponent growing from macMinBE to macMaxBE and then staying there. maxBe
 * is at least minBe (mac_pibNvInit sees to it). The PIB attribute is sixteen
 * bits, so a larger result is clamped.
 */
static u16 mac_frameTotalWaitTime(u8 minBe, u8 maxBe, u8 maxCsmaBackoffs)
{
	u32 slots = 0;
	u32 symbols;
	u8  growing;
	u8  i;

	growing = maxBe - minBe;

	if (growing > maxCsmaBackoffs) {
		growing = maxCsmaBackoffs;
	}

	for (i = 0; i < growing; i++) {
		slots += 1u << (minBe + i);
	}

	slots += ((1u << maxBe) - 1) * (u32)(maxCsmaBackoffs - growing);

	symbols = slots * MAC_UNIT_BACKOFF_PERIOD_SYMBOLS
	          + MAC_PHY_MAX_FRAME_DURATION_SYMBOLS;

	if (symbols > 0xffff) {
		symbols = 0xffff;
	}

	return symbols;
}

/*
 * Set the radio channel: record it in the MAC context, then tune the radio.
 * Anything that reads the context between the two sees the channel the
 * stack is moving to.
 */
void tl_zbMacChannelSet(u8 channel)
{
	g_zbMacCtx.curChannel = channel;
	rf_setChannel(channel);
}

/*
 * Reset the MAC (MLME-RESET with the default PIB): reload the PIB defaults
 * and stop accepting associations.
 */
void tl_zbMacReset(void)
{
	mac_pibNvInit(1);

	g_zbInfo.macPib.associationPermit = 0;
}

/*
 * Bring the MAC up: load the PIB (the defaults if isReset is non-zero),
 * initialise the transceiver, stop accepting associations, and take the raw
 * transmit buffer from the pool. A MAC that has just been reset or
 * initialised does not accept associations (macAssociationPermit) until NWK
 * enables them. The transmit path owns the raw transmit buffer from here on.
 */
void tl_zbMacInit(u8 isReset)
{
	mac_pibNvInit(isReset);
	mac_trxInit();

	g_zbInfo.macPib.associationPermit = 0;

	g_zbMacCtx.txRawDataBuf = zb_buf_allocate();
}


/*
 * The MAC task: run at most one request from NWK, then service the MAC's
 * one-shot timer.
 *
 * One request per call, not a loop: the stack is cooperatively scheduled,
 * and a loop here would let a busy network layer starve everything else.
 *
 * A table entry with no handler is skipped and the search carries on past
 * it, so a primitive could appear twice, once without a handler, and the
 * entry that has one would still be found. A request with no matching
 * entry is neither handled nor freed.
 *
 * The timer pass runs on every call, including when no request was waiting:
 * the timer drives backoffs, acknowledgement waits and retransmission.
 */
void tl_zbMacTaskProc(void)
{
	tl_zb_task_t task;

	if (tl_zbTaskQPop(TL_Q_NWK2MAC, &task) && task.data) {
		u8 id = ((zb_buf_t *)task.data)->hdr.id;
		u8 i;

		for (i = 0; i < MAC_EVENT_FROM_NWK_NUM; i++) {
			if (g_zbMacEventFromNwkTbl[i].primitive == id
			   && g_zbMacEventFromNwkTbl[i].handler) {
				g_zbMacEventFromNwkTbl[i].handler(task.data);

				break;
			}
		}
	}

	zb_macTimerEventProc();
}

/*
 * A transmission finished: route its confirm to whoever is waiting for one.
 *
 * The transmit handle stamped on the buffer decides. Everything the MAC
 * sends of its own accord carries one of the handles in mac_tx.h, and
 * anything else is an upper-layer data request, so the default branch is
 * the commonest path.
 *
 * The raw transmit buffer is released first, if this frame came out of it.
 * It is a single shared slot, so it has to be free before any handler runs:
 * a handler that sends a reply would otherwise find it busy.
 *
 * Two handles are answered with nothing: a beacon request expects a beacon
 * back, and an orphan notification a coordinator realignment, not a
 * confirm. They are listed so that they do not fall through to the
 * data-request confirm.
 */
void tl_zbMaxTxConfirmCb(void *pBuf, u8 status)
{
	zb_buf_t *pTxBuf = pBuf;          /* the transmit path's handle and active bit */
	u8 handle = pTxBuf->hdr.handle;

	if (pBuf == g_zbMacCtx.txRawDataBuf) {
		pTxBuf->hdr.active = 0;
	}

	if (handle == MAC_TX_HANDLE_ASSOCIATE_REQ) {
		tl_zbMacAssociateRequestStatusCheck(pBuf, status);
	} else if (handle == MAC_TX_HANDLE_COMM_STATUS) {
		tl_zbMacCommStatusSend(pBuf, status);
	} else if (handle == MAC_TX_HANDLE_DISASSOCIATE) {
		tl_zbMacDisassociateNotifyCmdConfirm(pBuf, status);
	} else if (handle == MAC_TX_HANDLE_DATA_REQ
	         || handle == MAC_TX_HANDLE_DATA_REQ_POLL) {
		tl_zbMacDataRequestStatusCheck(pBuf, status);
	} else if (handle == MAC_TX_HANDLE_COORD_REALIGN) {
		tl_zbMacStartReqConfirm(pBuf, status);
	} else if (handle == MAC_TX_HANDLE_ORPHAN_NOTIFY) {
	} else if (handle == MAC_TX_HANDLE_BEACON_REQ) {
	} else if (handle == MAC_TX_HANDLE_BEACON) {
		tl_zbMacMlmeBeaconSendConfirm(pBuf, status);
	} else if (handle == MAC_TX_HANDLE_ORPHAN_RESP) {
		tl_zbMacOrphanResponseStatusCheck(pBuf, status);
	} else {
		tl_zbMacMcpsDataRequestSendConfirm(pBuf, status);
	}
}

/*
 * Load the MAC PIB defaults if useDefaults is non-zero, work out the
 * attributes that follow from the PHY and from the others, and tune the
 * radio to the PIB's channel.
 *
 * Without useDefaults the PIB restored from NV is kept. With it the PIB
 * takes macPibDefault, an IEEE address is generated, and both sequence
 * numbers (macDSN and macBSN) are randomised, so that frames sent after a
 * restart are not mistaken by a neighbour for duplicates still in its
 * rejection table.
 *
 * Either way, macAckWaitDuration is set to the 2.4 GHz PHY's value and
 * macMaxFrameTotalWaitTime derived from macMinBE, macMaxBE and
 * macMaxCSMABackoffs (mac_frameTotalWaitTime), so that neither depends on
 * what an older default or NV image held. macMaxFrameTotalWaitTime is in
 * symbols: mac_indirect_data.c converts it to time at 16 us a symbol. A
 * macMaxBE below macMinBE is first corrected in the PIB itself by raising it
 * to macMinBE, which leaves every backoff at the same exponent.
 */
void mac_pibNvInit(u8 useDefaults)
{
	if (useDefaults) {
		memcpy(&g_zbInfo.macPib, &macPibDefault, sizeof(tl_zb_mac_pib_t));

		generateIEEEAddr();

		g_zbInfo.macPib.seqNum       = drv_u32Rand();
		g_zbInfo.macPib.beaconSeqNum = drv_u32Rand();
	}

	if (g_zbInfo.macPib.maxBe < g_zbInfo.macPib.minBe) {
		g_zbInfo.macPib.maxBe = g_zbInfo.macPib.minBe;
	}

	g_zbInfo.macPib.ackWaitDuration = MAC_ACK_WAIT_DURATION_SYMBOLS;

	g_zbInfo.macPib.frameTotalWaitTime =
		mac_frameTotalWaitTime(g_zbInfo.macPib.minBe, g_zbInfo.macPib.maxBe,
		                       g_zbInfo.macPib.maxCsmaBackoffs);

	tl_zbMacChannelSet(g_zbInfo.macPib.phyChannelCur);
}


/*
 * Register the application's MAC event hooks (tl_zb_mac.h). The receive and
 * MLME paths call through macAppIndCb before handling a frame themselves.
 */
void mac_appIndCbRegister(mac_appIndCb_t *cb)
{
	macAppIndCb = cb;
}

/*
 * The PHY has received a frame for this device: count it, give the
 * application's hooks a look, and hand it on by frame type. arg is the
 * receive buffer holding the internal receive indication
 * (tl_zb_mac_data_ind_t), pMhr the parsed MAC header and hdrLen its length.
 *
 * A frame to a short address is counted in g_sysDiags as a broadcast or a
 * unicast. The application's hooks see the raw frame, header included: the
 * beacon hook a beacon, the beacon-request hook a beacon request command
 * (id 7); a hook that returns zero has the frame dropped. Then the header is
 * stripped and the frame goes by type (IEEE 802.15.4-2006, 7.2.1.1.1): data
 * to tl_zbPhyMldeIndication and MAC commands to tl_zbPhyMlmeIndicate, both
 * of which own the buffer from there; acknowledgements and reserved types
 * are dropped.
 *
 * A beacon becomes an MLME-BEACON-NOTIFY.indication for NWK, unless
 * macAutoRequest is set. Its payload is validated in the order the fields
 * come: the superframe specification of a non-beacon PAN (beacon and
 * superframe order 15, final CAP slot 15), no GTS, a pending-address
 * specification whose short and extended counts give the length of the
 * address list, and at least the 15-byte Zigbee beacon payload after it.
 * The beacon is copied further up the same 192-byte buffer, past where the
 * 48-byte notification is written over the front, and the notification is
 * filled in from the copy and the parsed header and posted to NWK. During
 * an active or passive scan the beacon is also recorded with
 * tl_zbMacActiveScanListAdd (twice, if a helper sets macAutoRequest in the
 * meantime). Anything malformed, and any beacon while macAutoRequest is
 * set, is freed.
 */
void tl_zbPhyIndication(void *arg, tl_zb_mac_mhr_t *pMhr, u8 hdrLen)
{
	tl_zb_mac_data_ind_t *pInd = arg;
	u8 *pFrame = pInd->msdu;
	/* The SDK's frame-control word, of which only the type bits are used. */
	u16 fcf = (pFrame[1] << 8) | pFrame[0];
	u8 type = fcf & 7;
	u8 drop = 1;

	if (pMhr->dstAddrMode == 2) {
		if (pMhr->dstAddr.shortAddr == 0xffff) {
			g_sysDiags.macRxBcast++;
		} else {
			g_sysDiags.macRxUcast++;
		}
	}

	if (likely(macAppIndCb)) {
		if (type == 0) {
			if (macAppIndCb->macBeaconRcvCb
			   && unlikely(!macAppIndCb->macBeaconRcvCb(pFrame))) {
				goto discard;
			}
		} else if (type == 3) {
			if (macAppIndCb->macBeaconReqRcvCb && pInd->msdu[hdrLen] == 7
			   && unlikely(!macAppIndCb->macBeaconReqRcvCb(pFrame))) {
				goto discard;
			}
		}
	}

	pInd->msdu += hdrLen;
	switch (type) {
	case 1:
		tl_zbPhyMldeIndication(pInd, pMhr, hdrLen);
		return;
	case 3:
		tl_zbPhyMlmeIndicate(pInd, pMhr, hdrLen);
		return;
	case 0:
		break;
	default:
		goto discard;
	}

	pInd->msduLength -= hdrLen;
	if (!g_zbInfo.macPib.autoReq) {
		u8 lqi = pInd->lqi;
		u8 channel = pInd->channel;
		u8 *payload = pInd->msdu;
		u8 length = pInd->msduLength;
		u8 offset = 4;
		u8 copyOffset;
		u8 *copy;
		zb_mlme_beacon_notify_ind_t *pBeacon = arg;

		/*
		 * The first four payload bytes are read before the length is
		 * checked; the receive buffer always holds them.
		 */
		if (unlikely(payload[0] != 0xff) || (payload[1] & 15) != 15
		   || unlikely(payload[2] != 0) || unlikely(length <= 4)) {
			goto discard;
		}
		if (payload[3] & 7) {
			offset += 2 * (payload[3] & 7);
		}
		if ((payload[3] >> 4) & 7) {
			offset += 8 * ((payload[3] >> 4) & 7);
		}
		if (length < offset + 15u) {
			goto discard;
		}

		copyOffset = length < 30 ? 30 : length;
		if ((u32)(payload - (u8 *)arg + length + copyOffset) > 192) {
			goto discard;
		}
		copy = payload + copyOffset;
		memcpy(copy, payload, length);
		memcpy(&pBeacon->panDesc.superframeSpec, copy, 2);
		pBeacon->panDesc.gtsPermit = copy[2];
		if (pBeacon->panDesc.gtsPermit
		   || (pBeacon->panDesc.superframeSpec & 15) != 15) {
			goto discard;
		}

		memcpy(&pBeacon->panDesc.coordPanId, &pMhr->srcPanId, 2);
		pBeacon->panDesc.coordAddr.addrMode = pMhr->srcAddrMode;
		pBeacon->panDesc.linkQuality = lqi;
		pBeacon->panDesc.logicalChannel = channel;
		memcpy(&pBeacon->panDesc.coordAddr.addr, &pMhr->srcAddr, 8);
		pBeacon->bsn = pMhr->seqNum;
		pBeacon->pAddrList = 0;
		pBeacon->psduLength = 15;
		pBeacon->psdu = copy + offset;
		tl_zbPrimitivePost(1, 76, pBeacon);

		if (g_zbMacCtx.status == ZB_MAC_STATE_ACTIVE_SCAN
		   || g_zbMacCtx.status == ZB_MAC_STATE_PASSIVE_SCAN) {
			tl_zbMacActiveScanListAdd(0);
		}
		if (likely(!g_zbInfo.macPib.autoReq)) {
			return;
		}
		/*
		 * A helper changed macAutoRequest. The posted notification belongs
		 * to the queue now, so the buffer must not be freed below.
		 */
		drop = 0;
	}

	if (unlikely(g_zbMacCtx.status == ZB_MAC_STATE_ACTIVE_SCAN
	            || g_zbMacCtx.status == ZB_MAC_STATE_PASSIVE_SCAN)) {
		tl_zbMacActiveScanListAdd(0);
	}
	if (likely(!drop)) {
		return;
	}
discard:
	zb_buf_free(arg);
}
