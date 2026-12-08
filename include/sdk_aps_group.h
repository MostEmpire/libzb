/*
 * sdk_aps_group.h -- the SDK's APS group table.
 *
 * Restates the group-table functions of zigbee/aps/aps_api.h, defined in
 * zigbee/aps/aps_group.c (compiled from the SDK sources). The group table
 * (Zigbee spec 2.2.8.3, apsGroupTable) maps a group address to the local
 * endpoints that are members of it.
 *
 * No library unit looks inside a group-table entry -- the callers only test
 * whether a group exists -- so aps_group_tbl_ent_t is declared here without
 * its layout.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/aps/aps_api.h, whose declarations this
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

#ifndef SDK_APS_GROUP_H
#define SDK_APS_GROUP_H
#include "fw.h"

typedef struct aps_group_tbl_ent_s aps_group_tbl_ent_t;

u8   aps_groupTblNvInit(void);
void aps_groupTblReset(void);
void aps_init_group_num_set(void);
aps_group_tbl_ent_t *aps_group_search_by_addr(u16 group_addr);
u8  *aps_group_ep_info_get(u16 group_addr, u8 *epNum);

/*
 * The number of entries in use. A file-static count in aps_group.c; the
 * build of the SDK sources exports that same byte under this name for
 * aps_group_num.c's getter.
 */
extern u8 aps_group_entry_num;

#endif /* SDK_APS_GROUP_H */
