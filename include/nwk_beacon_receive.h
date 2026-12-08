/*
 * nwk_beacon_receive.h -- beacon reception for network discovery.
 *
 * Declares the handler in nwk_discovery.c for the MAC's MLME-BEACON-NOTIFY
 * indication, through which the network layer collects the beacons heard
 * during an active scan into its network descriptor and neighbour tables.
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

#ifndef NWK_BEACON_RECEIVE_H
#define NWK_BEACON_RECEIVE_H

#include "fw.h"

void tl_zbMacMlmeBeaconNotifyIndicationHandler(void *arg);

#endif /* NWK_BEACON_RECEIVE_H */
