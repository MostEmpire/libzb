/*
 * ss_tlCCM.h -- the CCM* engine, the MMO hash and the challenge generator.
 *
 * Prototypes for the non-static functions of ss_tlCCM.c not declared in
 * ss_ccm.h: the CCM* authentication and combined transforms (Zigbee spec
 * annex A), the ss_ccmEncryption/ss_ccmDecryption wrappers the NWK and APS
 * layers use, the keyed-hash MAC (spec B.1.4), the Matyas-Meyer-Oseas hash
 * (spec B.6) and the random challenge generator.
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

#ifndef SS_TLCCM_H
#define SS_TLCCM_H

#include "fw.h"

/*
 * The message length is a u16: every one of the CCM* transforms narrows its
 * argument to sixteen bits on entry, not eight. ss_ccmEncryption and
 * ss_ccmDecryption only ever pass a u8, so the width only shows in the
 * transforms themselves. (aes_ccmEncTran and aes_ccmDecTran, of the same
 * shape, are declared in ss_ccm.h.)
 */
u8 aes_ccmAuthTran(u8 micLen, u8 *pKey, u8 *pNonce, u8 *pMsg, u16 msgLen,
                   u8 *pAuth, u8 authLen, u8 *pMic);
u8 aes_ccmBaseTran(u8 micLen, u8 *pKey, u8 *pNonce, u8 *pMsg, u16 msgLen,
                   u8 *pAuth, u8 authLen, u8 *pMic, u8 dec);
u8 ss_ccmEncryption(u8 *pKey, u8 *pNonce, u8 authLen, u8 *pAuth, u8 msgLen,
                    u8 *pMsg);
u8 ss_ccmDecryption(u8 *pKey, u8 *pNonce, u8 authLen, u8 *pAuth, u8 msgLen,
                    u8 *pMsg);
u8 aes_ccmDecAuthTran(u8 micLen, u8 *pKey, u8 *pNonce, u8 *pMsg, u16 msgLen,
                      u8 *pAuth, u8 authLen, u8 *pMic);
void ss_ttlMAC(u8 msgLen, u8 *pMsg, u8 *pKey, u8 *pOut);
u8 tl_cryHashFunction(u8 *pIn, u8 inLen, u8 *pHash);
void ss_tlChallengeGen(u8 *data, u8 len);

#endif /* SS_TLCCM_H */
