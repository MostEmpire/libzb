/*
 * af_types.h -- the application framework's endpoint types.
 *
 * epInfo_t, the destination of an outgoing application frame, and
 * af_endpoint_descriptor_t, one entry of the registered-endpoint table, as
 * the SDK's zb_af.h lays them out. Types only. The short/extended address
 * union, tl_zb_addr_t, is mac_receive.h's.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/af/zb_af.h, whose declarations this file
 *   restates)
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

#ifndef AF_TYPES_H
#define AF_TYPES_H
#include "fw.h"
#include "mac_receive.h"            /* tl_zb_addr_t */
#include "af_simple_descriptor.h"   /* af_simple_descriptor_t */

/*
 * The destination endpoint descriptor: where a frame is going and how it
 * should get there. Eighteen bytes packed.
 *
 * Which member of dstAddr is live is decided by dstAddrMode. txOptions is the
 * SDK's aps_tx_options, a one-byte enum under -fshort-enums; bit 7 routes the
 * frame out inter-PAN (zcl_interpan.c).
 */
typedef struct {
	tl_zb_addr_t dstAddr;       /* +0  */
	u16  profileId;             /* +8  */
	u16  aliasSrcAddr;          /* +10 */
	bool useAlias;              /* +12 */
	u8   aliasSeqNum;           /* +13 */
	u8   dstAddrMode;           /* +14 */
	u8   dstEp;                 /* +15 */
	u8   txOptions;             /* +16 */
	u8   radius;                /* +17 */
} epInfo_t;                    /* 18 */

/* The two per-endpoint callbacks. */
typedef void (*af_endpoint_cb_t)(void *p);
typedef void (*af_dataCnf_cb_t)(void *p);

/*
 * One registered endpoint. The ZDO lives on endpoint 0 and has a descriptor
 * of its own outside the registered table.
 */
typedef struct {
	af_endpoint_cb_t cb_rx;     /* +0  a frame arrived for this endpoint */
	af_dataCnf_cb_t  cb_cnf;    /* +4  a frame this endpoint sent was confirmed */
	af_simple_descriptor_t *correspond_simple_desc;  /* +8 */
	u8 ep;                      /* +12 */
	u8 rsv[3];                  /* +13 */
} af_endpoint_descriptor_t;    /* 16 */

#endif /* AF_TYPES_H */
