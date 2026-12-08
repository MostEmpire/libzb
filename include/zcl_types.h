/*
 * zcl_types.h -- the ZCL structures shared between the cluster library and
 * the application.
 *
 * An attribute table entry, the parsed ZCL frame header (ZCL specification
 * 2.4.1), the address information and full description of an incoming
 * cluster command, and the two callback types a cluster registers. Types
 * only; the offsets in the comments are packed TC32 offsets.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/zcl/zcl.h and zcl_include.h, whose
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

#ifndef ZCL_TYPES_H
#define ZCL_TYPES_H
#include "fw.h"

/*
 * zcl.h's zclAttrInfo_t, one attribute table entry. Eight bytes packed,
 * which is the stride of every attribute table in flash.
 */
typedef struct {
	u16 id;                     /* +0 */
	u8  type;                   /* +2 */
	u8  access;                 /* +3 */
	u8 *data;                   /* +4 */
} zclAttrInfo_t;               /* 8 */

/*
 * zcl.h's zclHdr_t, the parsed ZCL header. The SDK spells the frame control
 * as the zclFrmCtrl_t bit-field union; every reader here tests it as a byte
 * (bit 3 is the direction), so it is kept a u8.
 */
typedef struct {
	u8  frmCtrl;                /* +0  bit 3 is the direction */
	u16 manufCode;              /* +1  */
	u8  seqNum;                 /* +3  */
	u8  cmd;                    /* +4  */
} zclHdr_t;                    /* 5 */

/*
 * zcl.h's zclIncomingAddrInfo_t, the address information of an incoming
 * cluster command.
 */
typedef struct {
	u16 profileId;              /* +0 */
	u16 srcAddr;                /* +2 */
	u16 dstAddr;                /* +4 */
	u8  srcEp;                  /* +6 */
	u8  dstEp;                  /* +7 */
	u8  seqNum;                 /* +8 */
	u8  dirCluster : 1;         /* +9 */
	u8  apsSec : 1;
	u8  reserved : 6;
} zclIncomingAddrInfo_t;       /* 10 */

/*
 * zcl.h's zclIncoming_t, an incoming ZCL message, packed: pData sits
 * unaligned at +8, and the zclHdr_t at +28 puts hdr.cmd at +32.
 *
 * clusterAppCb is the SDK's cluster_forAppCb_t, kept as a plain pointer here
 * because nothing reads it through this type. msg is the SDK's
 * `apsdeDataInd_t *' (zb_api.h, tag apsdeDataInd_s); the one unit that
 * follows it, app_zcl_incoming.c, completes the struct with the view it reads.
 */
struct apsdeDataInd_s;

typedef struct {
	void                  *clusterAppCb;  /* +0  */
	struct apsdeDataInd_s *msg;           /* +4  */
	u8                    *pData;         /* +8  */
	void                  *attrCmd;       /* +12 */
	u16                    dataLen;       /* +16 */
	zclIncomingAddrInfo_t  addrInfo;      /* +18 */
	zclHdr_t               hdr;           /* +28 */
} zclIncoming_t;               /* 33 */

/*
 * zcl_include.h: the two callbacks a cluster registers. The application's
 * handler for a cluster's commands (the one app_zcl_tables.c lists per
 * cluster), and the cluster's own incoming-command handler that the group and
 * scene register functions install.
 */
typedef u8 (*cluster_forAppCb_t)(void *pAddrInfo, u8 cmdId, void *cmdPayload);
typedef u8 (*cluster_cmdHandler_t)(void *pInMsg);

#endif /* ZCL_TYPES_H */
