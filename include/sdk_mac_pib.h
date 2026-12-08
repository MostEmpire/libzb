/*
 * sdk_mac_pib.h -- the SDK's IEEE address generator and MAC timing base.
 *
 * Restates generateIEEEAddr of zigbee/mac/includes/tl_zb_mac_pib.h, defined in
 * zigbee/mac/mac_pib.c. It loads the IEEE address from the MAC sector into
 * the PIB; when the sector is blank it makes one up and writes it there,
 * which is why erasing that sector changes the device's address for good.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/mac/includes/tl_zb_mac_pib.h, whose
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

#ifndef SDK_MAC_PIB_H
#define SDK_MAC_PIB_H

/*
 * aBaseSuperframeDuration (IEEE 802.15.4), 960 symbols at 16 us. The unit of
 * macResponseWaitTime and macTransactionPersistenceTime; a scan of duration
 * n spends (2^n + 1) of them on each channel.
 */
#define ZB_MAC_BASE_SUPERFRAME_DURATION_US  15360

void generateIEEEAddr(void);

#endif /* SDK_MAC_PIB_H */
