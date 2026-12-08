/*
 * nwk_formation.h -- network formation.
 *
 * Declares what nwk_formation.c provides: the NLME-NETWORK-FORMATION request
 * (Zigbee specification 3.2.2.3) and the energy-detect and active scans it
 * runs to choose a channel and a PAN id, and the beacon payload update that
 * advertises the network once started.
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

#ifndef NWK_FORMATION_H
#define NWK_FORMATION_H

#include "fw.h"

void tl_zbNwkBeaconPayloadUpdate(void);
void tl_zbNwkNlmeNetworkFormationRequestHandler(void *arg);
void tl_zbNwkFormationEdScanConfirm(void *arg);
void tl_zbNwkFormationActiveScanConfirm(void *arg);

#endif /* NWK_FORMATION_H */
