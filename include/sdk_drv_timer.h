/*
 * sdk_drv_timer.h -- the SDK's hardware-timer driver.
 *
 * Restates the functions of proj/drivers/drv_timer.h, defined in
 * proj/drivers/drv_timer.c, that the library uses to run one-shot hardware
 * timers with a callback.
 *
 * drv_hwTmr_set returns hw_timer_sts_t, an enum that -fshort-enums makes one
 * byte; it is spelled u8 here.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/drivers/drv_timer.h, whose declarations
 *   this file restates)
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

#ifndef SDK_DRV_TIMER_H
#define SDK_DRV_TIMER_H
#include "fw.h"
#include "drv_callbacks.h"      /* timerCb_t, as drv_timer.h defines it */

void drv_hwTmr_init(u8 tmrIdx, u8 mode);
u8   drv_hwTmr_set(u8 tmrIdx, u32 t_us, timerCb_t func, void *arg);
void drv_hwTmr_cancel(u8 tmrIdx);

#endif /* SDK_DRV_TIMER_H */
