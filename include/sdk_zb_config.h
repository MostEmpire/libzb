/*
 * sdk_zb_config.h -- the stack's build-time configuration, as the library
 * reads it at run time.
 *
 * Restates the table accessors of zigbee/common/zb_config.c, declared in
 * zigbee/common/includes/zb_common.h, and the configuration variables and
 * tables zb_config.c defines. The library units call these rather than taking
 * sizeof or an address themselves, because zb_config.c is compiled with the
 * application's table sizes and the library is not.
 *
 * brcTransRecordEntryGet returns the SDK's nwk_brcTransRecordEntry_t, which
 * this library models as nwk_brcTransEntry_t (nwk_broadcast.h).
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/common/includes/zb_common.h and
 *   zigbee/common/zb_config.c, whose declarations this file restates)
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

#ifndef SDK_ZB_CONFIG_H
#define SDK_ZB_CONFIG_H
#include "fw.h"
#include "nwk_broadcast.h"      /* nwk_brcTransEntry_t */
#include "aps_binding.h"        /* boundTblMapList_t, aps_binding_table_t */
#include "sys_diags.h"          /* sys_diagnostics_t */
#include "nwk_addr_map.h"       /* tl_zb_addrMap_t */
#include "nwk_neighbor.h"       /* tl_zb_neighbor_entry_t */
#include "nwk_forward_types.h"  /* nwk_routingTabEntry_t */
#include "zb_info.h"            /* tl_zb_mac_pib_t, nwk_nib_t */
#include "zdo_attributes.h"     /* zdo_attrCfg_t */
#include "mac_tx.h"             /* mac_txDesc_t */

/*
 * The configuration variables and tables zb_config.c defines. They are RAM
 * (or flash) objects rather than macros because zb_config.c is compiled with
 * the application's sizes and the library reads each one out of memory on
 * every use. Types are zb_config.c's, spelled with this library's names for
 * the SDK's records: tl_zb_addr_map_t is tl_zb_addrMap_t (nwk_addr_map.h),
 * tx_data_queue (mac_genFrame_t) is mac_txDesc_t (mac_tx.h), and bool is
 * fw.h's u8.
 *
 * Alignment is per unit: nwk_panid_conflict.c reads g_sysDiags through an
 * aligned(4) view of its own.
 */
extern sys_diagnostics_t g_sysDiags;
extern u16  TL_ZB_ASSOCJOIN_PERMIT_PANID;
extern u16  TL_ZB_ASSOCJOIN_FILTER_PANID;
extern u8   APS_INTERFRAME_DELAY;                       /* ms */
extern u8   APS_MAX_WINDOW_SIZE;
extern u8   APS_FRAGMEMT_PAYLOAD_SIZE;
extern u8   APS_MAX_FRAME_RETRIES;
extern u8   APS_ACK_EXPIRY;                             /* seconds */
extern u8   ZB_BUF_POOL_SIZE;
extern u8   ZB_MAC_PENDING_TRANS_QUEUE_SIZE;
extern u8   ZB_MAC_EXT_EXPEIRY_CNT;
extern u8   NWK_NEIGHBORTBL_ADD_LQITHRESHOLD;
extern u32  NWK_UNAUTH_CHILD_TABLE_LIFE_TIME;           /* ms */
extern u32  TRANSPORT_NETWORK_KEY_WAIT_TIME;            /* ms */
extern u8   NWK_COST_THRESHOLD_ONEHOP;
extern u8   NWK_NEIGHBOR_SEND_OUTGOING_THRESHOLD;
extern u16  TL_ZB_NWK_ADDR_MAP_SIZE;
extern tl_zb_addrMap_t g_nwkAddrMap;
extern u8   TL_ZB_NEIGHBOR_TABLE_SIZE;
extern u8   TL_ZB_CHILD_TABLE_SIZE;
extern tl_zb_neighbor_entry_t g_zb_neighborTbl;
extern u8   NWKC_TRANSFAILURE_CNT_THRESHOLD;
extern u8   NWKC_INITIAL_RREQ_RETRIES;
extern u8   NWKC_RREQ_RETRIES;
extern u16  ROUTING_TABLE_SIZE;
extern nwk_routingTabEntry_t g_routingTab[];
extern bool NWK_BRC_PASSIVE_ACK_ENABLE;
extern u8   NWK_BRC_TRANSTBL_SIZE;
extern u8   APS_BINDING_TABLE_SIZE;
extern aps_binding_table_t aps_binding_tbl;
extern u16  GROUP_MESSAGE_SEND_ADDRESS;
extern u8   RX_ZBBUF_OFFSET;
extern u8   MAC_TX_QUEUE_SIZE;
extern mac_txDesc_t g_txQueue[];
extern u32  LONG_UPTIME_THRESHOLD;                      /* seconds */

/*
 * The network key the firmware was built with, in flash. All zeroes means
 * "no key was configured", which is a legitimate choice and not an error --
 * a device with no preset key generates one (zb_nwkKeySet).
 */
extern const u8 nwkKeyDefault[16];

/*
 * The Zigbee global Trust Center link key ("ZigBeeAlliance09"), the one every
 * certified device knows: in flash, a constant of the standard and not of
 * this device.
 */
extern const u8 tcLinkKeyCentralDefault[16];
extern const u8 linkKeyDistributedCertification[16];
extern const tl_zb_mac_pib_t macPibDefault;
extern const nwk_nib_t nwkNibDefault;
extern const zdo_attrCfg_t zdoCfgAttrDefault;

nwk_brcTransEntry_t *brcTransRecordEntryGet(u8 idx);
boundTblMapList_t   *bindTblMapListGet(void);
u32 zbBufferSizeGet(void);
u32 bindTblSizeGet(void);
u32 neighborTblSizeGet(void);
u32 addrMapTblSizeGet(void);

#endif /* SDK_ZB_CONFIG_H */
