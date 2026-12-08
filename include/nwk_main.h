/*
 * nwk_main.h -- interface of nwk.c's task loop and command helpers.
 *
 * Declares the NWK task procedure, the network status command handler and the
 * builder of a link status command's entry list, all defined in nwk.c.
 *
 * The file is not named nwk.h because the SDK has one, on the include path of
 * every unit.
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

#ifndef NWK_MAIN_H
#define NWK_MAIN_H

#include "fw.h"
#include "nwk_cmd.h"
#include "nwk_frame.h"

u8 nwk_linkStEntryBuild(nwk_linkStatusEntry_t *pDst, u8 maxEntries);
void tl_zbNwkStatusCmdHandler(void *arg, nwk_hdr_t *pNwkHdr, nwkCmd_t *pCmd);
void tl_zbNwkTaskProc(void);

#endif /* NWK_MAIN_H */
