/*
 * nwk_formation.c -- forming a network.
 *
 * NLME-NETWORK-FORMATION (Zigbee specification 3.2.2.3) is how a coordinator
 * starts a network of its own: an energy-detect scan drops the noisy
 * channels, an active scan finds the networks already on the rest, the
 * channel with the fewest networks (then the least energy) is chosen with a
 * PAN id nobody there is using, and MLME-START starts it. Also here: the
 * beacon payload, rebuilt from the NIB whenever what it advertises changes.
 * Interface: nwk_formation.h.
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
#include "zb_storage.h"       /* g_zero_addr */
#include "sdk_af.h"
#include "sdk_drv_hw.h"
#include "sdk_string.h"
#include "mac_primitives.h"
#include "mac_scan.h"
#include "zb_info.h"
#include "nwk_formation.h"
#include "nwk_routing_find.h"
#include "sdk_zb_mac.h"

#include "nwk_ctx.h"
#include "zb_task_queue.h"
#include "second_clock.h"       /* g_secondCnt */
#include "sdk_zb_config.h"
#include "sdk_nwk.h"
#include "nwk_forward_types.h"
#include "nwk_neighbor.h"
#include "nwk_nlme_types.h"

/* The beacon payload is a fixed fifteen bytes. */
#define ZB_MAC_BEACON_PAYLOAD_LEN       15

/* The energy above which a channel is considered too noisy to form on. */
#define NWK_FORMATION_ENERGY_THRESHOLD  60

/* The PAN id that means "not chosen". */
#define NWK_PAN_ID_UNASSIGNED           0xffff

/*
 * The largest PAN id a coordinator may choose (Zigbee specification
 * 3.2.2.3.3: a new PAN id is a value from 0x0000 to 0x3fff).
 */
#define NWK_PAN_ID_MAX                  0x3fff

/*
 * Ask the MAC to start the network this device has decided to form.
 *
 * Two pieces of identity are settled here before the request goes out, and
 * neither is an argument -- the caller chose the PAN id and the channel, and
 * this fills in who the device will be on them.
 *
 * The short address is drawn at random. A device forming a network has no
 * parent to allocate one and nobody to collide with yet, so a random draw is as
 * good as any scheme; if it does turn out to collide later, the address
 * conflict machinery in nwk_addr_conflict.c is what resolves it.
 *
 * The extended PAN id defaults to this device's own extended address, and
 * only when it has not already been set -- an all-zero value is the "not set"
 * marker, the same convention the address map uses. Using the IEEE address is
 * the standard way to get an extended PAN id that is unique without
 * coordinating with anybody, and leaving an already-chosen one alone is what
 * lets a caller form a network with a specific identity.
 *
 * The request itself asks for a non-beacon network -- beacon order and
 * superframe order both fifteen -- with this device as the PAN coordinator and
 * no coordinator realignment, which is a start rather than a re-start.
 *
 * The state moves to formation last, after the request is posted rather
 * than before. Nothing can observe the difference on this device, since the MAC
 * answers through the task queue and cannot run in between; the ordering
 * matters only in that the state says "a start is outstanding", and it is not
 * outstanding until it has been sent.
 */
void tl_zbMlmeStartSend(zb_mac_mlme_start_req_t *pReq, u16 panId,
                        u16 logicalChannel)
{
	g_zbInfo.macPib.shortAddress = (u16)drv_u32Rand();

	if (memcmp(g_zbInfo.nwkNib.extPANId, g_zero_addr,
	          EXT_ADDR_LEN) == 0) {
		memcpy(g_zbInfo.nwkNib.extPANId,
		       g_zbInfo.macPib.extAddress, EXT_ADDR_LEN);
	}

	pReq->panId = panId;
	pReq->logicalChannel = logicalChannel;
	pReq->channelPage = 0;
	pReq->panCoordinator = 1;
	pReq->coordRealignment = 0;
	pReq->beaconOrder = ZB_TURN_OFF_ORDER;
	pReq->superframeOrder = ZB_TURN_OFF_ORDER;

	tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_START_REQ, pReq);

	g_zbNwkCtx.state = NLME_STATE_FORMATION;
}

/*
 * Rebuild the beacon payload from the current network state.
 *
 * A beacon is how a device advertises what it is and what it can take on, and
 * everything in it here is a copy of something the network layer already knows
 * -- which is why this is called after anything that changes that state rather
 * than being computed when a beacon goes out. The MAC sends whatever is in the
 * PIB, so this is where it is kept true.
 *
 * The payload is cleared first and then filled in field by field, so that
 * anything not set is zero rather than left from the last network. The protocol
 * id is one of those: it is zero for ZigBee and is never written.
 *
 * Three of the fields are advertisements of capacity, and they are the
 * interesting ones.
 *
 * `router_capacity' is set unconditionally. This device is a router and does
 * not track how many routers it has taken on, so it always claims room.
 *
 * `end_device_capacity' is set and then cleared if the child table is
 * already full.
 *
 * `tc_connectivity' says this device can still reach the trust centre, and it
 * is true if either there is an active route to the network manager or a
 * valid neighbour to forward to. Either alone is enough: a neighbour that can
 * forward does not need a route entry, and a route does not need its
 * destination to be a neighbour.
 *
 * Both are asked unconditionally.
 *
 * `long_uptime' is the WWAH flag for a device that has been up long enough to
 * be considered settled. It is a comparison against the seconds counter and
 * nothing else -- the flag is about elapsed time, not about anything the device
 * has achieved in it.
 */
void tl_zbNwkBeaconPayloadUpdate(void)
{
	nwk_routingTabEntry_t *pRoute;
	tl_zb_normal_neighbor_entry_t *pFwdNbr;

	memset(&g_zbInfo.macPib.beaconPayload, 0,
	       ZB_MAC_BEACON_PAYLOAD_LEN);

	g_zbInfo.macPib.beaconPayload.stack_profile =
		g_zbInfo.nwkNib.stackProfile;
	g_zbInfo.macPib.beaconPayload.protocol_version =
		ZB_PROTOCOL_VERSION;
	g_zbInfo.macPib.beaconPayload.device_depth =
		g_zbInfo.nwkNib.depth;

	memcpy(g_zbInfo.macPib.beaconPayload.extended_panid,
	       g_zbInfo.nwkNib.extPANId, EXT_ADDR_LEN);

	memset(g_zbInfo.macPib.beaconPayload.txoffset, 0xff, 3);

	g_zbInfo.macPib.beaconPayload.nwk_update_id =
		g_zbInfo.nwkNib.updateId;

	g_zbInfo.macPib.beaconPayload.router_capacity = 1;
	g_zbInfo.macPib.beaconPayload.end_device_capacity = 1;

	if (tl_zbNeighborTableChildEDNumGet() >= TL_ZB_CHILD_TABLE_SIZE) {
		g_zbInfo.macPib.beaconPayload.end_device_capacity = 0;
	}

	if (g_secondCnt >= LONG_UPTIME_THRESHOLD) {
		g_zbInfo.macPib.beaconPayload.long_uptime = 1;
	}

	pRoute = nwkRoutingTabEntryDstActiveGet(g_zbInfo.nwkNib.managerAddr);

	pFwdNbr = nwkVaildNeighborToFwd(g_zbInfo.nwkNib.managerAddr);

	if (pRoute || pFwdNbr) {
		g_zbInfo.macPib.beaconPayload.tc_connectivity = 1;
	}

	g_zbInfo.macPib.beaconPayloadLen = ZB_MAC_BEACON_PAYLOAD_LEN;
}

/*
 * NLME-NETWORK-FORMATION.request: the application has asked this device to
 * form a network.
 *
 * Two things disqualify the request and both answer the same way, with a
 * startup failure written over the request buffer and posted back up: the
 * network layer is busy -- any state other than idle means something else
 * is already running -- or this device is already on a network. Neither is
 * an error worth distinguishing, because the application's next move is the
 * same either way.
 *
 * Otherwise the scan parameters are copied into the network context, where the
 * confirm handlers will find them, and this device's own capability is refreshed
 * from the application framework -- including the receive-on-when-idle bit,
 * which is copied down into the MAC PIB because the MAC is what has to honour
 * it.
 *
 * Then the request buffer is rewritten in place as an MLME scan request and
 * posted to the MAC. One buffer, two primitives: the fields that matter happen
 * to be at compatible offsets and the network context now holds everything that
 * would otherwise be lost.
 *
 * Which scan is asked for depends on how many channels are in the mask. A
 * mask with a single bit set skips the energy-detect scan and goes straight to
 * an active scan, because an energy scan exists to choose the quietest of
 * several channels and there is nothing to choose between. The test is the
 * power-of-two test `!(m & (m - 1))', computed twice -- once for the scan type
 * (ED_SCAN 0, ACTIVE_SCAN 1) and once for the state -- from the context.
 */
void tl_zbNwkNlmeNetworkFormationRequestHandler(void *arg)
{
	nlme_nwkFormation_req_t *pReq = arg;
	zb_mac_mlme_scan_req_t *pScan = arg;
	nlme_nwkFormation_cnf_t *pCnf = arg;

	if (g_zbNwkCtx.state != NLME_STATE_IDLE || g_zbNwkCtx.joined) {
		pCnf->status = NWK_STATUS_STARTUP_FAILURE;

		tl_zbPrimitivePost(TL_Q_NWK2HIGH, NWK_NLME_NWK_FORMATION_CNF, pCnf);

		return;
	}

	g_zbNwkCtx.scanChannels = pReq->scanChannels;
	g_zbNwkCtx.scanDuration = pReq->scanDuration;

	g_zbInfo.nwkNib.capabilityInfo.raw = af_nodeMacCapabilityGet();
	g_zbInfo.macPib.rxOnWhenIdle =
		g_zbInfo.nwkNib.capabilityInfo.rcvOnWhenIdle;

	pScan->scanChannels = g_zbNwkCtx.scanChannels;
	pScan->scanDuration = g_zbNwkCtx.scanDuration;
	pScan->scanType = !(g_zbNwkCtx.scanChannels
	                    & (g_zbNwkCtx.scanChannels - 1));

	tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_SCAN_REQ, pScan);

	g_zbNwkCtx.state = !(g_zbNwkCtx.scanChannels
	                         & (g_zbNwkCtx.scanChannels - 1))
	                       + NLME_STATE_FORMATION_ED_SCAN;
}

/*
 * The energy scan finished. Throw away the noisy channels and look for
 * networks on what is left.
 *
 * The MAC reports one reading per channel it scanned, in ascending channel
 * order, packed from the start of the list (IEEE 802.15.4-2006, 7.1.11.2:
 * EnergyDetectList holds one value for each channel scanned). The readings
 * are therefore walked alongside the channel mask, one for each channel in
 * it, and each is copied into the formation scratch in the network context
 * at its channel's own index: the confirm buffer is about to be reused as the
 * next request, and the active scan's confirm looks the energy up by channel.
 *
 * Every channel from 11 to 26 that is in the mask is judged, and one whose
 * energy is above sixty is dropped from the mask. A channel the list holds no
 * reading for (it is shorter than the mask) stays in, with energy zero.
 *
 * If every channel was dropped there is nowhere to form, and the request
 * fails the same way a busy stack fails it: a startup failure written over the
 * buffer and posted up, with the state returned to idle.
 *
 * Otherwise the addition neighbour table is cleared -- the candidates it holds
 * came from a different question -- and the same buffer is rewritten as an
 * active scan over the surviving channels, to find out which of them
 * already have networks on them. The energy scan asked "is it quiet"; the
 * active scan asks "is it empty", and both have to be true.
 */
void tl_zbNwkFormationEdScanConfirm(void *arg)
{
	zb_mac_mlme_scan_conf_t *pCnf = arg;
	zb_mac_mlme_scan_req_t *pScan = arg;
	nlme_nwkFormation_cnf_t *pFormCnf = arg;
	u32 mask;
	u32 scanChannels;
	u32 channel;
	u8  energy;
	u8  idx;

	memset(g_zbNwkCtx.formationInfo.energy_detect, 0, TL_ZB_MAC_CHANNEL_NUM);

	scanChannels = g_zbNwkCtx.scanChannels;

	idx = 0;

	for (channel = TL_ZB_MAC_CHANNEL_START;
	    channel <= TL_ZB_MAC_CHANNEL_STOP; channel++) {
		mask = 1 << channel;

		if (!(scanChannels & mask)
		   || idx >= pCnf->resultListSize
		   || idx >= TL_ZB_MAC_CHANNEL_NUM) {
			continue;
		}

		energy = pCnf->resultList.energyDetectList[idx++];

		g_zbNwkCtx.formationInfo.energy_detect[
			channel - TL_ZB_MAC_CHANNEL_START] = energy;

		if (energy > NWK_FORMATION_ENERGY_THRESHOLD) {
			scanChannels ^= mask;
		}
	}

	g_zbNwkCtx.scanChannels = scanChannels;

	if (scanChannels) {
		tl_zbAdditionNeighborReset();

		pScan->scanChannels = g_zbNwkCtx.scanChannels;
		pScan->scanDuration = g_zbNwkCtx.scanDuration;
		pScan->scanType = ACTIVE_SCAN;

		tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_SCAN_REQ, pScan);

		g_zbNwkCtx.state = NLME_STATE_FORMATION_ACTIVE_SCAN;

		return;
	}

	pFormCnf->status = NWK_STATUS_STARTUP_FAILURE;

	tl_zbPrimitivePost(TL_Q_NWK2HIGH, NWK_NLME_NWK_FORMATION_CNF, pFormCnf);

	g_zbNwkCtx.state = NLME_STATE_IDLE;
}

/*
 * The active scan finished. Choose a channel and a PAN id, then start.
 *
 * The energy scan already dropped the noisy channels; this one heard which of
 * the survivors already have networks on them, and what it heard is in the
 * addition neighbour table. The first pass turns that table into a count of
 * networks per channel, which is what the choice is made on; the counts are
 * cleared first, so an earlier formation attempt does not add to them.
 *
 * The channel is chosen on two keys: fewest networks first, lowest measured
 * energy as the tie-break. A channel with no networks ends the search at
 * once -- nothing can beat it on the first key and the second cannot matter --
 * and that exit also skips the PAN id search below, because a channel with
 * nobody on it has nobody to collide with.
 *
 * The configured PAN id (the MAC PIB's) is kept if it is free. The
 * unassigned value 0xffff is replaced by a random id from 0x0000-0x3fff
 * (Zigbee specification 3.2.2.3.3). On a busy channel the candidate table is
 * then walked for a network using the identifier on the chosen channel, and
 * each collision moves to the next identifier, wrapping within 0x0000-0x3fff,
 * and walks again. The table holds at most `num' networks, so at most `num'
 * identifiers can collide and the search ends within num + 1 walks.
 *
 * With no usable channel, or none chosen, the formation fails with a startup
 * failure and the state returns to idle; otherwise tl_zbMlmeStartSend starts
 * the network on the chosen channel and PAN id.
 */
void tl_zbNwkFormationActiveScanConfirm(void *arg)
{
	nlme_nwkFormation_cnf_t *pCnf = arg;
	tl_zb_addition_neighbor_entry_t *pEntry;
	u32 scanChannels;
	u32 channel;
	u16 panId;
	u8  num;
	u32 i;
	u8  bestChannel;
	u8  bestCount;
	u8  bestEnergy;
	u8  count;
	u8  energy;
	u32 tries;

	panId = g_zbInfo.macPib.panId;

	if (panId == NWK_PAN_ID_UNASSIGNED) {
		panId = (u16)drv_u32Rand() & NWK_PAN_ID_MAX;
	}

	num = tl_zbAdditionNeighborTableNumGet();

	memset(g_zbNwkCtx.formationInfo.channel_pan_count, 0,
	       TL_ZB_MAC_CHANNEL_NUM);

	for (i = 0; i < num; i++) {
		pEntry = tl_zbAdditionNeighborEntryGetFromIdx(i);

		if (pEntry) {
			g_zbNwkCtx.formationInfo.channel_pan_count[
				pEntry->logicChannel - TL_ZB_MAC_CHANNEL_START]++;
		}
	}

	scanChannels = g_zbNwkCtx.scanChannels;

	bestChannel = 0;
	bestCount = 0xff;
	bestEnergy = 0xff;

	for (channel = TL_ZB_MAC_CHANNEL_START;
	    channel <= TL_ZB_MAC_CHANNEL_STOP; channel++) {
		if (!(scanChannels & (1 << channel))) {
			continue;
		}

		count = g_zbNwkCtx.formationInfo.channel_pan_count[
			channel - TL_ZB_MAC_CHANNEL_START];

		if (count > bestCount) {
			continue;
		}

		if (bestCount == count) {
			energy = g_zbNwkCtx.formationInfo.energy_detect[
				channel - TL_ZB_MAC_CHANNEL_START];

			if (energy > bestEnergy) {
				continue;
			}

			bestEnergy = energy;
			bestChannel = channel;

			if (!count) {
				break;
			}
		} else {
			bestEnergy = g_zbNwkCtx.formationInfo.energy_detect[
				channel - TL_ZB_MAC_CHANNEL_START];
			bestChannel = channel;

			if (!count) {
				break;
			}
		}

		bestCount = count;
	}

	if (channel > TL_ZB_MAC_CHANNEL_STOP) {
		/* No empty channel: make sure the identifier is free on this one. */
		if (bestChannel < TL_ZB_MAC_CHANNEL_START) {
			goto FAIL;
		}

		for (tries = 0; tries <= num; tries++) {
			for (i = 0; i < num; i++) {
				pEntry = tl_zbAdditionNeighborEntryGetFromIdx(i);

				if (pEntry && pEntry->panId == panId
				   && pEntry->logicChannel == bestChannel) {
					break;
				}
			}

			if (i == num) {
				break;
			}

			panId = (panId + 1) & NWK_PAN_ID_MAX;
		}

		if (tries > num) {
			goto FAIL;
		}
	}

	if (bestChannel > TL_ZB_MAC_CHANNEL_STOP) {
		goto FAIL;
	}

	tl_zbMlmeStartSend(pCnf, panId, bestChannel);

	return;

FAIL:
	pCnf->status = NWK_STATUS_STARTUP_FAILURE;

	tl_zbPrimitivePost(TL_Q_NWK2HIGH, NWK_NLME_NWK_FORMATION_CNF, pCnf);

	g_zbNwkCtx.state = NLME_STATE_IDLE;
}
