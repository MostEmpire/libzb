/*
 * nwk_discovery.c -- network discovery and beacon reception.
 *
 * NLME-NETWORK-DISCOVERY (Zigbee specification 3.2.2.1 and 3.2.2.2) finds
 * the networks within range: the request becomes an MLME-SCAN active scan,
 * every beacon heard during it arrives as an MLME-BEACON-NOTIFY indication
 * and is collected into the addition neighbour table, and when the scan
 * confirms, the table is summarised into network descriptors for the
 * discovery confirm.
 *
 * The beacon handler also serves the other procedures that scan (rejoin,
 * formation, touchlink), and outside a scan it watches the beacons of
 * neighbouring networks for PAN id conflicts and refreshes the depth of
 * neighbours in this network. Interface: nwk_discovery.h and
 * nwk_beacon_receive.h.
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

/*
 * This unit declares tl_zbAdditionNeighborEntryGetFromIdx itself (below);
 * defining this makes nwk_neighbor.h skip its prototype. It must precede
 * every #include.
 */
#define NWK_NEIGHBOR_ADDITION_GET_OWN_DECL
#include "fw.h"
#include "sdk_string.h"
#include "mac_scan.h"
#include "nwk_ctx.h"
#include "nwk_discovery.h"
#include "sdk_nwk.h"
#include "sdk_zb_mac.h"

#include "nwk_nlme_types.h"     /* nlme_nwkDisc_req_t */
#include "zb_buffer_model.h"
#include "zb_task_queue.h"
#include "nwk_accessors.h"
#include "nwk_primitives.h"
#include "nwk_neighbor.h"
#include "mac_receive.h"
#include "zb_info.h"
#include "sys_diags.h"
#include "nwk_beacon_receive.h"
#include "nwk_panid_conflict.h"
#include "sdk_zb_config.h"

/*
 * The scan confirm status that means the discovery is being abandoned rather
 * than reported: the buffer is freed and nobody is told.
 */
#define NWK_DISCOVERY_ABANDONED         0xfc

/*
 * NLME-NETWORK-DISCOVERY.request: turn the request into a MAC active scan,
 * in place.
 *
 * The same buffer carries both primitives and the conversion overwrites it:
 * the two structures share the channel mask at +0, and the scan duration moves
 * from +4 to +5 to make room for the scan type. Reading the duration out
 * before writing the type is therefore not optional -- the store to +4 lands
 * on the byte the duration is read from.
 *
 * An active scan and not a passive one: network discovery needs the beacon
 * payload, which only comes back in response to a beacon request.
 *
 * There is no confirm generated here and no state kept. The MAC's scan confirm
 * is what continues the discovery, so this function's whole job is the
 * translation.
 */
void tl_zbNwkNlmeNwkDiscRequestHandler(void *arg)
{
	nlme_nwkDisc_req_t *pReq = arg;
	zb_mac_mlme_scan_req_t *pScan = arg;

	u32 scanChannels = pReq->scanChannels;
	u8  scanDuration = pReq->scanDuration;

	pScan->scanType = ACTIVE_SCAN;
	pScan->scanChannels = scanChannels;
	pScan->scanDuration = scanDuration;

	tl_zbPrimitivePost(TL_Q_NWK2MAC, MAC_MLME_SCAN_REQ, pScan);
}

/*
 * The addition neighbour table entry at `idx', returned untyped here where
 * nwk_neighbor.h's prototype is typed.
 */
void *tl_zbAdditionNeighborEntryGetFromIdx(u8 idx);

/*
 * The scan has confirmed: turn the beacons it collected into the
 * NLME-NETWORK-DISCOVERY.confirm, in place, and post it to ZDO.
 *
 * The confirm is built over the same buffer the scan confirm arrived in, which
 * is why the MAC status (its first byte) is read before anything is written,
 * the descriptors are written from the front, and the status and count go at
 * +128 and +129 -- past all eight of them, so filling in descriptor n never
 * disturbs the fields the caller reads last.
 *
 * The upper layer's discovery hook is called first, before anything is
 * decided, because touchlink wants to know of the scan result before this
 * summary. The hook takes no argument (the SDK's nwkDiscoveryUserCb_t).
 *
 * An abandoned discovery frees the buffer and reports nothing. There is no
 * confirm to send: nobody is waiting for one.
 *
 * The descriptors are copied field by field rather than in bulk because the
 * beacon entry packs what the descriptor spreads out -- the stack profile, the
 * capacities and the joining flag all come out of one byte, and the beacon and
 * superframe orders out of two more. The extended PAN id is the only part that
 * transfers whole. The Zigbee version is ZB_PROTOCOL_VERSION, what this
 * device supports, rather than anything copied from the beacon. There is no
 * separate test for an empty table: the loop's own bound covers it.
 *
 * The confirm buffer is left in g_zbNwkCtx.joinCandidateList, from which a
 * following join chooses its parent.
 */
void tl_zbNwkNlmeNwkDiscConfirm(void *arg)
{
	nlme_nwkDisc_cnf_t *pCnf = arg;
	zb_mac_mlme_scan_conf_t *pScanCnf = arg;
	u8 status = pScanCnf->status;
	u8 nwkCount;
	u8 i;

	if (g_nwkUpLayerCb.discoveryCb) {
		g_nwkUpLayerCb.discoveryCb();
	}

	nwkCount = tl_zbAdditionNeighborTableNumGet();

	if (status == NWK_DISCOVERY_ABANDONED) {
		zb_buf_free(pCnf);

		return;
	}

	if (status == NWK_STATUS_SUCCESS) {
		for (i = 0; i < nwkCount; i++) {
			tl_zb_addition_neighbor_entry_t *pEntry =
				tl_zbAdditionNeighborEntryGetFromIdx(i);

			pCnf->nwkDescriptor[i].logicalChannel  = pEntry->logicChannel;
			pCnf->nwkDescriptor[i].stackProfile    = pEntry->stackProfile;
			pCnf->nwkDescriptor[i].zigbeeVer       = ZB_PROTOCOL_VERSION;
			pCnf->nwkDescriptor[i].beaconOrder     = pEntry->beaconOrder;
			pCnf->nwkDescriptor[i].superframeOrder = pEntry->superframeOrder;
			pCnf->nwkDescriptor[i].permitJoining   = pEntry->permitJoining;
			pCnf->nwkDescriptor[i].routerCapacity  = pEntry->routerCapacity;
			pCnf->nwkDescriptor[i].endDevCapacity  = pEntry->edCapacity;

			memcpy(pCnf->nwkDescriptor[i].extPANId, pEntry->extPanId, 8);
		}
	}

	pCnf->nwkCount = nwkCount;
	pCnf->status   = status;

	g_zbNwkCtx.joinCandidateList = pCnf;

	tl_zbPrimitivePost(TL_Q_NWK2HIGH, NWK_NLME_NWK_DISCOVERY_CNF, pCnf);
}

/*
 * The IEEE 802.15.4 superframe specification of a beacon (the SDK's
 * tl_zb_mac.h): beacon and superframe order, final CAP slot, battery life
 * extension, PAN coordinator and association permit.
 */
typedef struct {
	u8 beaconOrder:4;
	u8 superframeOrder:4;
	u8 finalCapSlot:4;
	u8 batteryLifeExtension:1;
	u8 resv:1;
	u8 panCoordinator:1;
	u8 associatePermit:1;
} zb_superframe_spec_t;

/*
 * MLME-BEACON-NOTIFY.indication: a beacon was heard. The buffer is always
 * freed here, except when PAN id conflict processing takes it.
 *
 * Only Zigbee PRO beacons are considered: protocol id 0, protocol version 2,
 * and a tx offset of 0xffffff. Then the NLME state decides:
 *
 *   - network discovery: the beacon's PAN is a candidate if it passes the
 *     configured PAN id include and exclude filters
 *     (TL_ZB_ASSOCJOIN_PERMIT_PANID, TL_ZB_ASSOCJOIN_FILTER_PANID; 0xffff
 *     disables either) and its coordinator permits association;
 *   - rejoin: only a beacon of the network's own extended PAN id;
 *   - formation active scan and touchlink commissioning: every beacon.
 *
 * A candidate is entered in the addition neighbour table with its link
 * quality, channel, depth, superframe orders, stack profile, capacities,
 * update id, extended PAN id, PAN id and the coordinator's address; it is a
 * potential parent when its stack profile matches ours and it has router
 * capacity, and a router (not the coordinator) unless the beacon says PAN
 * coordinator.
 *
 * Otherwise, on a joined device that is not joined_pro: the PAN id is noted in
 * the known-PAN-id table, and a PAN id conflict detected against it is handed
 * to tl_zbNwkPanidConflictProcess (once; panIdConflict then stays set). And a
 * beacon from a neighbour in this network refreshes that neighbour's depth.
 */
void tl_zbMacMlmeBeaconNotifyIndicationHandler(void *arg)
{
	zb_mlme_beacon_notify_ind_t *pInd = arg;
	zb_mac_beacon_payload_t *payload = (void *)pInd->psdu;
	zb_superframe_spec_t superframe;
	zb_superframe_spec_t current;
	u8 candidate = 0;

	memcpy(&superframe, &pInd->panDesc.superframeSpec, 2);
	current = *(zb_superframe_spec_t *)&pInd->panDesc.superframeSpec;
	if (!payload || payload->protocol_id != 0 || payload->protocol_version != 2
	   || payload->txoffset[0] != 255 || payload->txoffset[1] != 255
	   || payload->txoffset[2] != 255) {
		goto discard;
	}

	if (g_zbNwkCtx.state == 1) { /* network discovery: include/exclude filters */
		if (TL_ZB_ASSOCJOIN_PERMIT_PANID != 0xffff
		   && TL_ZB_ASSOCJOIN_PERMIT_PANID != pInd->panDesc.coordPanId) {
			goto discard;
		}
		if (TL_ZB_ASSOCJOIN_FILTER_PANID != 0xffff
		   && TL_ZB_ASSOCJOIN_FILTER_PANID == pInd->panDesc.coordPanId) {
			goto discard;
		}
		candidate = superframe.associatePermit;
	} else if (g_zbNwkCtx.state == 7) { /* rejoin: the saved extended PAN id */ {
		candidate = !memcmp(payload->extended_panid, g_zbInfo.nwkNib.extPANId, 8);
	}
	} else if (g_zbNwkCtx.state == 3 || g_zbNwkCtx.state == 12) {
		/* formation active scan and touchlink commissioning */
		candidate = 1;
	}

	if (candidate) {
		tl_zb_addition_neighbor_entry_t entry = {0};
		entry.lqi = pInd->panDesc.linkQuality;
		entry.logicChannel = pInd->panDesc.logicalChannel;
		entry.depth = payload->device_depth;
		entry.beaconOrder = current.beaconOrder;
		entry.permitJoining = current.associatePermit;
		entry.stackProfile = payload->stack_profile;
		entry.superframeOrder = current.superframeOrder;
		entry.routerCapacity = payload->router_capacity;
		entry.edCapacity = payload->end_device_capacity;
		entry.nwkUpdateId = payload->nwk_update_id;
		entry.potentialParent = entry.stackProfile == g_zbInfo.nwkNib.stackProfile
								&& entry.routerCapacity;
		memcpy(entry.extPanId, payload->extended_panid, 8);
		entry.panId = pInd->panDesc.coordPanId;
		entry.addrMode = pInd->panDesc.coordAddr.addrMode;
		if (entry.addrMode == 2) {
			memcpy(&entry.shortAddr, &pInd->panDesc.coordAddr.addr, 2);
		} else if (entry.addrMode == 3) {
			memcpy(entry.extAddr, &pInd->panDesc.coordAddr.addr, 8);
		}
		superframe.finalCapSlot = current.finalCapSlot;
		superframe.batteryLifeExtension = current.batteryLifeExtension;
		superframe.resv = current.resv;
		superframe.panCoordinator = current.panCoordinator;
		superframe.associatePermit = current.associatePermit;
		entry.deviceType = !superframe.panCoordinator;
		tl_zbAdditionNeighborTableUpdate(&entry);
		goto discard;
	}

	if (!g_zbNwkCtx.joined || g_zbNwkCtx.joined_pro) {
		goto discard;
	}
	/*
	 * With the known-PAN-id table full, conflict detection is skipped too;
	 * the depth refresh below still runs. The walk covers all eight slots,
	 * not just the used count, and stops at the PAN id or the first free one.
	 */
	if (g_zbNwkCtx.known_panids_cnt < PANID_TABLE_SIZE) {
		u32 i;
		for (i = 0; i < PANID_TABLE_SIZE; i++) {
			if (g_zbNwkCtx.known_panids[i] == pInd->panDesc.coordPanId) {
				break;
			}
			if (!g_zbNwkCtx.known_panids[i]) {
				g_zbNwkCtx.known_panids[i] = pInd->panDesc.coordPanId;
				g_zbNwkCtx.known_panids_cnt++;
				break;
			}
		}
		if (g_zbNwkCtx.panIdConflict) {
			goto discard;
		}
		if (tl_zbNwkPanidConflictDetect(pInd->panDesc.coordPanId,
									  payload->extended_panid)) {
			g_zbNwkCtx.panIdConflict = 1;
			g_sysDiags.panIdConflict++;
			tl_zbNwkPanidConflictProcess(arg);
			return; /* conflict processing owns the indication */
		}
	}

	if (pInd->panDesc.coordAddr.addrMode == 2) {
		tl_zb_normal_neighbor_entry_t *neighbor =
			nwk_neTblGetByShortAddr(pInd->panDesc.coordAddr.addr.shortAddr);
		if (neighbor && pInd->panDesc.coordPanId == g_zbInfo.nwkNib.panId
		   && !memcmp(payload->extended_panid, g_zbInfo.nwkNib.extPANId, 8)) {
			neighbor->depth = payload->device_depth;
		}
	}
discard:
	zb_buf_free(arg);
}
