/*
 * mac_common.c -- the IEEE 802.15.4 MAC header, laid out and taken apart.
 *
 * The MAC header (IEEE 802.15.4-2006, 7.2.1) is variable length: after the
 * two-byte frame control and the sequence number come a destination PAN id
 * and address, and a source PAN id and address, each present or absent and
 * each address short or extended, as the frame control's two addressing
 * modes and its PAN id compression bit say. tl_zbMacHdrSize predicts a
 * header's length from its frame control, tl_zbMacHdrBuilder lays one out
 * from a parsed tl_zb_mac_mhr_t, and tl_zbMacHdrParse fills a
 * tl_zb_mac_mhr_t in from a received frame. All three agree field for
 * field. Interface: mac_common.h.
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
#include "zb_storage.h"
#include "sdk_string.h"
#include "zb_info.h"
#include "mac_common.h"
#include "sdk_zb_mac.h"
#include "mac_frame.h"
#include "mac_receive.h"        /* tl_zb_addr_t, tl_zb_mac_mhr_t */

#define MAC_HDR_SIZE_MIN            3       /* frame control + sequence number */
#define MAC_HDR_SIZE_DST_SHORT      7       /* + PAN id + 2-byte address */
#define MAC_HDR_SIZE_DST_EXT       13       /* + PAN id + 8-byte address */

#define MAC_PANID_SIZE              2

/*
 * Lay out a MAC header at pHdr from the parsed header pMhr and return where
 * the payload starts.
 *
 * The addressing modes are taken from the frame control rather than from the
 * parsed dstAddrMode and srcAddrMode beside it: the frame control is what
 * goes on the air, so building from it guarantees that the fields that
 * follow match the bits that describe them. A field that is absent takes no
 * space, and returning the end pointer is how the caller learns how long the
 * header turned out to be.
 *
 * The sequence number is read from the MAC PIB (macDSN) and advanced in one
 * step: it has to be unique across everything this device sends, not just
 * within one path.
 *
 * A source PAN id is written only when PAN id compression is off. When it is
 * on, the receiver is being told the two PAN ids are the same.
 */
u8 *tl_zbMacHdrBuilder(u8 *pHdr, tl_zb_mac_mhr_t *pMhr)
{
	u16 frameCtrl = pMhr->frameCtrl;
	u8  dstAddrMode = MAC_FCF_ADDR_MODE(frameCtrl, MAC_FCF_DST_ADDR_MODE_SHIFT);
	u8  srcAddrMode = (frameCtrl >> MAC_FCF_SRC_ADDR_MODE_SHIFT) & 3;
	u8 *p;

	pHdr[0] = (u8)frameCtrl;
	pHdr[1] = (u8)(frameCtrl >> 8);
	p = pHdr + 2;
	*p++ = g_zbInfo.macPib.seqNum++;

	if (dstAddrMode != ZB_ADDR_NO_ADDR) {
		p[0] = (u8)pMhr->dstPanId;
		p[1] = (u8)(pMhr->dstPanId >> 8);
		p += 2;

		if (dstAddrMode == ZB_ADDR_64BIT_DEV) {
			memcpy(p, pMhr->dstAddr.extAddr, 8);

			p += 8;
		} else {
			p[0] = (u8)pMhr->dstAddr.shortAddr;
			p[1] = (u8)(pMhr->dstAddr.shortAddr >> 8);
			p += 2;
		}
	}

	if (srcAddrMode != ZB_ADDR_NO_ADDR) {
		if (!(frameCtrl & MAC_FCF_INTRA_PAN_BIT)) {
			*p++ = (u8)pMhr->srcPanId;
			*p++ = (u8)(pMhr->srcPanId >> 8);
		}

		if (srcAddrMode == ZB_ADDR_64BIT_DEV) {
			memcpy(p, pMhr->srcAddr.extAddr, 8);

			p += 8;
		} else {
			*p++ = (u8)pMhr->srcAddr.shortAddr;
			*p++ = (u8)(pMhr->srcAddr.shortAddr >> 8);
		}
	}

	return p;
}

/*
 * Take the MAC header at the start of pFrame apart into pMhr and return its
 * length in bytes: the length tl_zbMacHdrBuilder would have produced for the
 * same header.
 *
 * The whole structure is cleared first, so a field the header does not carry
 * reads as zero rather than as whatever the previous frame left; callers
 * decide what is present from the modes. panIdMode records the PAN id
 * compression bit, so that whether a source PAN id is present can be decided
 * from the structure alone. The two addressing modes are written into the
 * structure and then read back from it as the fields are parsed.
 */
u8 tl_zbMacHdrParse(tl_zb_mac_mhr_t *pMhr, u8 *pFrame)
{
	u16 frameCtrl = (pFrame[1] << 8) | pFrame[0];
	u8 *p;

	memset(pMhr, 0, sizeof(*pMhr));

	/*
	 * The frame control, the structure's first member, is stored with one
	 * halfword store through a u16 pointer, which assumes pMhr is
	 * halfword-aligned although the packed type does not promise it.
	 */
	*(u16 *)pMhr = frameCtrl;
	pMhr->seqNum    = pFrame[2];

	p = pFrame + 3;

	pMhr->dstAddrMode = MAC_FCF_ADDR_MODE(frameCtrl, MAC_FCF_DST_ADDR_MODE_SHIFT);
	pMhr->srcAddrMode = (frameCtrl >> MAC_FCF_SRC_ADDR_MODE_SHIFT) & 3;
	pMhr->panIdMode   = (u8)(((u32)frameCtrl << 25) >> 31);

	if (pMhr->dstAddrMode != ZB_ADDR_NO_ADDR) {
		memcpy(&pMhr->dstPanId, p, 2);

		p += 2;

		if (pMhr->dstAddrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
			memcpy(&pMhr->dstAddr.shortAddr, p, 2);

			p += 2;
		} else {
			memcpy(pMhr->dstAddr.extAddr, p, 8);

			p += 8;
		}
	}

	if (pMhr->srcAddrMode != ZB_ADDR_NO_ADDR) {
		if (!pMhr->panIdMode) {
			memcpy(&pMhr->srcPanId, p, 2);

			p += 2;
		}

		if (pMhr->srcAddrMode == ZB_ADDR_16BIT_DEV_OR_BROADCAST) {
			memcpy(&pMhr->srcAddr.shortAddr, p, 2);

			p += 2;
		} else {
			memcpy(pMhr->srcAddr.extAddr, p, 8);

			p += 8;
		}
	}

	return (u8)(p - pFrame);
}

/*
 * How long a MAC header with this frame control will be, in bytes.
 *
 * The counterpart of tl_zbMacHdrBuilder: the builder writes the header and
 * this predicts its length before a byte of it exists, which is what a
 * caller needs to reserve room for a payload or to find where one starts.
 *
 * Three bytes are unconditional, the frame control and the sequence number.
 * Everything after that is decided by the two addressing modes:
 *
 *   destination   none   nothing further
 *                 short  PAN id and a two-byte address      +4  -> 7
 *                 ext    PAN id and an eight-byte address  +10  -> 13
 *
 *   source        none   nothing further, and no source PAN id either
 *                 short  a two-byte address                 +2
 *                 ext    an eight-byte address              +8
 *
 * and then a source PAN id costs two more unless compression is on. That
 * test is reached only when a source address is present: compression says
 * "the source PAN id equals the destination's", and with no source
 * addressing there is no source PAN id to leave out.
 *
 * A destination mode of 1 is reserved by the standard and never appears; it
 * would be counted here as a short address. The builder makes the same
 * assumption. Extended destination addressing is the rare case, hence the
 * branch hint. The function is placed in RAM.
 */
RAM_CODE(tl_zbMacHdrSize) u8 tl_zbMacHdrSize(u16 frameCtrl)
{
	u8 dstAddrMode = MAC_FCF_ADDR_MODE(frameCtrl, MAC_FCF_DST_ADDR_MODE_SHIFT);
	u8 srcAddrMode = (frameCtrl >> MAC_FCF_SRC_ADDR_MODE_SHIFT) & 3;
	u8 size = MAC_HDR_SIZE_MIN;

	if (dstAddrMode != ZB_ADDR_NO_ADDR) {
		if (unlikely(dstAddrMode == ZB_ADDR_64BIT_DEV)) {
			size = MAC_HDR_SIZE_DST_EXT;
		} else {
			size = MAC_HDR_SIZE_DST_SHORT;
		}
	}

	if (srcAddrMode == ZB_ADDR_NO_ADDR) {
		return size;
	}

	if (srcAddrMode != ZB_ADDR_64BIT_DEV) {
		size += SHORT_ADDR_LEN;
	} else {
		size += EXT_ADDR_LEN;
	}

	if (!(frameCtrl & MAC_FCF_INTRA_PAN_BIT)) {
		size += MAC_PANID_SIZE;
	}

	return size;
}
