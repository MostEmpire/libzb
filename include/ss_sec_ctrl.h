/*
 * ss_sec_ctrl.h -- the security auxiliary header and the CCM* nonce.
 *
 * The security-control octet of the NWK and APS auxiliary headers (Zigbee
 * spec 4.5.1.1), the APS auxiliary header itself, the CCM* nonce built from
 * them (spec 4.5.2.2), and the key-identifier values. Shared by
 * ss_apsEnDecrypt.c, ss_nwkEnDecrypt.c, ss_aps_decrypt.c and
 * ss_zdoSecurityME.c.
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

#ifndef SS_SEC_CTRL_H
#define SS_SEC_CTRL_H

#include "fw.h"

/*
 * The one security level Zigbee PRO uses, at both layers: encryption with a
 * four-byte MIC (spec 4.5.1.1.1, level 5; the four is ss_tlCCM.c's M). Not an
 * SDK name -- the library sets the field from a literal.
 */
#define SS_SEC_LEVEL_ENC_MIC32          5

/* The header without the source address: control byte and four counter bytes. */
#define SS_AUX_HDR_LEN_SHORT            5

/* The keyId field (security_service.h). */
#define SS_SECUR_DATA_KEY               0
#define SS_SECUR_NWK_KEY                1
#define SS_SECUR_KEY_TRANSPORT_KEY      2
#define SS_SECUR_KEY_LOAD_KEY           3

/* The security-control octet (spec 4.5.1.1). */
typedef struct {
	u8 secLevel : 3;            /* bits 0-2 */
	u8 keyId    : 2;            /* bits 3-4 */
	u8 extNonce : 1;            /* bit  5   */
	u8 secResv  : 2;            /* bits 6-7 */
} ss_secCtrl_t;                /* 1 */

/*
 * The CCM* nonce (spec 4.5.2.2), in the order the standard lays it out:
 * source address, frame counter, security control. Thirteen bytes, every
 * field one already in the auxiliary header -- which is why the senders and
 * receivers assemble it from that rather than from the sources again.
 */
typedef struct {
	u8  srcAddr[8];             /* +0  */
	u32 frameCounter;           /* +8  */
	u8  secCtrl;                /* +12 */
} ss_ccmNonce_t;               /* 13 */

/*
 * The APS auxiliary header (spec 4.5.1): the control byte, the frame counter
 * -- unaligned by construction, one byte in -- and the sender's IEEE address,
 * which is present only when extNonce is set. So the header on the air is
 * five bytes or thirteen; SS_AUX_HDR_LEN_SHORT is the fixed part.
 * ss_apsEnDecrypt.c appends the address; ss_aps_decrypt.c copies the fixed
 * five bytes and reads the address separately.
 */
typedef struct {
	ss_secCtrl_t secCtrl;       /* +0 */
	u32 frameCounter;           /* +1, unaligned by construction */
	u8  srcAddr[8];             /* +5, present only with extNonce */
} ss_apsAuxHdr_t;              /* 5 or 13 */

/*
 * The fixed part alone, as ss_apsDecryptFrame holds it in a local: the same
 * first five bytes as ss_apsAuxHdr_t, copied out of the frame with memcpy.
 */
typedef struct {
	ss_secCtrl_t secCtrl;       /* +0 */
	u32 frameCounter;           /* +1 */
} ss_apsAuxHdrFixed_t;         /* 5 */

#endif /* SS_SEC_CTRL_H */
