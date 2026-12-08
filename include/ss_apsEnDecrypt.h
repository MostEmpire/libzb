/*
 * ss_apsEnDecrypt.h -- APS frame security, transmit side.
 *
 * Declares the functions of ss_apsEnDecrypt.c that build the APS auxiliary
 * security header and secure an outgoing APS frame. The receive side,
 * ss_apsDecryptFrame, is declared in ss_aps_decrypt.h.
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

#ifndef SS_APSENDECRYPT_H
#define SS_APSENDECRYPT_H

#include "fw.h"

u8 ss_apsEnAuxHdrFill(u8 *pAuxHdr, u8 *pApsCmd, u8 secCtrl);
u8 ss_apsSecureFrame(void *arg, u8 hdrLen, u8 auxOffset, u8 *pDstExtAddr);

#endif /* SS_APSENDECRYPT_H */
