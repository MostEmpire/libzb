/*
 * sdk_drv_hw.h -- the SDK's interrupt mask and random-number helpers.
 *
 * Restates three functions of proj/drivers/drv_hw.h, defined in
 * proj/drivers/drv_hw.c, and the system-timer rate they keep.
 *
 * drv_restore_irq returns the previous state as well as taking it; callers
 * that only restore ignore the result.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/drivers/drv_hw.h, whose declarations this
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

#ifndef SDK_DRV_HW_H
#define SDK_DRV_HW_H
#include "fw.h"

u32 drv_disable_irq(void);
u32 drv_restore_irq(u32 en);
u32 drv_u32Rand(void);

/*
 * System timer ticks per microsecond (drv_hw.c), so ticks per millisecond is
 * a thousand of those.
 */
extern u32 sysTimerPerUs;

#endif /* SDK_DRV_HW_H */
