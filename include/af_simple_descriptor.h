/*
 * af_simple_descriptor.h -- the application simple descriptor.
 *
 * The simple descriptor (Zigbee spec 2.3.2.5) of a registered endpoint, as
 * the SDK's zb_af.h lays it out: 16 bytes under -fpack-struct, the extent
 * appSimpleDesc occupies in flash.
 *
 * Two details differ in spelling from the SDK header without changing the
 * layout. The cluster lists are `const u16 *' here (the SDK has `u16 *'):
 * the lists they point at are const objects and the stack only reads through
 * these pointers. The struct tag is kept so that units which only pass the
 * descriptor around can name `struct af_simple_descriptor_s' without the full
 * definition.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/af/zb_af.h, whose declarations this file
 *   restates)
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

#ifndef AF_SIMPLE_DESCRIPTOR_H
#define AF_SIMPLE_DESCRIPTOR_H
#include "fw.h"

typedef struct af_simple_descriptor_s {
	u16 app_profile_id;         /* +0  */
	u16 app_dev_id;             /* +2  */
	u8  endpoint;               /* +4  */
	u8  app_dev_ver : 4;        /* +5  */
	u8  reserved : 4;
	u8  app_in_cluster_count;   /* +6  */
	u8  app_out_cluster_count;  /* +7  */
	const u16 *app_in_cluster_lst;   /* +8  */
	const u16 *app_out_cluster_lst;  /* +12 */
} af_simple_descriptor_t;      /* 16 */

#endif /* AF_SIMPLE_DESCRIPTOR_H */
