/*
 * aps_rx.h -- the APS receive path: parsed header and entry points.
 *
 * The APS header as the receiver parses it, the layout of a receive buffer
 * once NWK has handed it up, and the receive-side functions of aps.c and
 * aps_data.c: header parsing, command and group delivery, the indication
 * built for the application framework, acknowledgements and duplicate
 * rejection.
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

#ifndef APS_RX_H
#define APS_RX_H
#include "fw.h"
#include "nwk_nlme_types.h"     /* nlde_data_ind_t */

/*
 * The APS header (Zigbee spec 2.2.5.1) as the receiver has parsed it,
 * fifteen bytes sitting twenty bytes into the receive buffer.
 *
 * The field at +6 is a union and the frame control says which half: with the
 * group delivery mode it is a two-byte group address and with any other it
 * is a one-byte destination endpoint. That is the shape of the APS header
 * itself, where the two occupy the same position and are mutually exclusive.
 *
 * aps_hdr_parse (aps.c) clears all fifteen bytes before writing any, so
 * every field a given frame type does not carry reads as zero. The parser
 * writes neither +0 nor +4. aps_interPanDataIndCb stores the parser's return
 * value, the header length, into +0. +4 is the source short address, which
 * the receive path fills in before the header reaches the parser and which
 * aps_indPrimBuild copies into the indication.
 */
typedef struct {
	u8  hdrLen;                 /* +0  */
	u8  frameControl;           /* +1  */
	u8  apsCounter;             /* +2  */
	u8  srcEndpoint;            /* +3  */
	u16 srcAddr;                /* +4  */
	union {
		u8  dstEndpoint;        /* +6  unicast and broadcast */
		u16 groupId;            /* +6  group addressing */
	};
	u16 clusterId;              /* +8  */
	u16 profileId;              /* +10 */
	u8  blockControl;           /* +12 fragmentation, extended header */
	u8  blockNumber;            /* +13 */
	u8  ackBitfield;            /* +14 acknowledgements only */
} aps_hdr_t;                   /* 15 */

/* A receive buffer: the NLDE-DATA.indication, then the parsed header at 20. */
typedef struct {
	nlde_data_ind_t network;
	u8 reserved[2];
	aps_hdr_t header;
} aps_rx_frame_t;

/* aps.c */
u8   aps_hdr_parse(u8 *pFrame, aps_hdr_t *pHdr);
void aps_command_handle(void *arg);
void aps_deliver_group_msg(void *arg);
void aps_process_group_addressed_packet(void *pBuf);

/* aps_data.c */
void aps_data_indication_process(void *arg);

/* aps_data.c, the receive side. */
/*
 * Whether any duplicate-rejection timer is still running (the SDK's own
 * spelling); aps_data.c arms it.
 */
extern u8 apsDupliateCheckFlag;
void tl_apsDataIndRegister(void (*cb)(void *arg));
/*
 * The PAN the last inter-PAN frame came from, which is the PAN a touchlink
 * answer has to go back to (nwk_data.c).
 */
extern u16 dstPanID;
void aps_nwk_data_indication_cb(void *arg);
void aps_interPanDataIndCb(void *arg);
void aps_indPrimBuild(void *arg);
u8   aps_ack_send(void *arg, u8 ackBitfield);
void apsDuplicatePeriodic(void);

#endif /* APS_RX_H */
