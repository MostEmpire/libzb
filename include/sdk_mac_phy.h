/*
 * sdk_mac_phy.h -- the SDK's 802.15.4 PHY glue.
 *
 * Restates what the library uses of zigbee/mac/includes/mac_phy.h, defined in
 * zigbee/mac/mac_phy.c (compiled from the SDK sources): the transceiver
 * states, the CCA result, the radio control functions, and the PHY's state --
 * the receive and transmit DMA buffers, the busy flags and the RSSI
 * accumulators. rf_edDetect is the energy-detect poll hook, which mac_phy.h
 * does not declare.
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

#ifndef SDK_MAC_PHY_H
#define SDK_MAC_PHY_H
#include "fw.h"

/*
 * The transceiver states rf_setTrxState takes and rf_TrxStateGet returns
 * (rfMode holds one).
 */
#define RF_STATE_TX                 0
#define RF_STATE_RX                 1
#define RF_STATE_ED                 2
#define RF_STATE_OFF                3

/*
 * phy_ccaSts_t: rf_performCCA's answer. Only idle lets a transmission
 * through.
 */
#define PHY_CCA_IDLE                0x04
#define PHY_CCA_BUSY                0x00

/*
 * rf_trxds_st_e (mac_trx_api.h): the bits of rf_busyFlag. Note that RX_BUSY
 * is bit 0.
 */
#define RX_BUSY             0x01
#define TX_BUSY             0x02
#define TX_ACKPACKET        0x04
#define RX_WAITINGACK       0x08
#define RX_DATAPENDING      0x10
#define TX_UNDERWAY         0x20

void rf_edDetect(void);                                 /* mac_phy.c */
void rf_reset(void);
u8   rf_TrxStateGet(void);
void rf_setChannel(u8 chn);
u8   rf_getChannel(void);
u8   rf_getLqi(s8 rssi);
u8   rf_stopED(void);
void rf802154_tx_ready(u8 *buf, u8 len);

/*
 * mac_phy.c's state. rf_busyFlag is volatile, as in the SDK: the radio
 * interrupt and the task side both write it, so mac_trx.c's mac_csmaStart
 * re-reads it each time it tests it. Its bits are TX_BUSY, TX_ACKPACKET and
 * RX_BUSY above.
 */
extern u8 *rf_rxBuf;
extern volatile u8 rf_busyFlag;
extern volatile s8 soft_rssi;
extern volatile s32 cnt_rssi;
extern volatile s32 sum_rssi;

/*
 * The DMA frames: ZB_RADIO_TX_HDR_LEN (5, drv_radio.h) plus the payload room.
 * Both are _attribute_aligned_(4) in the SDK. rf802154_tx, the one reader of
 * rf_tx_buf, relies on that, so the promise is made here. Of rf_ack_buf's
 * readers only rf_init's ack build relies on it; all of them are in
 * lib/mac_phy.c, which redeclares rf_ack_buf aligned for itself, so this
 * header keeps the plain view.
 */
extern u8 rf_tx_buf[132] __attribute__((aligned(4)));
extern u8 rf_ack_buf[12];

#endif /* SDK_MAC_PHY_H */
