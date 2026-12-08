/*
 * nwk_nlme_types.h -- the NLDE and NLME service primitives.
 *
 * These are the structures the network layer and the layers above it hand
 * each other in pool buffers. The SDK's zigbee/nwk/includes/nwk.h names every
 * one of them, and every field name below is the SDK's.
 *
 * Types only. No object is declared here, so no unit inherits an alignment
 * promise from this header (zb_info.h explains why that matters).
 *
 * Every primitive is packed (-fpack-struct), so the offsets in the comments
 * are byte offsets; `bool' is fw.h's u8, and the [8] arrays are the SDK's
 * extAddr_t (EXT_ADDR_LEN), spelt as a literal because that macro is still
 * defined file by file.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/nwk/includes/nwk.h, whose declarations
 *   this file restates)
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

#ifndef NWK_NLME_TYPES_H
#define NWK_NLME_TYPES_H

#include "fw.h"
#include "zb_info.h"             /* capability_info_t */

/*
 * How a join is to be made (nwk.h). The method is an enum, and -fshort-enums
 * makes it one byte.
 */
typedef enum {
	NLME_REJOIN_METHOD_ASSOCIATION    = 0x00,
	NLME_REJOIN_METHOD_DIRECT         = 0x01,
	NLME_REJOIN_METHOD_REJOIN         = 0x02,
	NLME_REJOIN_METHOD_CHANGE_CHANNEL = 0x03
} rejoinNwk_method_t;

/*
 * NLDE-DATA.confirm. The network layer answers a data request with one of
 * these, written into the buffer that carried the request. The byte at +4 is
 * the status and the byte at +5 the handle: nwkDiscDataPendClear, for one,
 * passes 0xd0 (ROUTE_DISCOVERY_FAILED) as the status.
 */
typedef struct {
	u32 txTime;                 /* +0 */
	u8  status;                 /* +4 */
	u8  nsduHandle;             /* +5 */
} nlde_data_cnf_t;             /* 6 */

/* NLDE-DATA.indication. */
typedef struct {
	u8 *nsdu;                   /* +0  */
	u8  nsduLen;                /* +4  */
	u8  dstAddrMode;            /* +5  */
	bool securityUse;           /* +6  */
	u8  lqi;                    /* +7  */
	u16 dstAddr;                /* +8  */
	u16 srcAddr;                /* +10 */
	u32 rxTime;                 /* +12 */
	u16 srcMacAddr;             /* +16 */
} nlde_data_ind_t;             /* 18 */

/*
 * NLME-NETWORK-DISCOVERY.request. Channel mask then duration, the
 * same five bytes zdo_start_ed_scan copies for an energy scan.
 */
typedef struct {
	u32 scanChannels;           /* +0 */
	u8  scanDuration;           /* +4 */
} nlme_nwkDisc_req_t;          /* 5 */

/*
 * NLME-NETWORK-FORMATION.request. The distributed-network address
 * at +4 is the one field a centralised formation never writes, which is why
 * zb_nwkFormationReq leaves those two bytes alone.
 */
typedef struct {
	u32  scanChannels;          /* +0  */
	u16  distributedNwkAddr;    /* +4  */
	bool distributedNetwork;    /* +6  */
	bool batteryLifeExt;        /* +7  */
	u8   scanDuration;          /* +8  */
	u8   beaconOrder;           /* +9  */
	u8   superframeOrder;       /* +10 */
} nlme_nwkFormation_req_t;     /* 11 */

/*
 * NLME-NETWORK-FORMATION.confirm, and NLME-START-ROUTER.confirm. Both are one byte over the front of the same
 * buffer the MAC confirm arrived in, which is why nwk.c copies the status from
 * one view to the other even though the two offsets coincide -- the buffer is
 * being handed on as a different primitive, and writing the field is what
 * says so.
 */
typedef struct {
	u8 status;                  /* +0 */
} nlme_nwkFormation_cnf_t;     /* 1 */

/* NLME-START-ROUTER.request, and its confirm. */
typedef struct {
	u8   beaconOrder;           /* +0 */
	u8   superframeOrder;       /* +1 */
	bool batteryLifeExt;        /* +2 */
} nlme_startRouter_req_t;      /* 3 */

typedef struct {
	u8 status;                  /* +0 */
} nlme_startRouter_cnf_t;      /* 1 */

/*
 * NLME-ED-SCAN.request. The same five bytes as the discovery
 * request above, and a different primitive: zdo_start_ed_scan builds this one
 * and tl_zbNwkNlmeEDScanRequestHandler turns it into an energy scan, where a
 * discovery request becomes an active scan.
 */
typedef struct {
	u32 scanChannels;           /* +0 */
	u8  scanDuration;           /* +4 */
} nlme_edScan_req_t;           /* 5 */

/*
 * NLME-DIRECT-JOIN.request. zb_nwkDirectJoin takes it by value, so its
 * eleven bytes arrive in r0-r2 and are spilled to the stack there;
 * nwk_join.c reads the fields.
 */
typedef struct {
	u8  deviceAddr[8];                 /* +0  */
	u16 nwkAddr;                        /* +8  the SDK notes: not in the spec */
	capability_info_t capabilityInfo;   /* +10 */
} nlme_directJoin_req_t;               /* 11 */

/*
 * NLME-LEAVE.request: an address, and two flags. An all-zero
 * address means "this device itself", which is what makes a cleared request a
 * self-leave rather than an instruction to a child. The two flags are whole
 * bytes here where the over-the-air leave command packs them into one, which
 * is why zdp_services.c unpacks them on the way across.
 */
typedef struct {
	u8   deviceAddr[8];                /* +0 */
	bool removeChildren;                /* +8 */
	bool rejoin;                        /* +9 */
} nlme_leave_req_t;                    /* 10 */

/*
 * NLME-LEAVE.indication. What the layer above is told when somebody
 * else has left: the device that is leaving, and whether it means to come back.
 */
typedef struct {
	u8   deviceAddr[8];                /* +0 */
	bool rejoin;                        /* +8 */
} nlme_leave_ind_t;                    /* 9 */

/* NLME-LEAVE.confirm -- also the shape a factory reset is reported in. */
typedef struct {
	u8 deviceAddr[8];                  /* +0 */
	u8 status;                          /* +8 */
} nlme_leave_cnf_t;                    /* 9 */

/*
 * NLME-NWK-STATUS.indication, which zdo_nlme_status_indication
 * takes. Besides the network layer's own reports, both security units build
 * one over the front of a frame they could not secure or decrypt
 * (ss_apsSecureFrame, ss_nwkDecryptFrame) and post the buffer up as it.
 * The SDK's status is nwk_statusCode_t, one byte under -fshort-enums.
 */
typedef struct {
	u16 nwkAddr;                /* +0 */
	u8  status;                 /* +2 */
} nlme_nwkStatus_ind_t;        /* 3 */

/* NLME-SYNC.confirm. One byte. */
typedef struct {
	u8 status;                  /* +0 */
} nlme_sync_cnf_t;             /* 1 */

/*
 * NLME-SET.request. nibAttr is the SDK's nib_attribute_t, one byte under
 * -fshort-enums (sdk_nwk.h NIB_ATTRIBUTE_*).
 */
typedef struct {
	u8  *nibAttrVal;            /* +0 */
	u16 nibAttrLen;             /* +4 */
	u8  nibAttr;                /* +6 */
} nlme_set_req_t;              /* 7 */

/*
 * NLME-ROUTE-DISCOVERY.request, which nwkRouteDiscStart and
 * nwkRouteReqConcentInitiation take.
 */
typedef struct {
	u16 dstAddr;                /* +0 */
	u8  dstAddrMode;            /* +2 */
	u8  radius;                 /* +3 */
	u8  noRouteCache;           /* +4 */
} nlme_routeDisc_req_t;

/*
 * NLME-JOIN.indication, handed up to the ZDO in the buffer the join response
 * went out in (nwk_join.c builds it for both an association and a rejoin;
 * zdo_nwk_manager.c consumes it).
 */
typedef struct {
	u8  extAddr[8];                     /* +0  */
	u16 nwkAddr;                        /* +8  */
	capability_info_t capabilityInfo;   /* +10 */
	rejoinNwk_method_t rejoinNwk;       /* +11 */
	bool secureRejoin;                  /* +12 */
} nlme_join_ind_t;                      /* 13 */

#endif /* NWK_NLME_TYPES_H */
