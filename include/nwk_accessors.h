/*
 * nwk_accessors.h -- the upper-layer callback table and discovery hook of
 * the network layer.
 *
 * Declares the NWK-layer objects and registration functions defined in
 * nwk.c that the other NWK units use: the callback table through which the
 * network layer reports NLME confirmations and indications to the layers
 * above (ZDO), and the registration of the network-discovery hook. Every
 * unit that calls one of these includes this header rather than declaring
 * it itself.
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

#ifndef NWK_ACCESSORS_H
#define NWK_ACCESSORS_H

#include "fw.h"
#include "nwk_primitives.h"     /* nwk_upLayerCb_t */

/*
 * Defined in nwk.c: where the layers above leave their callbacks.
 * nwk.c reads it through a word-aligned redeclaration of its own;
 * nwk_discovery.c and nwk_join.c read it as declared here.
 */
extern nwk_upLayerCb_t g_nwkUpLayerCb;

void tl_nwkDiscoveryCbRegister(void (*cb)(void));

#endif /* NWK_ACCESSORS_H */
