/*
 * bdb_commission.h -- Base Device Behavior commissioning settings and callbacks.
 *
 * The types the application hands to BDB (the SDK's bdb.h): the link keys
 * and touchlink parameters of the commissioning setting, the binding peer
 * reported by finding & binding, and the application callback table.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/bdb/includes/bdb.h, whose declarations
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

#ifndef BDB_COMMISSION_H
#define BDB_COMMISSION_H
#include "fw.h"

/*
 * The commissioning setting, in the SDK's field order, packed by the
 * firmware's -fpack-struct ABI: 18 bytes.
 */
typedef struct {
	u8 *key;
	u8 keyType;
} bdb_linkKey_t;

typedef struct {
	bdb_linkKey_t tcLinkKey;
	bdb_linkKey_t distributeLinkKey;
	bdb_linkKey_t touchLinkKey;
} bdb_linkKey_info_t;

typedef struct {
	bdb_linkKey_info_t linkKey;
	u8 touchlinkEnable;
	u8 touchlinkChannel;
	u8 touchlinkLqiThreshold;
} bdb_commissionSetting_t;

/*
 * The binding peer handed to bdbFindBindSuccessCb: four bytes, and passed
 * by value to bdb_addIdentifyActiveEpForFB (app_identify.c).
 */
typedef struct {
	u16 addr;                   /* +0 */
	u8  endpoint;               /* +2 */
	u8  resv;                   /* +3 */
} findBindDst_t;               /* 4 */

/*
 * The application callbacks. Two differ from the SDK's bdb_appCb_t:
 * bdbFindBindSuccessCb also receives the local source endpoint, and there is
 * a fifth slot, findBindTimeoutCb, which bdb_findBindIdentifyQueryTimeout
 * calls with the local endpoint when the identify-query queue is exhausted.
 * This application leaves that slot NULL.
 */
typedef struct {
	void (*bdbInitCb)(u8 status, u8 joinedNetwork);
	void (*bdbCommissioningCb)(u8 status, void *arg);
	void (*bdbIdentifyCb)(u8 endpoint, u16 srcAddr, u16 identifyTime);
	void (*bdbFindBindSuccessCb)(findBindDst_t *dst, u8 srcEndpoint);
	void (*findBindTimeoutCb)(u8 endpoint);
} bdb_appCb_t;

/*
 * The commissioning gate. It is static in the SDK's bdb.c; this firmware
 * provides an exported version (src/sdk_overrides/bdb_commissioning_ctx.c).
 */
u8   bdb_topLevelCommissioning(u32 target);

#endif /* BDB_COMMISSION_H */
