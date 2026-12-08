/*
 * nwk_receive.h -- interface of the NWK receive path in nwk_data.c.
 *
 * Declares the MCPS-DATA.indication handler, the entry point through which
 * every frame the MAC receives reaches the network layer.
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

#ifndef NWK_RECEIVE_H
#define NWK_RECEIVE_H

#include "fw.h"

void tl_zbMacMcpsDataIndicationHandler(void *arg);

#endif /* NWK_RECEIVE_H */
