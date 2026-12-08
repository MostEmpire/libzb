/*
 * rf_cca.h -- the clear-channel-assessment state.
 *
 * The CCA threshold and the record of recent channel assessments, kept by
 * the radio PHY layer (the SDK's zigbee/mac/mac_phy.c). rf_init sets the
 * threshold; rf_performCCA records each assessment's average energy in the
 * sample array, and stops recording once eight are held -- the count
 * saturates rather than wrapping, so what is kept is the first eight
 * assessments since the count was last reset, not a rolling window.
 * rfInitTimerCb reads them, sorts them, adapts the threshold and zeroes the
 * count.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/mac/mac_phy.c, whose declarations this
 *   file restates)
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

#ifndef RF_CCA_H
#define RF_CCA_H

#include "fw.h"

#define CCA_SAMPLE_LOG   8

typedef struct {
	s8 threshold;                 /* +0  rf_init writes CCA_THRESHOLD here */
	u8 sampleCount;               /* +1  saturates at 8                    */
	s8 samples[CCA_SAMPLE_LOG];   /* +2  eight averages, read by rfInitTimerCb */
} ccaState_t;                     /* 10 */

/* The SDK names the whole state after its first byte. */
extern ccaState_t ccaThreshold;

/* Assess the channel: PHY_CCA_IDLE if it is clear, PHY_CCA_BUSY if not. */
u8  rf_performCCA(void);

/* The radio-init timer callback (mac_phy.c); app_timer_data.c arms it. */
s32 rfInitTimerCb(void *arg);

#endif /* RF_CCA_H */
