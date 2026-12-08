/*
 * zb_buffer_model.h -- the stack's packet buffers and their pool.
 *
 * The layout of a stack buffer (a 192-byte payload slot followed by a
 * header and the pool's bookkeeping), the pool object g_mPool, and the
 * functions of zb_buffer.c that allocate, free and convert buffers.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements, and its zigbee/common/includes/zb_buffer.h)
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

#ifndef ZB_BUFFER_MODEL_H
#define ZB_BUFFER_MODEL_H
#include "fw.h"

#define TL_BUF_SLOT_SIZE 192
#define ZB_BUF_STRIDE 208
#define ZB_SOURCE_POOL_COUNT 36

/*
 * How much of a buffer is worth copying: the payload and the three header
 * bytes that describe the packet -- its primitive id, its handle and the
 * signal strength it arrived with.
 *
 * The rest of the header is not the packet's, it is the allocator's. The
 * flags byte holds `used', the list link and the two counters are the free
 * list's bookkeeping, and all four already describe the destination buffer
 * correctly. Copying them over would hand the new buffer the old one's place
 * in the pool.
 */
#define ZB_BUF_COPY_LEN (TL_BUF_SLOT_SIZE + 3)

/*
 * The SDK defines only g_mPool. A unit that names the pool array on its own
 * equates zb_bufPool with g_mPool's array in its own object with
 * ZB_BUF_POOL_ALIAS(), so every reference assembles as g_mPool+8 and the
 * library links against the SDK's stock zb_config.c.
 */
#define ZB_BUF_POOL_ALIAS() __asm__(".set zb_bufPool, g_mPool + 8")

/*
 * The SDK's zb_buffer.h names, in its non-debug layout. A buffer is a
 * 192-byte payload slot with the four-byte header immediately after it, so
 * `handle', the second header byte, is at buffer offset 193, which the NWK
 * command senders write; `rssi' at +194 is what the Green Power stub reads,
 * because the MAC indication has nowhere to carry it.
 */
typedef struct {
	u8 id;                      /* +192 */
	u8 handle;                  /* +193 */
	s8 rssi;                    /* +194 */
	u8 used : 1;                /* +195 */
	u8 macTxFifo : 1;
	u8 leaveRejoin : 1;
	u8 active : 1;
	u8 pending : 1;
	u8 resvHdr : 3;
} zb_buf_hdr_t;                /* 4 */

typedef struct zb_buf_s {
	u8 buf[TL_BUF_SLOT_SIZE];   /* +0   */
	zb_buf_hdr_t hdr;           /* +192 */
	struct zb_buf_s *next;      /* +196 */
	u32 allocCnt;               /* +200 */
	u32 freeCnt;                /* +204 */
} zb_buf_t;                    /* 208, ZB_BUF_STRIDE */

typedef struct {
	zb_buf_t *head;
	u32 usedNum;                /* allocated-buffer count */
	zb_buf_t pool[ZB_SOURCE_POOL_COUNT];
} zb_buf_pool_t;

extern zb_buf_pool_t g_mPool; /* defined by the SDK's zb_config.c */
extern zb_buf_t zb_bufPool[ZB_SOURCE_POOL_COUNT]; /* same storage: g_mPool.pool */
extern u32 T_zbBufFreeDbg;
extern void *T_zbBufDbg;

/* The buffer pool's entry points, libzb/zb_buffer.c. */
void  tl_zbBufferInit(void);
void *zb_buf_allocate(void);
void *zb_buf_get(void);
u8    zb_buf_free(void *p);
void  zb_buf_clear(void *pBuf);
u8    is_zb_buf(void *p);
u8   *tl_getRxBuf(void);
void *tl_phyRxBufTozbBuf(u8 *pPhyBuf);
u8   *tl_zbBufToPhyRxBuf(u8 *p);

/*
 * Where in buffer pBuf to start building a frame of len bytes: the frame is
 * placed at the tail of the 192-byte slot, word aligned, leaving room for
 * the eight-byte header below it.
 */
void *tl_bufInitalloc(zb_buf_t *pBuf, u8 len);

#endif /* ZB_BUFFER_MODEL_H */
