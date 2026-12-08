/*
 * gp_transmit.h -- the Green Power transmit primitives.
 *
 * The SDK's dGP_stub.h GP-DATA.request with its transmit options, the
 * transmit queue entry, GP-DATA.confirm and its status codes, and the Green
 * Power endpoint's callback table (Green Power specification A.1.4.1). A
 * basic proxy's transmit queue holds a single GPDF waiting for the GPD to
 * ask for it (rxAfterTx). Offsets are those of the packed TC32 layout.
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

#ifndef GP_TRANSMIT_H
#define GP_TRANSMIT_H
#include "gp_receive.h"

/* A basic proxy's transmit queue holds one entry (dGP_stub.h). */
#define GP_TX_QUEUE_MAX_NUM         1

/* GP-DATA.request's transmit options. */
typedef struct {
	u8 useGpTxQueue : 1;
	u8 useCSMACA : 1;
	u8 useMACACK : 1;
	u8 txFrameType : 2;
	u8 txOnMatchingEndpoint : 1;
	u8 reserved : 2;
} gpDataReq_txOpt_t;

/* GP-DATA.request. */
typedef struct {
	u8 *gpdAsdu;                    /* +0 */
	u32 gpTxQueueEntryLifetime;     /* +4, SDK u24 is a u32 */
	gpdId_t gpdId;                 /* +8 */
	gpDataReq_txOpt_t txOptions;    /* +16 */
	u8 action;                     /* +17 */
	u8 appId;                      /* +18 */
	u8 endpoint;                   /* +19 */
	u8 gpdCmdId;                   /* +20 */
	u8 gpdAsduLen;                 /* +21 */
	u8 gpepHandle;                 /* +22 */
} gp_data_req_t;                  /* 23 */

/* A transmit queue entry: the queued request and the handle it came with. */
typedef struct {
	gp_data_req_t *buf;            /* +0 */
	u8 gpepHandle;                 /* +4 */
	u8 used;                       /* +5 */
} gp_data_req_pending_t;          /* 6 */

/* gpDataCnf_status_t (dGP_stub.h). */
enum {
	GP_DATA_CNF_STATUS_TX_QUEUE_FULL,
	GP_DATA_CNF_STATUS_ENTRY_REPLACED,
	GP_DATA_CNF_STATUS_ENTRY_ADDED,
	GP_DATA_CNF_STATUS_ENTRY_EXPIRED,
	GP_DATA_CNF_STATUS_ENTRY_REMOVED,
	GP_DATA_CNF_STATUS_GPDF_SENDING_FINALIZED
};

/* GP-DATA.confirm. */
typedef struct {
	u8 status;
	u8 gpepHandle;
} gp_data_cnf_t;                  /* 2, passed by value */

/* The Green Power endpoint's callbacks, registered with gpStubCbInit. */
typedef void (*gpDataCnfCb_t)(gp_data_cnf_t cnf);
typedef void (*gpDataIndCb_t)(void *arg);
typedef void (*gpSecReqCb_t)(void *arg);
typedef struct {
	gpDataCnfCb_t gpDataCnfCb;      /* +0 */
	gpDataIndCb_t gpDataIndCb;      /* +4 */
	gpSecReqCb_t gpSecReqCb;        /* +8 */
} gp_epCb_t;                      /* 12 */

#endif /* GP_TRANSMIT_H */
