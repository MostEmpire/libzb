/*
 * aps_cmd.h -- APS command identifiers and the APS command send request.
 *
 * The command identifiers of the APS command frames this stack handles
 * (Zigbee spec 4.4.10), the request structure aps_cmd_send() takes, and the
 * layout of the Confirm-Key command. aps.c dispatches incoming commands;
 * the security units (ss_apsSecurityME.c and friends) build outgoing ones.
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

#ifndef APS_CMD_H
#define APS_CMD_H

#include "fw.h"

/* The first byte of an APS command frame's payload. */
#define APS_CMD_TRANSPORT_KEY       5
#define APS_CMD_UPDATE_DEVICE       6
#define APS_CMD_REMOVE_DEVICE       7
#define APS_CMD_REQUEST_KEY         8
#define APS_CMD_SWITCH_KEY          9
#define APS_CMD_TUNNEL              14
#define APS_CMD_VERIFY_KEY          15
#define APS_CMD_CONFIRM_KEY         16

/*
 * What aps_cmd_send takes. Neither the function nor this type appears in any
 * SDK header; the names describe how the callers use each field.
 *
 * pBuf is the buffer the frame was carved from: every caller passes the
 * pointer it got from tl_bufInitalloc. dstAddr is a short address when
 * dstAddrMode is 2 and an extended address when it is 3 (zb_addr_mode_t).
 * apsSecurity requests APS security and nwkSecurity network security;
 * aps_cmd_send copies nwkSecurity to NLDE-DATA.request.securityEnable.
 *
 * The type is 21 bytes. Callers clear the whole structure first, but
 * nothing writes or reads the last byte by name.
 */
typedef struct {
	void *pBuf;                 /* +0  the buffer the frame was carved from */
	u8   *asdu;                 /* +4  */
	union {
		u16 shortAddr;          /* +8  when dstAddrMode is 2 */
		u8  extAddr[8];         /* +8  when dstAddrMode is 3 */
	} dstAddr;
	u8  dstAddrMode;            /* +16 */
	u8  asduLen;                /* +17 */
	u8  apsSecurity;            /* +18 */
	u8  nwkSecurity;            /* +19 */
	u8  unused20;               /* +20 cleared by the caller's memset, never read */
} aps_cmd_req_t;               /* 21 */

/* Send an APS command frame; `kind' selects the command. Returns nothing. */
void aps_cmd_send(aps_cmd_req_t *pReq, u8 kind);

/*
 * The APS Confirm-Key command as it arrives (Zigbee 3.0, APSME-CONFIRM-KEY):
 * the command identifier, the status, the key type, and the partner's IEEE
 * address. ss_apsConfirmKeyCmdHandle walks it with a byte pointer rather
 * than through this structure, so this type documents the layout.
 */
typedef struct {
	u8 cmdId;                   /* +0 */
	u8 status;                  /* +1 */
	u8 keyType;                 /* +2 */
	u8 extAddr[8];              /* +3 */
} aps_confirmKey_t;             /* 11 */

#endif /* APS_CMD_H */
