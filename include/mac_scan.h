/*
 * mac_scan.h -- the MLME-SCAN service: its working state and primitives.
 *
 * Energy-detect, active and orphan scans (IEEE 802.15.4-2006, 7.5.2.1)
 * are run by libzb/mac_scan.c, one channel at a time from a timer. This
 * header has the scan's working state, the MLME-SCAN.request and
 * MLME-SCAN.confirm primitives as tl_zb_mac.h lays them out, and the
 * functions other MAC units call while a scan is under way.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a and zigbee/mac/includes/tl_zb_mac.h of the Telink Zigbee
 *   SDK, whose behaviour and declarations this file re-implements)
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

#ifndef MAC_SCAN_H
#define MAC_SCAN_H
#include "fw.h"
#include "mac_primitives.h"
#include "mac_receive.h"

/*
 * g_macEdScanChannel when no energy detect is in progress. The channel a
 * detect is running on is kept apart from the scan cursor, g_macScanChannel,
 * because the reading is collected on the next pass, by which time the
 * cursor has moved on.
 */
#define MAC_SCAN_ED_CHANNEL_NONE 0xff

/* tl_zb_mac.h's zb_mac_scan_type_e value for a passive scan. */
#define PASSIVE_SCAN 2

/* The scan's working state, g_macScanParam. */
typedef struct {
	void *timer;                /* +0  */
	void *pReq;                 /* +4  */
	u32 scanChannels;           /* +8  */
	u8 scanType;                /* +12 */
	u8 currentChannel;          /* +13, last channel actually tuned */
	u8 savedChannel;            /* +14 */
	u8 scanDuration;            /* +15, the request's, 0..14 */
	u8 orphanScanDone;          /* +16 */
	u8 activeScanListCnt;       /* +17 */
	u8 savedTrxState;           /* +18 */
} mac_scan_param_t;             /* 19 */

/* MLME-SCAN.request. The request is rewritten in place as the confirm. */
typedef struct {
	u32 scanChannels;           /* +0 */
	u8 scanType;                /* +4 */
	u8 scanDuration;            /* +5 */
	u8 channelPage;             /* +6 */
	mac_security_t sec;         /* +7 */
} zb_mac_mlme_scan_req_t;        /* 18 */

/*
 * MLME-SCAN.confirm. The optional PAN-descriptor arm of the result list
 * makes the SDK type 224 bytes, but this router records active-scan
 * candidates in its neighbour table instead. The confirm is written over the
 * request at the start of a 208-byte pool buffer (zb_buf_t: a 192-byte
 * payload slot, then the buffer header), which does not hold the whole arm;
 * only the 8-byte header and the energy values actually present (at most 16)
 * are written. Do not clear or copy sizeof(this type) of a buffer: the
 * type's size is not the allocation's.
 */
typedef struct {
	u8 status;                  /* +0 */
	u8 scanType;                /* +1 */
	u8 channelPage;             /* +2, left as it was by the scan */
	u8 resultListSize;          /* +3 */
	u32 unscannedChannels;      /* +4, left as it was by the scan */
	union {
		u8 energyDetectList[16];
		mac_panDesc_t panDescList[6];
	} resultList;                /* +8 */
} zb_mac_mlme_scan_conf_t;       /* 224 */

/* libzb/mac_scan.c */
void tl_zbMacActiveScanListAdd(void *arg);
void tl_zbMacOrphanScanStatusUpdate(void);
s32  tl_zbMacScanRunning(void *arg);

#endif /* MAC_SCAN_H */
