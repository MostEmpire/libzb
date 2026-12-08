/*
 * zb_af_data.c -- the application framework's data path.
 *
 * What happens to a frame between the application and APS. Going down,
 * af_dataSend() turns the application's destination descriptor into an
 * APSDE-DATA.request, deciding whether the frame may be fragmented. Coming
 * up, af_aps_data_entry() and af_aps_data_fragment_entry() find the
 * registered endpoint(s) an APSDE-DATA.indication belongs to (Zigbee spec
 * 2.3.2 endpoints, profiles and clusters) and hand it over, and
 * af_dataCnfHandler() routes an APSDE-DATA.confirm back to the endpoint
 * that sent the frame. Interface: af_data.h.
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
#include "sdk_af.h"
#include "sdk_ev_buffer.h"
#include "sdk_string.h"
#include "af_data.h"
#include "aps_ib.h"
#include "sdk_nwk.h"
#include "sdk_aps.h"
#include "af_profiles.h"         /* ZDO_EP, LL_PROFILE_ID, WILDCARD_PROFILE_ID */
#include "sdk_zcl_const.h"       /* ZCL_STA_FAILURE */

/* This unit sees the AIB 4-aligned. */
extern aps_pib_attributes_t aps_ib __attribute__((aligned(4)));

/* aps_api.h: apsdeDataConf_t, aps_address_t, aps_data_req_t. */
#include "aps_tx.h"
/* zb_af.h: epInfo_t, af_endpoint_descriptor_t. */
#include "af_types.h"
#include "aps_indication.h"              /* 35 */
#include "af_simple_descriptor.h"
#include "zb_buffer_model.h"

/*
 * What an endpoint other than the ZDO is handed by af_aps_data_entry: the
 * indication, then a copy of the payload with its length.
 */
typedef struct {
	aps_data_ind_t indication;
	u16 dataLength;
	u8 data[];
} af_incoming_message_t;

/*
 * A frame that was sent has been confirmed. Give the confirmation to the
 * endpoint that sent it, and free it either way.
 *
 * Which endpoint sent it is in the confirmation's source endpoint. Endpoint
 * 0 is the ZDO, which is not in the registered table and has a descriptor
 * of its own; everything else is looked up by walking the table until an
 * endpoint number matches.
 *
 * An endpoint with no confirm callback is skipped rather than matched,
 * which lets an endpoint register a receive callback and nothing else: a
 * confirmation for it is simply dropped.
 *
 * The buffer is freed here whatever happened, because a confirmation is the
 * end of the transmission. A callback that wants to keep anything out of it
 * has to copy it before returning.
 */
void af_dataCnfHandler(void *arg)
{
	apsdeDataConf_t *pApsDataCnf = arg;
	af_endpoint_descriptor_t *pZdoEpDesc = af_zdoSimpleDescriptorGet();
	af_endpoint_descriptor_t *pEpDesc = af_epDescriptorGet();
	u8 epNum = af_availableEpNumGet();
	u8 i;

	if (pZdoEpDesc->cb_cnf && pApsDataCnf->srcEndpoint == ZDO_EP) {
		pZdoEpDesc->cb_cnf(pApsDataCnf);
	} else if (epNum) {
		i = 0;

		do {
			if (pEpDesc[i].cb_cnf
			   && pEpDesc[i].ep == pApsDataCnf->srcEndpoint) {
				pEpDesc[i].cb_cnf(pApsDataCnf);

				break;
			}
		} while (++i < epNum);
	}

	ev_buf_free(pApsDataCnf);
}

/*
 * Build an APSDE-DATA.request out of the application's destination
 * descriptor and hand it down. Returns the APS layer's status, or
 * ZCL_STA_FAILURE when the request cannot be made.
 *
 * The request is cleared first, so every field the addressing mode does not
 * use reads as zero.
 *
 * The address is the part that changes shape. A group address is two bytes
 * and carries no endpoint, because a group is not on any one endpoint. A
 * network or an IEEE address both carry one. The binding mode (indirect)
 * carries no address at all, the destination coming out of the binding
 * table later, and it refuses fragmentation outright: a bound send may go
 * to several devices, and a fragmented transfer is a conversation with one.
 *
 * Network-layer security is the inverse of a transmit option: the option
 * says disable the network key and the request field says enable security.
 *
 * The APS counter is taken here rather than in the APS layer because the
 * caller needs it to match a later confirmation, so it goes both into the
 * request and back out through pApsCnt.
 *
 * Fragmentation (Zigbee spec 2.2.8.4.5) is asked for by the caller and
 * granted here, or not:
 *
 *   * it needs a configured apsMaxFragmentPayloadSize (aps_ib); zero means
 *     no block size was configured.
 *   * a group send cannot fragment, and neither can a broadcast one. Both
 *     go to an unknown number of listeners, and reassembly needs one sender
 *     talking to one receiver that can acknowledge each window.
 *   * a payload that fits in one block does not need fragmenting, so the
 *     permission is withdrawn and it goes out as an ordinary frame. One that
 *     does not fit gains an acknowledgement requirement, because that is
 *     what drives the window.
 *
 * The permission is re-read after that rather than remembered, so the
 * withdrawn case falls through to the ordinary request.
 */
u8 af_dataSend(u8 srcEp, epInfo_t *pDstEpInfo, u16 clusterId, u16 cmdPldLen,
               u8 *cmdPld, u8 *pApsCnt)
{
	aps_data_req_t apsDataReq;
	u8 dstAddrMode;

	memset(&apsDataReq, 0, sizeof(aps_data_req_t));

	apsDataReq.src_endpoint = srcEp;

	dstAddrMode = pDstEpInfo->dstAddrMode;
	apsDataReq.dst_addr_mode = dstAddrMode;

	if (dstAddrMode == APS_SHORT_DSTADDR_WITHEP
	   || dstAddrMode == APS_LONG_DSTADDR_WITHEP) {
		apsDataReq.aps_addr.dst_endpoint = pDstEpInfo->dstEp;

		if (dstAddrMode == APS_SHORT_DSTADDR_WITHEP) {
			apsDataReq.aps_addr.dst_short_addr = pDstEpInfo->dstAddr.shortAddr;
		} else {
			memcpy(apsDataReq.aps_addr.dst_ext_addr,
			       pDstEpInfo->dstAddr.extAddr, 8);
		}
	} else if (dstAddrMode == APS_SHORT_GROUPADDR_NOEP) {
		apsDataReq.aps_addr.dst_group_addr = pDstEpInfo->dstAddr.shortAddr;
	} else if (pDstEpInfo->txOptions & APS_TX_OPT_FRAG_PERMITTED) {
		return ZCL_STA_FAILURE;
	}

	apsDataReq.cluster_id = clusterId;
	apsDataReq.profile_id = pDstEpInfo->profileId;
	apsDataReq.tx_options = pDstEpInfo->txOptions;
	apsDataReq.radius = pDstEpInfo->radius;
	apsDataReq.enableNWKsecurity =
	    !(pDstEpInfo->txOptions & APS_TX_OPT_DISABLE_NWK_KEY);
	apsDataReq.useAlias = pDstEpInfo->useAlias;
	apsDataReq.aliasSrcAddr = pDstEpInfo->aliasSrcAddr;
	apsDataReq.aliasSeqNum = pDstEpInfo->aliasSeqNum;

	apsDataReq.apsCnt = aps_get_counter_value();
	*pApsCnt = apsDataReq.apsCnt;

	if (apsDataReq.tx_options & APS_TX_OPT_FRAG_PERMITTED) {
		if (!aps_ib.aps_fragment_payload_size) {
			return ZCL_STA_FAILURE;
		}

		if (apsDataReq.dst_addr_mode == APS_SHORT_GROUPADDR_NOEP) {
			return ZCL_STA_FAILURE;
		}

		if (apsDataReq.dst_addr_mode == APS_SHORT_DSTADDR_WITHEP
		   && ZB_NWK_IS_ADDRESS_BROADCAST(apsDataReq.aps_addr.dst_short_addr)) {
			return ZCL_STA_FAILURE;
		}

		if (cmdPldLen <= aps_ib.aps_fragment_payload_size) {
			apsDataReq.tx_options &= ~APS_TX_OPT_FRAG_PERMITTED;
		} else {
			apsDataReq.tx_options |= APS_TX_OPT_ACK_TX;
		}

		/* The plain request is the unlikely path here. */
		if (likely(apsDataReq.tx_options & APS_TX_OPT_FRAG_PERMITTED)) {
			return apsDataFragmentRequest(&apsDataReq, cmdPld, cmdPldLen);
		}
	}

	return apsDataRequest(&apsDataReq, cmdPld, (u8)cmdPldLen);
}

/*
 * A reassembled fragmented frame has arrived. Find the endpoint it belongs
 * to and hand it over.
 *
 * An endpoint wants the frame if all three of these hold: it is the
 * endpoint the frame is addressed to, it lists the cluster, and it is on
 * the profile -- or the frame is Light Link, which every endpoint answers
 * regardless of its own profile, because touchlink commissioning has to
 * reach a device before either side knows what the other is.
 *
 * A wildcard profile is rewritten to the endpoint's own before the frame
 * goes up, so the handler never sees 0xffff.
 *
 * The buffer is freed here only when nobody took it: no endpoint matched,
 * or the one that did has no receive callback. A frame that is delivered
 * belongs to the callback.
 */
void af_aps_data_fragment_entry(void *arg)
{
	aps_data_ind_t *pApsDataInd = arg;
	af_endpoint_descriptor_t *pEpDesc = af_epDescriptorGet();
	u8 epNum = af_availableEpNumGet();
	u8 i;
	u16 profileId;

	for (i = 0; i < epNum; i++) {
		if (pApsDataInd->dst_ep == pEpDesc[i].ep
		   && af_clsuterIdMatched(pApsDataInd->cluster_id,
		                          pEpDesc[i].correspond_simple_desc)
		   && (af_profileIdMatched(pApsDataInd->profile_id,
		                           pEpDesc[i].correspond_simple_desc)
		       || pApsDataInd->profile_id == LL_PROFILE_ID)) {
			if (!pEpDesc[i].cb_rx) {
				break;
			}

			profileId = pApsDataInd->profile_id;

			if (profileId == WILDCARD_PROFILE_ID) {
				profileId = pEpDesc[i].correspond_simple_desc->app_profile_id;
			}

			pApsDataInd->profile_id = profileId;

			pEpDesc[i].cb_rx(pApsDataInd);

			return;
		}
	}

	ev_buf_free(pApsDataInd);
}

/*
 * Ordinary APS delivery: hand a received frame to the endpoint(s) it is
 * addressed to.
 *
 * Endpoint 0 (the ZDO) is handed the original indication, and only when
 * the profile is 0 (the ZDP profile); otherwise the frame is dropped. Other
 * endpoints receive a newly allocated message: the indication followed by
 * the payload's length and a copy of the payload. A frame addressed to
 * endpoint 255, the broadcast endpoint, goes to every endpoint on a
 * matching profile, each getting a copy of its own; the copy carries the
 * receiving endpoint as its destination endpoint. Profile matching is as
 * in af_aps_data_fragment_entry, including the Light Link and wildcard
 * rules, but there is no cluster-list check on this path.
 *
 * The input buffer always belongs to this function except for the direct
 * ZDO handoff, and is freed on every other path. A unicast endpoint that
 * matches but has no receive callback ends the search, as does a failed
 * copy allocation for a broadcast.
 *
 * The message size is computed in a u8: a payload longer than 255 minus
 * the message header wraps the allocation size, while the payload copy
 * still uses the full 16-bit length. An unfragmented frame fits in one
 * 127-byte PHY frame, so in practice the sum stays below 256.
 */
void af_aps_data_entry(void *arg)
{
	aps_data_ind_t *ind = arg;
	af_endpoint_descriptor_t *endpoints;
	af_incoming_message_t *message;
	af_incoming_message_t *copy;
	u8 count, i, size;
	u16 profile;

	if (ind->dst_ep == ZDO_EP) {
		if (ind->profile_id == 0) {
			af_zdoSimpleDescriptorGet()->cb_rx(ind);
			return;
		}
		zb_buf_free(ind);
		return;
	}

	endpoints = af_epDescriptorGet();
	count = af_availableEpNumGet();
	if (!count) {
		zb_buf_free(ind);
		return;
	}

	size = ind->asduLength + sizeof(af_incoming_message_t);
	message = ev_buf_allocate(size);
	if (!message) {
		zb_buf_free(ind);
		return;
	}
	memcpy(&message->indication, ind, sizeof(aps_data_ind_t));
	message->dataLength = ind->asduLength;
	memcpy(message->data, ind->asdu, ind->asduLength);

	for (i = 0; i < count; i++) {
		if (ind->dst_ep == endpoints[i].ep
		   && (af_profileIdMatched(ind->profile_id,
		                           endpoints[i].correspond_simple_desc)
		       || ind->profile_id == LL_PROFILE_ID)) {
			if (!endpoints[i].cb_rx) {
				break;
			}
			profile = ind->profile_id;
			if (profile == WILDCARD_PROFILE_ID) {
				profile = endpoints[i].correspond_simple_desc->app_profile_id;
			}
			message->indication.profile_id = profile;
			endpoints[i].cb_rx(message);
			goto FREE_INPUT;
		} else if (ind->dst_ep == 255
		           && (af_profileIdMatched(ind->profile_id,
		                                   endpoints[i].correspond_simple_desc)
		               || ind->profile_id == LL_PROFILE_ID)) {
			if (!endpoints[i].cb_rx) {
				continue;
			}
			profile = ind->profile_id;
			if (profile == WILDCARD_PROFILE_ID) {
				profile = endpoints[i].correspond_simple_desc->app_profile_id;
			}
			message->indication.profile_id = profile;
			message->indication.dst_ep = endpoints[i].ep;
			copy = ev_buf_allocate(size);
			if (!copy) {
				break;
			}
			memcpy(copy, message, size);
			endpoints[i].cb_rx(copy);
		}
	}
	ev_buf_free(message);
FREE_INPUT:
	zb_buf_free(ind);
}
