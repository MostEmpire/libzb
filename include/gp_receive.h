/*
 * gp_receive.h -- the Green Power receive layouts.
 *
 * The GPDF field constants and the receive-side records of the Green Power
 * stub (Green Power specification A.1.4): application ids, NWK frame types
 * and security levels, the GPDF NWK frame control and extended frame control
 * octets, the parsed GPDF header, the GPD id, the dGP stub's indication from
 * the MAC, GP-DATA.indication, the table entry of a frame waiting for its
 * GP-SEC.response, and GP-SEC.request and GP-SEC.response with their status
 * codes. Names follow the SDK's cGP_stub.h and dGP_stub.h. Offsets are those
 * of the packed TC32 layout.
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

#ifndef GP_RECEIVE_H
#define GP_RECEIVE_H
#include "fw.h"
#include "zb_storage.h"   /* SRC_ID_LEN, EXT_ADDR_LEN */

/* Application ID: which kind of identifier a GPDF carries. */
#define GP_APP_ID_SRC_ID                0x00    /* a 32-bit source id */
#define GP_APP_ID_LPED                  0x01    /* low-power endpoint device */
#define GP_APP_ID_GPD                   0x02    /* an IEEE address */

/* The frame type in the NWK frame control. */
#define GP_NWK_FRAME_TYPE_DATA          0
#define GP_NWK_FRAME_TYPE_MAINTENANCE   1

/*
 * The security level in the extended NWK frame control. Level one is
 * reserved. The two above it both put a four-byte frame counter in front of
 * the payload and a four-byte integrity code behind it; only the second
 * encrypts, so under level 2 the command id is still in the clear.
 */
#define GP_SEC_LEVEL_NO_SECURITY            0
#define GP_SEC_LEVEL_RESERVED               1
#define GP_SEC_LEVEL_4BFC_4BMIC             2
#define GP_SEC_LEVEL_4BFC_4BMIC_ENCRYPTION  3

/*
 * The integrity code a secured frame puts after the payload. A GPD is
 * identified by SRC_ID_LEN or EXT_ADDR_LEN bytes (zb_storage.h).
 */
#define GP_MIC_LEN                      4

/* The other GPDF field widths, from the front of the frame. */
#define GP_NWK_FC_LEN                   1
#define GP_CMD_ID_LEN                   1
#define GP_EXT_NWK_FC_LEN               1
#define GP_ENDPOINT_LEN                 1
#define GP_SEC_FRAME_CNT_LEN            4

/* GPD command ids 0xf0-0xff are reserved for commands to a GPD. */
#define GPD_CMD_ID_IS_INVALID(cmdId)    (((cmdId) & 0xF0) == 0xF0)

/*
 * The NWK frame control octet of a GPDF, and the extended one that follows it
 * when the extension bit is set (cGP_stub.h).
 */
typedef struct {
	u8 frameType             : 2;
	u8 protocolVer           : 4;
	u8 autoCommissioning     : 1;
	u8 nwkFrameCtrlExtension : 1;
} gp_nwkHdrFrameCtrl_t;

typedef struct {
	u8 appId         : 3;
	u8 securityLevel : 2;
	u8 securityKey   : 1;
	u8 rxAfterTx     : 1;
	u8 direction     : 1;
} gp_extNwkFrameCtrl_t;

/*
 * Not SDK types. gp_gpdfGenerate builds both octets and passes them to
 * gp_gpdfCreat as values, which writes each out whole as well as testing it
 * field by field; the union gives both views of the one byte without taking
 * its address.
 */
typedef union {
	gp_nwkHdrFrameCtrl_t f;
	u8 v;
} gp_nwkHdrFrameCtrlVal_t;

typedef union {
	gp_extNwkFrameCtrl_t f;
	u8 v;
} gp_extNwkFrameCtrlVal_t;

/* The parsed GPDF NWK header that gpNwkHdrParse fills in. */
typedef struct {
	u32 gpdSrcId;                           /* +0  */
	u32 secFrameCnt;                        /* +4  */
	gp_nwkHdrFrameCtrl_t nwkFrameCtrl;      /* +8  */
	gp_extNwkFrameCtrl_t extNwkFrameCtrl;   /* +9  */
	u8  endpoint;                           /* +10 */
} gp_nwkHdr_t;

/* A GPD's identifier: a source id or an IEEE address, by application id. */
typedef union {
	u32 srcId;                  /* appId 0b000 */
	u8  gpdIeeeAddr[8];         /* appId 0b010 */
} gpdId_t;

/*
 * The dGP stub's indication of a received GPDF from the MAC (the cGP stub's
 * CGP-DATA.indication).
 */
typedef struct {
	u8 *gpMpdu;                 /* +0  */
	u16 srcPanId;               /* +4  */
	u16 dstPanId;               /* +6  */
	u8  srcAddr[8];             /* +8  */
	u8  dstAddr[8];             /* +16 */
	u8  srcAddrMode;            /* +24 */
	u8  dstAddrMode;            /* +25 */
	s8  rssi;                   /* +26 */
	u8  lqi;                    /* +27 */
	u8  seqNum;                 /* +28 */
	u8  gpMpduLen;              /* +29 */
} dgp_data_ind_t;              /* 30 */

/*
 * GP-DATA.indication (dGP_stub.h). It is written over the MAC-facing
 * indication in place.
 */
typedef struct {
	u8 *gpdAsdu;               /* +0 */
	u32 srcId;                 /* +4 */
	u32 gpdSecFrameCnt;         /* +8 */
	u32 mic;                   /* +12 */
	u8 srcAddr[8];             /* +16 */
	u16 srcPanId;              /* +24 */
	u8 autoCommissioning;      /* +26 */
	u8 rxAfterTx;              /* +27 */
	u8 status;                 /* +28 */
	s8 rssi;                   /* +29 */
	u8 lqi;                    /* +30 */
	u8 seqNum;                 /* +31 */
	u8 srcAddrMode;            /* +32 */
	u8 appId;                  /* +33 */
	u8 gpdfSecurityLevel;      /* +34 */
	u8 gpdfKeyType;            /* +35 */
	u8 endpoint;               /* +36 */
	u8 gpdCmdId;               /* +37 */
	u8 gpdAsduLen;             /* +38 */
	u8 frameType;              /* +39 */
} gp_data_ind_t;               /* 40 */

/*
 * A converted GP-DATA.indication waiting for its GP-SEC.response
 * (dGP_stub.h).
 */
typedef struct {
	gp_data_ind_t *buf;         /* +0, the converted indication */
	u8    timeout;              /* +4 */
	u8    dGpStubHandle;        /* +5 */
	u8    gpdfSecKey   : 1;     /* +6 bit 0,   written by gpDataFrameProcess */
	u8    gpdfSecLevel : 2;     /*    bits 1-2, written by gpDataFrameProcess */
	u8    used         : 1;     /*    bit 3 */
	u8    reserved     : 4;
} gp_data_ind_entry_t;         /* 7 */

/*
 * GP-SEC.request (dGP_stub.h). It owns no payload pointer; the pending table
 * retains the converted indication until the security response arrives.
 */
typedef struct {
	gpdId_t gpdId;             /* +0 */
	u32 gpdSecFrameCnt;         /* +8 */
	u8 appId;                  /* +12 */
	u8 endpoint;               /* +13 */
	u8 gpdfSecurityLevel;      /* +14 */
	u8 gpdfKeyType;            /* +15 */
	u8 dgpStubHandle;          /* +16 */
} gp_sec_req_t;                /* 17 */

/*
 * GP-SEC.response (dGP_stub.h): the endpoint's answer to a GP-SEC.request,
 * with the key to check the frame with.
 */
typedef struct {
	gpdId_t gpdId;             /* +0 */
	u32 gpdSecFrameCnt;         /* +8 */
	u8 status;                 /* +12, gpSecRsp_status_t */
	u8 dgpStubHandle;          /* +13 */
	u8 appId;                  /* +14 */
	u8 endpoint;               /* +15 */
	u8 gpdKey[16];             /* +16 */
	u8 gpdfSecurityLevel;      /* +32 */
	u8 gpdfKeyType;            /* +33 */
} gp_sec_rsp_t;                /* 34 */

/* gpSecRsp_status_t (dGP_stub.h). */
enum {
	GP_SEC_RSP_STATUS_DROP_FRAME,
	GP_SEC_RSP_STATUS_MATCH,
	GP_SEC_RSP_STATUS_PASS_UNPROCESSED,
	GP_SEC_RSP_STATUS_TX_THEN_DROP,
	GP_SEC_RSP_ERROR
};

/* gpDataInd_status_t (dGP_stub.h): GP-DATA.indication's status. */
enum {
	GP_DATA_IND_STATUS_SEC_SUCCESS,
	GP_DATA_IND_STATUS_NO_SECURITY,
	GP_DATA_IND_STATUS_CNT_FAILURE,
	GP_DATA_IND_STATUS_AUTH_FAILURE,
	GP_DATA_IND_STATUS_UNPROCESSED
};

#endif /* GP_RECEIVE_H */
