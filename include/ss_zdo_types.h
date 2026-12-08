/*
 * ss_zdo_types.h -- the ZDO and security-service primitives.
 *
 * The request and indication structures that pass in pool buffers between
 * zdo_nwk_manager.c, the ss_* units and BDB: the APSME-TRANSPORT-KEY,
 * UPDATE-DEVICE, REMOVE-DEVICE and SWITCH-KEY primitives of Zigbee spec
 * 4.4, the child-authentication request and the ZDO start-device confirm.
 * They follow zigbee/ss/security_service.h and zigbee/zdo/zdo_api.h in the
 * SDK. Types only: no object is declared here.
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

#ifndef SS_ZDO_TYPES_H
#define SS_ZDO_TYPES_H

#include "fw.h"

/*
 * APSME-TRANSPORT-KEY.request (security_service.h): built by
 * ss_zdoSecurityME.c, sent by ss_apsmeTransportKeyReq (ss_apsSecurityME.c).
 * Field names are the SDK's, initatorFlag's spelling included.
 *
 * The address at +27 serves two purposes: it is the parent to tunnel through
 * when relayByParent (+25) is set, and the partner device when the key being
 * transported is an application link key. The two never apply at once. The
 * key sequence number at +26 goes straight to offset 18 of the transport-key
 * command frame, where the air format puts it.
 *
 * nwkSecurity (+36) is the request's NWK-security switch: with it clear the
 * command goes out without network-layer security, unless it is tunnelled
 * through the parent, which always keeps NWK security on.
 */
typedef struct {
	u8 dstAddr[8];              /* +0  */
	u8 keyType;                 /* +8  */
	u8 key[16];                 /* +9  */
	u8 relayByParent;           /* +25 */
	u8 keySeqNum;               /* +26 */
	u8 partnerAddr[8];          /* +27 also the parent, when relayed */
	u8 initatorFlag;            /* +35 */
	u8 nwkSecurity;             /* +36 */
} ss_apsmeTransportKeyReq_t;   /* 37 */

/*
 * APSME-UPDATE-DEVICE.request (security_service.h): who to tell (the trust
 * centre), who it is about, that device's short address, and what happened to
 * it. Field names are the SDK's.
 */
typedef struct {
	u8  dstAddr[8];             /* +0  who to tell -- the trust centre */
	u8  devAddr[8];             /* +8  who it is about */
	u16 devShortAddr;           /* +16 */
	u8  status;                 /* +18 */
} ss_apsmeUpdateDeviceReq_t;   /* 19 */

/*
 * APSME-UPDATE-DEVICE.indication (security_service.h): who sent the update,
 * who it is about, that device's short address, and what happened to it
 * (sdk_ss.h SS_DEV_LEFT is the one ss_zdoUpdateDeviceIndHandle acts on).
 */
typedef struct {
	u8  srcAddr[8];             /* +0  */
	u8  devAddr[8];             /* +8  */
	u16 devShortAddr;           /* +16 */
	u8  status;                 /* +18 */
} ss_apsmeUpdateDeviceInd_t;   /* 19 */

/*
 * APSME-REMOVE-DEVICE.request (security_service.h): the parent of the device
 * to remove (the device itself, for a router), and the device.
 */
typedef struct {
	u8 parentAddr[8];           /* +0 */
	u8 targetExtAddr[8];        /* +8 */
} ss_apsmeRemoveDeviceReq_t;   /* 16 */

/*
 * APSME-SWITCH-KEY.request (security_service.h): where to send the
 * switch-key command (all ones broadcasts it) and the network key to use.
 */
typedef struct {
	u8 dstAddr[8];              /* +0 */
	u8 keySeqNum;               /* +8 */
} ss_apsmeSwitchKeyReq_t;      /* 9 */

/*
 * The child-authentication request zdo_nwk_manager.c builds and hands to
 * ss_zdoChildAuthStart. Its first nineteen bytes are ss_apsmeUpdateDeviceReq_t
 * exactly, and the update-device request ss_zdoChildAuthStart forwards is
 * built back over the same bytes, which is why the addresses do not have to
 * move. The two bytes after them say how the child joined (a
 * rejoinNwk_method_t, one byte) and whether its rejoin was secured. It is
 * written out flat rather than nesting the update-device request.
 */
typedef struct {
	u8   dstAddr[8];            /* +0  */
	u8   devAddr[8];            /* +8  */
	u16  devShortAddr;          /* +16 */
	u8   status;                /* +18 */
	u8   rejoinNwk;             /* +19 */
	bool secureRejoin;          /* +20 */
} ss_zdoChildAuthReq_t;        /* 21 */

/*
 * The APSME-REMOVE-DEVICE indication as ss_apsSecurityME.c builds it and
 * ss_zdoRemoveDeviceIndHandle (ss_zdoSecurityME.c) reads it back: who asked,
 * and who is to go. The SDK's ss_apsmeRemoveDeviceInd_t (security_service.h)
 * is the same sixteen bytes, calling them tcAddr and childExtAddr.
 *
 * ss_zdoSecurityME.c turns the same buffer into an nlme_leave_req_t, and the
 * target address overlaps that request's two flag bytes -- which is why the
 * target has to be compared before either of them is written.
 */
typedef struct {
	u8 srcAddr[8];              /* +0 */
	u8 targetAddr[8];           /* +8 */
} aps_removeDeviceInd_t;       /* 16 */

/*
 * zdo_start_device_confirm_t (zdo_api.h): the start-device confirm the ZDO
 * posts to zdo_startup_complete and BDB's bdb_zdoStartDevCnf. Field names
 * here are zdo_nwk_manager.c's, which builds it; the SDK calls the last three
 * channel_num, pan_id and short_addr. The readers only look at the status,
 * which is its first byte.
 */
typedef struct {
	u8  status;                 /* +0 a zdo_status_t */
	u8  channel;                /* +1 */
	u16 panId;                  /* +2 */
	u16 shortAddress;           /* +4 */
} zdo_startDevCnf_t;           /* 6 */

#endif /* SS_ZDO_TYPES_H */
