/*
 * nwk_broadcast.h -- the broadcast transaction record.
 *
 * One entry of the broadcast transaction table that nwk_brc.c keeps: which
 * broadcast it is (source address and sequence number), the frame being
 * relayed, its retry timer and count, and the neighbours heard relaying it
 * (the passive acknowledgements).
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

#ifndef NWK_BROADCAST_H
#define NWK_BROADCAST_H
#include "fw.h"
#include "nwk_pending.h"

/* One broadcast transaction record, 20 bytes. */
typedef struct {
	nwk_txDataPendEntry_t *entry; /* +0  the pending frame being relayed */
	void *retryTimer;           /* +4  */
	u16 *passiveAckAddr;        /* +8  */
	u16 srcAddr;                /* +12 */
	u8  seqNum;                 /* +14 */
	u8  retries;                /* +15 */
	u8  activeNum;              /* +16 */
	u8  expirationTime;         /* +17 */
	u8  status;                 /* +18 */
	u8  used;                   /* +19 */
} nwk_brcTransEntry_t;         /* 20 */

#endif /* NWK_BROADCAST_H */
