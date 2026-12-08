/*
 * ss_info_base.h -- the security information base.
 *
 * The layout of ss_ib, the security service's state (the SDK's
 * ss_info_base_t in zigbee/ss/security_service.h): the outgoing NWK frame
 * counter, the two network-key material sets of Zigbee spec 4.4.10 (the
 * active one and the one a key switch moves to), the trust centre's address,
 * the security level, the trust-centre policy and the link keys. This is the
 * one model of the object in libzb; every unit that touches ss_ib includes
 * it. ss_ib itself is defined in ss_apsSecurityME.c.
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

#ifndef SS_INFO_BASE_H
#define SS_INFO_BASE_H

#include "fw.h"

/*
 * A network-key material set (security_service.h): the key, its sequence
 * number and its type. Eighteen bytes.
 */
typedef struct {
	u8 key[16];                 /* +0  */
	u8 keySeqNum;               /* +16 */
	u8 keyType;                 /* +17 */
} ss_material_set_t;           /* 18 */

/*
 * The security information base (security_service.h). The structure is
 * packed, so the u32 frame counters and pointers have no padding before them.
 */
typedef struct {
	u32 ssTimeoutPeriod;                    /* +0  */
	u32 outgoingFrameCounter;               /* +4  */
	u32 prevOutgoingFrameCounter;           /* +8  */
	u8 *keyPairSetNew;                      /* +12 */
	ss_material_set_t nwkSecurMaterialSet[2]; /* +16 */
	u16 devKeyPairNum;                      /* +52 */
	u8  trust_center_address[8];            /* +54 */
	u8  securityLevel             : 3;      /* +62 */
	u8  secureAllFresh            : 1;
	u8  activeSecureMaterialIndex : 2;
	u8  reserved                  : 2;
	u8  activeKeySeqNum;                    /* +63 */
	u8  preConfiguredKeyType;               /* +64 */
	/*
	 * The trust-centre policy (security_service.h), three bytes rather than
	 * seven: this is the router library, so ZB_COORDINATOR_ROLE is off and
	 * the four coordinator-only policy bytes are not compiled in.
	 */
	struct {
		u8 useWhiteList;                    /* +65 */
		u8 allowInstallCode;                /* +66 */
		u8 updateTCLKrequired;              /* +67 */
	} tcPolicy;
	u8 *touchLinkKey;                       /* +68 */
	u8 *distibuteLinkKey;                   /* +72 */
	u8  tcLinkKeyType;                      /* +76 */
	u8 *tcLinkKey;                          /* +77 */
} ss_info_base_t;                          /* 81 */

/*
 * Defined in ss_apsSecurityME.c. The extern is plain: units that read the
 * word fields with word loads (bdb_zdo_start_cnf.c, nwk_addr_conflict.c,
 * nwk_leave.c, nwk.c, nwk_panid_conflict.c, nwk_route_disc.c,
 * ss_apsSecurityME.c, zdp_services.c) each declare an aligned(4) view of
 * their own; the rest see it as declared here, with no alignment promised.
 */
extern ss_info_base_t ss_ib;

#endif /* SS_INFO_BASE_H */
