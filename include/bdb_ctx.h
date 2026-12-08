/*
 * bdb_ctx.h -- the BDB context, g_bdbCtx's type.
 *
 * The Base Device Behavior context as the SDK's bdb.h lays it out, 45
 * bytes: the application's descriptors and callbacks, the finding & binding
 * state, the commissioning state machine's state and role, and the
 * operational channel.
 *
 * The type has a header of its own so that units can see it without the
 * 4-aligned declarations of g_zbInfo and g_bdbCtx that other headers carry:
 * an alignment promise changes how a unit accesses those objects, so each
 * unit takes the declaration it needs. sdk_bdb.h includes this header and
 * declares g_bdbCtx without alignment.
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

#ifndef BDB_CTX_H
#define BDB_CTX_H

#include "fw.h"
#include "bdb_commission.h"     /* findBindDst_t */

/* The commissioning state at +39: idle. */
#define BDB_STATE_IDLE                0

typedef struct {
	void *simpleDesc;             /* +0  */
	void *commissionSettings;     /* +4  */
	void *identifyTimer;          /* +8  union with retrieveTcLkKeyTimer */
	void *bdbAppCb;               /* +12 */
	void *pFindBindQ;             /* +16 */
	u16  *clusterList;            /* +20 */
	u16  *matchClusterList;       /* +24 */
	findBindDst_t findDstInfo;    /* +28 */
	findBindDst_t bindDstInfo;    /* +32 */
	u8 clusterNum;                /* +36 */
	u8 matchClusterNum;           /* +37 */
	u8 networkType;               /* +38 */
	u8 state;                     /* +39, BDB_STATE_* */
	u8 status;                    /* +40 */
	u8 role;                      /* +41 */
	u8 channel;                   /* +42 */
	u8 inited : 1;                /* +43 */
	u8 factoryNew : 1;
	u8 leaveDoing : 1;
	u8 securityDisable : 1;
	u8 resv : 4;
	u8 initResult;                /* +44 */
} bdb_ctx_t;                     /* 45 */

#endif /* BDB_CTX_H */
