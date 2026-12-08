/*
 * gp_storage.h -- the Green Power state.
 *
 * The objects the Green Power proxy and the dGP stub share, defined in
 * dGP_stub.c and gp_base.c: the proxy context, the stub handle counter, the
 * device-announce hook, the endpoint callbacks, the transmit queue and the
 * table of frames waiting for a GP-SEC.response.
 *
 * An alignment attribute appears here only where every unit that reads the
 * object promises it; otherwise the declaration is plain and a unit that
 * wants the word-aligned view redeclares it after including this header.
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

#ifndef GP_STORAGE_H
#define GP_STORAGE_H
#include "fw.h"
#include "gp_context.h"     /* gp_ctx_t */
#include "gp_transmit.h"    /* gp_epCb_t, gp_data_req_pending_t */
#include "gp_receive.h"     /* gp_data_ind_entry_t */

/* The dGP stub's handle window (gp_handle_e, dGP_stub.h): GP_HANDLE_MIN .. 190. */
#define DGP_STUB_HANDLE_FIRST     112
#define DGP_STUB_HANDLE_LAST      190

/* The number of frames that can wait for a GP-SEC.response at once. */
#define GP_SEC_REQ_TBL_SIZE         4

/* Its one reader, gp_base.c, wants the word-aligned view. */
extern gp_ctx_t g_gpCtx __attribute__((aligned(4)));

/*
 * The handle a security request goes out with, and the counter that
 * allocates it. gpDataFrameProcess copies it into the request it posts, so
 * it is what matches an answer back to the slot that is waiting for it.
 *
 * It cycles through a fixed window (DGP_STUB_HANDLE_FIRST..LAST) rather than
 * the whole byte, which is how Green Power handles are kept from colliding
 * with the MAC's own -- mac.c hands out 232 and 233 for its data requests,
 * and the transmit paths use others above 190. The wrap is tested after the
 * increment, so 190 is used and 191 is what sends it back to the bottom.
 */
extern u8 dGpStubHandle;

/*
 * The Green Power hook. A proxy registers it to claim announces that belong
 * to a Green Power device, and a non-zero answer means it has taken the
 * frame. gp_base.c installs gpDeviceAnnounceCkeckCb as its initial value.
 */
extern u8 (*g_gpDeviceAnnounceCheckCb)(u16 nwkAddr, u8 *pExtAddr);

/*
 * The application's Green Power endpoint callbacks. gpEpCb is a pointer to
 * the table rather than the table itself, so both it and the entry have to
 * be checked -- an application that registered a table but left this
 * callback out is the ordinary case, not an error.
 */
extern gp_epCb_t *gpEpCb;

/*
 * The single-entry transmit queue (dGP_stub.h). cGpDataCnfHandler tests
 * `used' for the slot being in use and compares `gpepHandle' against the
 * confirm's handle. Plain here: dGP_stub.c, its one reader, redeclares it
 * word-aligned.
 */
extern gp_data_req_pending_t gpTxQueue;

/*
 * The Green Power frames waiting on the application to supply a key, each
 * until its GP-SEC.response arrives (dGP_stub.h).
 */
extern gp_data_ind_entry_t g_gpDataIndSecReqTab[GP_SEC_REQ_TBL_SIZE];

#endif /* GP_STORAGE_H */
