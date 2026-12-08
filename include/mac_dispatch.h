/*
 * mac_dispatch.h -- the MAC's two dispatch tables and their handlers.
 *
 * Requests from NWK arrive at the MAC task as a primitive id in a buffer;
 * g_zbMacEventFromNwkTbl maps each id to its request handler. Received MAC
 * command frames (IEEE 802.15.4-2006, 7.3) are dispatched by command id
 * through g_zbMacMlmeEventFromPhyTbl. Both tables are defined in
 * libzb/mac.c; the handlers live in the MAC units that own each exchange.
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

#ifndef MAC_DISPATCH_H
#define MAC_DISPATCH_H
#include "fw.h"
#include "mac_receive.h"

#define MAC_EVENT_FROM_NWK_NUM 8
#define MAC_MLME_EVENT_FROM_PHY_NUM 7

/* One request primitive from NWK and its handler. */
typedef struct {
	u8 primitive;
	void (*handler)(void *buffer);
} mac_event_handler_t;

/*
 * A received MAC command's handler. The caller supplies the parsed header
 * and its length in bytes. No handler uses the length; those that need raw
 * header offsets read them through a byte view of the parsed header.
 */
typedef void (*mac_mlmeCmdHandler_t)(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);

/* One MAC command id and its handler. */
typedef struct {
	u8 cmdId;
	mac_mlmeCmdHandler_t handler;
} mac_mlmeEventFromPhy_t;

extern const mac_event_handler_t g_zbMacEventFromNwkTbl[MAC_EVENT_FROM_NWK_NUM];
extern const mac_mlmeEventFromPhy_t g_zbMacMlmeEventFromPhyTbl[MAC_MLME_EVENT_FROM_PHY_NUM];

void tl_zbMacAssociateRequestHandler(void *buffer);
void tl_zbMacAssociateResponseHandler(void *buffer);
void tl_zbMacOrphanResponseHandler(void *buffer);
void tl_zbMacPollRequestHandler(void *buffer);
void tl_zbMacResetRequestHandler(void *buffer);
void tl_zbMacScanRequestHandler(void *buffer);
void tl_zbMacStartRequestHandler(void *buffer);
void tl_zbMacDisassociateRequestHandler(void *buffer);

void tl_zbMlmeCmdAssociateReqRecvd(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);
void tl_zbMlmeCmdBeaconReqRecvd(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);
void tl_zbMlmeCmdAssociateRespRecvd(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);
void tl_zbMlmeCmdDisassociateNotifyRecvd(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);
void tl_zbMlmeCmdDataReqRecvd(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);
void tl_zbMlmeCmdOrphanNotifyRecvd(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);
void tl_zbMlmeCmdCoordRealignRecvd(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);
void tl_zbPhyMlmeIndicate(void *buffer, tl_zb_mac_mhr_t *header, u8 headerLength);

#endif /* MAC_DISPATCH_H */
