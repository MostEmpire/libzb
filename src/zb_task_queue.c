/*
 * zb_task_queue.c -- the stack's task queues and scheduler.
 *
 * Five rings of (callback, argument) tasks: the user queue that
 * tl_zbTaskPost() feeds, and four inter-layer queues on which
 * tl_zbPrimitivePost() carries primitives between MAC, NWK and the layers
 * above. tl_zbTaskProcedure() is the stack's main-loop step: it runs the MAC
 * and NWK task procedures and one user task. A post that fails releases the
 * buffer it carried and raises a system exception. Interface:
 * zb_task_queue.h.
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
#include "sdk_ev_buffer.h"
#include "sdk_string.h"
#include "sdk_zb_mac.h"

#include "zb_task_queue.h"
#include "zb_buffer_model.h"
#include "nwk_main.h"
#include "ss_zdo_security.h"
#include "mac.h"
#include "zb_storage.h"

/* What buf_type_get reports. */
#define BUF_TYPE_ZB         0
#define BUF_TYPE_EV         1
#define BUF_TYPE_NONE       2

/*
 * The sizes zb_sched_init clears: the user ring (32 eight-byte tasks and
 * the two indices, sizeof(tl_zbtaskq_user_t)), and the four stack queues
 * (16 tasks, the two indices and two bytes of slack each, a stride of 132).
 */
#define TASKQ_USER_SIZE     258
#define ZB_TASKQ_SIZE       660

/*
 * The exception codes tl_zbTaskPost and tl_zbPrimitivePost raise
 * (proj/os/ev.h). They name the three ways a post can be lost: with a stack
 * buffer attached, with an event buffer attached, or with nothing attached.
 */
#define SYS_EXCEPTTION_COMMON_TASK_POST     5
#define SYS_EXCEPTTION_ZB_TASK_POST         0x15
#define SYS_EXCEPTTION_EV_TASK_POST         0x73

/*
 * A note on the exceptions. sys_exceptionPost (sdk_ev.h) takes a line number
 * and a code; the SDK's ZB_EXCEPTION_POST(evt) macro passes __LINE__. The
 * line numbers passed below (191, 195, 199, 214, 228, 84 and 126) are the
 * lines of the calls in Telink's zb_task_queue.c, so they are written as
 * literals. They are what tells apart two sites that raise the same code,
 * such as the push and the pop raising SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION,
 * the SDK's generic "something is wrong with a Zigbee buffer".
 */

/*
 * The queues and their diagnostics; all start cleared.
 *
 * taskQ_user and g_zbTaskQ are defined under a second C name that carries
 * the real symbol as its assembler name, so that the code in this file sees
 * only the extern declarations of zb_task_queue.h and addresses each object
 * on its own rather than through a section anchor. Same objects, sections
 * and symbols.
 *
 * T_exceptTaskPost holds the last posted (queue, primitive) pair. It is
 * written on every tl_zbPrimitivePost and read by nothing in the firmware:
 * it is there to be found in a memory dump after a stall, which is why it
 * is updated before anything can go wrong. The T_DBG_taskQPop_* and
 * T_DBG_taskQPush_* fields record the task that tripped the freed-buffer
 * check, copied out before the exception is posted.
 */
tl_zbtaskq_user_t taskQ_user_object __asm__("taskQ_user") __attribute__((aligned(4)));
tl_zbtaskq_stack_t g_zbTaskQ_object[ZB_TASKQ_COUNT] __asm__("g_zbTaskQ") __attribute__((aligned(4)));
u8 T_exceptTaskPost[2] __attribute__((aligned(4)));
u8 T_DBG_taskQPop_idx;
tl_zb_callback_t T_DBG_taskQPop_cb;
void *T_DBG_taskQPop_data;
u8 T_DBG_taskQPush_idx;
tl_zb_callback_t T_DBG_taskQPush_cb;
void *T_DBG_taskQPush_data;

/*
 * Return how many tasks are in the user queue: the difference of the two
 * byte-wide indices, truncated modulo 256. (The fullness test in
 * tl_zbTaskQPush does not truncate; see there.)
 */
u8 tl_zbUserTaskQNum(void)
{
	return taskQ_user.writeIdx - taskQ_user.readIdx;
}

/*
 * Return which pool a pointer came from: BUF_TYPE_ZB for a stack buffer,
 * BUF_TYPE_EV for an event buffer, BUF_TYPE_NONE when it is neither and
 * the caller is holding something this layer did not allocate.
 */
u8 buf_type_get(void *p)
{
	if (is_zb_buf(p)) {
		return BUF_TYPE_ZB;
	}

	if (!is_ev_buf(p)) {
		return BUF_TYPE_NONE;
	}

	return BUF_TYPE_EV;
}

/* Clear the user queue and the four stack queues at start of day. */
void zb_sched_init(void)
{
	memset(&taskQ_user, 0, TASKQ_USER_SIZE);
	memset(g_zbTaskQ, 0, ZB_TASKQ_SIZE);
}

/*
 * One pass of the stack's work, called from the main loop.
 *
 * MAC first, then network, then one queued user task, then the security
 * information update. The user queue is not drained here: taking one task
 * per pass keeps the MAC and network layers running between user tasks,
 * which stops a burst of application work from starving the radio.
 *
 * The security update goes last and runs whether or not a task was taken,
 * so a task that changed the security state has it written out in the same
 * pass.
 */
void tl_zbTaskProcedure(void)
{
	tl_zb_task_t task;

	tl_zbMacTaskProc();
	tl_zbNwkTaskProc();

	if (tl_zbTaskQPop(0, &task)) {
		task.tlCb(task.data);
	}

	zdo_ssInfoUpdate();
}

/*
 * Queue a callback to run from the task loop. Returns ZB_RET_OK, or
 * ZB_RET_OVERFLOW when the user queue is full.
 *
 * The task is built on the stack and copied into the queue by the push, so
 * the caller owns nothing afterwards, and that makes the failure path this
 * function's responsibility. If the push overflows, whatever buffer the
 * argument points at would otherwise never be freed: the caller has already
 * handed it over, and nothing else knows it exists.
 *
 * So the type of the argument is asked for and it is released to the pool
 * it came from. An argument that is not a buffer at all is the third case,
 * and it still raises an exception: the post was lost either way, and losing
 * one silently is how a chronically full queue stays invisible.
 */
u8 tl_zbTaskPost(tl_zb_callback_t tlCb, void *data)
{
	tl_zb_task_t task;
	u8 ret;

	task.tlCb = tlCb;
	task.data = data;

	ret = tl_zbTaskQPush(TL_Q_EV_TASK, &task);
	if (ret == ZB_RET_OK) {
		return ret;
	}

	switch (buf_type_get(data)) {
		case BUF_TYPE_ZB:
			sys_exceptionPost(191, SYS_EXCEPTTION_ZB_TASK_POST);
			zb_buf_free(data);
			break;

		case BUF_TYPE_EV:
			sys_exceptionPost(195, SYS_EXCEPTTION_EV_TASK_POST);
			ev_buf_free(data);
			break;

		default:
			sys_exceptionPost(199, SYS_EXCEPTTION_COMMON_TASK_POST);
			break;
	}

	return ret;
}

/*
 * Hand a primitive to a layer's queue. Returns the push's status.
 *
 * The task carries no callback: a primitive is dispatched by the receiving
 * layer's own task procedure from the buffer's id, not by calling something
 * the sender chose. That is the difference from tl_zbTaskPost, and it is
 * why the id has to be written into the buffer before the push: it is the
 * only thing that tells the far side what arrived.
 *
 * A null buffer raises an exception and then goes on to write through it,
 * as Telink's code does: the store lands at absolute address 192, which on
 * this part is inside the flash-mapped region and discards the write, so
 * the call proceeds to push a task with a null argument rather than
 * faulting.
 *
 * On a failed push only two primitives are freed here, the MAC-to-network
 * data indication and beacon notification, which arrive holding a buffer
 * that nobody else will free. Everything else either owns no buffer or has
 * an owner that will free it, so freeing here would be a double free;
 * those raise an exception instead.
 */
u8 tl_zbPrimitivePost(u8 layerQ, u8 primitive, void *arg)
{
	zb_buf_t *pBuf = arg;
	tl_zb_task_t task;
	u8 ret;

	T_exceptTaskPost[0] = layerQ;
	T_exceptTaskPost[1] = primitive;

	if (pBuf == 0) {
		sys_exceptionPost(214, SYS_EXCEPTTION_ZB_BUFFER_OVERFLOWN);
	}

	pBuf->hdr.id = primitive;

	task.data = pBuf;
	task.tlCb = 0;

	ret = tl_zbTaskQPush(layerQ, &task);
	if (ret == ZB_RET_OK) {
		return ret;
	}

	if (layerQ == TL_Q_MAC2NWK &&
	   (primitive == MAC_MCPS_DATA_IND ||
	    primitive == MAC_MLME_BEACON_NOTIFY_IND)) {
		zb_buf_free(pBuf);
	} else {
		sys_exceptionPost(228, SYS_EXCEPTTION_ZB_TASK_POST);
	}

	return ret;
}

/*
 * Take the next task off a queue. Returns the queue entry taken (its
 * contents copied into *pTask), or NULL when the queue was empty.
 *
 * The whole body runs with interrupts off, for the read index: a queue is
 * written from interrupt context and drained from the task loop, and
 * advancing the index and reading the entry it points at have to happen
 * together or the same task can be delivered twice.
 *
 * The caller's task is cleared first, so a caller that ignores the return
 * value and runs the callback anyway calls nothing rather than whatever was
 * on its stack.
 *
 * Emptiness is write index equal to read index; both indices are eight bits
 * and free-running. Only the low bits select a slot, so the indices wrap at
 * 256 while the ring wraps at 32 or 16.
 *
 * The check at the end is a use-after-free detector, not part of the pop.
 * If the argument is a Zigbee buffer it must still be allocated; a task
 * holding a buffer that has already been freed is a bug that would
 * otherwise show up much later as corrupted contents. The debug fields are
 * filled in before the exception is posted.
 */
tl_zb_task_t *tl_zbTaskQPop(u8 which, tl_zb_task_t *pTask)
{
	tl_zb_task_t *pEntry = 0;
	u32 saved;

	pTask->data = 0;
	pTask->tlCb = 0;

	saved = drv_disable_irq();

	if (which == TL_Q_EV_TASK) {
		if (taskQ_user.writeIdx != taskQ_user.readIdx) {
			pEntry = &taskQ_user.evt[taskQ_user.readIdx
			                         & (TASKQ_USER_ENTRIES - 1)];

			taskQ_user.readIdx++;
		}
	} else {
		tl_zbtaskq_stack_t *pQ = &g_zbTaskQ[which - 1];

		if (pQ->writeIdx != pQ->readIdx) {
			pEntry = &pQ->evt[pQ->readIdx & (TASKQ_ZB_ENTRIES - 1)];

			pQ->readIdx++;
		}
	}

	if (pEntry) {
		pTask->data = pEntry->data;
		pTask->tlCb = pEntry->tlCb;

		if (buf_type_get(pEntry->data) == BUF_TYPE_ZB) {
			zb_buf_t *pBuf = pEntry->data;

			if (!pBuf->hdr.used) {
				T_DBG_taskQPop_idx  = which;
				T_DBG_taskQPop_cb   = pEntry->tlCb;
				T_DBG_taskQPop_data = pEntry->data;

				sys_exceptionPost(84, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION);
			}
		}
	}

	drv_restore_irq(saved);

	return pEntry;
}

/*
 * Put a task on a queue. Returns ZB_RET_OK, or ZB_RET_OVERFLOW when the
 * queue is full.
 *
 * The mirror of tl_zbTaskQPop, with the same use-after-free check. Queue
 * zero is taskQ_user, a separate object; queues one upwards index
 * g_zbTaskQ, hence the subscript `which - 1'. Because the ring depth divides
 * 256, `writeIdx & (depth - 1)' selects the slot correctly across the wrap.
 *
 * The fullness test is
 *
 *     if (writeIdx - readIdx > depth - 1) return overflow;
 *
 * Both indices promote to int, so this is a signed, unmasked difference,
 * and it does not implement modular fullness once the write index has
 * wrapped. For example user indices write=0/read=224 describe 32 queued
 * entries modulo 256, but -224 is not greater than 31 and another push is
 * accepted, overwriting the oldest task. The stack queues behave the same
 * way at write=0/read=240. This is Telink's behaviour; casting the
 * difference to u8 would change it.
 *
 * The whole thing runs with interrupts off: the index pair is read,
 * compared and advanced, and an interrupt posting to the same queue
 * between the read and the advance would hand out the same slot twice.
 *
 * The task is copied into the slot before the freed-buffer check, so a
 * caller whose argument turns out to be a freed buffer still gets its task
 * queued and the function still returns success: the exception is a
 * diagnostic, not a rejection.
 *
 * This function runs from RAM and tl_zbTaskQPop does not. Anything can post
 * a task, interrupt handlers included, and an interrupt that posts while
 * the flash controller is busy must not stall on an instruction fetch. The
 * pop is only reached from tl_zbTaskProcedure on the main loop.
 */
RAM_CODE(tl_zbTaskQPush) u8 tl_zbTaskQPush(u8 which, tl_zb_task_t *pTask)
{
	tl_zb_task_t *pEntry;
	u32 saved;

	saved = drv_disable_irq();

	if (which == TL_Q_EV_TASK) {
		if (taskQ_user.writeIdx - taskQ_user.readIdx > TASKQ_USER_ENTRIES - 1) {
			drv_restore_irq(saved);

			return ZB_RET_OVERFLOW;
		}

		pEntry = &taskQ_user.evt[taskQ_user.writeIdx
		                         & (TASKQ_USER_ENTRIES - 1)];

		taskQ_user.writeIdx++;
	} else {
		tl_zbtaskq_stack_t *pQ = &g_zbTaskQ[which - 1];

		if (pQ->writeIdx - pQ->readIdx > TASKQ_ZB_ENTRIES - 1) {
			drv_restore_irq(saved);

			return ZB_RET_OVERFLOW;
		}

		pEntry = &pQ->evt[pQ->writeIdx & (TASKQ_ZB_ENTRIES - 1)];

		pQ->writeIdx++;
	}

	/*
	 * Copied field by field, which keeps the copy inline; a struct
	 * assignment between these alignment-1 types would become a call to
	 * memcpy.
	 */
	pEntry->tlCb = pTask->tlCb;
	pEntry->data = pTask->data;

	if (buf_type_get(pTask->data) == BUF_TYPE_ZB) {
		zb_buf_t *pBuf = pTask->data;

		if (!pBuf->hdr.used) {
			T_DBG_taskQPush_idx  = which;
			T_DBG_taskQPush_cb   = pTask->tlCb;
			T_DBG_taskQPush_data = pTask->data;

			sys_exceptionPost(126, SYS_EXCEPTTION_ZB_BUFFER_EXCEPTION);
		}
	}

	drv_restore_irq(saved);

	return ZB_RET_OK;
}

/*
 * Return whether there is nothing left to run: every stack queue between
 * the layers and the user queue must be empty. The power manager (drv_pm.c)
 * only sleeps then. g_zbTaskQ has five slots, but queues 1 to 4 use only
 * the first four, and those are the ones checked.
 */
u8 zb_isTaskDone(void)
{
	u8 i;

	for (i = 0; i < ZB_TASKQ_COUNT - 1; i++) {
		if (g_zbTaskQ[i].readIdx != g_zbTaskQ[i].writeIdx) {
			return 0;
		}
	}

	return taskQ_user.writeIdx == taskQ_user.readIdx;
}
