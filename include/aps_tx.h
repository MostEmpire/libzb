/*
 * aps_tx.h -- the APS transmit path: requests, cache and fragmentation.
 *
 * The APSDE-DATA.request and .confirm primitives, the transmit cache that
 * holds every frame between being sent and being confirmed or acknowledged
 * (with its states and events), the fragmentation transmit window, the
 * binding-expansion lists, and the transmit-side functions of aps.c,
 * aps_data.c and aps_me.c.
 *
 * The types are packed by the firmware's compiler flags; alignment is given
 * on each object's extern where it matters.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements, and its zigbee/aps/aps_api.h)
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

#ifndef APS_TX_H
#define APS_TX_H
#include "fw.h"

#define APS_TX_CACHE_SIZE 16

/*
 * The six states of a queued transmit, in the order apsTxEventPost switches
 * on them. A fresh entry starts at START and is either sent at once or
 * parked in WAIT_ADDR until its destination's short address is known; a sent
 * entry sits in SENT until the network layer confirms it went out, then in
 * WAIT_ACK until the peer acknowledges it; a retransmission sits in RESENT,
 * which is SENT again but distinguishable so that the retry can be told from
 * the first attempt.
 *
 * Nothing in this stack sets ABORT. Its handler confirms the entry without
 * looking at the event; the state exists so that the switch has six arms.
 */
#define APS_TX_STATE_START          0
#define APS_TX_STATE_WAIT_ADDR      1
#define APS_TX_STATE_SENT           2
#define APS_TX_STATE_WAIT_ACK       3
#define APS_TX_STATE_RESENT         4
#define APS_TX_STATE_ABORT          5

/*
 * The four events, named from their posters rather than their handlers.
 * Event 1 is not only "the acknowledgement timer expired": apsAckPeriodic
 * posts it for that, but aps_nwk_data_confirm_cb posts it too, when the
 * network layer reports the frame did not get out. Both mean the attempt
 * failed and another is worth making, so the event is a retry and the
 * handler decides whether any are left.
 *
 * Event 3 is likewise not only a failure. apsAckPeriodic posts it when an
 * address lookup has given up, but aps_nwk_data_confirm_cb posts it on a
 * successful transmission that wanted no acknowledgement: there is nothing
 * further to wait for, so the entry is finished. It carries the status
 * either way.
 */
#define APS_TX_EVT_SEND             0
#define APS_TX_EVT_RETRY            1
#define APS_TX_EVT_SENT             2
#define APS_TX_EVT_CONFIRM          3

/*
 * How much of an APS data request aps_ack_send and ss_apsSecurityME.c clear
 * before filling it in.
 */
#define APS_TX_REQ_CLEAR_LEN        26

/* The destination endpoint of a group-addressed frame: none applies. */
#define APS_ENDPOINT_NONE           0xff

/* One transmit-cache entry: a frame between being sent and being finished. */
typedef struct {
	u8    dstAddr[8];           /* +0  */
	void *pReq;                 /* +8  */
	u8    dstAddrMode;          /* +12 */
	u8    dstEndpoint;          /* +13 */
	u8    srcEndpoint;          /* +14 */
	u8    nsduHandle;           /* +15 */
	/*
	 * The APS counter of the frame this entry sent. It is written once, from
	 * the request, and read by aps_nwk_data_indication_cb, which compares it
	 * against the counter of an arriving acknowledgement to decide which
	 * cached frame is being acknowledged.
	 */
	u8    apsCounter;           /* +16 */
	u8    zdpSeqNo;             /* +17 */
	u8    used             : 1; /* +18 */
	u8    noShortAddr      : 1;
	u8    ackRequired      : 1;
	u8    interPan         : 1;
	u8    state            : 4;
	u8    retryCnt;             /* +19 */
	s8    ackWaitTimer;         /* +20 */
	s8    addrWaitTimer;        /* +21 */
	/*
	 * aps_data_request keeps extFrameCtrl and blockNum across the in-place
	 * conversion to a network request and stores them here. The ack handler
	 * tests `fragmented' and matches `blockNumber' against the block number
	 * of the received acknowledgement.
	 */
	u8    fragmented;           /* +22 */
	u8    blockNumber;          /* +23 */
	u16   clusterId;            /* +24 */
	/*
	 * Unused: cleared when the entry is inserted (apsTxDataPost) and never
	 * read. The entry stride is 28 bytes.
	 */
	u8    unused26[2];          /* +26 */
} aps_txDataEntry_t;           /* 28 */

/*
 * An APS destination address. Nine bytes, and which shape is live follows
 * the address mode: a group address is two bytes and carries no endpoint,
 * everything else does.
 */
typedef union {
	u16 dst_group_addr;
	struct {
		union {
			u8  dst_ext_addr[8];
			u16 dst_short_addr;
		};
		u8 dst_endpoint;
	};
} aps_address_t;               /* 9 */

/* The APSDE-DATA.request primitive (Zigbee spec 2.2.4.1.1). */
typedef struct {
	u8 *asdu;                   /* +0  */
	u16 profile_id;             /* +4  */
	u16 cluster_id;             /* +6  */
	u8  src_endpoint;           /* +8  */
	u8  asdu_length;            /* +9  */
	u8  tx_options;             /* +10 */
	u8  radius;                 /* +11 */
	u8  dst_addr_mode;          /* +12 */
	u8  enableNWKsecurity;      /* +13 */
	u8  handle;                 /* +14 */
	u8  apsCnt;                 /* +15 */
	aps_address_t aps_addr;     /* +16 */
	u8  useAlias;               /* +25 */
	u16 aliasSrcAddr;           /* +26 */
	u8  aliasSeqNum;            /* +28 */
	u8  extFrameCtrl;           /* +29 */
	u8  blockNum;               /* +30 */
} aps_data_req_t;              /* 31 */

/* The window of a fragmented transmission (Zigbee spec 2.2.8.4.5). */
typedef struct {
	aps_txDataEntry_t *pBlock[8];   /* +0  */
	aps_data_req_t *pReq;           /* +32 */
	u8   *pAsdu;                    /* +36 */
	u16   asduLen;                  /* +40 */
	u8    blockNum;                 /* +42 */
	u8    blockIdx;                 /* +43 */
	u8    winBlockCnt;              /* +44 */
	u8    ackBitfield;              /* +45 */
	u8    retryPending;             /* +46 */
	u8    inUse;                    /* +47 */
} __attribute__((aligned(4))) aps_fragment_trans_win_t; /* 48 */

typedef struct {
	aps_txDataEntry_t entry[APS_TX_CACHE_SIZE];  /* +0   */
	u8 usedCnt;                                  /* +448 */
} aps_tx_cache_t;                               /* 449 */

/*
 * Defined in aps_data.c. The cache is 4-aligned; the fragment transmit window
 * is declared without alignment everywhere.
 */
extern aps_tx_cache_t g_apsTxCache __attribute__((aligned(4)));
extern aps_fragment_trans_win_t g_apsDataFragmentTransWin;

/*
 * The APSDE-DATA.confirm primitive (Zigbee spec 2.2.4.1.2). The SDK spells
 * the address union's members addr_short/addr_long and the timestamp
 * tx_time.
 */
typedef struct {
	union {
		u16 shortAddr;
		u8  extAddr[8];
	} dstAddr;                  /* +0  short or extended, per the mode */
	u8  dstAddrMode;            /* +8  */
	u8  dstEndpoint;            /* +9  */
	u8  srcEndpoint;            /* +10 */
	u8  status;                 /* +11 */
	u32 txTime;                 /* +12 */
	u8  handle;                 /* +16 */
	u8  apsCnt;                 /* +17 */
	u16 clusterId;              /* +18 */
} apsdeDataConf_t;             /* 20 */

/* The destinations of a transmission addressed through the binding table. */
typedef struct {
	aps_address_t aps_addr;     /* +0 */
	u8 dst_addr_mode;           /* +9 */
} bind_dst_list;               /* 10 */

typedef struct {
	u8 *txData;                 /* +0 */
	u8  txCnt;                  /* +4 */
	u8  totalCnt;               /* +5 */
	u8  resv[2];                /* +6 */
	bind_dst_list list[];       /* +8 */
} bind_dst_list_tbl;

/* aps_data.c: the APSDE-DATA.request primitive handler. */
void aps_data_request(void *arg);

/* aps_data.c, the transmit side. */
u8   apsDataRequest(aps_data_req_t *pReq, u8 *pAsdu, u8 asduLen);
u8   apsDataFragmentRequest(aps_data_req_t *pReq, u8 *pAsdu, u16 asduLen);
/*
 * apsTxDataPost returns the cache entry it made (NULL if there was none),
 * not a status; ss_apsSecurityME.c passes it straight to apsTxEventPost.
 */
void *apsTxDataPost(u8 ackRequired, u8 noShortAddr, u8 interPan, void *pBuf,
                    void *arg);
/*
 * ss_apsSecurityME.c declares this with a void * entry and defines
 * APS_TX_EVENT_POST_UNTYPED to keep the typed form out of its way.
 */
#ifndef APS_TX_EVENT_POST_UNTYPED
void apsTxEventPost(aps_txDataEntry_t *pEntry, u8 event, u8 status);
#endif
u8   apsTxDataSendStart(aps_txDataEntry_t *pEntry);
void aps_txCacheAsNoShortAddr(u8 *pExtAddr, u8 *pSeqNo);
void aps_conf(void *arg);
void aps_data_fragment(void *arg);
s32  aps_data_fragment_delay(void *arg);
void apsDataFragmentReSend(void);
s32  bindingTxBack(void *arg);
void aps_nwk_addr_req_cb(void *arg);
void aps_nwk_data_confirm_cb(void *arg);
void endDevTimeoutReq(void *arg);
void apsAckPeriodic(void);

/* aps_data.c */
void aps_txCacheConfirm(void *arg, u32 status);

/* aps.c, which also defines the two counters. */
extern u8 aps_counter;
extern u8 aps_handle;
void aps_init(void);
u8   aps_get_counter_value(void);
u8   aps_get_handle(void);
void aps_route_discovery_confirm(void *pBuf);
u8   aps_get_current_counter_value(void);
/* aps.c. The request is an nlme_routeDisc_req_t (nwk_nlme_types.h). */
u8   aps_route_disc_req(void *pRouteDiscReq);
u8   aps_txBufInit(void **ppBuf, u8 **ppPayload, u8 len);

/* aps_data.c, not linked by the firmware. */
u8   apsHandleIsExit(u8 handle);
void apsCleanToStopSecondClock(void);

/* aps_me.c: expand a binding-addressed request into its destinations. */
u8   aps_search_dst_from_bind_tbl(aps_data_req_t *pReq,
                                  bind_dst_list_tbl *pBindList);

#endif /* APS_TX_H */
