/*
 * zb_task_queue.h -- the stack's task queues.
 *
 * The queues the stack runs on, as the SDK's zb_task_queue.h lays them out:
 * the user (event task) queue that tl_zbTaskPost feeds, and the four
 * inter-layer queues that tl_zbPrimitivePost carries primitives on between
 * MAC, NWK and the layers above. Also the queue debug variables and the
 * functions of zb_task_queue.c.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements, and its zigbee/common/includes/zb_task_queue.h)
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

/*
 * The guard has a LIBZB_ prefix because the SDK's zb_task_queue.h, which
 * some units also include, already uses ZB_TASK_QUEUE_H.
 */
#ifndef LIBZB_ZB_TASK_QUEUE_H
#define LIBZB_ZB_TASK_QUEUE_H
#include "fw.h"

#define TASKQ_USER_ENTRIES 32
#define TASKQ_ZB_ENTRIES 16
#define ZB_TASKQ_COUNT 5

/*
 * zb_sta_e. Non-zero is failure, and zb_task_queue.c relies on it: a push
 * that overflows leaves the caller's buffer unqueued, so it has to be
 * released there or it is lost for the lifetime of the device.
 */
#define ZB_RET_OK       0
#define ZB_RET_OVERFLOW 1

/*
 * The five task queues: the event task's, then the ones tl_zbPrimitivePost
 * carries primitives between the layers on.
 */
#define TL_Q_EV_TASK    0
#define TL_Q_MAC2NWK    1
#define TL_Q_NWK2MAC    2
#define TL_Q_HIGH2NWK   3
#define TL_Q_NWK2HIGH   4

typedef void (*tl_zb_callback_t)(void *arg);

typedef struct {
	tl_zb_callback_t tlCb;
	void *data;
} tl_zb_task_t;

/*
 * The two queue shapes: the user (event task) queue and the stack queues
 * tl_zbPrimitivePost carries primitives on. Same leading layout, different
 * ring sizes. The SDK calls the indices wptr and rptr.
 */
typedef struct {
	tl_zb_task_t evt[TASKQ_USER_ENTRIES];
	u8 writeIdx;
	u8 readIdx;
} tl_zbtaskq_user_t;

typedef struct {
	tl_zb_task_t evt[TASKQ_ZB_ENTRIES];
	u8 writeIdx;
	u8 readIdx;
	u8 used;                    /* the SDK's; never accessed here */
	u8 resv;
} tl_zbtaskq_stack_t;

extern tl_zbtaskq_user_t taskQ_user;
extern tl_zbtaskq_stack_t g_zbTaskQ[ZB_TASKQ_COUNT];
extern u8 T_exceptTaskPost[2];
extern u8 T_DBG_taskQPop_idx;
extern tl_zb_callback_t T_DBG_taskQPop_cb;
extern void *T_DBG_taskQPop_data;
extern u8 T_DBG_taskQPush_idx;
extern tl_zb_callback_t T_DBG_taskQPush_cb;
extern void *T_DBG_taskQPush_data;

/* libzb/zb_task_queue.c */
void zb_sched_init(void);
u8   tl_zbPrimitivePost(u8 layerQ, u8 primitive, void *arg);
u8   tl_zbTaskQPush(u8 which, tl_zb_task_t *pTask);
tl_zb_task_t *tl_zbTaskQPop(u8 which, tl_zb_task_t *pTask);
u8   tl_zbUserTaskQNum(void);
u8   buf_type_get(void *p);
u8   zb_isTaskDone(void);
/*
 * Queue a callback to run from the stack's task loop with one argument.
 * Returns 0 on success, non-zero when the queue is full.
 */
u8 tl_zbTaskPost(tl_zb_callback_t tlCb, void *data);

#endif /* LIBZB_ZB_TASK_QUEUE_H */
