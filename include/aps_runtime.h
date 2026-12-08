/*
 * aps_runtime.h -- APS run-time state shared between the APS units.
 *
 * The group-delivery queue (aps.c), the binding table's flash-save work
 * buffer (aps_me.c), the fragmentation debug counters (aps_data.c) and the
 * application's hook for watching every APS data indication.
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

#ifndef APS_RUNTIME_H
#define APS_RUNTIME_H
#include "fw.h"
#include "zb_buffer_model.h"

#define APS_GROUP_Q_NUM 4

/* A small ring of group-addressed frames waiting to be delivered locally. */
typedef struct {
	zb_buf_t *pCurBuf;          /* +0, group frame currently being delivered */
	u8 bufIdx[APS_GROUP_Q_NUM]; /* +4, pool indices rather than pointers */
	u8 rIdx;                    /* +8 */
	u8 wIdx;                    /* +9 */
} aps_group_q_t;               /* 10 */

/*
 * Counters kept by aps_txCacheConfirm for fragmented transmissions. The
 * object is eight bytes but only the first four are used. The counters are
 * volatile, like the other fragmentation debug counters, so each increment
 * is a separate byte load and store.
 */
typedef struct {
	volatile u8 calls;
	volatile u8 readyConfirms;
	volatile u8 completedTransfers;
	volatile u8 advancedWindows;
	u8 unusedTail[4];
} aps_fragment_confirm_stats_t;

/* Defined 4-aligned in aps.c, its only reader. */
extern aps_group_q_t aps_group_q __attribute__((aligned(4)));
/*
 * Two bytes of used-mask then an extended address, handed to the binding
 * table's flash save (aps_me.c).
 */
extern u8 bindAddrInfoWork[10];
/* Fragmentation debug counters, for diagnostics only. */
extern volatile u8 T_DBG_fgmt[16];
extern volatile u8 T_DBG_fgmtBlk[8];
extern aps_fragment_confirm_stats_t T_DBG_fgmtCnf;
/* Fragment reassembly timeouts (aps_data.c). */
extern volatile u8 T_DBG_fgmtTout;
/* Set by the application to see every APS data indication (aps_data.c). */
extern void (*g_apsDataIndCb)(void *arg);

#endif /* APS_RUNTIME_H */
