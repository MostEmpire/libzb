/*
 * gp_cgp_data.h -- the CGP-DATA primitives of the Green Power stub.
 *
 * The SDK's cGP_stub.h primitives between the two halves of the Green Power
 * stub (Green Power specification A.1.4): the CGP-DATA.request the dGP stub
 * hands the cGP stub (dGP_stub.c builds it, cGP_stub.c turns it into an
 * MCPS-DATA.request), and the CGP-DATA.confirm the MAC hands back (mac_data.c
 * fills it, cGp_dataCnf forwards it), with the cGP stub's entry points.
 * Offsets are those of the packed TC32 layout.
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

#ifndef GP_CGP_DATA_H
#define GP_CGP_DATA_H
#include "fw.h"

/* The two transmit choices the Green Power layer cares about. */
typedef struct {
	u8 useCSMACA : 1;
	u8 useMACACK : 1;
	u8 reserved  : 6;
} cgpDataReq_txOpt_t;

/*
 * CGP-DATA.request: an MPDU the dGP stub has already built, and who to send
 * it to. The SDK types the two addresses as tl_zb_addr_t; they are the
 * equivalent eight-byte arrays here.
 */
typedef struct {
	u8 *gpMpdu;                 /* +0  */
	u16 srcPanId;               /* +4  */
	u16 dstPanId;               /* +6  */
	u8  srcAddr[8];             /* +8  */
	u8  dstAddr[8];             /* +16 */
	u8  srcAddrMode;            /* +24 */
	u8  dstAddrMode;            /* +25 */
	u8  gpMpduLen;              /* +26 */
	u8  gpMpduHandle;           /* +27 */
	cgpDataReq_txOpt_t txOptions;   /* +28 */
} cgp_data_req_t;              /* 29 */

/*
 * CGP-DATA.confirm. mac_data.c writes it over the front of the confirmed
 * buffer, which is why it needs its own view rather than a field of the MCPS
 * confirm: the two overlays disagree about what +0 and +1 mean. Not
 * dGP_stub.h's gp_data_cnf_t (gp_transmit.h), which has the same two-byte
 * shape but carries the GP endpoint handle; this one carries the MPDU handle
 * the MAC transmitted under (cgp_data_req_t.gpMpduHandle).
 */
typedef struct {
	u8 status;                  /* +0 */
	u8 gpMpduHandle;            /* +1 */
} cgp_data_cnf_t;              /* 2 */

/* The cGP stub's entry points, cGP_stub.c. */
s32  cGp_dataReq(void *arg);
void cGp_dataCnf(void *pCnf);
void cGp_mcpsDataInd(void *arg);

#endif /* GP_CGP_DATA_H */
