/*
 * sys_diags.h -- the stack's diagnostic counters.
 *
 * g_sysDiags counts resets, NV writes, MAC, NWK and APS traffic and
 * failures, neighbour-table churn and radio interrupt events; the layers
 * increment its fields as the events happen and the application can read
 * them. The layout is the SDK's sys_diagnostics_t (zb_common.h) in full,
 * eighty-six bytes, and the field names are the SDK's, including
 * phytoMACqueuelimitreached at +74.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/common/includes/zb_common.h, whose
 *   declarations this file restates)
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

#ifndef SYS_DIAGS_H
#define SYS_DIAGS_H

#include "fw.h"

typedef struct {
	u16 numberOfResets;                 /* +0  */
	u16 persistentMemoryWrites;         /* +2  */

	u32 macRxCrcFail;                   /* +4  */
	u32 macTxCcaFail;                   /* +8  */
	u32 macRxBcast;                     /* +12 */
	u32 macTxBcast;                     /* +16 */
	u32 macRxUcast;                     /* +20 */
	u32 macTxUcast;                     /* +24 */
	u16 macTxUcastRetry;                /* +28 */
	u16 macTxUcastFail;                 /* +30 */

	u16 nwkTxCnt;                       /* +32 */
	u16 nwkTxEnDecryptFail;             /* +34 */

	u16 apsRxBcast;                     /* +36 */
	u16 apsTxBcast;                     /* +38 */
	u16 apsRxUcast;                     /* +40 */
	u16 apsTxUcastSuccess;              /* +42 */
	u16 apsTxUcastRetry;                /* +44 */
	u16 apsTxUcastFail;                 /* +46 */

	u16 routeDiscInitiated;             /* +48 */
	u16 neighborAdded;                  /* +50 */
	u16 neighborRemoved;                /* +52 */
	u16 neighborStale;                  /* +54 */
	u16 joinIndication;                 /* +56 */
	u16 childMoved;                     /* +58 */

	u16 nwkFCFailure;                   /* +60 */
	u16 apsFCFailure;                   /* +62 */
	u16 apsUnauthorizedKey;             /* +64 */
	u16 nwkDecryptFailures;             /* +66 */
	u16 apsDecryptFailures;             /* +68 */
	u16 packetBufferAllocateFailures;   /* +70 */
	u16 relayedUcast;                   /* +72 */
	u16 phytoMACqueuelimitreached;      /* +74 */
	u16 packetValidateDropCount;        /* +76 */

	u8  lastMessageLQI;                 /* +78 */
	s8  lastMessageRSSI;                /* +79 */
	u8  macTxIrqTimeoutCnt;             /* +80 */
	u8  macTxIrqCnt;                    /* +81 */
	u8  macRxIrqCnt;                    /* +82 */
	u8  phyLengthError;                 /* +83 */
	u8  panIdConflict;                  /* +84 */
	u8  panIdModified;                  /* +85 */
} sys_diagnostics_t;                   /* 86 */

#endif /* SYS_DIAGS_H */
