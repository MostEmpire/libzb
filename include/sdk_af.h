/*
 * sdk_af.h -- the SDK's application framework interface.
 *
 * Restates zigbee/af/zb_af.h: the node and power descriptor types and the
 * functions of zigbee/af/zb_af.c (compiled from the SDK sources) that the
 * library calls -- endpoint registration, the descriptor copies ZDP answers
 * Node_Desc_req, Power_Desc_req and Simple_Desc_req with, and the profile and
 * cluster matching used when an incoming frame is delivered to an endpoint.
 * zdp_services.c is the unit that fills the descriptors in.
 *
 * af_nodeDevTypeGet returns device_type_t, an enum that -fshort-enums makes
 * one byte; it is spelled u8 here.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/af/zb_af.h, whose declarations this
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

#ifndef SDK_AF_H
#define SDK_AF_H
#include "fw.h"
#include "af_types.h"           /* af_endpoint_descriptor_t, af_*_cb_t,
                                   af_simple_descriptor_t */

/*
 * The node descriptor (Zigbee spec 2.3.2.3), thirteen bytes. The library
 * itself reads only the server mask.
 */
typedef struct {
	u8  logical_type         : 3;   /* +0  */
	u8  complex_desc_ava     : 1;
	u8  user_descriptor_ava  : 1;
	u8  reserved             : 3;
	u8  aps_flag             : 3;   /* +1  */
	u8  freq_band            : 5;
	u8  mac_capability_flag;        /* +2  */
	u8  mcL8;                       /* +3  */
	u8  mcH8;                       /* +4  */
	u8  max_buff_size;              /* +5  */
	u16 max_in_tr_size;             /* +6  */
	u16 server_mask;                /* +8  */
	u16 max_out_tr_size;            /* +10 */
	u8  desc_capability_field;      /* +12 */
} node_descriptor_t;               /* 13 */

/*
 * The power descriptor (Zigbee spec 2.3.2.4): mains or battery, and what is
 * left of the battery. Two bytes.
 */
typedef struct {
	u8 currentPowerModeAndAvailableSources;     /* +0 */
	u8 currentPowerSourceAndLevel;              /* +1 */
} power_descriptor_t;                          /* 2 */

void af_init(void);
void af_nodeDescManuCodeUpdate(u16 manuCode);
u8   af_nodeDescStackRevisionGet(void);
u8   af_nodeMacCapabilityGet(void);
u8   af_nodeDevTypeGet(void);
u8   af_simpleDescriptorCopy(u8 *dst, af_simple_descriptor_t *sd);
void af_nodeDescriptorCopy(node_descriptor_t *dst);
void af_powerDescriptorCopy(power_descriptor_t *dst);
u8   af_availableEpNumGet(void);
af_endpoint_descriptor_t *af_epDescriptorGet(void);
af_endpoint_descriptor_t *af_zdoSimpleDescriptorGet(void);
af_simple_descriptor_t   *af_simpleDescGet(u8 ep);
bool af_profileMatchedLocal(u16 profileID, u8 ep);
bool af_clusterMatchedLocal(u16 clusterID, u8 ep);
bool af_clsuterIdMatched(u16 clusterID,
                         af_simple_descriptor_t *pSimpleDesc);
bool af_profileIdMatched(u16 profileID,
                         af_simple_descriptor_t *pSimpleDesc);
bool af_endpointRegister(u8 ep, af_simple_descriptor_t *simple_desc,
                         af_endpoint_cb_t rx_cb,
                         af_dataCnf_cb_t cnfCb);

#endif /* SDK_AF_H */
