/*
 * ss_zdoSecurityME.h -- the ZDO security manager's entry points.
 *
 * Prototypes for the non-static functions of ss_zdoSecurityME.c that the
 * rest of the stack calls: storing a child's authentication state, switching
 * the active network key, setting the security mode, starting a child's
 * authentication, looking up a network key by sequence number and handling an
 * APSME-TRANSPORT-KEY.indication. The rest of that file's interface is in
 * ss_zdo_security.h.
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

#ifndef SS_ZDOSECURITYME_H
#define SS_ZDOSECURITYME_H

#include "fw.h"
#include "nwk_neighbor.h"

void ss_zdoChildTableStore(tl_zb_normal_neighbor_entry_t *pNbr);
void ss_zdoNwkKeySwitch(u8 seqNum);
void ss_securityModeSet(u8 mode);
void ss_zdoChildAuthStart(void *arg);
u8 *ss_zdoGetNwkKeyBySeqNum(u8 keySeqNum);
void ss_zdoTransportKeyIndHandle(void *arg);

#endif /* SS_ZDOSECURITYME_H */
