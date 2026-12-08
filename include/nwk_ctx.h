/*
 * nwk_ctx.h -- the network layer's working context.
 *
 * g_zbNwkCtx (defined in nwk.c) holds the network layer's state that is not
 * part of the NIB: the NLME state machine, the formation scan results, the
 * parent being joined, the join candidate list, the scan parameters, the
 * node's status bits (factory new, joined, trust centre, ...), the PAN ids
 * heard during conflict detection, and the addresses kept for many-to-one
 * and source route repair. The layout is the SDK's
 * zigbee/nwk/includes/nwk_ctx.h, with TL_ZB_MAC_CHANNEL_NUM 16 and
 * PANID_TABLE_SIZE 8: 84 bytes.
 *
 * The type carries no alignment attribute; a unit that wants word-wide
 * access to the object redeclares it with `aligned(4)'.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/nwk/includes/nwk_ctx.h, whose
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

#ifndef NWK_CTX_H
#define NWK_CTX_H

/*
 * The size of the known-PAN-id table, and the number of channels: the
 * 2.4 GHz band has sixteen.
 */
#define PANID_TABLE_SIZE                8
#define TL_ZB_MAC_CHANNEL_NUM           16

/* The SDK's nlme_state_t: what the state nibble at +51 holds. */
#define NLME_STATE_IDLE                         0
#define NLME_STATE_DISC                         1
#define NLME_STATE_FORMATION_ED_SCAN            2
#define NLME_STATE_FORMATION_ACTIVE_SCAN        3
#define NLME_STATE_FORMATION                    4
#define NLME_STATE_ROUTER                       5
#define NLME_STATE_ED_SCAN                      6
#define NLME_STATE_REJOIN                       7
#define NLME_STATE_ORPHAN_SCAN                  8
#define NLME_STATE_PANID_CONFLICT_RESOLUTION    10

/*
 * Kept so the NLDE-DATA confirm of a unicast sent along a many-to-one route
 * can be matched against what was sent: the forwarded frame's destination
 * and source, the MAC-level sender of the last many-to-one route failure
 * status, and the address a send last failed to.
 */
typedef struct {
	u16 nwkFwdDstAddr;              /* +0 */
	u16 nwkFwdSrcAddr;              /* +2 */
	u16 senderAddr;                 /* +4 */
	u16 lastSendFailAddr;           /* +6 */
} manyToOne_repair_t;              /* 8 */

/* The same for a frame sent along a source route. */
typedef struct {
	u16 nwkFwdDstAddr;              /* +0 */
	u16 nwkFwdSrcAddr;              /* +2 */
} srcRoute_repair_t;               /* 4 */

/* The network layer's context, 84 bytes. */
typedef struct {
	/*
	 * Coordinator only: what the two formation scans found, one byte per
	 * channel each -- the energy measured and the number of PANs heard.
	 */
	struct {
		u8 energy_detect[TL_ZB_MAC_CHANNEL_NUM];      /* +0  */
		u8 channel_pan_count[TL_ZB_MAC_CHANNEL_NUM];  /* +16 */
	} formationInfo;

	/*
	 * The parent being joined or rejoined -- one pointer under two names,
	 * because the two procedures never overlap. A
	 * tl_zb_addition_neighbor_entry_t *, left untyped here so that units
	 * which only pass it along need not include the neighbour table.
	 */
	union {
		struct { void *pParent; } assocJoin;          /* +32 */
		struct { void *pParent; } rejoin;
	} join;

	/*
	 * The candidate list a join walks. It carries the pending discovery
	 * confirmation as well -- nwk_discovery.c stores the confirm buffer
	 * here while the upper layer's hook runs. One field, two lifetimes, and
	 * they do not overlap: a discovery has finished by the time a join
	 * starts choosing from its results.
	 */
	u8 *joinCandidateList;                            /* +36 */

	/* Unused; the SDK marks it for removal. */
	void *curJoiningDevTimerEvt;                      /* +40 */

	u32 scanChannels;                                 /* +44 */
	u8  scanDuration;                                 /* +48 */

	/*
	 * The node's status bits, with the SDK's names. joined_pro means
	 * "joined across stack profiles": the parent chosen is on a network
	 * whose stack profile differs from this PRO device's (for instance
	 * plain Zigbee, profile 1), so the device is an end device there and
	 * its MAC does not act as a router (tl_zbNwkParentChoose, nwk_join.c).
	 */
	u8 is_factory_new    : 1;                         /* +49 bit 0 */
	u8 permit_join       : 1;
	u8 joined            : 1;
	u8 router_started    : 1;   /* unused */
	u8 is_tc             : 1;
	u8 joined_pro        : 1;
	u8 panIdConflict     : 1;
	u8 joinAccept        : 1;

	u8 known_panids_cnt  : 4;                         /* +50 */
	u8 discoverRoute     : 1;
	u8 panidUpdateRecv   : 1;
	u8 resv              : 1;
	u8 parentIsChanged   : 1;

	u8 user_state        : 4;                         /* +51 */
	u8 state             : 4;

	u8  parent;                                       /* +52 */
	u8  leaveRejoin;            /* +53, unused */
	u16 new_panid;                                    /* +54 */

	u16 known_panids[PANID_TABLE_SIZE];               /* +56 */

	manyToOne_repair_t manyToOneRepair;               /* +72 */
	srcRoute_repair_t  srcRouteRepair;                /* +80 */
} nwk_ctx_t;                                          /* 84 */

/*
 * Defined in nwk.c. Plain, per the note at the top: a unit that needs the
 * word-aligned view redeclares it, after including this header, with
 * `__attribute__((aligned(4)))'.
 */
extern nwk_ctx_t g_zbNwkCtx;

#endif /* NWK_CTX_H */
