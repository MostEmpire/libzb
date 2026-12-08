/*
 * rf_phy_api.h -- the radio PHY's entry points.
 *
 * The functions of the radio PHY layer (the SDK's zigbee/mac/mac_phy.c)
 * that the MAC calls: initialise the radio, switch it between receive,
 * transmit and off, start a transmission, and start an energy detect.
 *
 * Kept apart from the firmware's rf_phy.h, which also declares g_zbInfo and
 * the PA pins as word-aligned objects; the MAC units that need only these
 * calls include this header and make no assumption about that alignment.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/mac/includes/mac_phy.h, whose
 *   declarations this file restates)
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

#ifndef RF_PHY_API_H
#define RF_PHY_API_H
#include "fw.h"

void rf_init(void);
void rf_setTrxState(u8 state);
void rf802154_tx(void);
void rf_startED(void);

#endif /* RF_PHY_API_H */
