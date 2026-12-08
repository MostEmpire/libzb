/*
 * nwk_pending.h -- layouts of a parked transmission and of a cached frame.
 *
 * A unicast that has to wait for a route discovery is parked in nwk_pend.c's
 * table as an nwk_txDataPendEntry_t, holding a cached copy of the frame laid
 * out as an nwk_txDataCache_t. nwk_brc.c uses the same cached-frame layout
 * for a queued broadcast. nwk_pend.h declares the table and its functions.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements, and the SDK's zigbee/nwk/includes/nwk.h, whose
 *   declarations this file restates)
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

#ifndef NWK_PENDING_H
#define NWK_PENDING_H
#include "fw.h"
#include "nwk_frame.h"           /* nwk_hdr_t */

/*
 * One parked transmission, as declared in the SDK's nwk.h.
 * nwkTxDataPendTabEntryCreate stores the buffer at +0 and the two addresses
 * at +4 and +6; nwkTxDataPendTabEntryRtDiscFind matches on the destination
 * at +6 and the route request id at +10.
 *
 * Bit 7 of +11 (used) is the slot being in use: nwkTxDataPendTabEntryCreate
 * skips a slot that has it set, and nwkTxDataPendTabEntryClear refuses to
 * release one that does not.
 *
 * Bit 6 (needRouteDisc) says a route discovery is running for this frame.
 * nwk_fwdPacket sets it as soon as nwkRouteDiscEntryDstFind hands back the
 * discovery, and copies that discovery's routeReqId into +10 -- which is what
 * nwkTxDataPendTabEntryRtDiscFind's second argument matches against.
 * nwkDiscDataPendSend clears the bit when the frame finally goes out.
 *
 * The low six bits count down the entry's remaining lifetime.
 */
typedef struct {
	void *srcBuf;               /* +0  */
	u16 srcAddr;                /* +4  */
	u16 dstAddr;                /* +6  */
	u8  handle;                 /* +8  */
	u8  seqNum;                 /* +9  */
	u8  routeReqId;             /* +10 */
	union {
		u8 flags;                   /* +11 */
		struct {
			u8 expirationTime : 6;
			u8 needRouteDisc  : 1;
			u8 used           : 1;
		} bf;
	};
} nwk_txDataPendEntry_t;       /* 12 */

/*
 * The cached frame, laid over the front of a buffer: a length byte, the
 * payload pointer, and the network header. Everything after it is the payload
 * the pointer points into, which is why a copy has to rebase the pointer
 * rather than just duplicate it.
 *
 * nwkTxDataPendTabEntryAdd fills one and nwkTxDataCachePacketCopy copies it
 * (nwk_pend.c); nwk_brc.c builds the same thing for a queued broadcast in
 * nwkBrcTimerStart and reads it back in nwkMsgSendCb and from a
 * nwkTxDataCachePacketCopy in nwkBrcMsgAllDevicesCb.
 */
typedef struct {
	u8  dataLen;                /* +0  */
	u8 *pData;                  /* +1, unaligned */
	nwk_hdr_t nwkHdr;           /* +5  */
} nwk_txDataCache_t;           /* 37 */
#endif /* NWK_PENDING_H */
