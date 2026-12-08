/*
 * aps_binding.h -- the APS binding table and the APSME binding interface.
 *
 * The binding table (Zigbee spec 2.2.8.2) as the SDK's aps_api.h lays it
 * out, the APSME-BIND.request primitive, and the binding and AIB functions
 * of aps_me.c. zdp_services.c uses the same types for the ZDP Bind_req,
 * Unbind_req and Mgmt_Bind_req handlers. The table object itself,
 * aps_binding_tbl, is declared in sdk_zb_config.h.
 *
 * The aligned(4) attributes on the row types are the SDK's own. They are
 * needed: they let the code read a cluster id with a single halfword load,
 * which -fpack-struct would otherwise forbid.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements, and its zigbee/aps/aps_api.h)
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

#ifndef APS_BINDING_H
#define APS_BINDING_H

#include "fw.h"

/*
 * How a destination row addresses its target. These are the values the
 * table stores and not the ones ZDP puts on the wire; zdp_services.c maps
 * between the two and the mapping is not the identity.
 */
#define APS_BIND_DST_ADDR_GROUP     0
#define APS_BIND_DST_ADDR_LONG      1

/*
 * The binding table is three structures nested rather than one. A source
 * entry and a destination entry make a row of twenty bytes, the stride every
 * loop over the table walks by.
 *
 * The counts at the front are not the capacity. `src_n_elements' is how many
 * source rows are in use; the capacity is APS_BINDING_TABLE_SIZE, a separate
 * byte the linker places elsewhere. Searches are bounded by both, because
 * used rows are not required to be contiguous.
 */
typedef struct {
	u16 profile_id;             /* +0  */
	u16 device_id;              /* +2  */
	u16 cluster_id;             /* +4  */
	u16 src_addr_ref;           /* +6, an index into the address map */
	u8  src_ep;                 /* +8  */
	u8  used;                   /* +9  */
	/*
	 * A bitmask of destination rows, one bit each, despite the name. The
	 * name is the SDK's (aps_api.h), so it stays.
	 */
	u16 dst_tbl_idx;            /* +10 */
} aps_bind_src_tbl_t __attribute__((aligned(4)));  /* 12 */

typedef struct {
	u16 dst_addr;               /* +0, an index into the address map */
	u8  dst_end;                /* +2 */
	u8  reserved;               /* +3 */
} aps_bind_long_dst_addr_t;    /* 4 */

typedef struct {
	u8  dst_addr_mode;          /* +0 */
	u8  used;                   /* +1 */
	u16 src_table_index;        /* +2 */
	union {
		u16 group_addr;         /* +4 */
		aps_bind_long_dst_addr_t long_addr;
	};
} aps_bind_dst_table_t __attribute__((aligned(4)));  /* 8 */

typedef struct {
	aps_bind_src_tbl_t   src_table;     /* +0  */
	aps_bind_dst_table_t dst_table;     /* +12 */
} aps_bind_tbl_t __attribute__((aligned(4)));  /* 20 */

/*
 * The type of aps_binding_tbl (zb_config.c, declared in sdk_zb_config.h).
 * aps_bindingTblGet and the flash save only pass its address and length;
 * the walks in aps_me.c read the rows.
 */
typedef struct {
	u8 src_n_elements;          /* +0 */
	u8 dst_n_elements;          /* +1 */
	u8 bound_cnt;               /* +2 */
	u8 resv;                    /* +3 */
	aps_bind_tbl_t table[];     /* +4 */
} aps_binding_table_t __attribute__((aligned(4)));

/*
 * A binding is a pair of rows, one source and one destination, and this is
 * the pair. The SDK keeps an array of these inside the table itself, after
 * the rows, and bindTblMapListGet hands back its first element; the table
 * model above stops at the rows, and the list is reached through the
 * accessor.
 */
typedef struct {
	u8 srcTblIdx;
	u8 dstTblIdx;
} boundTblMapList_t;           /* 2 */

/*
 * The APSME-BIND.request / APSME-UNBIND.request primitive (Zigbee spec
 * 2.2.4.3.1), which both aps_me.c (the binder) and zdp_services.c (the ZDP
 * bind/unbind handlers) build or read. The cluster id is two bytes rather
 * than a u16, as in the SDK, so nothing reads it as a halfword.
 */
typedef struct {
	u8 ext_src_addr[8];         /* +0  */
	u8 src_ep;                  /* +8  */
	u8 cid16_l;                 /* +9  */
	u8 cid16_h;                 /* +10 */
	u8 dst_addr_mode;           /* +11 */
	union {
		struct {
			u8 dst_ext_addr[8]; /* +12 */
			u8 dst_ep;          /* +20 */
		};
		u16 dst_group_addr;     /* +12 */
	};
} aps_me_bind_req_t;           /* 21 */

/* aps_me.c: the table. */
void  aps_bindingTabInit(void);
void *aps_bindingTblGet(void);

/* aps_me.c: binding and unbinding. */
void  aps_me_init(void);
u8    aps_bindingTblNvInit(void);
u8    aps_me_bind_req(aps_me_bind_req_t *pReq);
u8    aps_me_unbind_req(aps_me_bind_req_t *pReq);
u8    aps_me_find_src_ref(u16 srcAddrRef, u8 srcEp, u16 clusterId);
u8    aps_me_find_dst_ref(aps_me_bind_req_t *pReq);
u16   aps_bindingTblExist(u16 addrRef);
u8    aps_bindingTblMatched(u16 clusterId, u8 srcEp);
void  aps_delete_bind_by_dst(u16 addrMapIdx);

/* aps_me.c: AIB access and table maintenance. */
u8    apsSetChnMsk(u32 chnMask);
void  tl_zbApsPibSet(u8 attrId, u8 len, u8 *value);
u8    aps_bindingTblNum(void);
void  aps_bindingTab_clear(void);
u8    aps_me_free_src_table_find(void);
u8    aps_me_free_dst_table_find(void);

#endif /* APS_BINDING_H */
