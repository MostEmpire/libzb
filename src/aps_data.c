/*
 * aps_data.c -- the APS data service.
 *
 * The APSDE (Zigbee spec 2.2.4.1) and everything it needs to deliver
 * frames reliably:
 *
 *   transmit    apsDataRequest/aps_data_request build an APS frame in place
 *               of the request and turn it into an NLDE-DATA.request;
 *               binding-addressed sends are expanded to one frame per bound
 *               destination (bindingTxBack); APS commands go out through
 *               aps_cmd_send.
 *   tx cache    every frame sent waits in the transmit cache (apsTxDataPost)
 *               until the network layer confirms it and, when an APS ack was
 *               requested, until the ack arrives (2.2.8.4.3); a destination
 *               with no known short address waits for an NWK_addr_req
 *               answer first. apsTxEventPost is the cache entry's state
 *               machine, apsAckPeriodic its timers, aps_txCacheConfirm and
 *               aps_conf the confirms.
 *   fragments   a payload larger than apsMaxFragmentPayloadSize is sent as
 *               blocks, a window of apsMaxWindowSize blocks at a time, each
 *               window acknowledged with a bitfield (2.2.8.4.5); received
 *               blocks are collected in a two-slot window and reassembled.
 *   receive     aps_nwk_data_indication_cb takes frames from the NWK layer,
 *               matches acknowledgements, and posts the rest to
 *               aps_data_indication_process, which decrypts, acknowledges,
 *               rejects duplicates (2.2.8.4.2) and delivers; inter-PAN
 *               frames come in through aps_interPanDataIndCb.
 *
 * Interface: aps_tx.h (transmit side), aps_rx.h and aps_indication.h
 * (receive side); the fragment windows are aps_fragment_rx.h's and
 * aps_tx.h's, the debug counters aps_runtime.h's.
 *
 * Several functions report impossible conditions through sys_exceptionPost
 * and then carry on. Its first argument is a line number; the numbers
 * passed here are the lines of the calls in Telink's aps_data.c.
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

#include "fw.h"
#include "sdk_zb_common.h"
#include "zb_task_queue.h"   /* tl_zbTaskPost */
#include "sdk_af.h"
#include "sdk_aps.h"
#include "aps_frame_ctrl.h"   /* APS_FC_*, APS_EXT_FC_* */
#include "sdk_ev.h"
#include "sdk_ev_buffer.h"
#include "sdk_ev_timer.h"
#include "sdk_string.h"
#include "af_data.h"
#include "mac_data_primitives.h"
#include "aps_ib.h"
#include "aps_tx.h"
#include "aps_runtime.h"     /* T_DBG_fgmtTout */
#include "nwk_addr_map.h"
#include "nwk_data.h"
#include "ss_apsEnDecrypt.h"
#include "zb_api_fns.h"
#include "zb_storage.h"
#include "sdk_nwk.h"
#include "sdk_zdo.h"
#include "sdk_zdp.h"
#include "sdk_zb_mac.h"

/* This unit sees the AIB 4-aligned. */
extern aps_pib_attributes_t aps_ib __attribute__((aligned(4)));
#include "zb_info.h"
#include "sdk_zb_config.h"
#include "nwk_primitives.h"
#include "zb_buffer_model.h"
#include "nwk_nlme_types.h"
#include "aps_fragment_rx.h"     /* 90 */
#include "aps_rx.h"                   /* 15 */
#include "aps_indication.h"              /* 35 */
#include "second_clock.h"     /* secondClockStop */
#include "af_types.h"
#include "zdp_types.h"           /* zdo_nwk_addr_req_t, zdo_nwk_addr_resp_t */
#include "aps_cmd.h"
#include "ss_zdo_security.h"
#include "nwk_ctx.h"
#include "ss_aps_decrypt.h"

/*
 * How much of a queued request is copied into a fresh buffer when it is
 * sent (apsTxDataSendStart) or sent on to another bound destination
 * (bindingTxBack): the whole 192-byte slot and the first three header bytes,
 * as ZB_BUF_COPY_LEN.
 */
#define APS_TX_REQ_COPY_LEN         195

/* A fragment window has at most eight blocks, one ack bit each. */
#define APS_FRAG_WIN_SLOTS          8

/* The fragment receive window's two slots. */
#define APS_FRAG_RCV_SLOTS          2

/*
 * Request handles. aps_get_handle hands out 0..63, so everything from 64 up
 * is reserved by the APS for its own frames, and their confirms can be
 * recognised by handle: 73 the device announce, 75 an acknowledgement, 0x48
 * a transport-key command sent through a tunnel.
 */
#define APS_TX_HANDLE_RESERVED      64
#define APS_TX_HANDLE_DEV_ANNCE     73
#define APS_TX_HANDLE_ACK           75
#define APS_HANDLE_TRANSPORT_KEY_TUNNEL 0x48

/*
 * The stack revision after which End_Device_Timeout_Request exists (R21 is
 * revision 21).
 */
#define ZB_STACK_REVISION_R21       20

/* zb_common.h's return codes (counted through the enum from RET_OK). */
#define RET_BUF_FULL                57
#define RET_OUT_OF_RANGE            6

/* Exception codes (proj/os/ev.h). */
#define SYS_EXCEPTTION_ZB_APS_PARAM 0x50
#define SYS_EXCEPTTION_ZB_APS_FRAGMENT_TRANS    0x51
#define SYS_EXCEPTTION_ZB_APS_FRAGMENT_RCV  0x52

/*
 * The line numbers passed with those exceptions (see the file comment).
 * aps_data_fragment's three checks are fifteen lines apart in Telink's
 * source.
 */
#define APS_FRAG_NO_REQUEST_LINE    1847
#define APS_FRAG_OFFSET_LINE        1871
#define APS_FRAG_BLOCK_LEN_LINE     1886
#define APS_DATA_REQ_HEAD_LINE      1755

/* No configured inter-frame delay (apsInterframeDelay) means 100 ms. */
#define APS_INTERFRAME_DELAY_DFLT   100
#define APS_DEFAULT_INTERFRAME_DELAY 100

/*
 * The payload has to start more than this many bytes into its buffer, to
 * leave the request room at the head: seven more than the 31-byte request.
 */
#define APS_TX_BUF_HEAD_MIN         38

/*
 * bindingTxBack's interval between bound destinations, in ms; also how long
 * until a destination that got no buffer is tried again.
 */
#define APS_BINDING_TX_INTERVAL     100

/*
 * Where the parsed APS header (aps_hdr_t) sits in a receive buffer, after
 * the 18-byte NLDE-DATA.indication and two spare bytes.
 */
#define APS_IND_APSHDR_OFF          20

/*
 * The inter-PAN network header is two bytes of frame control and nothing
 * else -- no addresses, no radius, no sequence number, because an inter-PAN
 * frame is not routed. The APS header starts straight after it.
 */
#define INTERPAN_NWK_HDR_LEN        2

/*
 * The frame control aps_ack_send puts on an acknowledgement. Frame type 2
 * is the acknowledgement; bit 4 says the frame being acknowledged was a
 * command; bit 7 an extended header.
 */
#define APS_ACK_FC_DATA             0x02
#define APS_ACK_FC_DATA_EXT_HDR     0x82
#define APS_ACK_FC_CMD              0x12

/* The extended header's control byte on a fragment acknowledgement. */
#define APS_EXT_HDR_FRAGMENTATION   0x02

/*
 * A data acknowledgement is a bare APS header -- frame control, both
 * endpoints, the cluster and profile, and the counter -- and a command
 * acknowledgement is the frame control and the counter alone. The extended
 * header adds three more to a data acknowledgement.
 */
#define APS_ACK_HDR_LEN_DATA        8
#define APS_ACK_HDR_LEN_DATA_EXT    11
#define APS_ACK_HDR_LEN_CMD         2

/* NLDE-DATA.request's short (unicast) addressing mode. */
#define NWK_ADDR_MODE_SHORT         2

/* The largest APS auxiliary security header. */
#define APS_ACK_AUX_HDR_MAX         14

/* nwk.h: addressing mode 1 on an indication means it arrived as a multicast. */
#define NLDE_DST_ADDR_MODE_GROUP    1

/* Every block of the window acknowledged, so there is nothing to retransmit. */
#define APS_FRAGMENT_ACK_ALL        0xff

/* The key type of a Transport-Key command carrying the network key. */
#define APS_NETWORK_KEY 1

/*
 * aps_data_request: the broadcast address range (0xfff8 and up) and the
 * bits of an APSDE-DATA.request's txOptions.
 */
#define APS_REQUEST_BROADCAST_MASK 0xfff8
#define APS_REQUEST_INTERPAN 0x80
#define APS_REQUEST_SECURITY 0x01
#define APS_REQUEST_ACK 0x04
#define APS_REQUEST_EXT_HEADER 0x08

/*
 * A byte of the zb_buf_t header the request sits in: hdr.handle is +193 and
 * hdr.id +192. Stored through a byte pointer, which may alias the request
 * sharing the buffer, so request fields are re-read after it. On the path
 * with no short address for the destination, the source endpoint goes into
 * the id byte.
 */
#define ZB_BUF_HDR_BYTE(buf, field)     (((u8 *)(buf))[__builtin_offsetof(zb_buf_t, hdr.field)])

/*
 * The reassembly buffer's header: the 35-byte indication plus the u16
 * running length (aps_fragment_rcv_buf_t).
 */
#define APS_FRAGMENT_REASSEMBLY_PREFIX 37

/*
 * The data service's state, zero-filled at boot: the transmit cache, the
 * two fragment windows, the indication callback and the fragmentation debug
 * counters (whose sizes include unused tail bytes).
 *
 * The transmit cache is a structure of sixteen 28-byte entries followed by
 * a count of the entries in use (449 bytes), aligned on the object rather
 * than on the type. It is defined under a second C name that carries the
 * real symbol as its assembler name, so the code here sees only aps_tx.h's
 * extern declaration and addresses it on its own rather than through a
 * section anchor. Same object, section and symbol.
 *
 * The receive window is ninety bytes; its pointer at +4 and word at +0 are
 * accessed a word at a time, hence the alignment.
 */
aps_tx_cache_t g_apsTxCache_object __asm__("g_apsTxCache") __attribute__((aligned(4)));
aps_fragment_trans_win_t g_apsDataFragmentTransWin;
aps_fragment_rcv_win_t g_apsDataFragmentRcvWin __attribute__((aligned(4)));
void (*g_apsDataIndCb)(void *arg);
volatile u8 T_DBG_fgmt[16];
volatile u8 T_DBG_fgmtBlk[8];
aps_fragment_confirm_stats_t T_DBG_fgmtCnf;
volatile u8 T_DBG_fgmtTout;

/*
 * The fragmented-transfer timer (posted by aps_data_fragment and
 * aps_txCacheConfirm) has run out. Three outcomes from two bytes of the
 * transmit window:
 *
 *   the window is not in use          nothing to do
 *   in use, nothing outstanding       hand the next block to the task loop
 *   in use, something outstanding     resend it (apsDataFragmentReSend)
 *
 * A transfer still waiting on an acknowledgement must not have another
 * block pushed behind it, so the same tick either advances the transfer or
 * repeats it, never both. Returns -1, one-shot: whoever wants another tick
 * arms one.
 */
s32 aps_data_fragment_delay(void *arg)
{
	if (g_apsDataFragmentTransWin.inUse == 0) {
		return -1;
	}

	if (g_apsDataFragmentTransWin.retryPending == 0) {
		tl_zbTaskPost(aps_data_fragment, 0);
	} else {
		apsDataFragmentReSend();
	}

	return -1;
}

/*
 * A cached transmit has no short address for its destination: ask for one
 * with an NWK_addr_req (Zigbee spec 2.4.3.1.1), whose ZDP sequence number
 * goes to *pSeqNo so that aps_nwk_addr_req_cb can match the answer.
 *
 * The request is broadcast to 0xfffc, all routers -- not to the device,
 * which cannot be addressed, that being the problem. Any router holding the
 * mapping answers.
 *
 * Ten bytes of request: the extended address, then two zeroes. The first
 * is the request type -- single rather than extended, so the answer is just
 * the address and not the responder's neighbour list -- and the second is a
 * start index that only matters for the extended form.
 */
void aps_txCacheAsNoShortAddr(u8 *pExtAddr, u8 *pSeqNo)
{
	zdo_nwk_addr_req_t req;

	memcpy(req.ieee_addr_interest, pExtAddr, 8);

	req.req_type = 0;
	req.start_index = 0;

	zb_zdoNwkAddrReq(NWK_BROADCAST_ROUTER_COORDINATOR, &req, pSeqNo, aps_nwk_addr_req_cb);
}

/*
 * Hand a queued transmit request to the network layer. Returns 0 when it was
 * handed over, non-zero when no buffer could be had.
 *
 * The queued buffer begins with the complete NLDE-DATA.request, and it is
 * copied into a fresh buffer rather than sent from the queue's own. The
 * queue keeps its copy because the transmission may have to be repeated --
 * an acknowledgement may not come back -- and the network layer consumes
 * whatever it is given.
 *
 * Copying moves the request, so the payload pointer inside it is rebased by
 * offset: how far the payload sits from the start of the old buffer is how
 * far it sits from the start of the new one. The offset is taken in eight
 * bits, which is enough: a payload never sits 256 bytes into its own
 * buffer.
 *
 * Inter-PAN goes a different way. An inter-PAN frame has no network header
 * to build, so it is handed straight to the network layer's inter-PAN entry
 * point rather than posted as an ordinary data request.
 *
 * A failed allocation confirms the entry as APS_STATUS_INTERNAL_BUF_FULL
 * and returns non-zero: the request has been answered and the entry is
 * finished with, where on the success paths it is still live and waiting
 * for the network layer's confirm.
 */
u8 apsTxDataSendStart(aps_txDataEntry_t *pEntry)
{
	nlde_data_req_t *pReq = pEntry->pReq;
	nlde_data_req_t *pCopy;

	pCopy = zb_buf_allocate();

	if (!pCopy) {
		aps_txCacheConfirm(pEntry, APS_STATUS_INTERNAL_BUF_FULL);

		return 1;
	}

	memcpy(pCopy, pReq, APS_TX_REQ_COPY_LEN);

	pCopy->nsdu = (u8 *)pCopy + (u8)(pReq->nsdu - (u8 *)pReq);

	if (pEntry->interPan) {
		tl_zbNwkInterPanDataReq(pCopy);
	} else {
		tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLDE_DATA_REQ, pCopy);
	}

	return 0;
}

/*
 * Retransmit one block of a fragmented transfer whose acknowledgement came
 * back with gaps in it.
 *
 * The peer answers a window with a bitfield saying which blocks it got. The
 * blocks it did not get have to go again, and this sends one of them: the
 * first slot whose bit is clear. One per call, because the caller is a
 * timer tick and pushing all the missing blocks back into the queue at once
 * would undo the point of having a window.
 *
 * The bit is then set by the retransmission itself. Once the block has been
 * handed back to the transmit queue it is the queue that owns its fate, and
 * this sweep must not pick it a second time. So the bitfield comes to mean
 * "this needs nothing further from me" rather than "the peer has this". The
 * next window acknowledgement brings a fresh bitfield.
 *
 * When the bitfield reaches all-ones there is nothing left to pick, and the
 * retry flag is cleared so that the next tick advances the transfer instead
 * of repeating it.
 *
 * The re-sent entry is reset before it goes: its state back to START and
 * both counters reloaded from the configured limits, so that the retry does
 * not inherit the exhausted counters of the attempt it is replacing.
 */
void apsDataFragmentReSend(void)
{
	aps_txDataEntry_t *pEntry;
	u8 ackBitfield;
	u8 i;

	if (g_apsDataFragmentTransWin.inUse == 0) {
		return;
	}

	if (g_apsDataFragmentTransWin.retryPending == 0) {
		return;
	}

	ackBitfield = g_apsDataFragmentTransWin.ackBitfield;

	if (ackBitfield == 0xff) {
		g_apsDataFragmentTransWin.retryPending = 0;

		return;
	}

	for (i = 0; i < APS_FRAG_WIN_SLOTS; i++) {
		if ((ackBitfield >> i) & 1) {
			continue;
		}

		pEntry = g_apsDataFragmentTransWin.pBlock[i];

		pEntry->state = 0;
		pEntry->ackWaitTimer = APS_ACK_EXPIRY;
		pEntry->retryCnt = APS_MAX_FRAME_RETRIES;

		apsTxEventPost(pEntry, 0, 0);

		g_apsDataFragmentTransWin.ackBitfield |= (1 << i);

		return;
	}
}

/*
 * Run every queued transmit's clock down by one tick, and act on the ones
 * that run out. Called from the stack's one-second clock.
 *
 * Each state has its own counter, and only its own counter moves. An entry
 * waiting for an acknowledgement runs ackWaitTimer; one waiting for an
 * address lookup runs addrWaitTimer; an entry in any other state runs
 * neither. An entry that goes out, is not acknowledged and is retried must
 * not have the retry charged against the time it spent waiting for its
 * address.
 *
 * A silent acknowledgement is APS_STATUS_NO_ACK and is worth retrying, so it
 * is posted as a retry and apsTxEventPost decides whether any retries are
 * left. A silent address lookup is APS_STATUS_NO_SHORT_ADDRESS and is not
 * worth retrying here -- the request went to every router and none of them
 * knew -- so the entry is confirmed with that status and released.
 *
 * The counters are signed and tested for having gone past zero rather than
 * for reaching it, so an entry that arrives already at zero expires at once
 * instead of wrapping round.
 */
void apsAckPeriodic(void)
{
	u8 i;

	for (i = 0; i < APS_TX_CACHE_SIZE; i++) {
		if (!g_apsTxCache.entry[i].used) {
			continue;
		}

		if (g_apsTxCache.entry[i].state == APS_TX_STATE_WAIT_ACK) {
			if (--g_apsTxCache.entry[i].ackWaitTimer <= 0) {
				apsTxEventPost(&g_apsTxCache.entry[i], APS_TX_EVT_RETRY,
				               APS_STATUS_NO_ACK);
			}
		} else if (g_apsTxCache.entry[i].state == APS_TX_STATE_WAIT_ADDR) {
			if (--g_apsTxCache.entry[i].addrWaitTimer <= 0) {
				apsTxEventPost(&g_apsTxCache.entry[i], APS_TX_EVT_CONFIRM,
				               APS_STATUS_NO_SHORT_ADDRESS);
			}
		}
	}
}

/*
 * The state machine of a transmit-cache entry: the one place an entry
 * changes state (APS_TX_STATE_* and APS_TX_EVT_* in aps_tx.h). Everything
 * that can happen to an entry -- it is time to send, the send failed, the
 * send worked, give up -- arrives here as an event, and what it means
 * depends on where the entry already was.
 *
 * The switch is on the state and the event is secondary. START and ABORT do
 * not look at the event at all: an entry only ever reaches START one way,
 * and ABORT is over whatever happened.
 *
 * START chooses between the two ways out of the queue. If the destination
 * has no short address the entry cannot go anywhere yet, so it parks in
 * WAIT_ADDR and the lookup aps_txCacheAsNoShortAddr sent will wake it with
 * a send event. Otherwise it goes now.
 *
 * A send that fails to allocate leaves the state alone, in all three places
 * this function sends from: apsTxDataSendStart has already confirmed the
 * entry and it is finished with.
 *
 * The retry arm is the only one that can refuse. It gives up when the entry
 * wanted no acknowledgement in the first place -- a second transmission
 * would prove nothing -- and when the retry budget is spent. The budget is
 * read before it is decremented, so a budget of one permits one retry and a
 * budget of zero none.
 *
 * A retry that does go out reloads the acknowledgement timer and lands in
 * RESENT rather than SENT. The two are handled identically here; the
 * distinction is for aps_nwk_data_confirm_cb and other readers of the state.
 */
void apsTxEventPost(aps_txDataEntry_t *pEntry, u8 event, u8 status)
{
	switch (pEntry->state) {
		case APS_TX_STATE_START:
			if (pEntry->noShortAddr) {
				pEntry->state = APS_TX_STATE_WAIT_ADDR;
			} else if (apsTxDataSendStart(pEntry) == 0) {
				pEntry->state = APS_TX_STATE_SENT;
			}
			break;

		case APS_TX_STATE_WAIT_ADDR:
			if (event == APS_TX_EVT_SEND) {
				if (apsTxDataSendStart(pEntry) == 0) {
					pEntry->state = APS_TX_STATE_SENT;
				}
			} else if (event == APS_TX_EVT_CONFIRM) {
				aps_txCacheConfirm(pEntry, status);
			}
			break;

		case APS_TX_STATE_SENT:
		case APS_TX_STATE_WAIT_ACK:
		case APS_TX_STATE_RESENT:
			if (event == APS_TX_EVT_RETRY) {
				if (pEntry->ackRequired && pEntry->retryCnt-- != 0) {
					if (apsTxDataSendStart(pEntry) == 0) {
						pEntry->ackWaitTimer = APS_ACK_EXPIRY;
						pEntry->state = APS_TX_STATE_RESENT;
					}
				} else {
					aps_txCacheConfirm(pEntry, status);
				}
			} else if (event == APS_TX_EVT_SENT) {
				pEntry->state = APS_TX_STATE_WAIT_ACK;
			} else if (event == APS_TX_EVT_CONFIRM) {
				aps_txCacheConfirm(pEntry, status);
			}
			break;

		case APS_TX_STATE_ABORT:
			aps_txCacheConfirm(pEntry, status);
			break;
	}
}

/*
 * The network layer has finished with a frame (NLDE-DATA.confirm). Find
 * whose it was and tell it.
 *
 * The confirm carries a handle, not a pointer, so the cache is searched for
 * the entry that sent under that handle. A match has to be in use, carry
 * the right handle, and be in one of the two states that are waiting for a
 * confirm, SENT or RESENT. The state test matters: handles are one byte and
 * get reused, and an entry that has moved on to waiting for an
 * acknowledgement must not be knocked back by a late confirm for an earlier
 * frame that happened to reuse its number.
 *
 * The status decides which of three things happened. SUCCESS and
 * MAC_STA_FRAME_PENDING both mean the frame got out (frame pending is the
 * MAC ack telling us the peer has traffic waiting). The entry then either
 * has an APS acknowledgement still to wait for, or it does not and is
 * finished.
 *
 * NWK_STATUS_ROUTE_DISCOVERY_FAILED and MAC_STA_TRANSACTION_EXPIRED are
 * refusals rather than losses: there is no route to the destination, or the
 * destination never came to collect. Sending the same frame again would get
 * the same answer, so the entry is finished with that status.
 *
 * Everything else -- a busy channel, a missing MAC acknowledgement -- is a
 * transient failure and gets a retry, with the status carried along so that
 * it is what the application hears if the retries run out.
 *
 * The buffer is freed on every path, including the one where no entry
 * matched.
 */
void aps_nwk_data_confirm_cb(void *arg)
{
	nlde_data_cnf_t *pCnf = (nlde_data_cnf_t *)arg;
	aps_txDataEntry_t *pEntry;
	u8 state;
	u8 i;

	for (i = 0; i < APS_TX_CACHE_SIZE; i++) {
		pEntry = &g_apsTxCache.entry[i];

		if (!g_apsTxCache.entry[i].used) {
			continue;
		}

		if (pEntry->nsduHandle != pCnf->nsduHandle) {
			continue;
		}

		state = pEntry->state;

		if (state != APS_TX_STATE_SENT && state != APS_TX_STATE_RESENT) {
			continue;
		}

		/* The retry is the common case. */
		if (unlikely(pCnf->status == MAC_STA_FRAME_PENDING)
		   || pCnf->status == SUCCESS) {
			if (pEntry->ackRequired) {
				apsTxEventPost(&g_apsTxCache.entry[i], APS_TX_EVT_SENT, 0);
			} else {
				apsTxEventPost(&g_apsTxCache.entry[i], APS_TX_EVT_CONFIRM, 0);
			}
		} else if (unlikely(pCnf->status == MAC_STA_TRANSACTION_EXPIRED
		                  || pCnf->status == NWK_STATUS_ROUTE_DISCOVERY_FAILED)) {
			apsTxEventPost(&g_apsTxCache.entry[i], APS_TX_EVT_CONFIRM, pCnf->status);
		} else {
			apsTxEventPost(&g_apsTxCache.entry[i], APS_TX_EVT_RETRY, pCnf->status);
		}

		break;
	}

	zb_buf_free(pCnf);
}

/*
 * What the ZDO hands a response callback. Only the first field, the
 * response itself, is wanted here.
 */
typedef struct {
	u8 *pZdpRsp;                /* +0 */
} zdo_zdpRspInd_t;

/*
 * A router has answered the NWK_addr_req aps_txCacheAsNoShortAddr
 * broadcast (an NWK_addr_rsp, zdo_nwk_addr_resp_t). Release the transmit
 * that was waiting on it.
 *
 * The answer goes into the address map first, unconditionally, before any
 * cache entry is looked for. It is worth having whether or not anything is
 * still waiting for it: another transmit to the same device will not have
 * to ask.
 *
 * Then the cache is searched, and the entry has to satisfy four things: it
 * is in use, it is one that had no short address, it went out under the
 * ZDP sequence number this response is answering, and it is in WAIT_ADDR.
 * The sequence number makes the match exact when two entries are waiting
 * for two different devices at once.
 *
 * The address is written into the NLDE-DATA.request the entry is holding,
 * because the request is what the network layer will read. Then the state
 * goes back to START so that the send event finds an entry ready to go, and
 * the no-address flag is cleared, since START is the one state that reads
 * it.
 *
 * A response with a status other than success is dropped before any of
 * this. It carries no address, so the entry stays in WAIT_ADDR and its timer
 * is what will eventually give up.
 */
void aps_nwk_addr_req_cb(void *arg)
{
	zdo_zdpRspInd_t *pInd = (zdo_zdpRspInd_t *)arg;
	zdo_nwk_addr_resp_t *pRsp;
	aps_txDataEntry_t *pEntry;
	nlde_data_req_t *pReq;
	u16 addrmapIdx;
	u8 state;
	u8 i;

	pRsp = (zdo_nwk_addr_resp_t *)pInd->pZdpRsp;

	if (pRsp->status != ZDO_SUCCESS) {
		return;
	}

	tl_zbNwkAddrMapAdd(pRsp->nwk_addr_remote, pRsp->ieee_addr_remote, &addrmapIdx);

	for (i = 0; i < APS_TX_CACHE_SIZE; i++) {
		pEntry = &g_apsTxCache.entry[i];

		if (!g_apsTxCache.entry[i].used) {
			continue;
		}

		if (!g_apsTxCache.entry[i].noShortAddr) {
			continue;
		}

		if (pEntry->zdpSeqNo != pRsp->seq_num) {
			continue;
		}

		state = pEntry->state;

		if (state != APS_TX_STATE_WAIT_ADDR) {
			continue;
		}

		pReq = (nlde_data_req_t *)pEntry->pReq;

		pReq->dstAddr = pRsp->nwk_addr_remote;

		pEntry->state = APS_TX_STATE_START;
		pEntry->noShortAddr = 0;

		apsTxEventPost(pEntry, APS_TX_EVT_SEND, 0);

		return;
	}
}

/*
 * The fragment receive window's timer: the window has been sitting still
 * for another APS_ACK_EXPIRY seconds. Decide whether it is waiting or dead.
 *
 * -1 cancels the timer and 0 asks for another tick. A window that is not in
 * use has nothing to time and the timer stops. A window that has all its
 * blocks and no reassembly buffer is finished rather than stalled: it is
 * cleared outright and the timer stops.
 *
 * Everything else is a window still waiting, and it gets one tick closer to
 * being given up on. The budget is APS_MAX_FRAME_RETRIES, the same number
 * the transmit side spends on retries, so a receiver waits as long as a
 * sender would keep trying.
 *
 * When it runs out the window is torn down. The reassembly buffer is freed
 * on the way, to the event pool, which it came from, and counted in
 * T_DBG_fgmtTout, which counts abandoned reassemblies. The tick counter and
 * the timer handle are cleared again after the general clear.
 */
s32 aps_data_fragment_process_timeout(void *arg)
{
	if (!g_apsDataFragmentRcvWin.inUse) {
		return -1;
	}

	if (g_apsDataFragmentRcvWin.blockRcvd == g_apsDataFragmentRcvWin.blockNum
	   && g_apsDataFragmentRcvWin.pBuf == 0) {
		memset(&g_apsDataFragmentRcvWin, 0, sizeof(g_apsDataFragmentRcvWin));

		return -1;
	}

	if (++g_apsDataFragmentRcvWin.timeoutCnt < APS_MAX_FRAME_RETRIES) {
		return 0;
	}

	if (g_apsDataFragmentRcvWin.pBuf) {
		T_DBG_fgmtTout++;

		ev_buf_free(g_apsDataFragmentRcvWin.pBuf);
	}

	apsDataFragmentRcvWinClear();

	g_apsDataFragmentRcvWin.timeoutCnt = 0;
	g_apsDataFragmentRcvWin.pTimer = 0;

	return -1;
}

/*
 * Abandon whatever is being reassembled and give every buffer back.
 *
 * A window that is not in use is left alone, so this is safe to call from
 * anywhere without knowing whether a transfer is in flight.
 *
 * The timer is cancelled first, if it is armed. Then the reassembly buffer
 * pointer is dropped without freeing the buffer; the callers that abandon a
 * transfer free it themselves (aps_data_fragment_process_timeout), and on
 * completion it has been handed to the application.
 *
 * Then both slots, each only as far as it filled: the block count bounds
 * the walk, and it is re-read after every free. Each pointer is cleared as
 * it goes.
 *
 * The memset at the end is what resets the window. The loops are not
 * redundant with it: a memset would drop the pointers without freeing what
 * they point at.
 */
void apsDataFragmentRcvWinClear(void)
{
	aps_fragment_rcv_slot_t *pRcvInfo;
	u8 i;
	u8 num;

	if (!g_apsDataFragmentRcvWin.inUse) {
		return;
	}

	if (g_apsDataFragmentRcvWin.pTimer) {
		ev_timer_taskCancel(&g_apsDataFragmentRcvWin.pTimer);
	}

	g_apsDataFragmentRcvWin.pBuf = 0;

	for (i = 0; i < APS_FRAG_RCV_SLOTS; i++) {
		pRcvInfo = &g_apsDataFragmentRcvWin.slot[i];

		if (pRcvInfo->state) {
			for (num = 0; num < pRcvInfo->blockCnt; num++) {
				if (pRcvInfo->pBlock[num]) {
					zb_buf_free(pRcvInfo->pBlock[num]);

					pRcvInfo->pBlock[num] = 0;
				}
			}
		}
	}

	memset(&g_apsDataFragmentRcvWin, 0, sizeof(g_apsDataFragmentRcvWin));
}

/*
 * zb_info_save is declared here taking a u8, against zb_initialize.c's
 * `(void)': the call below passes an argument that the function ignores.
 * This unit therefore does not include zb_initialize.h.
 */
void  zb_info_save(u8 unused);

/*
 * A transmission has been confirmed (APSDE-DATA.confirm). Either the
 * application wanted to know, or the APS did; the handle says which.
 *
 * An application confirm (handle below 64) is copied out of the buffer it
 * arrived in before it goes up, because the application framework runs
 * later, off a task post. A failed allocation drops the confirm silently;
 * there is nowhere to report the failure to. The clear before the copy is
 * redundant with it.
 *
 * The device announce's confirm is the other one handled. A device that has
 * just told the network its address checks that its own entry in the
 * address map agrees, and fixes it if not: this device's short address
 * changes when it joins or rejoins, and nothing else updates the entry it
 * holds for itself. The result is saved to flash, so that the address map
 * agrees with the device after a reset.
 *
 * Then the End_Device_Timeout_Request, on a stack revision that has one.
 * Neither is worth doing until the announce has actually gone out, so a
 * failed confirm skips both.
 */
void aps_conf(void *arg)
{
	apsdeDataConf_t *pConf = (apsdeDataConf_t *)arg;
	apsdeDataConf_t *pCopy;
	u16 shortAddr;
	u16 addrmapIdx;

	if (pConf->handle < APS_TX_HANDLE_RESERVED) {
		pCopy = (apsdeDataConf_t *)ev_buf_allocate(sizeof(apsdeDataConf_t));

		if (!pCopy) {
			return;
		}

		memset(pCopy, 0, sizeof(apsdeDataConf_t));
		memcpy(pCopy, pConf, sizeof(apsdeDataConf_t));

		tl_zbTaskPost(af_dataCnfHandler, pCopy);

		return;
	}

	if (pConf->status != APS_STATUS_SUCCESS) {
		return;
	}

	if (pConf->handle != APS_TX_HANDLE_DEV_ANNCE) {
		return;
	}

	addrmapIdx = 0;

	if (tl_zbShortAddrByExtAddr(&shortAddr, g_zbInfo.macPib.extAddress,
	                          &addrmapIdx) == 0) {
		if (shortAddr != g_zbInfo.macPib.shortAddress) {
			tl_zbNwkAddrMapAdd(g_zbInfo.macPib.shortAddress,
			                   g_zbInfo.macPib.extAddress, &addrmapIdx);

			zb_info_save(0);
		}
	}

	if (af_nodeDescStackRevisionGet() > ZB_STACK_REVISION_R21) {
		tl_zbTaskPost(endDevTimeoutReq, 0);
	}
}

/*
 * Whether any duplicate-rejection clock is still running. The SDK's own
 * name, misspelling included. File-local in Telink's library; exported here
 * (aps_rx.h), in its own .bss section, which the linker script places.
 */
u8 apsDupliateCheckFlag;

/*
 * Age every duplicate-rejection clock by one tick, and stop ticking when
 * they have all run out.
 *
 * A received frame's APS counter is remembered against its sender's
 * address-map entry for a few ticks (Zigbee spec 2.2.8.4.2,
 * apsDuplicateRejectionTimeOut) so that a repeat of it can be recognised and
 * dropped. This is what makes those memories expire, so it has to run while
 * any of them is alive. The flag is both the switch and the answer:
 * aps_data_indication_process sets it when it starts a clock, and this
 * clears it on the first pass that finds nothing left running.
 *
 * The walk is bounded by how many map entries are in use, not by the size
 * of the table: the map has holes, so counting the used ones as they are
 * found and stopping at validNum reaches every live entry without walking
 * the empty tail.
 *
 * The tests read the whole flags byte and mask it; the decrement goes
 * through the bitfield, a read-modify-write of the clock's three bits.
 *
 * The accumulator is an OR of the new values, not a count: it only matters
 * whether any clock is still running. An empty map takes the same exit as
 * a map whose clocks have all expired.
 */
void apsDuplicatePeriodic(void)
{
	u8  clockAny = 0;
	u16 i;
	u32 usedSeen = 0;

	if (!apsDupliateCheckFlag) {
		return;
	}

	for (i = 0; usedSeen < g_nwkAddrMap.validNum; i++) {
		if (!(TL_ADDR_MAP_ENTRY_USED & g_nwkAddrMap.addrMap[i].flags)) {
			continue;
		}

		usedSeen++;

		if (!(TL_ADDR_MAP_ENTRY_DUP_CLOCK & g_nwkAddrMap.addrMap[i].flags)) {
			continue;
		}

		g_nwkAddrMap.addrMap[i].bf.aps_dup_clock--;

		clockAny |= g_nwkAddrMap.addrMap[i].bf.aps_dup_clock;
	}

	if (clockAny == 0) {
		apsDupliateCheckFlag = 0;
	}
}


/*
 * Begin a fragmented transmission (Zigbee spec 2.2.8.4.5). Returns RET_OK,
 * or RET_BUF_FULL.
 *
 * There is one window, so there is one fragmented transfer at a time. An
 * in-use window, or one still holding a request, is refused the same way as
 * a missing buffer. The two tests are not one test twice: the flag is
 * cleared when the transfer finishes and the request pointer when the
 * buffer is handed back, and those are not the same moment.
 *
 * The request is copied, because a fragmented transfer outlives the call
 * that started it. The payload is not copied -- only the pointer is kept --
 * so the payload has to stay put until the transfer confirms.
 *
 * The block count is a ceiling division, the quotient plus one if there is
 * any remainder.
 *
 * The window is armed and then the first block is asked for through the
 * task queue rather than sent here: everything after this point happens on
 * the timer and the queue.
 */
u8 apsDataFragmentRequest(aps_data_req_t *pReq, u8 *pAsdu, u16 asduLen)
{
	aps_data_req_t *pCopy;

	if (g_apsDataFragmentTransWin.inUse || g_apsDataFragmentTransWin.pReq) {
		return RET_BUF_FULL;
	}

	pCopy = (aps_data_req_t *)ev_buf_allocate(sizeof(aps_data_req_t));

	if (!pCopy) {
		return RET_BUF_FULL;
	}

	memset(pCopy, 0, sizeof(aps_data_req_t));
	memcpy(pCopy, pReq, sizeof(aps_data_req_t));

	g_apsDataFragmentTransWin.inUse = 1;
	g_apsDataFragmentTransWin.retryPending = 0;
	g_apsDataFragmentTransWin.ackBitfield = 0xff;
	g_apsDataFragmentTransWin.pReq = pCopy;
	g_apsDataFragmentTransWin.pAsdu = pAsdu;
	g_apsDataFragmentTransWin.asduLen = asduLen;

	g_apsDataFragmentTransWin.blockNum =
		asduLen / aps_ib.aps_fragment_payload_size
		+ ((asduLen % aps_ib.aps_fragment_payload_size) != 0);

	g_apsDataFragmentTransWin.blockIdx = 0;

	tl_zbTaskPost(aps_data_fragment, 0);

	return RET_OK;
}

/*
 * Send the next block of the fragmented transfer.
 *
 * The first block is described differently from all the others, in the
 * extended header (Zigbee spec 2.2.5.1.8). A first block says so and then
 * carries the number of blocks the whole transfer will be, which is how the
 * receiver knows what it is committing to. Every block after it carries its
 * own index instead.
 *
 * An acknowledgement is asked for on the last block of each window
 * (apsMaxWindowSize blocks), and on the last block of the transfer. The
 * request is set when the blocks already in flight fill the window and
 * cleared otherwise -- cleared explicitly, because the request structure is
 * reused for every block.
 *
 * The last block is short: the whole payload less the blocks already sent,
 * computed in eight bits, which bounds a fragmented transfer to what a byte
 * of block length can describe. Three impossible conditions are reported as
 * exceptions -- a window in use with no request (which ends the call), a
 * block offset past the payload, and a last block longer than the block
 * size -- and the last two do not stop the block being sent.
 *
 * The timer is armed only when the block was not accepted (apsDataRequest
 * returns zero on success). A block that went out needs no timer: its
 * confirm (aps_txCacheConfirm) advances the window and arms the timer for
 * the next one. A block that could not be built has nothing coming back for
 * it, so the timer is the only thing that will try again, after the
 * configured inter-frame delay. The same timer serves both roles, which is
 * why aps_data_fragment_delay looks at the window to decide what it is for.
 */
void aps_data_fragment(void *arg)
{
	aps_data_req_t *pReq;
	u8 *pBlock;
	u32 offset;             /* a u16 value */
	u8  len;
	u8  delay;

	if (!g_apsDataFragmentTransWin.inUse) {
		return;
	}

	pReq = g_apsDataFragmentTransWin.pReq;

	if (!pReq) {
		sys_exceptionPost(APS_FRAG_NO_REQUEST_LINE,
		                  SYS_EXCEPTTION_ZB_APS_FRAGMENT_TRANS);

		return;
	}

	if (g_apsDataFragmentTransWin.blockIdx == 0) {
		pReq->extFrameCtrl = APS_EXT_FC_FIRST_FRAGMENT;
		pReq->blockNum = g_apsDataFragmentTransWin.blockNum;
	} else {
		pReq->extFrameCtrl = APS_EXT_FC_FRAGMENT;
		pReq->blockNum = g_apsDataFragmentTransWin.blockIdx;
	}

	if (g_apsDataFragmentTransWin.winBlockCnt
	   < aps_ib.aps_max_window_size - 1) {
		pReq->tx_options &= ~APS_TX_OPT_ACK_TX;
	} else {
		pReq->tx_options |= APS_TX_OPT_ACK_TX;
	}

	pBlock = g_apsDataFragmentTransWin.pAsdu;

	offset = (u16)(g_apsDataFragmentTransWin.blockIdx
	               * aps_ib.aps_fragment_payload_size);

	pBlock = pBlock + offset;

	if (g_apsDataFragmentTransWin.asduLen <= offset) {
		sys_exceptionPost(APS_FRAG_OFFSET_LINE,
		                  SYS_EXCEPTTION_ZB_APS_FRAGMENT_TRANS);
	}

	len = aps_ib.aps_fragment_payload_size;

	if (g_apsDataFragmentTransWin.blockNum - 1
	   <= g_apsDataFragmentTransWin.blockIdx) {
		len = len * g_apsDataFragmentTransWin.blockIdx;
		len = g_apsDataFragmentTransWin.asduLen - len;

		pReq->tx_options |= APS_TX_OPT_ACK_TX;

		if (likely(len > aps_ib.aps_fragment_payload_size)) {
			sys_exceptionPost(APS_FRAG_BLOCK_LEN_LINE,
			                  SYS_EXCEPTTION_ZB_APS_FRAGMENT_TRANS);
		}
	}

	if (!apsDataRequest(pReq, pBlock, len)) {
		return;
	}

	delay = APS_INTERFRAME_DELAY_DFLT;

	if (aps_ib.aps_interframe_delay) {
		delay = aps_ib.aps_interframe_delay;
	}

	ev_timer_taskPost(aps_data_fragment_delay, 0, delay);
}

/*
 * Put one outgoing APS frame together and hand it to the task queue
 * (aps_data_request). Returns RET_OK, RET_BUF_FULL when there is no buffer,
 * or RET_OUT_OF_RANGE when the payload leaves no room for the headers.
 *
 * The frame is built in a fresh buffer, not in the caller's request: the
 * request describes what to send and the buffer is what gets sent, and the
 * two have different lifetimes. tl_bufInitalloc decides where in the buffer
 * the payload goes, leaving room in front of it for the request and the
 * headers the lower layers will prepend. If it leaves too little the frame
 * cannot be built at all, which is a misconfiguration rather than a runtime
 * condition: the buffer goes back and an exception is raised.
 *
 * The handle has to be unique among the transmissions still in the cache,
 * which is what the loop is for. Handles come from a counter masked to six
 * bits, so they wrap every sixty-four frames, and a wrap that lands on a
 * handle the cache is still waiting on would make the confirm for the old
 * frame look like the confirm for the new one. So a colliding handle is
 * thrown away and another is asked for. The cache is sixteen entries and the
 * counter has sixty-four values, so this terminates.
 *
 * The device announce (ZDP profile, Device_annce cluster) is the exception
 * and takes a fixed reserved handle, by which aps_conf recognises its
 * confirm.
 *
 * The payload is copied in first and the request over the head of the
 * buffer second, and then two fields of the copy are corrected: the payload
 * pointer and the length, which is this call's and not the request's.
 */
u8 apsDataRequest(aps_data_req_t *pReq, u8 *pAsdu, u8 asduLen)
{
	aps_data_req_t *pBuf;
	u8 *pPayload;
	aps_txDataEntry_t *pEntry;
	u8  collision;
	u8  handle;

	pBuf = (aps_data_req_t *)zb_buf_allocate();

	if (!pBuf) {
		return RET_BUF_FULL;
	}

	memset(pBuf, 0, sizeof(aps_data_req_t));

	pPayload = (u8 *)tl_bufInitalloc((u8 *)pBuf, asduLen);

	if ((u32)(pPayload - (u8 *)pBuf) <= APS_TX_BUF_HEAD_MIN) {
		zb_buf_free(pBuf);

		sys_exceptionPost(APS_DATA_REQ_HEAD_LINE,
		                  SYS_EXCEPTTION_ZB_APS_PARAM);

		return RET_OUT_OF_RANGE;
	}

	if (pReq->profile_id == 0 && pReq->cluster_id == DEVICE_ANNCE_CLID) {
		pReq->handle = APS_TX_HANDLE_DEV_ANNCE;
	} else {
		do {
			handle = aps_get_handle();

			collision = 0;

			for (pEntry = g_apsTxCache.entry; ; pEntry++) {
				if (pEntry->used && pEntry->nsduHandle == handle) {
					collision = 1;

					break;
				}

				if (pEntry == &g_apsTxCache.entry[APS_TX_CACHE_SIZE - 1]) {
					break;
				}
			}
		} while (collision);

		pReq->handle = handle;
	}

	memcpy(pPayload, pAsdu, asduLen);
	memcpy(pBuf, pReq, sizeof(aps_data_req_t));

	pBuf->asdu = pPayload;
	pBuf->asdu_length = asduLen;

	tl_zbTaskPost(aps_data_request, pBuf);

	return RET_OK;
}

/*
 * Send a bound frame to the next destination on its list (built by
 * aps_search_dst_from_bind_tbl). A timer callback: returns the interval to
 * the next destination, or -1 when the list is done.
 *
 * A binding can name several destinations, and it is one destination per
 * call, on a timer: each destination needs its own buffer, and building
 * them all at once would take as many buffers as the binding has entries.
 * Sending them a tenth of a second apart keeps one buffer in use at a time.
 *
 * The original request buffer is copied and then three fields of the copy
 * are overwritten: the addressing mode, the endpoint and the address.
 * Everything else -- profile, cluster, payload, options -- is the same
 * frame going to a different place. A long destination's address is eight
 * bytes and a group's two; no other kind is produced by the binding
 * expansion.
 *
 * Copying moves the frame, so the payload pointer inside it is rebased by
 * the distance it sat from the start of the old buffer.
 *
 * The count is advanced before the frame is sent, so aps_data_request,
 * called directly, sees a list that has already accounted for this
 * destination.
 *
 * When the last destination has gone, the original frame and the list are
 * released and the timer stops. A failed allocation leaves the list alone
 * and tries the same destination again after the interval.
 */
s32 bindingTxBack(void *arg)
{
	bind_dst_list_tbl *pTbl = (bind_dst_list_tbl *)arg;
	bind_dst_list *pDst;
	aps_data_req_t *pReq;
	aps_data_req_t *pCopy;

	pCopy = (aps_data_req_t *)zb_buf_allocate();

	if (!pCopy) {
		return APS_BINDING_TX_INTERVAL;
	}

	memcpy(pCopy, pTbl->txData, APS_TX_REQ_COPY_LEN);

	pReq = (aps_data_req_t *)pTbl->txData;

	pCopy->asdu = (u8 *)pCopy + (pReq->asdu - (u8 *)pReq);

	pDst = &pTbl->list[pTbl->txCnt];

	pCopy->dst_addr_mode = pDst->dst_addr_mode;
	pCopy->aps_addr.dst_endpoint = pDst->aps_addr.dst_endpoint;

	if (pDst->dst_addr_mode == APS_LONG_DSTADDR_WITHEP) {
		memcpy(pCopy->aps_addr.dst_ext_addr,
		       pDst->aps_addr.dst_ext_addr, 8);
	} else if (pDst->dst_addr_mode == APS_SHORT_GROUPADDR_NOEP) {
		pCopy->aps_addr.dst_group_addr = pDst->aps_addr.dst_group_addr;
	}

	pTbl->txCnt++;

	aps_data_request(pCopy);

	if (pTbl->txCnt >= pTbl->totalCnt) {
		zb_buf_free(pTbl->txData);

		ev_buf_free(pTbl);

		return -1;
	}

	return APS_BINDING_TX_INTERVAL;
}

/*
 * Take a slot in the transmit cache for a frame that is about to go out.
 * Returns the entry, or NULL with the refusal written to the confirm's
 * status.
 *
 * `arg' is the APSDE-DATA.confirm prepared for the frame
 * (apsdeDataConf_t); the entry's destination, addressing, handle and APS
 * counter are copied from it, and `pBuf' is the buffer holding the frame.
 *
 * Two passes over the table, looking for different things. The first asks
 * whether this frame may be sent at all; the second asks where to put it.
 *
 * The first pass refuses on two grounds. A cached frame for the same
 * destination that is already waiting for that destination's short
 * address means the lookup is in flight and a second frame would send a
 * second lookup (APS_STATUS_SHORT_ADDR_REQUESTING). A cached frame with the
 * same handle means the confirms would be indistinguishable
 * (APS_STATUS_HANDLE_BACKING).
 *
 * The second pass takes the first free entry; a full table is reported as
 * APS_STATUS_INTERNAL_BUF_FULL.
 *
 * The three flag arguments are what the request does not say: whether an
 * acknowledgement is wanted, whether the destination has no short address
 * yet, and whether this is inter-PAN. Each is stored into a one-bit field,
 * so only its low bit counts. ss_apsTunnelCmdHandle passes
 * `pAsdu[9] & 0x40' as ackRequired, which is 0 or 0x40 and never 1, so a
 * tunnelled command never asks for an acknowledgement, whatever its inner
 * header says; this is Telink's behaviour.
 *
 * The two timers are loaded from the configured limits and are not the
 * same limit. The acknowledgement timer is one expiry, because one attempt
 * is what it measures. The address timer is every retry's worth plus one,
 * because an address lookup has to outlast the whole retry budget.
 *
 * The caller then posts a send event to the entry.
 */
void *apsTxDataPost(u8 ackRequired, u8 noShortAddr, u8 interPan, void *pBuf,
                    void *arg)
{
	apsdeDataConf_t *pReq = arg;
	aps_txDataEntry_t *pEntry;

	for (pEntry = g_apsTxCache.entry; ; pEntry++) {
		if (pEntry->used) {
			if (memcmp(pEntry->dstAddr, pReq->dstAddr.extAddr, 8) == 0
			   && pEntry->state == APS_TX_STATE_WAIT_ADDR) {
				pReq->status = APS_STATUS_SHORT_ADDR_REQUESTING;

				return 0;
			}

			if (pReq->handle == pEntry->nsduHandle) {
				pReq->status = APS_STATUS_HANDLE_BACKING;

				return 0;
			}
		}

		if (pEntry == &g_apsTxCache.entry[APS_TX_CACHE_SIZE - 1]) {
			break;
		}
	}

	for (pEntry = g_apsTxCache.entry; pEntry->used; pEntry++) {
		if (pEntry == &g_apsTxCache.entry[APS_TX_CACHE_SIZE - 1]) {
			pReq->status = APS_STATUS_INTERNAL_BUF_FULL;

			return 0;
		}
	}

	memset(pEntry, 0, sizeof(aps_txDataEntry_t));

	pEntry->used = 1;
	pEntry->dstAddrMode = pReq->dstAddrMode;

	memcpy(pEntry->dstAddr, pReq->dstAddr.extAddr, 8);

	pEntry->dstEndpoint = pReq->dstEndpoint;
	pEntry->srcEndpoint = pReq->srcEndpoint;
	pEntry->nsduHandle = pReq->handle;
	pEntry->apsCounter = pReq->apsCnt;
	pEntry->clusterId = pReq->clusterId;
	pEntry->pReq = pBuf;

	pEntry->state = APS_TX_STATE_START;
	pEntry->ackRequired = ackRequired;
	pEntry->noShortAddr = noShortAddr;

	pEntry->retryCnt = APS_MAX_FRAME_RETRIES;

	pEntry->interPan = interPan;

	pEntry->addrWaitTimer = (APS_MAX_FRAME_RETRIES + 1) * APS_ACK_EXPIRY;
	pEntry->ackWaitTimer = APS_ACK_EXPIRY;

	g_apsTxCache.usedCnt++;

	return pEntry;
}

/*
 * Turn a received network frame into the APSDE-DATA.indication the APS
 * hands upward, in the buffer it arrived in.
 *
 * The output overlaps both inputs: the NLDE-DATA.indication occupies the
 * first eighteen bytes and the parsed APS header the fifteen from offset
 * twenty, and the thirty-five bytes of output cover both. So both are copied
 * onto the stack before the buffer is cleared and rebuilt.
 *
 * Rebuilding in place keeps the payload where it is: the ASDU pointer is
 * the network payload advanced past the APS header, still inside this same
 * buffer.
 *
 * The destination comes from two different places depending on the
 * delivery mode. A group frame carries its group address in the APS header,
 * in the position a destination endpoint occupies otherwise, and the
 * indication reports it with the group addressing mode. Anything else
 * reports the network-layer destination with the short mode. The source is
 * always a short address.
 *
 * The signal level is read from the pool buffer's own header (hdr.rssi, at
 * +194), past everything the clear touches, which is where the radio left
 * it. The security status records APS and NWK security separately.
 */
void aps_indPrimBuild(void *arg)
{
	aps_data_ind_t *pInd = (aps_data_ind_t *)arg;
	nlde_data_ind_t nlde;
	aps_hdr_t hdr;

	memcpy(&nlde, arg, sizeof(nlde_data_ind_t));
	hdr = *(aps_hdr_t *)((u8 *)arg + APS_IND_APSHDR_OFF);

	memset(pInd, 0, sizeof(aps_data_ind_t));

	pInd->cluster_id = hdr.clusterId;
	pInd->profile_id = hdr.profileId;
	pInd->src_ep = hdr.srcEndpoint;
	pInd->dst_ep = hdr.dstEndpoint;
	pInd->src_short_addr = hdr.srcAddr;
	pInd->src_addr_mode = APS_SHORT_DSTADDR_WITHEP;
	pInd->srcMacAddr = nlde.srcMacAddr;
	pInd->aps_counter = hdr.apsCounter;
	pInd->lqi = nlde.lqi;
	pInd->rssi = ((zb_buf_t *)arg)->hdr.rssi;

	if ((hdr.frameControl & APS_FC_DELIVERY_MODE_MASK) == APS_DELIVERY_GROUP) {
		pInd->dst_addr = hdr.groupId;
		pInd->dst_addr_mode = APS_SHORT_GROUPADDR_NOEP;
	} else {
		pInd->dst_addr = nlde.dstAddr;
		pInd->dst_addr_mode = APS_SHORT_DSTADDR_WITHEP;
	}

	pInd->asdu = nlde.nsdu + hdr.hdrLen;
	pInd->asduLength = nlde.nsduLen - hdr.hdrLen;

	if (hdr.frameControl & APS_FC_SECURITY) {
		pInd->security_status |= APS_IND_SEC_APS;
	}

	if (nlde.securityUse) {
		pInd->security_status |= APS_IND_SEC_NWK;
	}
}

/*
 * The PAN the last inter-PAN frame came from, which is the PAN a reply must
 * go to. A global rather than a field of the indication because the reply
 * is sent later, by application code that was never given the frame.
 */
u16 dstPanID;


/*
 * Take delivery of an inter-PAN frame (ZLL / touchlink, forwarded as the
 * MAC indication by tl_zbMacInterPanDataHandle) and turn it into an
 * ordinary APSDE-DATA.indication.
 *
 * The result is the same aps_data_ind_t any other received frame produces,
 * so the application does not have to know that a frame arrived from
 * outside the network.
 *
 * The APS header is parsed into the buffer at offset twenty, over the MAC
 * indication's source address. That is safe because the source address has
 * already been copied into the indication being built on the stack. The
 * parser's return value, the header length, is written into the header's
 * first byte, which the parser leaves alone.
 *
 * The frame is delivered to the first endpoint that lists the cluster, and
 * dropped if none does. An inter-PAN header has no endpoint fields, so the
 * cluster is the only thing that can route it.
 *
 * The indication is built on the stack and copied over the buffer at the
 * end, because the buffer is read up to the moment the endpoint is found,
 * and a frame that finds no endpoint is released untouched.
 */
void aps_interPanDataIndCb(void *arg)
{
	zb_mscp_data_ind_t *pMacInd = arg;
	aps_hdr_t *pHdr = (aps_hdr_t *)((u8 *)arg + APS_IND_APSHDR_OFF);
	af_endpoint_descriptor_t *pEpDesc;
	aps_data_ind_t ind;
	u8 *pAsdu;
	u16 clusterId;
	u8  asduLen;
	u8  hdrLen;
	u8  epNum;
	u8  i;

	pAsdu   = pMacInd->msdu + INTERPAN_NWK_HDR_LEN;
	asduLen = pMacInd->msduLength - INTERPAN_NWK_HDR_LEN;

	dstPanID = pMacInd->srcPanId;

	memset(&ind, 0, sizeof(ind));

	ind.lqi = pMacInd->mpduLinkQuality;
	ind.src_addr_mode = pMacInd->srcAddr.addrMode;

	if (pMacInd->srcAddr.addrMode == APS_LONG_DSTADDR_WITHEP) {
		memcpy(ind.src_ext_addr, pMacInd->srcAddr.addr.extAddr, 8);
	} else {
		ind.src_short_addr = pMacInd->srcAddr.addr.shortAddr;
	}

	if (pMacInd->dstAddr.addrMode == APS_SHORT_DSTADDR_WITHEP) {
		ind.dst_addr = pMacInd->dstAddr.addr.shortAddr;
	}

	hdrLen = aps_hdr_parse(pAsdu, pHdr);

	pHdr->hdrLen = hdrLen;

	clusterId = pHdr->clusterId;

	ind.cluster_id = clusterId;
	ind.profile_id = pHdr->profileId;
	ind.asdu = pAsdu + hdrLen;
	ind.asduLength = asduLen - hdrLen;

	pEpDesc = af_epDescriptorGet();
	epNum = af_availableEpNumGet();

	for (i = 0; i < epNum; i++) {
		if (af_clsuterIdMatched(clusterId,
		                       pEpDesc[i].correspond_simple_desc)) {
			ind.dst_ep = pEpDesc[i].ep;

			break;
		}
	}

	if (i >= epNum) {
		zb_buf_free(arg);

		return;
	}

	memcpy(arg, &ind, sizeof(ind));

	tl_zbTaskPost(af_aps_data_entry, arg);
}
/*
 * Send an End_Device_Timeout_Request: empty in this router build.
 *
 * aps_conf posts it once the device announce has been confirmed, on a stack
 * revision past R21. That request (Zigbee R21 NWK command) is the one an
 * end device sends its parent to negotiate how long the parent keeps it in
 * the child table. A router is the parent in that exchange and never the
 * child -- nwkEndDevTimeoutReqCmdHandler in nwk_endDev_timeout.c is its
 * answer -- so it has no occasion to send one. The argument is ignored.
 */
void endDevTimeoutReq(void *arg)
{
	(void)arg;
}
/*
 * The buffer a fragmented transfer is reassembled into, which the receive
 * window's `pBuf' points at:
 *
 *   +0   the first block's indication, copied in whole, so the finished
 *        transfer can be handed to af_aps_data_fragment_entry as if it were
 *        an ordinary reception
 *   +35  the running total of payload bytes, added to as each block lands
 *   +37  the payload, block n at n * blockSize
 *
 * It is reached through a pointer, so under -fpack-struct its alignment is
 * one and the total at +35 is read and written a byte at a time.
 */
typedef struct {
	aps_data_ind_t ind;         /* +0  */
	u16            totalLength; /* +35 */
	u8             payload[1];  /* +37 */
} aps_fragment_rcv_buf_t;


/*
 * A slot of the receive window is complete (state RCVING): fold its blocks
 * into the reassembly buffer.
 *
 * Each block is first turned into an indication (aps_indPrimBuild). The
 * first block of a transfer (the slot's firstBlock is zero) does two things
 * the rest do not: its length becomes the window's block size, used from
 * then on to place every block, and its indication is copied into the
 * reassembly buffer, so the finished transfer arrives with the addressing,
 * cluster and security of the fragment that opened it.
 *
 * Each block's payload is copied in and its length added to the running
 * total; the block's buffer is then released and `blockRcvd' counts up.
 * The slot itself is cleared when the walk ends.
 *
 * The destination pointer accumulates: pDst starts at the payload and has
 * (firstBlock + i) * blockSize added for each block, rather than being set
 * to payload + (firstBlock + i) * blockSize. That places blocks correctly
 * only while a slot holds at most two blocks; a third lands a block too far
 * along. This is Telink's behaviour.
 *
 * Then `blockRcvd' against `blockNum': equal means complete, and the buffer
 * is handed to af_aps_data_fragment_entry and the window torn down. Greater
 * means more blocks arrived than the transfer declared, which is reported
 * as an exception, after which the counters are re-read and the equality
 * retested. A window with no reassembly buffer is the other exception.
 */
void apsRcvingWindowHandling(aps_fragment_rcv_slot_t *pSlot)
{
	aps_fragment_rcv_buf_t *pBuf;
	aps_data_ind_t         *pInd;
	u8                     *pDst;
	u8                      i;
	u8                      blockRcvd;
	u8                      blockNum;

	if (pSlot->state != APS_FRAGMENT_SLOT_STATE_RCVING) {
		return;
	}

	pBuf = (aps_fragment_rcv_buf_t *)g_apsDataFragmentRcvWin.pBuf;

	if (!pBuf) {
		sys_exceptionPost(451, SYS_EXCEPTTION_ZB_APS_FRAGMENT_RCV);

		return;
	}

	if (likely(pSlot->blockCnt)) {
		pDst = pBuf->payload;

		for (i = 0; i < pSlot->blockCnt; i++) {
			if (!pSlot->pBlock[i]) {
				continue;
			}

			aps_indPrimBuild(pSlot->pBlock[i]);

			pInd = pSlot->pBlock[i];

			if (pSlot->firstBlock == 0) {
				g_apsDataFragmentRcvWin.blockSize =
				        pInd->asduLength;

				memcpy(&pBuf->ind, pInd,
				       sizeof(aps_data_ind_t));
			}

			pDst += (pSlot->firstBlock + i)
			        * g_apsDataFragmentRcvWin.blockSize;

			memcpy(pDst, pInd->asdu, pInd->asduLength);

			pBuf->totalLength += pInd->asduLength;

			zb_buf_free(pSlot->pBlock[i]);

			pSlot->pBlock[i] = 0;

			g_apsDataFragmentRcvWin.blockRcvd++;
		}
	}

	memset(pSlot, 0, sizeof(aps_fragment_rcv_slot_t));

	blockRcvd = g_apsDataFragmentRcvWin.blockRcvd;
	blockNum  = g_apsDataFragmentRcvWin.blockNum;

	if (blockRcvd > blockNum) {
		sys_exceptionPost(482, SYS_EXCEPTTION_ZB_APS_FRAGMENT_RCV);

		blockRcvd = g_apsDataFragmentRcvWin.blockRcvd;
		blockNum  = g_apsDataFragmentRcvWin.blockNum;
	}

	if (blockRcvd != blockNum) {
		return;
	}

	tl_zbTaskPost(af_aps_data_fragment_entry, pBuf);

	apsDataFragmentRcvWinClear();
}

/*
 * Acknowledge one received APS frame (Zigbee spec 2.2.8.4.3). Returns 0,
 * APS_STATUS_INTERNAL_BUF_FULL, or APS_STATUS_SECURITY_FAIL.
 *
 * The acknowledgement goes back to the frame's source, and for a data frame
 * it carries the source endpoint, cluster, profile, destination endpoint
 * and counter of the frame it acknowledges (Zigbee spec 2.2.5.2.3), so the
 * sender can match the two.
 *
 * A command frame is acknowledged with two bytes, the frame control and the
 * counter; bit 4 of the frame control (ack format) tells the receiver which
 * of the two it is holding.
 *
 * Fragmentation is acknowledged through the extended header, which carries
 * the block being acknowledged and the caller's bitfield of which blocks in
 * the window have arrived.
 *
 * A secured frame is acknowledged securely. The auxiliary header is built
 * first so that its length is known before the frame is placed in the
 * buffer, and the acknowledgement is then encrypted for the extended
 * address of the frame's source. Failing to find that address frees the
 * buffer and reports the failure; a failed encryption has already handed
 * the buffer to the security code.
 */
u8 aps_ack_send(void *arg, u8 ackBitfield)
{
	nlde_data_req_t *pReq;
	aps_hdr_t         *pHdr;
	u8                *pFrame;
	u8                *pCursor;
	u8                 auxHdr[APS_ACK_AUX_HDR_MAX];
	u8                 dstExtAddr[EXT_ADDR_LEN];
	u8                 frameCtrl;
	u8                 hdrLen;
	u8                 auxLen;

	pReq = zb_buf_allocate();

	if (!pReq) {
		return APS_STATUS_INTERNAL_BUF_FULL;
	}

	pHdr = (aps_hdr_t *)((u8 *)arg + APS_IND_APSHDR_OFF);

	memset(auxHdr, 0, sizeof(auxHdr));

	if ((pHdr->frameControl & APS_FC_FRAME_TYPE_MASK)
	   == APS_FRAME_TYPE_CMD) {
		hdrLen    = APS_ACK_HDR_LEN_CMD;
		frameCtrl = APS_ACK_FC_CMD;
		auxLen    = 0;

		pFrame = tl_bufInitalloc(pReq, APS_ACK_HDR_LEN_CMD);

		pFrame[0] = APS_ACK_FC_CMD;

		pCursor = pFrame + 1;

		pCursor[0] = pHdr->apsCounter;
		pCursor   += 1;
	} else {
		if (pHdr->frameControl & APS_FC_EXT_HEADER) {
			frameCtrl = APS_ACK_FC_DATA_EXT_HDR;
			hdrLen    = APS_ACK_HDR_LEN_DATA_EXT;
		} else {
			frameCtrl = APS_ACK_FC_DATA;
			hdrLen    = APS_ACK_HDR_LEN_DATA;
		}

		auxLen = 0;

		if (pHdr->frameControl & APS_FC_SECURITY) {
			frameCtrl &= ~APS_FC_SECURITY;
			frameCtrl |= APS_FC_SECURITY;

			auxLen = ss_apsEnAuxHdrFill(auxHdr, 0, 0);

			hdrLen = (u8)(hdrLen + auxLen);
		}

		pFrame = tl_bufInitalloc(pReq, hdrLen);

		pFrame[0] = (u8)(frameCtrl & ~APS_FC_ACK_FORMAT);

		pCursor = pFrame + 1;

		*pCursor++ = pHdr->srcEndpoint;
		*pCursor++ = (u8)pHdr->clusterId;
		*pCursor++ = (u8)(pHdr->clusterId >> 8);
		*pCursor++ = (u8)pHdr->profileId;
		*pCursor++ = (u8)(pHdr->profileId >> 8);
		*pCursor++ = pHdr->dstEndpoint;
		*pCursor++ = pHdr->apsCounter;
	}

	/* Bit 7 of the frame control, the extended header, tested as the sign. */
	if (unlikely((s8)pHdr->frameControl < 0)) {
		*pCursor++ = APS_EXT_HDR_FRAGMENTATION;
		*pCursor++ = pHdr->blockNumber;
		*pCursor++ = ackBitfield;
	}

	if (!auxLen) {
		memset(pReq, 0, APS_TX_REQ_CLEAR_LEN);

		pReq->radius         = 0;
		pReq->addrMode       = NWK_ADDR_MODE_SHORT;
		pReq->discoverRoute  = 1;
		pReq->dstAddr        = pHdr->srcAddr;
		pReq->securityEnable = 1;
		pReq->ndsuHandle     = APS_TX_HANDLE_ACK;
		pReq->nsduLen        = hdrLen;
		pReq->nsdu           = pFrame;
	} else {
		memcpy(pCursor, auxHdr, auxLen);

		memset(pReq, 0, APS_TX_REQ_CLEAR_LEN);

		pReq->addrMode       = NWK_ADDR_MODE_SHORT;
		pReq->discoverRoute  = 1;
		pReq->dstAddr        = pHdr->srcAddr;
		pReq->securityEnable = 1;
		pReq->ndsuHandle     = APS_TX_HANDLE_ACK;
		pReq->nsduLen        = hdrLen;
		pReq->nsdu           = pFrame;

		if (zb_address_ieee_by_short_u16(pHdr->srcAddr, dstExtAddr)) {
			zb_buf_free(pReq);

			return APS_STATUS_SECURITY_FAIL;
		}

		if (ss_apsSecureFrame(pReq, hdrLen, (u8)(hdrLen - auxLen),
		                     dstExtAddr)) {
			return APS_STATUS_SECURITY_FAIL;
		}
	}

	tl_zbPrimitivePost(TL_Q_HIGH2NWK, NWK_NLDE_DATA_REQ, pReq);

	return 0;
}

/*
 * Record a fragment acknowledgement's bitfield in the transmit window and
 * mark the highest block that is still outstanding, and still has a live
 * cache entry, as needing an acknowledgement again. Inlined into
 * aps_ack_handle.
 */
static void apsDataFragmentBlocksUpdate(u8 ackBit)
{
	u8 bits;
	s8 i;

	if (!g_apsDataFragmentTransWin.inUse) {
		return;
	}

	/*
	 * Bits at or above the window size describe blocks that do not
	 * exist, so they are forced to look acknowledged rather than being
	 * searched for.
	 */
	bits = (u8)(ackBit | -(1 << aps_ib.aps_max_window_size));

	for (i = 7; i >= 0; i--) {
		if ((bits >> i) & 1) {
			continue;
		}

		if (!g_apsDataFragmentTransWin.pBlock[i]->used) {
			continue;
		}

		g_apsDataFragmentTransWin.pBlock[i]->ackRequired = 1;

		break;
	}

	g_apsDataFragmentTransWin.retryPending = 1;
	g_apsDataFragmentTransWin.ackBitfield  = bits;
}

/*
 * Match an APS acknowledgement against the transmit cache, by APS counter.
 * The caller frees the frame.
 *
 * An unfragmented frame is simply confirmed. For a fragmented one the
 * acknowledgement must carry the extended header and the block number of
 * the window's first block (zero when that is the transfer's block count,
 * i.e. the first window). An all-ones bitfield means every block of the
 * window arrived and the entry is confirmed; otherwise the entry is reset to
 * START with a fresh expiry and retry count, because the peer has just
 * shown it is listening, and the missing blocks are resent.
 */
static void aps_ack_handle(aps_hdr_t *pHdr)
{
	aps_txDataEntry_t *pEntry;
	u8                 i;
	u8                 blockNum;

	for (i = 0; i < APS_TX_CACHE_SIZE; i++) {
		pEntry = &g_apsTxCache.entry[i];

		if (!pEntry->used
		   || pEntry->state != APS_TX_STATE_WAIT_ACK) {
			continue;
		}

		if (pEntry->apsCounter != pHdr->apsCounter) {
			continue;
		}

		if (!pEntry->fragmented) {
			apsTxEventPost(pEntry, APS_TX_EVT_CONFIRM, 0);

			return;
		}

		if (!(pHdr->frameControl & APS_FC_EXT_HEADER)) {
			continue;
		}

		blockNum = g_apsDataFragmentTransWin.pBlock[0]->blockNumber;

		if (blockNum == g_apsDataFragmentTransWin.blockNum) {
			blockNum = 0;
		}

		if (pHdr->blockNumber != blockNum) {
			continue;
		}

		if (pHdr->ackBitfield == APS_FRAGMENT_ACK_ALL) {
			apsTxEventPost(pEntry, APS_TX_EVT_CONFIRM, 0);

			return;
		}

		pEntry->state       = APS_TX_STATE_START;
		pEntry->ackWaitTimer = (s8)APS_ACK_EXPIRY;
		pEntry->retryCnt    = APS_MAX_FRAME_RETRIES;
		pEntry->ackRequired = 0;

		apsDataFragmentBlocksUpdate(pHdr->ackBitfield);

		apsDataFragmentReSend();

		return;
	}
}

/*
 * The network layer has a frame for the APS (NLDE-DATA.indication); decide
 * what to do with it.
 *
 * This runs on the network layer's callback and does as little as it can:
 * the header is parsed (into the buffer at APS_IND_APSHDR_OFF, with the
 * network source address), the frame is checked for being worth passing
 * on, and the work of handling it is posted as a task.
 *
 * A frame that arrived as an NWK multicast is rewritten to look like an APS
 * group frame: the group goes where the destination endpoint would be and
 * the delivery mode becomes group, so everything downstream reads one
 * header.
 *
 * An acknowledgement is matched against the transmit cache
 * (aps_ack_handle) and then freed. Other frames are dropped when the header
 * leaves no payload, and data frames also when no local endpoint serves the
 * profile; group-addressed data skips the profile check, because a group
 * frame is addressed to whoever is in the group.
 */
void aps_nwk_data_indication_cb(void *arg)
{
	nlde_data_ind_t   *pInd = (nlde_data_ind_t *)arg;
	aps_hdr_t         *pHdr;
	u8                 hdrLen;
	u8                 frameCtrl;

	pHdr = (aps_hdr_t *)((u8 *)arg + APS_IND_APSHDR_OFF);

	hdrLen = aps_hdr_parse(pInd->nsdu, pHdr);

	pHdr->hdrLen  = hdrLen;
	pHdr->srcAddr = pInd->srcAddr;

	if (pInd->dstAddrMode == NLDE_DST_ADDR_MODE_GROUP) {
		pHdr->dstEndpoint = APS_ENDPOINT_NONE;

		pHdr->frameControl &= ~APS_FC_DELIVERY_MODE_MASK;
		pHdr->frameControl |= APS_DELIVERY_GROUP;

		pHdr->groupId = pInd->dstAddr;
	}

	frameCtrl = pHdr->frameControl;

	if ((frameCtrl & APS_FC_FRAME_TYPE_MASK) == APS_FRAME_TYPE_ACK) {
		aps_ack_handle(pHdr);
	} else if (pInd->nsduLen > hdrLen) {
		if ((frameCtrl & APS_FC_FRAME_TYPE_MASK) != APS_FRAME_TYPE_DATA
		   || (frameCtrl & APS_FC_DELIVERY_MODE_MASK) == APS_DELIVERY_GROUP
		   || af_profileMatchedLocal(pHdr->profileId, pHdr->dstEndpoint)) {
			tl_zbTaskPost(aps_data_indication_process, arg);

			return;
		}
	}

	zb_buf_free(arg);
}

/* Register the application's hook that sees every APSDE-DATA.indication. */
void tl_apsDataIndRegister(void (*cb)(void *arg))
{
	g_apsDataIndCb = cb;
}

/*
 * Return whether a frame with this NSDU handle is still in the transmit
 * cache. The handle goes to the network layer with the frame, so a new one
 * must not be in use. Not linked by this firmware.
 */
u8 apsHandleIsExit(u8 handle)
{
	aps_txDataEntry_t *cache = g_apsTxCache.entry;
	u8 i;

	for (i = 0; i < APS_TX_CACHE_SIZE; i++, cache++) {
		if (cache->used && cache->nsduHandle == handle) {
			return 1;
		}
	}

	return 0;
}

/*
 * Stop the second clock if the APS layer no longer needs it: no duplicate
 * check is running and no cached frame waits for an address or an
 * acknowledgement, the two states the clock times out. Not linked by this
 * firmware.
 */
void apsCleanToStopSecondClock(void)
{
	u8 i;

	if (apsDupliateCheckFlag) {
		return;
	}

	for (i = 0; i < APS_TX_CACHE_SIZE; i++) {
		if (g_apsTxCache.entry[i].used) {
			if (g_apsTxCache.entry[i].noShortAddr
			   && g_apsTxCache.entry[i].state == APS_TX_STATE_WAIT_ADDR) {
				return;
			}
			if (g_apsTxCache.entry[i].ackRequired
			   && g_apsTxCache.entry[i].state == APS_TX_STATE_WAIT_ACK) {
				return;
			}
		}
	}

	secondClockStop();
}

/*
 * Send an APS command frame (Zigbee spec 4.4.10): build the two-byte
 * command header in front of the command, optionally secure it at the APS
 * layer and wrap it for a tunnel, and queue the network request in the
 * transmit cache.
 *
 * `handle' is the request handle; APS_HANDLE_TRANSPORT_KEY_TUNNEL marks a
 * Transport-Key command that is to be tunnelled (APS Tunnel command, 4.4.10.8)
 * to a joining device through its parent: the frame is secured with the
 * destination taken from the tunnel header, then the tunnel's own frame
 * control, counter and command id are put in front of it.
 *
 * A Transport-Key carrying the network key is sent with route discovery
 * off, and, unless the network is distributed or the frame is tunnelled or
 * broadcast, with a radius of one: it goes to a neighbour.
 *
 * Failures before encryption free the caller's buffer. An encryption
 * failure has already handed the buffer to the security code, so it is
 * only confirmed. A refusal by the transmit cache reports the status
 * apsTxDataPost wrote. A destination with no known short address is sent
 * once its address has been looked up (aps_txCacheAsNoShortAddr).
 */
void aps_cmd_send(aps_cmd_req_t *request, u8 handle)
{
	nlde_data_req_t *network = request->pBuf;
	u8 counter = aps_get_counter_value();
	apsdeDataConf_t confirmation;
	u8 header[4];   /* two used */
	u8 auxiliary[14];
	u8 discoverRoute, radius = 0, headerLength, tunnel, ackRequired, missingAddress;
	u8 destinationMode;
	u8 *frame, *destination;
	u16 mapIndex;
	aps_txDataEntry_t *entry;

	memset(&confirmation, 0, sizeof(confirmation));
	confirmation.apsCnt = counter;
	confirmation.handle = handle;
	tunnel = handle == APS_HANDLE_TRANSPORT_KEY_TUNNEL;
	destinationMode = request->dstAddrMode;
	confirmation.dstAddrMode = destinationMode;
	if (destinationMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		confirmation.dstAddr.shortAddr = request->dstAddr.shortAddr;
	} else {
		memcpy(confirmation.dstAddr.extAddr, request->dstAddr.extAddr, 8);
		if ((u8)(destinationMode - ZB_ADDR_16BIT_DEV_OR_BROADCAST) > 1) {
			confirmation.status = APS_STATUS_INVALID_PARAMETER;
			goto rejected;
		}
	}
	discoverRoute = g_zbNwkCtx.discoverRoute;
	if (request->asdu[0] == APS_CMD_TRANSPORT_KEY && request->asdu[1] == APS_NETWORK_KEY) {
		if (!ss_securityModeIsDistributed() && handle != APS_HANDLE_TRANSPORT_KEY_TUNNEL) {
			if (request->dstAddrMode != ZB_ADDR_16BIT_DEV_OR_BROADCAST
			   || (request->dstAddr.shortAddr & NWK_BROADCAST_MASK) != NWK_BROADCAST_MASK) {
				radius = 1;
			}
		}
		discoverRoute = 0;
	}
	header[0] = 1; /* Command frame, with a two-byte base header. */
	header[1] = counter;
	memset(auxiliary, 0, sizeof(auxiliary));
	headerLength = 2;
	if (tunnel || request->apsSecurity) {
		headerLength += ss_apsEnAuxHdrFill(auxiliary, request->asdu, 0);
	}
	frame = request->asdu - headerLength;
	memcpy(frame, header, 2);
	memset(network, 0, sizeof(*network));
	network->radius = radius;
	network->discoverRoute = discoverRoute;
	network->securityEnable = request->nwkSecurity;
	network->ndsuHandle = handle;
	network->nsduLen = request->asduLen + headerLength;
	network->nsdu = frame;

	ackRequired = 0;
	if (tunnel || request->apsSecurity) {
		if (headerLength > 2) memcpy(frame + 2, auxiliary, headerLength - 2);
		if (tunnel) {
			destination = network->nsdu - 8;
		} else if (request->dstAddrMode == ZB_ADDR_64BIT_DEV) {
			destination = request->dstAddr.extAddr;
		} else {
			destination = tl_zbExtAddrPtrByShortAddr(request->dstAddr.shortAddr);
			if (!destination) {
				confirmation.status = APS_STATUS_SECURITY_FAIL;
				goto rejected;
			}
		}
		if (ss_apsSecureFrame(network, headerLength, 2, destination) == 1) {
			confirmation.status = APS_STATUS_SECURITY_FAIL;
			aps_conf(&confirmation);
			return;
		}
		if (tunnel) {
			u8 *p;

			network->nsdu -= 11;
			network->nsduLen += 11;
			p = network->nsdu;
			p[0] = header[0];
			p[1] = header[1];
			p[2] = APS_CMD_TUNNEL;
		}
		ackRequired = (header[0] >> 6) & 1;
	}
	network->addrMode = ZB_ADDR_16BIT_DEV_OR_BROADCAST;
	missingAddress = 0;
	if (request->dstAddrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
		network->dstAddr = request->dstAddr.shortAddr;
	} else if (tl_zbShortAddrByExtAddr(&network->dstAddr, request->dstAddr.extAddr, &mapIndex) == 0xff) {
		memcpy(network->ieeAddr, request->dstAddr.extAddr, 8);
		missingAddress = 1;
	}
	entry = apsTxDataPost(ackRequired, missingAddress, 0, network, &confirmation);
	if (!entry) goto rejected;
	apsTxEventPost(entry, 0, 0);
	if (missingAddress) aps_txCacheAsNoShortAddr(request->dstAddr.extAddr, &entry->zdpSeqNo);
	return;

rejected:
	aps_conf(&confirmation);
	zb_buf_free(network);
}

/*
 * Finish with a transmit-cache entry: confirm it and release it.
 *
 * An unfragmented entry is confirmed with `status' (aps_conf), its buffer
 * freed and the entry cleared.
 *
 * A fragmented entry is one block of the window. Once the block has been
 * sent or is waiting (any state from WAIT_ADDR to RESENT), either the
 * transfer is over -- a failure status, or the last window -- and the whole
 * transfer is confirmed with the saved request's addressing and the window
 * torn down, tolerating empty block slots; or the window is complete and
 * its blocks are released (every slot must then be non-null) and the window
 * reset for the next. Unless a retransmission is pending, the block index
 * then advances, and the fragment timer is armed for the next window after
 * the inter-frame delay.
 *
 * The debug counters in T_DBG_fgmtCnf count calls, ready confirms,
 * completed transfers and advanced windows.
 */
void aps_txCacheConfirm(void *arg, u32 status)
{
	aps_txDataEntry_t *entry = arg;
	apsdeDataConf_t confirm;
	aps_data_req_t *request;
	aps_txDataEntry_t *block;
	u8 i, delay;

	memset(&confirm, 0, sizeof(confirm));
	if (!entry->fragmented) {
		confirm.handle = entry->nsduHandle;
		confirm.apsCnt = entry->apsCounter;
		confirm.status = status;
		confirm.srcEndpoint = entry->srcEndpoint;
		confirm.dstAddrMode = entry->dstAddrMode;
		memcpy(confirm.dstAddr.extAddr, entry->dstAddr, sizeof(confirm.dstAddr.extAddr));
		confirm.dstEndpoint = entry->dstEndpoint;
		confirm.clusterId = entry->clusterId;
		aps_conf(&confirm);
		if (entry->pReq) {
			zb_buf_free(entry->pReq);
		}
		memset(entry, 0, sizeof(*entry));
		g_apsTxCache.usedCnt--;
		return;
	}

	T_DBG_fgmtCnf.calls++;
	/* Any state from WAIT_ADDR to RESENT: the block has been dealt with. */
	if (entry->state == APS_TX_STATE_RESENT || entry->state == APS_TX_STATE_WAIT_ACK
	   || unlikely(entry->state == APS_TX_STATE_WAIT_ADDR)
	   || entry->state == APS_TX_STATE_SENT) {
		T_DBG_fgmtCnf.readyConfirms++;
		if (status || g_apsDataFragmentTransWin.blockIdx
					 >= g_apsDataFragmentTransWin.blockNum - 1) {
			request = g_apsDataFragmentTransWin.pReq;
			confirm.handle = request->handle;
			confirm.apsCnt = request->apsCnt;
			confirm.status = status;
			confirm.srcEndpoint = request->src_endpoint;
			confirm.dstAddrMode = request->dst_addr_mode;
			memcpy(confirm.dstAddr.extAddr, request->aps_addr.dst_ext_addr,
				   sizeof(confirm.dstAddr.extAddr));
			confirm.dstEndpoint = request->aps_addr.dst_endpoint;
			confirm.clusterId = request->cluster_id;
			aps_conf(&confirm);
			if (g_apsDataFragmentTransWin.inUse) {
				if (g_apsDataFragmentTransWin.pReq) {
					ev_buf_free(g_apsDataFragmentTransWin.pReq);
				}
				for (i = 0; i < g_apsDataFragmentTransWin.winBlockCnt; i++) {
					block = g_apsDataFragmentTransWin.pBlock[i];
					if (block) {
						if (block->pReq) {
							zb_buf_free(block->pReq);
						}
						memset(block, 0, sizeof(*block));
						g_apsTxCache.usedCnt--;
					}
				}
				memset(&g_apsDataFragmentTransWin, 0,
					   sizeof(g_apsDataFragmentTransWin));
			}
			T_DBG_fgmtCnf.completedTransfers++;
			return;
		}
		for (i = 0; i < g_apsDataFragmentTransWin.winBlockCnt; i++) {
			block = g_apsDataFragmentTransWin.pBlock[i];
			if (block->pReq) {
				zb_buf_free(block->pReq);
			}
			memset(block, 0, sizeof(*block));
			g_apsTxCache.usedCnt--;
			g_apsDataFragmentTransWin.pBlock[i] = 0;
		}
		g_apsDataFragmentTransWin.winBlockCnt = 0;
		g_apsDataFragmentTransWin.retryPending = 0;
		g_apsDataFragmentTransWin.ackBitfield = 0xff;
		T_DBG_fgmtCnf.advancedWindows++;
	}
	/*
	 * One increment for both paths: an advanced window has just cleared
	 * retryPending, so it always counts.
	 */
	if (!g_apsDataFragmentTransWin.retryPending) {
		g_apsDataFragmentTransWin.blockIdx++;
	}
	delay = aps_ib.aps_interframe_delay;
	if (!delay) {
		delay = APS_DEFAULT_INTERFRAME_DELAY;
	}
	ev_timer_taskPost(aps_data_fragment_delay, 0, delay);
}

/*
 * The APSDE-DATA.request handler (Zigbee spec 2.2.4.1.1), run as a task on
 * the buffer apsDataRequest built: convert the application request in place
 * into an NLDE-DATA.request with the APS header in front of the payload,
 * and queue it in the transmit cache.
 *
 * The confirm is prepared first and survives the conversion. The
 * destination address mode decides the shape (APS spec values: 0 indirect,
 * 1 group, 2 short with endpoint, 3 extended with endpoint):
 *
 *   indirect   the request is expanded through the binding table into one
 *              frame per destination, sent by bindingTxBack on a timer; an
 *              indirect fragment is an error (exception 1395).
 *   group      sent as an NWK multicast if nwkUseMulticast is set, else as
 *              a broadcast to all routers and coordinator
 *              (GROUP_MESSAGE_SEND_ADDRESS) without an acknowledgement; APS
 *              security is never used for groups.
 *   short      a broadcast address (0xfff8 and up) drops APS security and
 *              the acknowledgement and sends with broadcast delivery.
 *   extended   the short address is looked up in the address map; if it is
 *              not known the frame waits in the cache for an NWK_addr_req
 *              answer.
 *
 * Bit 7 of txOptions sends the frame inter-PAN, with a five-byte header and
 * no acknowledgement. Otherwise the header is the frame control, the
 * destination endpoint or group, cluster, profile, source endpoint and
 * counter (the alias sequence number when an alias is used), then the
 * extended header for a fragment and the auxiliary security header.
 *
 * A secured group or broadcast frame, an unknown destination IEEE address
 * or a failed encryption ends in APS_STATUS_SECURITY_FAIL (0xad) without
 * freeing the buffer (after a failed encryption it belongs to the security
 * code; on the other two paths nothing frees it); a fragment instead moves
 * on to the next block. A refusal by the transmit cache confirms the frame and
 * releases the buffer (a fragment moves on). A fragment's cache entry is
 * recorded in the transmit window, with its block number.
 */
void aps_data_request(void *arg)
{
	aps_data_req_t *request = arg;
	u8 fragment = request->extFrameCtrl, block = request->blockNum;
	apsdeDataConf_t confirmation = {0};
	u8 mode = request->dst_addr_mode;
	u8 frameControl = 0, missingAddress = 0;
	u8 interPan, ackRequired, options, headerLength, auxOffset;
	u8 *cursor;
	aps_txDataEntry_t *entry;

	confirmation.handle = request->handle;
	confirmation.apsCnt = request->apsCnt;
	confirmation.srcEndpoint = request->src_endpoint;
	confirmation.dstAddrMode = mode;
	confirmation.clusterId = request->cluster_id;
	if (mode == 1 || mode == 2) {
		if (mode == 2)
			confirmation.dstEndpoint = request->aps_addr.dst_endpoint;
		confirmation.dstAddr.shortAddr = request->aps_addr.dst_short_addr;
	} else if (mode == 3) {
		confirmation.dstEndpoint = request->aps_addr.dst_endpoint;
		memcpy(confirmation.dstAddr.extAddr, request->aps_addr.dst_ext_addr, 8);
	} else {
		bind_dst_list_tbl *destinations;
		if (fragment)
			sys_exceptionPost(1395, 0x50);
		destinations = ev_buf_allocate(sizeof(*destinations)
									  + APS_BINDING_TABLE_SIZE * sizeof(bind_dst_list));
		if (!destinations) {
			confirmation.status = 0xb9;
			goto rejected;
		}
		confirmation.status = aps_search_dst_from_bind_tbl(request, destinations);
		if (confirmation.status) {
			ev_buf_free(destinations);
			goto rejected;
		}
		destinations->txData = arg;
		ev_timer_taskPost(bindingTxBack, destinations, 1);
		return;
	}

	options = request->tx_options;
	interPan = options >> 7;
	nlde_data_req_t network = {0};
	network.useAlias = request->useAlias;
	network.aliasSrcAddr = request->aliasSrcAddr;
	network.aliasSeqNum = request->aliasSeqNum;
	network.radius = request->radius;
	network.addrMode = 2;
	network.discoverRoute = g_zbNwkCtx.discoverRoute;
	network.unicastSkipRouting = (options >> 5) & 1;
	if (mode == 1) {
		if (g_zbInfo.nwkNib.useMulticast) {
			network.addrMode = 1;
			network.dstAddr = request->aps_addr.dst_group_addr;
			request->aps_addr.dst_endpoint = 0xff;
			network.nonmemberRadius = aps_ib.aps_nonmember_radius;
			frameControl = 8;
		} else {
			network.dstAddr = GROUP_MESSAGE_SEND_ADDRESS;
			options &= ~APS_REQUEST_ACK;
			frameControl = 12;
		}
		options &= ~APS_REQUEST_SECURITY;
		request->tx_options = options;
	} else if (mode == 2) {
		u16 destination = request->aps_addr.dst_short_addr;
		if ((destination & APS_REQUEST_BROADCAST_MASK) == APS_REQUEST_BROADCAST_MASK) {
			request->tx_options &= ~(APS_REQUEST_SECURITY | APS_REQUEST_ACK);
			frameControl = 8;
			options = request->tx_options;
		}
		network.dstAddr = destination;
	} else if (!interPan) {
		u16 index;
		if (tl_zbShortAddrByExtAddr(&network.dstAddr,
								 request->aps_addr.dst_ext_addr, &index) == 0xff
		   || (network.dstAddr & APS_REQUEST_BROADCAST_MASK) == APS_REQUEST_BROADCAST_MASK) {
			memcpy(network.ieeAddr, request->aps_addr.dst_ext_addr, 8);
			ZB_BUF_HDR_BYTE(arg, handle) = request->handle;
			ZB_BUF_HDR_BYTE(arg, id) = request->src_endpoint;
			missingAddress = 1;
		}
		options = request->tx_options;
	}
	if (interPan) {
		frameControl = (frameControl & ~3) | 3;
		request->tx_options = options &= ~APS_REQUEST_ACK;
		if (request->dst_addr_mode == 3) {
			network.addrMode = 3;
			memcpy(network.ieeAddr, request->aps_addr.dst_ext_addr, 8);
		}
	} else {
		options = request->tx_options;
	}
	ackRequired = (options >> 2) & 1;
	if (ackRequired)
		frameControl |= 0x40;
	frameControl &= ~0x10;
	if (options & APS_REQUEST_EXT_HEADER)
		frameControl |= 0x80;

	if (interPan) {
		cursor = request->asdu - 5;
		*cursor++ = frameControl;
		*cursor++ = request->cluster_id;
		*cursor++ = request->cluster_id >> 8;
		*cursor++ = request->profile_id;
		*cursor = request->profile_id >> 8;
		headerLength = 5;
		auxOffset = 0;
	} else {
		u8 group = (frameControl & 12) == 12;
		u8 extended = frameControl >> 7;
		u8 auxiliaryLength = 0;
		u8 auxiliary[14];
		auxOffset = 8 + group;
		if (extended) {
			auxOffset += 2;
			frameControl |= 0x40;
		}
		headerLength = auxOffset;
		if (options & APS_REQUEST_SECURITY) {
			memset(auxiliary, 0, sizeof(auxiliary));
			frameControl |= 0x20;
			auxiliaryLength = ss_apsEnAuxHdrFill(auxiliary, 0, options);
			headerLength += auxiliaryLength;
		}
		cursor = request->asdu - headerLength;
		*cursor++ = frameControl;
		if (group) {
			*cursor++ = request->aps_addr.dst_group_addr;
			*cursor++ = request->aps_addr.dst_group_addr >> 8;
		} else {
			*cursor++ = request->aps_addr.dst_endpoint;
		}
		*cursor++ = request->cluster_id;
		*cursor++ = request->cluster_id >> 8;
		*cursor++ = request->profile_id;
		*cursor++ = request->profile_id >> 8;
		*cursor++ = request->src_endpoint;
		*cursor++ = request->useAlias ? request->aliasSeqNum : request->apsCnt;
		if (extended) {
			*cursor++ = request->extFrameCtrl;
			*cursor++ = request->blockNum;
		}
		if (auxiliaryLength)
			memcpy(cursor, auxiliary, auxiliaryLength);
	}
	network.securityEnable = request->enableNWKsecurity;
	network.ndsuHandle = request->handle;
	network.nsduLen = request->asdu_length + headerLength;
	network.nsdu = request->asdu - headerLength;
	ZB_BUF_HDR_BYTE(arg, handle) = request->handle;
	memcpy(arg, &network, sizeof(network));
	if (frameControl & 0x20) {
		u8 *destination;
		if (frameControl & 12)
			goto security_failed;
		destination = missingAddress ? network.ieeAddr
									 : tl_zbExtAddrPtrByShortAddr(network.dstAddr);
		if (!destination || ss_apsSecureFrame(arg, headerLength, auxOffset, destination) == 1)
			goto security_failed;
	}
	entry = apsTxDataPost(ackRequired, missingAddress, interPan, arg, &confirmation);
	if (!entry) {
		if (fragment)
			goto next_fragment;
		goto rejected;
	}
	if (fragment) {
		entry->fragmented = fragment;
		entry->blockNumber = block;
		g_apsDataFragmentTransWin.pBlock[g_apsDataFragmentTransWin.winBlockCnt] = entry;
		g_apsDataFragmentTransWin.winBlockCnt++;
	}
	apsTxEventPost(entry, 0, 0);
	if (missingAddress)
		aps_txCacheAsNoShortAddr(network.ieeAddr, &entry->zdpSeqNo);
	return;
security_failed:
	if (fragment)
		goto next_fragment;
	confirmation.status = 0xad;
	aps_conf(&confirmation);
	return;
next_fragment:
	tl_zbTaskPost(aps_data_fragment, 0);
	return;
rejected:
	aps_conf(&confirmation);
	zb_buf_free(arg);
}

/*
 * Process a received APS frame as a task (posted by
 * aps_nwk_data_indication_cb).
 *
 * An ordinary frame is decrypted if APS-secured, acknowledged if the sender
 * asked, checked against the duplicate-rejection table, turned into an
 * APSDE-DATA.indication and delivered: commands to aps_command_handle, data
 * (only once joined) to the group queue or to the application framework.
 * The application's g_apsDataIndCb hook sees every indication first.
 *
 * Duplicate rejection (Zigbee spec 2.2.8.4.2) keeps the last APS counter
 * per sender in the address map, with a clock of
 * APS_MAX_FRAME_RETRIES * APS_ACK_EXPIRY + 1 ticks: a frame from the same
 * sender with the same counter while the clock runs is dropped.
 *
 * A frame with an extended header is a block of a fragmented transfer
 * (2.2.8.4.5). Only unicast data to a real endpoint is accepted. The first
 * block of a transfer opens the receive window: a reassembly buffer sized
 * from the declared block count (or a large event buffer when the first
 * block seen is not the first of the transfer), and the sender and APS
 * counter that every later block must match. Blocks are collected in two
 * slots of apsMaxWindowSize blocks, each with an ack bitfield. The window
 * is acknowledged when its last block (or the transfer's) arrives, and
 * every block after that re-sends the ack; the receive timer restarts with
 * each ack. A complete slot is handed to apsRcvingWindowHandling. A block
 * older than the current window is answered with an all-ones ack for the
 * previous window and dropped.
 *
 * The T_DBG_fgmt counters record each path through the fragment code, and
 * T_DBG_fgmtBlk the declared block count at each stage.
 */
void aps_data_indication_process(void *arg)
{
	aps_rx_frame_t *frame = arg;
	aps_hdr_t *header = &frame->header;
	u8 control = header->frameControl;
	if (control & APS_FC_SECURITY) {
		if (ss_apsDecryptFrame(arg))
			goto discard;
		control = header->frameControl;
	}
	if (!(control & APS_FC_EXT_HEADER)) {
		u16 index;
		u8 counter;
		if ((control & APS_FC_ACK_REQUEST) && aps_ack_send(arg, 0))
			goto discard;
		counter = header->apsCounter;
		if (!tl_addrByShort(header->srcAddr, 1, 0, &index)) {
			tl_zb_addrMapEntry_t *entry = &g_nwkAddrMap.addrMap[index];
			if (entry->bf.aps_dup_clock) {
				u8 previous = entry->aps_dup_cnt;
				entry->aps_dup_cnt = counter;
				entry->bf.aps_dup_clock = APS_MAX_FRAME_RETRIES * APS_ACK_EXPIRY + 1;
				apsDupliateCheckFlag = 1;
				if (counter == previous)
					goto discard;
			} else {
				entry->aps_dup_cnt = counter;
				entry->bf.aps_dup_clock = APS_MAX_FRAME_RETRIES * APS_ACK_EXPIRY + 1;
				apsDupliateCheckFlag = 1;
			}
		}
		control = header->frameControl;
		u8 type = control & APS_FC_FRAME_TYPE_MASK;
		aps_indPrimBuild(arg);
		if (g_apsDataIndCb)
			g_apsDataIndCb(arg);
		if (type == APS_FRAME_TYPE_CMD) {
			aps_command_handle(arg);
		} else if (g_zbNwkCtx.joined) {
			if ((control & APS_FC_DELIVERY_MODE_MASK) == APS_DELIVERY_GROUP)
				tl_zbTaskPost(aps_process_group_addressed_packet, arg);
			else
				tl_zbTaskPost(af_aps_data_entry, arg);
		} else {
			goto discard;
		}
		return;
	}
	if ((control & APS_FC_FRAME_TYPE_MASK) != APS_FRAME_TYPE_DATA
	   || (control & APS_FC_DELIVERY_MODE_MASK) == APS_DELIVERY_GROUP
	   || !header->dstEndpoint || header->dstEndpoint == 0xff)
		goto discard;

	T_DBG_fgmt[0]++;
	if (!g_apsDataFragmentRcvWin.inUse) {
		u8 total = 0;
		u16 length = 0;
		u8 *buffer;
		if (g_apsDataFragmentRcvWin.pBuf) {
			T_DBG_fgmt[1]++;
			zb_buf_free(arg);
			return;
		}
		if (header->blockControl == APS_EXT_FC_FIRST_FRAGMENT) {
			total = header->blockNumber;
			length = total * (frame->network.nsduLen - header->hdrLen);
		} else if (aps_ib.aps_max_window_size <= header->blockNumber) {
			T_DBG_fgmt[2]++;
			zb_buf_free(arg);
			return;
		}
		buffer = length ? ev_buf_allocate((u16)(length + APS_FRAGMENT_REASSEMBLY_PREFIX))
						: long_ev_buf_get();
		if (!buffer) {
			T_DBG_fgmt[3]++;
			zb_buf_free(arg);
			return;
		}
		memset(buffer, 0, APS_FRAGMENT_REASSEMBLY_PREFIX);
		g_apsDataFragmentRcvWin.inUse = 1;
		g_apsDataFragmentRcvWin.timeoutCnt = 0;
		g_apsDataFragmentRcvWin.pBuf = buffer;
		g_apsDataFragmentRcvWin.blockSize = 0;
		g_apsDataFragmentRcvWin.sourceAddr = header->srcAddr;
		g_apsDataFragmentRcvWin.apsCounter = header->apsCounter;
		g_apsDataFragmentRcvWin.blockNum = total;
		g_apsDataFragmentRcvWin.blockRcvd = 0;
		g_apsDataFragmentRcvWin.nextBlock = 0;
	}
	u8 total = g_apsDataFragmentRcvWin.blockNum;
	T_DBG_fgmtBlk[0] = total;
	if (header->srcAddr != g_apsDataFragmentRcvWin.sourceAddr
	   || header->apsCounter != g_apsDataFragmentRcvWin.apsCounter) {
		T_DBG_fgmt[4]++;
		zb_buf_free(arg);
		return;
	}
	u8 block;
	if (header->blockControl == APS_EXT_FC_FIRST_FRAGMENT) {
		g_apsDataFragmentRcvWin.blockNum = header->blockNumber;
		header->blockNumber = 0;
		total = g_apsDataFragmentRcvWin.blockNum;
		block = 0;
	} else {
		block = header->blockNumber;
	}
	T_DBG_fgmtBlk[1] = total;
	aps_fragment_rcv_slot_t *slot = 0;
	if (g_apsDataFragmentRcvWin.inUse) {
		if (g_apsDataFragmentRcvWin.slot[0].state == APS_FRAGMENT_SLOT_STATE_FILLING)
			slot = &g_apsDataFragmentRcvWin.slot[0];
		else if (g_apsDataFragmentRcvWin.slot[1].state == APS_FRAGMENT_SLOT_STATE_FILLING)
			slot = &g_apsDataFragmentRcvWin.slot[1];
	}
	if (slot) {
		if (block >= slot->firstBlock + slot->blockCnt) {
			T_DBG_fgmt[5]++;
			zb_buf_free(arg);
			return;
		}
		if (block < slot->firstBlock) {
			T_DBG_fgmt[11]++;
			goto old_block;
		}
	} else {
		u8 first = g_apsDataFragmentRcvWin.nextBlock;
		if (first > block) {
			T_DBG_fgmt[12]++;
			goto old_block;
		}
		if (!g_apsDataFragmentRcvWin.inUse) {
			T_DBG_fgmt[6]++;
			zb_buf_free(arg);
			return;
		}
		if (!g_apsDataFragmentRcvWin.slot[0].state)
			slot = &g_apsDataFragmentRcvWin.slot[0];
		else if (!g_apsDataFragmentRcvWin.slot[1].state)
			slot = &g_apsDataFragmentRcvWin.slot[1];
		else{
			T_DBG_fgmt[6]++;
			zb_buf_free(arg);
			return;
		}
		slot->state = APS_FRAGMENT_SLOT_STATE_FILLING;
		slot->ackSent = 0;
		slot->blockCnt = aps_ib.aps_max_window_size;
		slot->firstBlock = first;
		slot->ackBitfield = 0xff;
		u32 bits = 0xff;
		u8 i;
		for (i = 0; i < slot->blockCnt; i++)
			bits &= ~(1u << i);
		slot->ackBitfield = bits;
		if (!g_apsDataFragmentRcvWin.nextBlock) {
			T_DBG_fgmt[7]++;
			g_apsDataFragmentRcvWin.timeoutCnt = 0;
			g_apsDataFragmentRcvWin.pTimer = ev_timer_taskPost(
				aps_data_fragment_process_timeout, 0, APS_ACK_EXPIRY * 1000);
		}
		total = g_apsDataFragmentRcvWin.blockNum;
		block = header->blockNumber;
	}
	T_DBG_fgmtBlk[2] = total;
	u8 blockCount = slot->blockCnt;
	u8 index = block % blockCount;
	if (slot->pBlock[index]) {
		/* A block already held: drop the duplicate. */
		zb_buf_free(arg);
	} else {
		slot->pBlock[index] = arg;
		slot->ackBitfield |= 1u << (u8)(header->blockNumber % blockCount);
		total = g_apsDataFragmentRcvWin.blockNum;
		if (total && header->blockNumber == total - 1) {
			T_DBG_fgmt[8]++;
			u8 i;
			for (i = total; i < slot->firstBlock + blockCount; i++)
				slot->ackBitfield |= 1u << (u8)(i % blockCount);
		}
	}
	total = g_apsDataFragmentRcvWin.blockNum;
	T_DBG_fgmtBlk[3] = total;
	if ((total && header->blockNumber == total - 1)
	   || header->blockNumber == slot->firstBlock + slot->blockCnt - 1
	   || slot->ackSent) {
		T_DBG_fgmt[9]++;
		slot->ackSent = 1;
		aps_ack_send(slot->pBlock[0], slot->ackBitfield);
		if (g_apsDataFragmentRcvWin.pTimer)
			ev_timer_taskCancel(&g_apsDataFragmentRcvWin.pTimer);
		g_apsDataFragmentRcvWin.timeoutCnt = 0;
		g_apsDataFragmentRcvWin.pTimer = ev_timer_taskPost(
			aps_data_fragment_process_timeout, 0, APS_ACK_EXPIRY * 1000);
		total = g_apsDataFragmentRcvWin.blockNum;
	}
	T_DBG_fgmtBlk[4] = total;
	if (slot->ackBitfield == 0xff) {
		T_DBG_fgmt[10]++;
		slot->state = APS_FRAGMENT_SLOT_STATE_RCVING;
		g_apsDataFragmentRcvWin.nextBlock += aps_ib.aps_max_window_size;
		tl_zbTaskPost((void (*)(void *))apsRcvingWindowHandling, slot);
		total = g_apsDataFragmentRcvWin.blockNum;
	}
	T_DBG_fgmtBlk[5] = total;
	return;
old_block:
	T_DBG_fgmt[13]++;
	header->blockNumber = g_apsDataFragmentRcvWin.nextBlock - aps_ib.aps_max_window_size;
	aps_ack_send(arg, 0xff);
discard:
	zb_buf_free(arg);
}
