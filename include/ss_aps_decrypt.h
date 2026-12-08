/*
 * ss_aps_decrypt.h -- APS frame security, receive side.
 *
 * Declares ss_apsDecryptFrame (ss_apsEnDecrypt.c), which authenticates and
 * decrypts an incoming APS frame in place. The transmit side is declared in
 * ss_apsEnDecrypt.h.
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

#ifndef SS_APS_DECRYPT_H
#define SS_APS_DECRYPT_H

#include "fw.h"

u8 ss_apsDecryptFrame(void *arg);

#endif /* SS_APS_DECRYPT_H */
