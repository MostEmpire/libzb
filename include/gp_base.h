/*
 * gp_base.h -- the Green Power proxy base.
 *
 * The functions of gp_base.c: the device-announce check that defends GPD
 * aliases, alias derivation, commissioning mode and the transmit channel,
 * the tunneling delay, and the Green Power endpoint's callbacks to the dGP
 * stub. The public ones are those the SDK's zigbee/gp/gp.h declares.
 * gp_base.c also installs the device-announce check as
 * g_gpDeviceAnnounceCheckCb's initial value (gp_storage.h).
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

#ifndef GP_BASE_H
#define GP_BASE_H
#include "fw.h"
#include "sdk_gp.h"           /* gpd_channelConfigurationCmd_payload_t */
#include "gp_transmit.h"      /* gp_data_req_t, gp_data_cnf_t */

u8 gpDeviceAnnounceCkeckCb(u16 nwkAddr, u8 *pExtAddr);
u16 gpAliasSrcAddrDerived(u8 appId, gpdId_t gpdId);

void gpStubInit(void);
void gpExitCommissioningMode(void);
void gpSwitchToTransmitChannel(gpd_channelConfigurationCmd_payload_t channel, u8 tempMasterTxChannel);
void gpTranimitGPDF(gp_data_req_t *pGpDataReq);
void gpTransmitChannelTimeoutStop(void);
s32  gpTransmitChannelTimeoutCb(void *arg);
u8   gppTunnelingDelayGet(u8 rxAfterTx, u8 lqi, u8 firstToForward, u8 noRoute);
void gpDataCnfPrc(gp_data_cnf_t gpDataCnf);
void gpDataIndPrc(void *arg);
void gpSecReqPrc(void *arg);

#endif /* GP_BASE_H */
