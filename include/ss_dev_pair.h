/*
 * ss_dev_pair.h -- device link-key pair records.
 *
 * The persisted 36-byte record, ss_dev_pair_set_t (the SDK's
 * security_service.h), is distinct from the 40-byte pending negotiation,
 * which adds a runtime timer. Stack and NV users need the record alone;
 * timeout and key-confirmation users need the pending object. Sizes and
 * offsets are those of the packed TC32 ABI.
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

#ifndef SS_DEV_PAIR_H
#define SS_DEV_PAIR_H

#include "fw.h"

/* The persisted record's size, as the NV calls and the clears pass it. */
#define SS_KEY_PAIR_SET_SIZE        36

/*
 * ss_dev_pair_set_t, as in security_service.h -- thirty-six bytes. The
 * timer handle of ss_pending_key_pair_t is not part of this structure, so a
 * clear of SS_KEY_PAIR_SET_SIZE bytes stops at the persisted size and leaves
 * the handle standing.
 */
typedef struct {
	u8    device_address[8];    /* +0  */
	u8    linkKey[16];          /* +8  */
	u8    keyAttr;              /* +24 */
	u8    apsLinkKeyType;       /* +25 */
	u8    used;                 /* +26 */
	u8    mappingIndex;         /* +27, SDK rsv: mapping index to stack item */
	u32   outgoingFrameCounter; /* +28 */
	u32   incomingFrameCounter; /* +32 */
} ss_dev_pair_set_t;           /* 36 */

typedef struct {
	ss_dev_pair_set_t keyPairSet;   /* +0, persisted separately */
	union {
		void *timer;                /* +36, negotiation timeout handle */
		u8 timerBytes[4];           /* the timeout callback clears the handle bytewise */
	};
} ss_pending_key_pair_t;            /* 40 */

#endif /* SS_DEV_PAIR_H */
