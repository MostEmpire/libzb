/*
 * nwk_frame.h -- the parsed NWK frame header.
 *
 * The network header as the network layer works with it (the SDK's nwk.h
 * types): the frame control field, the multicast control octet, the source
 * route subframe and the parsed header that holds them. nwkHdrParse and
 * nwkHdrBuilder (nwk.c) convert between this form and the wire format of the
 * Zigbee specification's NWK frame header (3.3.1).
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

#ifndef NWK_FRAME_H
#define NWK_FRAME_H
#include "fw.h"

/* The NWK frame control field, two bytes in wire order (3.3.1.1). */
typedef struct {
	u8 frameType : 2;
	u8 protocolVer : 4;
	u8 discRoute : 2;
	u8 multicastFlg : 1;
	u8 security : 1;
	u8 srcRoute : 1;
	u8 dstIEEEAddr : 1;
	u8 srcIEEEAddr : 1;
	u8 endDevInitiator : 1;
	u8 reserved : 2;
} nwkFrameCtrl_t;              /* 2 */

/* The multicast control octet (3.3.1.8). */
typedef struct {
	u8 multicastMode : 2;
	u8 nonmemberRadius : 3;
	u8 maxNonmemberRadius : 3;
} nwkMcastCtrl_t;              /* 1 */

/*
 * The source route subframe (3.3.1.9): the relay count, the index of the
 * next relay, and the relay list -- a pointer into the frame it was parsed
 * from, two bytes per relay.
 */
typedef struct {
	u8  relayCnt;               /* +0 */
	u8  relayIdx;               /* +1 */
	u8 *relayList;              /* +2 */
} srcRouteSubframe_t;          /* 6 */

/* The parsed network header, not the wire format. */
typedef struct {
	u16 dstAddr;                /* +0  */
	u16 srcAddr;                /* +2  */
	nwkFrameCtrl_t frameControl;/* +4  */
	u8  radius;                 /* +6  */
	u8  seqNum;                 /* +7  */
	u8  dstIeeeAddr[8];         /* +8  */
	u8  srcIeeeAddr[8];         /* +16 */
	nwkMcastCtrl_t mcastControl;/* +24 */
	u8  frameHdrLen;            /* +25 */
	srcRouteSubframe_t srcRouteSubframe;    /* +26 */
} nwk_hdr_t;                   /* 32 */

#endif /* NWK_FRAME_H */
