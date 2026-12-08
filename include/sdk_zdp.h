/*
 * sdk_zdp.h -- the SDK's ZDP cluster ids and initialisation.
 *
 * Restates zdp_init of zigbee/zdo/zdp.h, defined in zigbee/zdo/zdp.c, and the
 * ZDP cluster ids (zdp_clusterId_t, Zigbee specification 2.4.3 and 2.4.4)
 * that more than one unit names: Device_annce and the request clusters the
 * public API (zb_api.c) sends.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/zdo/zdp.h, whose declarations this file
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

#ifndef SDK_ZDP_H
#define SDK_ZDP_H

#define DEVICE_ANNCE_CLID       0x0013

/* zdp_clusterId_t: the request clusters the public API (zb_api.c) sends. */
#define POWER_DESC_REQ_CLID                 0x0003
#define ACTIVE_EP_REQ_CLID                  0x0005
#define COMPLEX_DESC_REQ_CLID               0x0010
#define USER_DESC_REQ_CLID                  0x0011
#define SYSTEM_SERVER_DISCOVERY_REQ_CLID    0x0015
#define BIND_REQ_CLID                       0x0021
#define UNBIND_REQ_CLID                     0x0022
#define MGMT_LQI_REQ_CLID                   0x0031
#define MGMT_BIND_REQ_CLID                  0x0033
#define MGMT_LEAVE_REQ_CLID                 0x0034
#define MGMT_NWK_UPDATE_REQ_CLID            0x0038

void zdp_init(void);

#endif /* SDK_ZDP_H */
