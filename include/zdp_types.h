/*
 * zdp_types.h -- the ZDP request and response layouts shared between units.
 *
 * zdo_req_t is the descriptor of an outgoing ZDP request (destination,
 * cluster, payload, response callback, transaction sequence number) that
 * zdo_send_req and zdp_data_send (zdp_services.h) consume. The other
 * structures are the bodies of individual ZDP commands, with the SDK's
 * zigbee/zdo/zdp.h names: NWK_addr_req/rsp, IEEE_addr_req, Match_Desc_req,
 * End_Device_Bind_req and System_Server_Discovery_req. Offsets describe the
 * target ABI: packed structures and 32-bit pointers.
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

#ifndef ZDP_TYPES_H
#define ZDP_TYPES_H
#include "fw.h"

#include "aps_indication.h"              /* 35 */

/* zdp.h's MAX_RSPNUM: the associated devices one NWK_addr_rsp lists. */
#define ZDO_MAX_RSPNUM              6

/*
 * zdp.h's limit for one cluster list, and the most endpoints a match
 * response carries. zdo_matchDescriptorIndicate only enforces twice it,
 * across both lists together.
 */
#define MAX_REQUESTED_CLUSTER_NUMBER    8

/* A Match_Desc_req's two lists share one array of this many entries. */
#define ZDP_MATCH_DESC_MAX_CLUSTERS     (2 * MAX_REQUESTED_CLUSTER_NUMBER)

typedef struct {
	u8   *pPayload;             /* +0  */
	void *pBuf;                 /* +4  the slot the payload was carved from */
	union {
		u16 dstAddr;            /* +8, short destination */
		u8  dstExtAddr[8];      /* +8, extended destination */
	};
	u16   clusterId;            /* +16 */
	u8    payloadLen;           /* +18 */
	/*
	 * How the destination above was supplied: zero means the two bytes of
	 * dstAddr, one means eight bytes of dstExtAddr to copy whole. The frame
	 * goes out short-addressed either way -- zdo_send_req sets the same
	 * addressing mode in both cases and only the amount copied differs. The
	 * rest of the union is ignored for a short address. Any other value
	 * leaves the destination unset entirely.
	 */
	u8    dstAddrLong;          /* +19 */
	void *pCb;                  /* +20 the response callback, or null */
	u8    seqNum;               /* +24, the ZDP transaction sequence number */
} zdo_req_t;                   /* 25 */

/*
 * zdp.h's zdo_nwk_addr_req_t, the body of an NWK_addr_req: the extended
 * address to resolve, the request type (0 single, 1 extended) and the start
 * index into the associated device list, which only the extended form uses.
 * aps_data.c builds one to find a cached transmit's short address;
 * zdp_services.c decodes the ones that arrive. Ten bytes:
 * zdo_addr_req_type is one byte under -fshort-enums.
 */
typedef struct {
	u8 ieee_addr_interest[8];   /* +0 */
	u8 req_type;                /* +8 */
	u8 start_index;             /* +9 */
} zdo_nwk_addr_req_t;          /* 10 */

/*
 * zdp.h's NWK_addr_rsp. Twenty-six bytes. zdp_services.c keeps the whole of
 * it as a local even though only three fields are touched, and aps_data.c
 * reads only the head of an arriving one, never past +12.
 */
typedef struct {
	u8  seq_num;                /* +0  */
	u8  status;                 /* +1  */
	u8  ieee_addr_remote[8];    /* +2  */
	u16 nwk_addr_remote;        /* +10 */
	u8  num_assoc_dev;          /* +12 */
	u8  start_index;            /* +13 */
	u16 nwk_addr_assoc_dev_lst[ZDO_MAX_RSPNUM];     /* +14 */
} zdo_nwk_addr_resp_t;         /* 26 */

/*
 * zdp.h's body of a Match_Desc_req. Both lists share one array, the input
 * list first and the output list straight behind it, so between them they
 * may name at most 2 * 8 clusters. The same structure serves three ways:
 * what a caller hands zb_zdoMatchDescReq, what zdp_data_send serialises
 * (only the counts' worth of the array is read), and the record
 * zdo_matchDescriptorIndicate decodes an arriving request into.
 */
typedef struct {
	u16 nwk_addr_interest;      /* +0  */
	u16 profile_id;             /* +2  */
	u8  num_in_clusters;        /* +4  */
	u8  num_out_clusters;       /* +5  */
	u16 cluster_list[ZDP_MATCH_DESC_MAX_CLUSTERS];         /* +6 */
} zdo_match_descriptor_req_t;  /* 38 */

/*
 * zdp.h's body of an End_Device_Bind_req as the caller hands it in:
 * fixed-size cluster lists, of which only the counts' worth go on the air.
 */
typedef struct {
	u16 binding_target;         /* +0  */
	u16 profile_id;             /* +2  */
	u8  src_ext_addr[8];        /* +4  */
	u16 in_cluster_lst[MAX_REQUESTED_CLUSTER_NUMBER];   /* +12 */
	u16 out_cluster_lst[MAX_REQUESTED_CLUSTER_NUMBER];  /* +28 */
	u8  src_endpoint;           /* +44 */
	u8  num_in_clusters;        /* +45 */
	u8  num_out_clusters;       /* +46 */
} zdo_edBindReq_t;             /* 47 */

/* zdp.h's body of a System_Server_Discovery_req: the server mask. */
typedef struct {
	u16 server_mask;            /* +0 */
} zdo_system_server_discovery_req_t;   /* 2 */

/* zdp.h's body of an IEEE_addr_req. */
typedef struct {
	u16 nwk_addr_interest;      /* +0 */
	u8  req_type;               /* +2 */
	u8  start_index;            /* +3 */
} zdo_ieee_addr_req_t;          /* 4 */

#endif /* ZDP_TYPES_H */
