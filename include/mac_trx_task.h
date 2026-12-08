/*
 * mac_trx_task.h -- the transceiver state machine.
 *
 * mac_trxTask (libzb/mac_trx.c) is the MAC's transmit state machine: it is
 * posted an event (mac_tx.h's mac_txEvt_t) whenever a frame is queued, the
 * channel assessment finishes, the radio reports the transmission, or an
 * acknowledgement arrives or times out.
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

#ifndef MAC_TRX_TASK_H
#define MAC_TRX_TASK_H
#include "fw.h"

void mac_trxTask(void *arg);

#endif /* MAC_TRX_TASK_H */
