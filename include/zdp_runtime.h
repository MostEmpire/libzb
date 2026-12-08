/*
 * zdp_runtime.h -- the ZDP services' working state.
 *
 * The records zdp_services.c keeps between calls: the Mgmt_NWK_Update_req
 * being worked through (zdo_nur), the table of callbacks waiting for a ZDP
 * response (zdp_cbl), and the end-device bind rendezvous (ed_binding_ctx)
 * with its timer. Sizes and offsets are the packed TC32 layouts.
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

#ifndef ZDP_RUNTIME_H
#define ZDP_RUNTIME_H
#include "fw.h"

/* Slots in the pending-response table zdp_cbl. */
#define ZDP_CB_LIST_NUM 4

/*
 * zdo_nur -- the Mgmt_NWK_Update_req this device is working through. Nine
 * bytes, the size of the request's over-the-air payload.
 *
 * The tail is a working record, not the wire order. On the air the request
 * carries nwkUpdateId and the manager address after scanCount; here
 * zdo_mgmNwkUpdateIndicate stores a halfword at +6 and a byte at +8, and
 * zdo_nwkUpdateNotifyRespSend reads them back the same way, using the
 * halfword as the address to answer and the byte as the ZDP sequence number.
 *
 * The head is zdp.h's zdo_mgmt_nwk_update_req_t, two plain fields as the SDK
 * has them; they are also the five bytes zdo_start_ed_scan copies, byte by
 * byte, into the NLME-ED-SCAN.request it posts.
 */
typedef struct {
	u32 scanChannels;               /* +0 */
	u8  scanDuration;               /* +4 */
	u8  scanCount;                  /* +5 */
	u16 nwkManagerAddr;             /* +6, response destination */
	u8  seqNum;                     /* +8 */
} zdo_nwkUpdateReq_t;              /* 9, working record rather than wire order */

/*
 * One entry of the pending-response list (the SDK's zdp.h callback list).
 * There are four slots, filled round-robin by the write index beside the
 * table (zdpCblWptr), so a fifth outstanding request overwrites the oldest
 * rather than being refused.
 */
typedef struct {
	void (*cb)(void *buf);          /* +0 */
	u16 tsn;                        /* +4 */
	u8  unusedRegistrationMarker;   /* +6, set to 1 on registration; no reader */
	u8  used;                       /* +7 */
} zdp_cb_entry_t;                  /* 8 */

/*
 * The end-device bind rendezvous (Zigbee spec 2.4.3.2.1,
 * End_Device_Bind_req). Two devices have to ask within a window of each
 * other, so the first one's request is parked in ed_binding_ctx until the
 * second arrives or the timer gives up. Fifty bytes, cleared as a whole when
 * either happens.
 *
 * The matcher does not bound its index into matchedCluster: a seventeenth
 * matching cluster is written over matchedCnt and unusedTail.
 */
typedef struct {
	void *pBuf;                     /* +0, first request, kept until matched or timed out */
	u16 addr1;                      /* +4 */
	u8  ep1;                        /* +6 */
	u8  firstSrcCnt;                /* +7, matched clusters sourced by the first device */
	u8  unusedBeforeSecondDevice[4];/* +8, only ever cleared */
	u16 addr2;                      /* +12 */
	u8  ep2;                        /* +14 */
	u8  secondSrcCnt;               /* +15 */
	u16 matchedCluster[16];         /* +16, index not bounded by the matcher */
	u8  matchedCnt;                 /* +48 */
	u8  unusedTail;                 /* +49, cleared with the rest */
} ed_binding_ctx_t;                /* 50 */

/*
 * Defined in zdp_services.c, which is also the only reader and sees the
 * three structures through aligned(4) views of its own.
 */
#include "ev_timer_model.h"
extern zdo_nwkUpdateReq_t zdo_nur;
extern zdp_cb_entry_t zdp_cbl[ZDP_CB_LIST_NUM];
extern ed_binding_ctx_t ed_binding_ctx;
extern ev_timer_event_t *zdo_bind_timer_event;

/*
 * The pending-response entry waiting for this transaction sequence number,
 * or null.
 */
zdp_cb_entry_t *zdo_cb_exist(u16 tsn);

#endif /* ZDP_RUNTIME_H */
