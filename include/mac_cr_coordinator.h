/*
 * mac_cr_coordinator.h -- the coordinator and router side of the MAC.
 *
 * Declares what libzb/mac_cr_coordinator.c provides: answering a beacon
 * request with a beacon, the confirms of beacons and orphan responses, the
 * coordinator realignment command (IEEE 802.15.4-2006, 7.3.8), and the
 * delayed send of a parked frame.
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

#ifndef MAC_CR_COORDINATOR_H
#define MAC_CR_COORDINATOR_H
#include "fw.h"

void tl_zbMacBeaconRequestCb(void *arg);
void tl_zbMacMlmeBeaconSendConfirm(void *pBuf, u8 status);
void tl_zbMacOrphanResponseStatusCheck(void *pBuf, u8 status);
s32  tl_zbMacPacketDelaySend(void);

/*
 * Send a coordinator realignment command. The broadcast form (mac_mlme.c,
 * from a start request) passes no destination at all; the unicast form
 * (tl_zbMacOrphanResponseHandler) passes the orphan's IEEE address and the
 * short address it is being given.
 */
u8   tl_zbMacMlmeCoordRealignmentCmdSend(u8 broadcast, u8 *pOrphanAddr,
                                         u16 shortAddr, void *arg);

#endif /* MAC_CR_COORDINATOR_H */
