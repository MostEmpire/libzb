/*
 * nwk_cmd.h -- the parsed NWK command.
 *
 * nwkCmd_t is the network layer's parsed form of a NWK command frame's
 * payload (Zigbee specification 3.4): the command identifier and, in a union,
 * one arm per command -- route request, route reply, network status, leave,
 * route record, rejoin request and response, link status, network report and
 * update, and the end device timeout request and response. The receive path
 * parses into it and the command builders fill it before sending. Offsets in
 * the comments are for the packed (-fpack-struct) layout.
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

#ifndef NWK_CMD_H
#define NWK_CMD_H
#include "fw.h"
#include "zb_info.h"             /* capability_info_t */

/*
 * The route record payload (3.4.5), as far as it is read: the relay count
 * and a pointer to the relay list in the frame.
 */
typedef struct {
	u8 *relayList;              /* +4 */
	u8  relayCnt;               /* +8 */
} nwkCmd_routeRecord_t;

/*
 * The route request payload (3.4.1). The options byte is a union so the
 * whole byte can go on the wire in one store.
 */
typedef struct {
	u8  dstIeeeAddr[8];         /* +4  */
	union {
		u8 opts;                    /* +12 */
		struct {
			u8 reservedL          : 3;
			u8 manyToOne          : 2;
			u8 dstIeeeAddrPresent : 1;
			u8 multicast          : 1;
			u8 reservedH          : 1;
		} bf;
	};
	u8  routeReqId;             /* +13 */
	u16 dstAddr;                /* +14 */
	u8  pathCost;               /* +16 */
} nwkCmd_routeReq_t;

/*
 * The network status payload (3.4.3). statusCode is the SDK's
 * nwk_statusCode_t, one byte under -fshort-enums.
 */
typedef struct {
	u16 dstAddr;                /* +4 */
	u8  statusCode;             /* +6 */
} nwkCmd_nwkStatus_t;

/* The route reply payload (3.4.2); it shares the union with the route record. */
typedef struct {
	u8  originatorIeeeAddr[8];  /* +4  */
	u8  responderIeeeAddr[8];   /* +12 */
	u16 originatorAddr;         /* +20 */
	u16 responderAddr;          /* +22 */
	union {
		u8 opts;                    /* +24 */
		struct {
			u8 reservedL                : 4;
			u8 originatorIeeeAddrPresent: 1;
			u8 responderIeeeAddrPresent : 1;
			u8 multicast                : 1;
			u8 reservedH                : 1;
		} bf;
	};
	u8  routeReqId;             /* +25 */
	u8  pathCost;               /* +26 */
} nwkCmd_routeReply_t;

/*
 * The leave command's options octet (3.4.4). The command senders read it as
 * a byte; their callers and handlers also use the bit-field view.
 */
typedef union {
	u8 options;
	struct {
		u8 reserved : 5;
		u8 rejoin : 1;
		u8 request : 1;
		u8 removeChildren : 1;
	};
} nwkCmd_leave_t;

/*
 * One link status entry (3.4.8): a neighbour's short address, then the
 * incoming cost in bits 0-2 and the outgoing cost in bits 4-6.
 */
typedef struct {
	u16 shortAddr;
	u8 incomingCost : 3;
	u8 reserved3 : 1;
	u8 outgoingCost : 3;
	u8 reserved7 : 1;
} nwk_linkStatusEntry_t;       /* 3 */

/*
 * The link status payload: a pointer to the entries and the options octet
 * (entry count, first frame, last frame).
 */
typedef struct {
	nwk_linkStatusEntry_t *entries;
	union {
		u8 options;
		struct {
			u8 entryCount : 5;
			u8 firstFrame : 1;
			u8 lastFrame : 1;
			u8 reserved : 1;
		} bf;
	};
} nwkCmd_linkStatus_t;         /* 5 */

/*
 * The network report payload (3.4.9): the extended PAN id, a pointer to the
 * reported PAN ids, and the options octet (report information count and
 * report command identifier).
 */
typedef struct {
	u8 epid[8];
	u8 *panIds;
	union {
		u8 options;
		struct { u8 reportInfoCnt : 5; u8 reportCmdId : 3; } bf;
	};
} nwkCmd_nwkReport_t;          /* 13 */

/*
 * The network update payload (3.4.10): the extended PAN id, the new PAN id,
 * the options octet (update information count and update command
 * identifier) and the update id.
 */
typedef struct {
	u8 epid[8];
	u16 newPanId;
	union {
		u8 options;
		struct { u8 updateInfoCnt : 5; u8 updateCmdId : 3; } bf;
	};
	u8 updateId;
} nwkCmd_nwkUpdate_t;          /* 12 */

/*
 * A parsed NWK command: the command id, three bytes of padding, and the
 * payload of whichever command it is. The route reply is the largest arm and
 * sets the union's 23 bytes.
 */
typedef struct {
	u8 cmdId;                   /* +0 */
	u8 reserved[3];
	union {
		nwkCmd_routeReq_t    rreq;      /* +4 */
		nwkCmd_nwkStatus_t   nwkStatus; /* +4 */
		nwkCmd_routeRecord_t rrec;      /* +4 */
		nwkCmd_routeReply_t  rrep;      /* +4 */
		nwkCmd_leave_t leave;
		union { u8 capability; capability_info_t capabilityInfo; } rejoinReq;
		struct { u16 nwkAddr; u8 status; } rejoinResp;
		nwkCmd_linkStatus_t linkStatus;
		nwkCmd_nwkReport_t nwkReport;
		nwkCmd_nwkUpdate_t nwkUpdate;
		struct { u8 timeout; u8 configuration; } endDevTimeoutReq;
		struct { u8 status; u8 parentInfo; } endDevTimeoutRsp;
	};
} nwkCmd_t;                    /* 27 */

/*
 * Role names for the same 27-byte parsed-command storage, used by the
 * handlers that build or read one particular command. They are aliases, not
 * views: zeroing one clears all twenty-seven bytes, not just the few the
 * command puts on the air (nwk_endDev_timeout.c), and the rejoin request's
 * two transmitted bytes are not adjacent in it, which is why nwk_join.c copies
 * them out one at a time.
 */
typedef nwkCmd_t nwk_rejoinReqCmd_t;
typedef nwkCmd_t nwk_endDevTimeoutReqCmd_t;

#endif /* NWK_CMD_H */
