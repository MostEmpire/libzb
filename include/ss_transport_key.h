/*
 * ss_transport_key.h -- the APSME-TRANSPORT-KEY.indication record.
 *
 * ss_apsme_transport_key_ind_t, as in the SDK's security_service.h: what a
 * received transport-key command is reported as -- the sender, the key type
 * and key, then either the network key's sequence number or, for an
 * application link key, the partner's IEEE address. 33 bytes on TC32.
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

#ifndef SS_TRANSPORT_KEY_H
#define SS_TRANSPORT_KEY_H

#include "fw.h"

typedef struct {
	u8 srcAddr[8];
	u8 keyType;
	u8 key[16];
	union {
		u8 keySeqNum;
		u8 partnerAddr[8];
	};
} ss_apsme_transport_key_ind_t;

#endif /* SS_TRANSPORT_KEY_H */
