/*
 * nwk_report.h -- interface of the network report command handler in nwk.c.
 *
 * Declares the receive handler for the NWK network report command (Zigbee
 * spec 3.4.9), with which a device tells the network manager of a PAN
 * identifier conflict.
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

#ifndef NWK_REPORT_H
#define NWK_REPORT_H

#include "fw.h"
#include "nwk_frame.h"

void tl_zbNwkReportCmdHandler(void *pBuf, nwk_hdr_t *pNwkHdr, void *pCmd);

#endif /* NWK_REPORT_H */
