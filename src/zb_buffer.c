/*
 * zb_buffer.c -- the stack's buffer pool.
 *
 * Allocation and release of the stack's 208-byte packet buffers from the
 * pool g_mPool (defined by the SDK's zb_config.c), threaded as a free list,
 * with the integrity checks that report a corrupted list, a double free or
 * a free of foreign memory as system exceptions. Also the conversions
 * between a stack buffer and the radio's receive buffer inside it.
 * Interface: zb_buffer_model.h.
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
#include "sdk_drv_hw.h"
#include "sdk_ev.h"
#include "sdk_string.h"
#include "sdk_zb_config.h"
#include "zb_buffer_model.h"
#include "sys_diags.h"
#include "zb_mac_ctx.h"
#include "zb_storage.h"

/* The stack's header room ahead of a buffer built by tl_bufInitalloc. */
#define TL_BUF_HEADER_SIZE      8

/* The exception codes zb_buf_free raises (proj/os/ev.h). */
#define SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION_FREE_OVERFLON   0x11
#define SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION_FREE_MULIT      0x12

/* Bit 16 of the recorded word: freed more times than it was allocated. */
#define ZB_BUF_DBG_FREE_OVERRUN     0x10000

/*
 * A note on the exceptions. sys_exceptionPost takes a line number and a
 * code; the line numbers passed here are those of the calls in Telink's
 * zb_buffer.c, and they are what tells apart sites that raise the same
 * code.
 */

/*
 * zb_buf_free's diagnostics, cleared at boot: the word describing the last
 * failed free and the buffer it was about. They are written together and
 * only when zb_buf_free finds a buffer it cannot free cleanly. The buffer
 * storage itself is the SDK's g_mPool.
 */
u32 T_zbBufFreeDbg;
void *T_zbBufDbg;

/* zb_bufPool names g_mPool's buffer array in this object. */
ZB_BUF_POOL_ALIAS();

/*
 * Convert a PHY receive buffer to the stack buffer around it.
 *
 * The radio writes a received frame into the middle of a stack buffer, so
 * that the stack has room in front of the payload for its own bookkeeping.
 * This converts one pointer to the other by subtracting how much room that
 * is. The offset is a byte in RAM (RX_ZBBUF_OFFSET) rather than a constant,
 * set at run time.
 */
void *tl_phyRxBufTozbBuf(u8 *pPhyBuf)
{
	return pPhyBuf - RX_ZBBUF_OFFSET;
}

/*
 * Return where a frame of this length starts inside its 192-byte slot. The
 * slot is filled from the top: the payload ends at the end of the slot, so
 * a shorter frame begins further in. Eight bytes are reserved ahead of it
 * for the stack's own header, and the result is rounded down to a multiple
 * of four so that what lands there stays word-aligned.
 */
void *tl_bufInitalloc(zb_buf_t *pBuf, u8 len)
{
	return (u8 *)pBuf + ((TL_BUF_SLOT_SIZE - (u8)(len + TL_BUF_HEADER_SIZE)) & ~3);
}

/*
 * Return whether this pointer is inside the Zigbee buffer pool.
 *
 * Used to tell a stack buffer from an event buffer when only the pointer is
 * to hand; see buf_type_get in zb_task_queue.c.
 *
 * The upper bound is not the end of the pool. It is the end of the last
 * buffer's payload, which stops one header short of the pool's true end: a
 * pointer into the trailing bookkeeping of the last slot is not a buffer
 * pointer and does not answer yes.
 */
u8 is_zb_buf(void *p)
{
	if ((u8 *)p < (u8 *)zb_bufPool) {
		return 0;
	}

	{
		u8 *pLast = (u8 *)zb_bufPool + (ZB_BUF_POOL_SIZE - 1) * ZB_BUF_STRIDE;

		return (u8 *)p < pLast + TL_BUF_SLOT_SIZE;
	}
}

/*
 * Return a buffer's header to its just-allocated state without giving the
 * buffer up.
 *
 * The four header bytes at +192..+195 are cleared and everything else is
 * left alone, in particular the free-list link at +196.
 *
 * One bit inside those four bytes has to survive: `used', bit 0 of +195,
 * which says the buffer is allocated. zb_buf_get sets it, zb_buf_free clears
 * it, and freeing a buffer that does not have it set is reported as a
 * double free. Clearing it here would make the next free of this buffer
 * look like one.
 *
 * The bit is read before interrupts are disabled and the clear and
 * write-back are done with them off: the read-modify-write of the shared
 * byte is what needs protecting.
 */
void zb_buf_clear(void *pBuf)
{
	zb_buf_t *p = pBuf;
	u8 used = p->hdr.used;
	u32 saved = drv_disable_irq();

	memset(&p->hdr, 0, sizeof(zb_buf_hdr_t));

	p->hdr.used = used;

	drv_restore_irq(saved);
}

/*
 * Thread the buffer pool onto its free list.
 *
 * The pool is laid out as a free-list head, one more word of bookkeeping,
 * and then the buffers; the SDK names the whole g_mPool, and zb_bufPool is
 * the array eight bytes in.
 *
 * The whole pool is cleared first, header included, and the size comes
 * from zbBufferSizeGet rather than from a constant here: the pool is sized
 * at link time, by the SDK's configuration.
 *
 * Then every buffer but the last is pointed at its successor and the last
 * is terminated. The loop bound is a signed comparison against
 * `count - 1', so a pool of one buffer skips the loop and only the
 * termination applies.
 */
void tl_zbBufferInit(void)
{
	zb_buf_t *pBuf;
	s32 i;

	memset(&g_mPool, 0, zbBufferSizeGet());

	g_mPool.head = g_mPool.pool;

	pBuf = g_mPool.pool;

	for (i = 0; i < ZB_BUF_POOL_SIZE - 1; i++) {
		pBuf->next = pBuf + 1;

		pBuf = pBuf->next;
	}

	pBuf->next = 0;
}

/*
 * Take a buffer from the pool; NULL if none is free.
 *
 * A forwarder onto zb_buf_get: zb_buf_get is what the pool exports and
 * zb_buf_allocate is the name the layers above it call (aps.c, mac.c,
 * bdb_base.c, mac_associate.c, ...).
 */
void *zb_buf_allocate(void)
{
	return zb_buf_get();
}

/*
 * Take a buffer and return where the radio should write into it; NULL if
 * the pool is empty.
 *
 * The inverse of tl_phyRxBufTozbBuf: that one goes from the radio's pointer
 * back to the stack buffer around it, and this one allocates a stack
 * buffer and hands out the radio's pointer inside it. A frame received
 * into that address arrives with RX_ZBBUF_OFFSET bytes of room in front of
 * it, which is where the stack writes its own header on the way up.
 *
 * The null check comes first: the pool runs dry under load, and adding an
 * offset to a null pointer would hand the radio a DMA target a couple of
 * hundred bytes above zero.
 */
u8 *tl_getRxBuf(void)
{
	u8 *pBuf = zb_buf_get();

	if (pBuf == 0) {
		return 0;
	}

	return pBuf + RX_ZBBUF_OFFSET;
}

/*
 * Take a buffer off the free list. Returns the cleared buffer, or NULL
 * (counted in g_sysDiags.packetBufferAllocateFailures) when there is none.
 *
 * Three things are checked before a buffer is handed out, in this order:
 *
 *   1. the pool is not already fully allocated: `usedNum' against
 *      ZB_BUF_POOL_SIZE, before the list is even looked at;
 *   2. the free-list head, if it is not null, points inside the pool: not
 *      below the first buffer and not past the last;
 *   3. the head is not null.
 *
 * The second is a consistency check, not a filter: a head outside the pool
 * raises an exception and then the allocation carries on regardless, using
 * whatever the head says. As with the task queue's use-after-free check,
 * the exception is the report; refusing to allocate on top of it would
 * turn a diagnosable fault into a stall. The upper bound is the last
 * buffer's address rather than the end of the pool. The null test is last
 * in that condition; a null pointer is below the first buffer anyway, so
 * the order does not change which pointers are accepted.
 *
 * If the list is empty while `usedNum' is below the pool size, the pool
 * has lost a buffer (none is free and not all are allocated), and that
 * raises the same exception before the common failure path. When usedNum
 * has genuinely reached the limit there is nothing wrong and no exception.
 *
 * A handed-out buffer is cleared in two steps: the four-byte header at
 * +192 is zeroed (and `used' then set), and the 192-byte payload is cleared
 * with memset. The bookkeeping after the header is left alone: the next
 * pointer at +196 has been consumed, and the allocation counter at +200
 * counts how many times this slot has been handed out and is never reset.
 *
 * The whole thing runs with interrupts off. The free list is touched from
 * the radio interrupt (tl_getRxBuf is on that path), so a head read here
 * and stored back after an interrupt had taken the same buffer would hand
 * the same memory to two owners.
 */
void *zb_buf_get(void)
{
	zb_buf_t *pBuf;
	u32 saved;

	saved = drv_disable_irq();

	if (g_mPool.usedNum >= ZB_BUF_POOL_SIZE) {
		goto failed;
	}

	pBuf = g_mPool.head;

	if ((pBuf < g_mPool.pool
	    || pBuf > &g_mPool.pool[ZB_BUF_POOL_SIZE - 1]) && pBuf) {
		sys_exceptionPost(67, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION);
	}

	pBuf = g_mPool.head;

	if (!pBuf) {
		if (g_mPool.usedNum < ZB_BUF_POOL_SIZE) {
			sys_exceptionPost(85, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION);
		}

		goto failed;
	}

	g_mPool.head = pBuf->next;

	pBuf->next = 0;

	/* The four header bytes, cleared through their type. */
	memset(&pBuf->hdr, 0, sizeof(pBuf->hdr));

	memset(pBuf, 0, TL_BUF_SLOT_SIZE);

	g_mPool.usedNum++;

	pBuf->hdr.used = 1;

	pBuf->allocCnt++;

	drv_restore_irq(saved);

	return pBuf;

failed:
	drv_restore_irq(saved);

	g_sysDiags.packetBufferAllocateFailures++;

	return 0;
}

/*
 * Put a buffer back on the free list. Always returns 0, as the SDK's u8
 * prototype promises; no caller in this firmware reads it.
 *
 * Most of this function is integrity checks, each with its own exception
 * code and line number, and every one of them reports and carries on, as
 * zb_buf_get does: refusing to complete the free would leak the buffer.
 *
 * The MAC's raw transmit buffer is not pool memory. mac.c allocates it once
 * at start of day and holds it for the life of the device, so a free of
 * that pointer is a no-op: it is checked first and returns without touching
 * the list. The only thing that can go wrong on that path is both pointers
 * being null at once, a free of NULL before the MAC ever allocated, and
 * that is reported (line 164).
 *
 * The remaining checks are:
 *
 *   line 176  the pointer is outside the pool. The upper bound here is the
 *             last buffer's header, not the end of the pool, so a pointer
 *             into the final buffer's trailing counters is out of range.
 *   line 195  the buffer is not in a state that can be freed. Three things
 *             have to hold: it is not held by the MAC transmit FIFO, it has
 *             not been freed more times than it was allocated, and it is
 *             currently marked used. Failing any of them records a word
 *             describing which before raising the exception.
 *   line 200  the free-list head is outside the pool, the same check
 *             zb_buf_get makes before popping.
 *   line 209  the buffer is outside the pool, checked again after it has
 *             been linked in. Redundant on any path that reaches it.
 *
 * The recorded word, T_zbBufFreeDbg, is a bitfield for a debugger to read:
 *
 *     31..24  the macTxFifo flag
 *        16   set when the free count has passed the allocation count
 *         0   the used flag as it was found
 *
 * with the buffer's own address alongside it in T_zbBufDbg. Nothing in the
 * firmware reads either; they let a halted device be asked which buffer
 * went wrong and how.
 *
 * The free proper is four statements: the pool's allocation count comes
 * down, the buffer is pushed on the head of the list, `used' is cleared and
 * the handle is set to 0xff. Clearing `used' is what makes a second free of
 * this buffer report at line 195: the double-free detector.
 */
u8 zb_buf_free(void *p)
{
	zb_buf_t *pBuf = p;
	zb_buf_t *pHead;
	u32 saved;
	u32 dbg;

	saved = drv_disable_irq();

	if ((u8 *)pBuf == g_zbMacCtx.txRawDataBuf) {
		if (!pBuf) {
			sys_exceptionPost(164,
			                  SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION_FREE_OVERFLON);
		}

		goto done;
	}

	if ((u8 *)pBuf >= (u8 *)&g_mPool.pool[ZB_BUF_POOL_SIZE - 1].hdr
	   || (u8 *)pBuf < (u8 *)zb_bufPool) {
		sys_exceptionPost(176,
		                  SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION_FREE_OVERFLON);
	}

	pBuf->freeCnt++;

	if (pBuf->hdr.macTxFifo
	   || pBuf->freeCnt > pBuf->allocCnt
	   || !pBuf->hdr.used) {
		dbg = ((u32)pBuf->hdr.macTxFifo << 24)
		      | ((pBuf->freeCnt > pBuf->allocCnt) ? ZB_BUF_DBG_FREE_OVERRUN : 0)
		      | pBuf->hdr.used;

		T_zbBufFreeDbg = dbg;
		T_zbBufDbg     = pBuf;

		sys_exceptionPost(195, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION_FREE_MULIT);
	}

	pHead = g_mPool.head;

	if ((pHead < g_mPool.pool
	    || pHead > &g_mPool.pool[ZB_BUF_POOL_SIZE - 1]) && pHead) {
		sys_exceptionPost(200, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION);
	}

	g_mPool.usedNum--;

	pBuf->next   = g_mPool.head;
	g_mPool.head = pBuf;

	if (pBuf < g_mPool.pool || pBuf > &g_mPool.pool[ZB_BUF_POOL_SIZE - 1]) {
		sys_exceptionPost(209, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION);
	}

	pBuf->hdr.used   = 0;
	pBuf->hdr.handle = 0xff;

done:
	drv_restore_irq(saved);

	return 0;
}

/*
 * The inverse of tl_phyRxBufTozbBuf: return where the radio's receive
 * buffer starts inside a stack buffer.
 */
u8 *tl_zbBufToPhyRxBuf(u8 *p)
{
	return p + RX_ZBBUF_OFFSET;
}
