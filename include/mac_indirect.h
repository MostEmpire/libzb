/*
 * mac_indirect.h -- the types of MAC indirect transmission.
 *
 * A parent holds frames for a child that sleeps with its receiver off; the
 * child polls with a data request command and the parent then sends what it
 * holds (IEEE 802.15.4-2006, 7.5.6.3). This header has the poll primitives,
 * the addressing of a data request command, and the descriptors of a frame
 * parked on the pending queue. Types only; they are shared by the MAC
 * (mac_associate.c, mac_cr_coordinator.c, mac_data.c, mac_indirect_data.c,
 * mac_mlme.c) and NWK (nwk_join.c, nwk_nlme.c).
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/mac/includes/tl_zb_mac.h, whose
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

#ifndef MAC_INDIRECT_H
#define MAC_INDIRECT_H
#include "fw.h"
#include "mac_receive.h"            /* tl_zb_addr_t */

/*
 * tl_zb_mac.h's MLME-POLL.request: ask the coordinator for anything it is
 * holding for this device. The coordinator address is the eight-byte
 * short/extended union; nwk_join.c fills only its short half because the
 * mode it sets says short.
 */
typedef struct {
	u16 coordPanId;             /* +0  */
	tl_zb_addr_t coordAddr;     /* +2  */
	u8  coordAddrMode;          /* +10 */
} mac_mlme_poll_req_t;         /* 11 */

/*
 * tl_zb_mac.h's MLME-POLL.indication, produced by mac_indirect_data.c and
 * consumed by nwk_nlme.c. It is written over the front of the receive
 * indication that announced the data request: the polling device's address
 * arrives in that indication's srcAddr (+10) and srcAddrMode (+18) and is
 * moved to +1 and +0.
 */
typedef struct {
	u8  addrMode;               /* +0 */
	tl_zb_addr_t devAddr;       /* +1, unaligned */
} mac_mlme_poll_ind_t;         /* 9 */

/*
 * tl_zb_mac.h's zb_mlme_data_req_cmd_t: the addressing a MAC data request
 * command frame goes out with. Both senders build one on the stack;
 * tl_zbMacMlmeDataRequestCmdSend puts the two modes straight into the frame
 * control -- destination at bits 10 and 11, source at 14 and 15 -- and
 * copies the two addresses into the header. The SDK types the addresses as
 * tl_zb_addr_t; they are the equivalent eight-byte arrays here.
 *
 * cbType is set to zero by tl_zbReadyToPullParentForAssoRsp and to one by
 * the poll path in mac_mlme.c. By its SDK name it selects which confirm
 * path the data request is answered on, but nothing reads it, including
 * tl_zbMacMlmeDataRequestCmdSend.
 */
typedef struct {
	u8 srcAddrMode;             /* +0  */
	u8 dstAddrMode;             /* +1  */
	u8 srcAddr[8];              /* +2  */
	u8 dstAddr[8];              /* +10 */
	u8 cbType;                  /* +18 */
} zb_mlme_data_req_cmd_t;      /* 19 */

/*
 * tl_zb_mac.h: who a pending frame is held for, in proj/common/types.h's
 * addr_t layout (eight address bytes, then the mode). Nine bytes, passed by
 * value to macDataPending and so carried in three argument registers.
 */
typedef struct {
	u8 extAddr[8];              /* +0 */
	u8 addrMode;                /* +8 */
} mac_pendAddr_t;              /* 9, three registers */

/*
 * The head of a parked frame's buffer: where the built frame is and how many
 * bytes it has. No SDK header declares a type for it.
 *
 * Writers: tl_zbMacAssociateResponseHandler (over the first five bytes of
 * the association response once the frame is built), mac_data.c (over the
 * first five bytes of an MCPS-DATA.request queued for indirect transmission;
 * bytes 5..7 keep the rest of srcAddr.addr and the fields from the mode at
 * +8 on stay usable) and tl_zbMacMlmeBeaconCmdSend (at the head of
 * zb_buf_t.buf for a delayed send). Readers: mac_indirect_data.c's poll
 * handler and tl_zbMacPacketDelaySend. In the delayed-send buffer the frame
 * itself sits at the tail of the same 192-byte slot, where tl_bufInitalloc
 * places it; the bytes in between are unused.
 */
typedef struct {
	u8 *pData;                  /* +0, fetched byte-wise */
	u8  len;                    /* +4 */
} mac_pendingTx_t;             /* 5 */

/*
 * The pending-data queue entry: a frame held for a sleeping child until it
 * polls. It is a linked-list node: tl_zbMacPendingDataSearch walks it by the
 * pointer at +0, and the address it is held for is at +8 with the mode that
 * says how many of those eight bytes count. mac_indirect_data.c owns the
 * queue and its states (MAC_PENDING_STATE_*); the transmit path (mac_tx.h)
 * carries a pointer to the entry a frame was sent for.
 */
typedef struct mac_pendingEntry_s {
	struct mac_pendingEntry_s *next;    /* +0  */
	u8 *pBuf;                   /* +4  */
	u8  addr[8];                /* +8  */
	u8  addrMode;               /* +16 */
	u8  expiry;                 /* +17 */
	u8  extExpiryCnt;           /* +18 */
	u8  state;                  /* +19 */
	u8  status;                 /* +20 */
} mac_pendingEntry_t;           /* 21 */

#endif /* MAC_INDIRECT_H */
