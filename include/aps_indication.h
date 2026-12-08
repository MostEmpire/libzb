/*
 * aps_indication.h -- the APSDE-DATA.indication primitive.
 *
 * The indication APS hands up to the application framework for each
 * delivered frame (Zigbee spec 2.2.4.1.3), as the SDK's aps_api.h lays it
 * out: 35 bytes packed.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/aps/aps_api.h, whose declarations this
 *   file restates)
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

#ifndef APS_INDICATION_H
#define APS_INDICATION_H
#include "fw.h"

/*
 * security_status is a pair of bits, not the status enum the SDK header
 * describes: bit 0 for the APS layer having secured the frame and bit 1 for
 * the network layer. The two are independent and both can be set, which an
 * enum of mutually exclusive statuses could not express.
 */
#define APS_IND_SEC_APS             0x01
#define APS_IND_SEC_NWK             0x02

typedef struct aps_data_ind_s {
	u8 dst_addr_mode;
	u8 dst_ep;
	u16 dst_addr;
	u8 src_addr_mode;
	u8 src_ep;
	u16 profile_id;
	u16 cluster_id;
	u16 asduLength;             /* +10 */
	u8 *asdu;                   /* +12 */
	u32 rx_tick;                /* +16 */
	union {
		u16 src_short_addr;     /* +20 */
		u8 src_ext_addr[8];
	};
	u16 srcMacAddr;             /* +28 */
	u8 status;                  /* +30 */
	union {
		u8 security_status;     /* +31, APS/NWK security flags */
		struct {
			u8 securedInApsLayer : 1;
			u8 securedInNwkLayer : 1;
			u8 reservedSecurity : 6;
		};
	};
	u8 lqi;                     /* +32 */
	s8 rssi;                    /* +33 */
	u8 aps_counter;             /* +34 */
} aps_data_ind_t;

/*
 * Return the low byte of the ASDU length. The APS security tunnel handler
 * reads only that byte of the length.
 */
static inline u8 aps_indication_length_low(const aps_data_ind_t *ind)
{
	return *(const u8 *)&ind->asduLength;
}

#endif /* APS_INDICATION_H */
