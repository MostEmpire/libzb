/*
 * drv_callbacks.h -- the callback types of the SDK's driver and poll layers.
 *
 * The stack and the firmware register GPIO interrupt handlers, hardware
 * timer handlers and main-loop poll hooks with the driver layer; these are
 * the types of those callbacks, named as the SDK names them, in one header
 * for every unit that registers one.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/drivers/drv_gpio.h, drv_timer.h and
 *   proj/os/ev_poll.h, whose declarations this file restates)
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

#ifndef DRV_CALLBACKS_H
#define DRV_CALLBACKS_H
#include "fw.h"

/* proj/drivers/drv_gpio.h: a GPIO interrupt handler (drv_gpio_irq_config). */
typedef void (*irq_callback)(void);

/*
 * proj/drivers/drv_timer.h: a hardware timer handler (drv_hwTmr_set). Only
 * timer 0 is ever used, and always in mode 0.
 */
typedef int (*timerCb_t)(void *arg);

/* proj/os/ev_poll.h: a main-loop poll hook (ev_on_poll). */
typedef void (*ev_poll_callback_t)(void);

#endif /* DRV_CALLBACKS_H */
