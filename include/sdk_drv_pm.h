/*
 * sdk_drv_pm.h -- the SDK's power-management wrapper.
 *
 * Restates drv_pm_deepSleep_frameCnt_get of proj/drivers/drv_pm.h, defined in
 * proj/drivers/drv_pm.c: the network frame counter kept across deep sleep.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/drivers/drv_pm.h, whose declarations this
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

#ifndef SDK_DRV_PM_H
#define SDK_DRV_PM_H
#include "fw.h"

u32 drv_pm_deepSleep_frameCnt_get(void);

#endif /* SDK_DRV_PM_H */
