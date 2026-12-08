/*
 * mac_frame.h -- frame-control fields of the IEEE 802.15.4 MAC header.
 *
 * The parts of the frame control (IEEE 802.15.4-2006, 7.2.1.1) that the MAC
 * builds and parses and that the SDK's tl_zb_mac.h leaves unnamed. The
 * SDK's own frame-control constants are in sdk_zb_mac.h.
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

#ifndef MAC_FRAME_H
#define MAC_FRAME_H
#include "fw.h"

/* Frame control, bit 4 of the low byte: the sender has more for the receiver. */
#define MAC_FCF_FRAME_PENDING           0x10

/*
 * The two two-bit address-mode fields of the frame control, and one read out:
 * `bit' is the field's lower bit, so the result is 0..3.
 */
#define MAC_FCF_DST_ADDR_MODE_SHIFT     10
#define MAC_FCF_SRC_ADDR_MODE_SHIFT     14
#define MAC_FCF_ADDR_MODE(fc, bit)      ((u8)(((u32)(fc) << (30 - (bit))) >> 30))

/*
 * The same two fields as the high byte of the frame control holds them, under
 * MAC_FCF_DST_ADDR_BIT and MAC_FCF_SRC_ADDR_BIT (sdk_zb_mac.h): a mode of
 * ZB_ADDR_16BIT_DEV_OR_BROADCAST or ZB_ADDR_64BIT_DEV, shifted into place.
 */
#define MAC_FCF_DST_ADDR_SHORT          0x08
#define MAC_FCF_DST_ADDR_EXT            0x0c
#define MAC_FCF_SRC_ADDR_SHORT          0x80
#define MAC_FCF_SRC_ADDR_EXT            0xc0

#endif /* MAC_FRAME_H */
