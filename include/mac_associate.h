/*
 * mac_associate.h -- MLME association and disassociation.
 *
 * Declares what libzb/mac_associate.c provides: the confirm paths of an
 * association request and of a disassociation notification, the poll a
 * joining device sends its parent to collect the association response, and
 * the disassociation notification command itself (IEEE 802.15.4-2006,
 * 7.3.1 and 7.3.3).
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

#ifndef MAC_ASSOCIATE_H
#define MAC_ASSOCIATE_H
#include "fw.h"

void tl_zbMacAssociateRequestStatusCheck(void *pBuf, u8 status);
s32  tl_zbReadyToPullParentForAssoRsp(void *arg);

/*
 * The association response has arrived: cancel the indirect-data timer and
 * idle the MAC. The argument is ignored; the one caller (mac_mlme.c) passes
 * zero. No SDK header declares this function.
 */
void tl_zbMacAssociateRespReceived(u8 unusedZero);

u8   tl_macMlmeDisassociateNotifyCmdSend(void *arg, u8 indirect);
void tl_zbMacDisassociateNotifyCmdConfirm(void *pBuf, u8 status);

#endif /* MAC_ASSOCIATE_H */
