/*
 * sdk_ev_buffer.h -- the SDK's event-buffer pool.
 *
 * Restates the functions of proj/os/ev_buffer.h, defined in
 * proj/os/ev_buffer.c (compiled from the SDK sources): the pool of buffers
 * every frame and primitive of the stack travels in.
 *
 * EV_BUFFER_DEBUG is 0 in this build, so ev_buf_allocate and ev_buf_free are
 * the plain functions and not the my_ev_buf_*(..., __LINE__) macros of the
 * debug configuration.
 *
 * ev_buf_free returns buf_sts_t, an enum that -fshort-enums makes one byte;
 * it is spelled u8 here, as fw.h does for nv_sts_t.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/os/ev_buffer.h, whose declarations this
 *   file restates)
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

#ifndef SDK_EV_BUFFER_H
#define SDK_EV_BUFFER_H
#include "fw.h"

void ev_buf_reset(void);
u8  *ev_buf_allocate(u16 size);
u8   ev_buf_free(u8 *pBuf);
u8   is_ev_buf(void *arg);
u16  ev_buf_getFreeMaxSize(void);
u8  *long_ev_buf_get(void);

#endif /* SDK_EV_BUFFER_H */
