/*
 * ss_nwk_crypto.h -- NWK frame security.
 *
 * Declares the two functions of ss_nwkEnDecrypt.c: ss_nwkSecureFrame, which
 * adds the NWK auxiliary security header and encrypts an outgoing NWK frame,
 * and ss_nwkDecryptFrame, which authenticates and decrypts an incoming one.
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

#ifndef SS_NWK_CRYPTO_H
#define SS_NWK_CRYPTO_H

#include "fw.h"
#include "nwk_frame.h"

/* The fifth argument is reserved and unused by this firmware; LQI is sixth. */
u8 ss_nwkDecryptFrame(void *arg, u8 hdrLen, u8 frameLen, u8 *frame,
                      nwk_hdr_t *header, u8 lqi);

u8 ss_nwkSecureFrame(void *arg, u8 hdrLen);

#endif /* SS_NWK_CRYPTO_H */
