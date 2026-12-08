/*
 * gp_dgp_stub.h -- the dGP stub's entry points.
 *
 * The functions of dGP_stub.c, the device-side half of the Green Power stub
 * (Green Power specification A.1.4): GP-DATA.request and its transmit queue,
 * the GPDF builder, the parser of received GPDFs, GP-SEC.request and
 * GP-SEC.response handling with the CCM* check of secured frames, and the
 * delivery of GP-DATA.indication and GP-DATA.confirm to the Green Power
 * endpoint. The public ones are those the SDK's dGP_stub.h declares. (The
 * name is not dgp_stub.h: on a case-insensitive file system that is the
 * SDK's dGP_stub.h.) The types are in gp_receive.h and gp_transmit.h.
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

#ifndef GP_DGP_STUB_H
#define GP_DGP_STUB_H
#include "fw.h"
#include "gp_receive.h"
#include "gp_transmit.h"

void gpDataCnfDeliver(gp_data_cnf_t cnf);
void cGpDataCnfHandler(void *pCnf);

u8   dGpStubHandleGet(void);
gp_data_ind_entry_t *gpDataIndGet(u8 handle);
void gpDataIndSecReqEntryClear(gp_data_ind_entry_t *pEntry);
void gpDataIndSecReqTabInit(void);
void gpDataIndSend(void *arg);
void gpTxQueueInit(void);
void gpTxQueueFree(void);
void gpStubCbInit(gp_epCb_t *cb);
void gpTxQueueListAdd(gp_data_req_pending_t *pGpTxQueueList, gp_data_req_t *pGpDataReq);
void gpTxQueueListReplace(gp_data_req_pending_t *pGpTxQueueList, gp_data_req_t *pGpDataReq);
void gpTxQueueCheck(gp_data_req_t *pGpDataReq);
void gpDataReq(void *arg);
u8   gpSecHeaderBuild(gp_data_ind_entry_t *pEntry, u8 **header, u8 *headerLen);
u8   gpSecNonceBuild(u8 isOutgoingMsg, u8 appId, gpdId_t gpdId, u32 frameCounter, u8 *nonce);
u8   gpCcmStar(gp_data_ind_entry_t *pEntry, u8 *pKey);
void gpSecRsp(void *arg);

void dGp_dataInd(void *arg);

u8   gpNwkHdrParse(gp_nwkHdr_t *pNwkHdr, u8 *pFrame);

void gpDataFrameProcess(dgp_data_ind_t *ind, gp_nwkHdr_t *header, u8 appId,
                        u8 *payload, u8 length, u32 mic);

gp_data_ind_entry_t *gpDataIndSecReqEntryAdd(void *pBuf);

void gpSecReqSend(void *pBuf);
void gpTxQueueListClear(gp_data_req_pending_t *pEntry);

u8   gpNwkHdrFrameCtrlBuild(u8 frameType, u8 autoCommissioning, u8 appId,
                            u8 securityLevel, u8 securityKey, u8 rxAfterTx,
                            u8 direction,
                            gp_extNwkFrameCtrl_t *pExtNwkFrameCtrl);

u8  *gp_gpdfCreat(gp_data_req_t *pReq, gp_nwkHdrFrameCtrlVal_t nwkFrameCtrl,
                  gp_extNwkFrameCtrlVal_t extNwkFrameCtrl, u32 secFrameCnt,
                  u32 mic, u8 *pLen);

void gp_gpdfGenerate(gp_data_req_pending_t *pEntry, u8 frameType);

void gp_gpdfTransSchedule(u8 frameType, u8 appId, gpdId_t gpdId, u8 endpoint,
                          u8 unusedZero);

#endif /* GP_DGP_STUB_H */
