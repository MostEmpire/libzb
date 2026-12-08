/*
 * sdk_zcl_const.h -- the ZCL constants this firmware uses.
 *
 * Restates cluster ids, attribute data types and status codes from
 * zigbee/zcl/zcl_const.h, with the SDK's names, values and spellings (ZCL
 * specification 2.6.2 and 2.6.3).
 *
 * The spellings matter as well as the values. src/lib/zcl_onoff.c is built
 * against the SDK's own zcl_include.h, which defines every one of these; a
 * second definition reaching the same unit must be token-for-token the same
 * or it is a redefinition the build's -w would hide.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's zigbee/zcl/zcl_const.h, whose declarations this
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

#ifndef SDK_ZCL_CONST_H
#define SDK_ZCL_CONST_H

/* Cluster identifiers. */
#define ZCL_CLUSTER_GEN_GROUPS                            0x0004
#define ZCL_CLUSTER_GEN_SCENES                            0x0005
#define ZCL_CLUSTER_GEN_ON_OFF                            0x0006
#define ZCL_CLUSTER_GEN_TIME                              0x000A

/* Attribute data types. */
#define ZCL_DATA_TYPE_DATA8                              0x08
#define ZCL_DATA_TYPE_BOOLEAN                            0x10
#define ZCL_DATA_TYPE_BITMAP8                            0x18
#define ZCL_DATA_TYPE_BITMAP16                           0x19
#define ZCL_DATA_TYPE_BITMAP24                           0x1a
#define ZCL_DATA_TYPE_BITMAP32                           0x1b
#define ZCL_DATA_TYPE_BITMAP40                           0x1c
#define ZCL_DATA_TYPE_BITMAP48                           0x1d
#define ZCL_DATA_TYPE_BITMAP56                           0x1e
#define ZCL_DATA_TYPE_BITMAP64                           0x1f
#define ZCL_DATA_TYPE_UINT8                              0x20
#define ZCL_DATA_TYPE_UINT16                             0x21
#define ZCL_DATA_TYPE_UINT24                             0x22
#define ZCL_DATA_TYPE_UINT32                             0x23
#define ZCL_DATA_TYPE_UINT48                             0x25
#define ZCL_DATA_TYPE_INT8                               0x28
#define ZCL_DATA_TYPE_INT16                              0x29
#define ZCL_DATA_TYPE_INT24                              0x2a
#define ZCL_DATA_TYPE_INT32                              0x2b
#define ZCL_DATA_TYPE_ENUM8                              0x30
#define ZCL_DATA_TYPE_ENUM16                             0x31
#define ZCL_DATA_TYPE_SINGLE_PREC                        0x39
#define ZCL_DATA_TYPE_DOUBLE_PREC                        0x3a
#define ZCL_DATA_TYPE_CHAR_STR                           0x42
#define ZCL_DATA_TYPE_ARRAY                              0x48

/* Status codes. */
#define ZCL_STA_SUCCESS                              0x00
#define ZCL_STA_FAILURE                              0x01
#define ZCL_STA_UNSUP_CLUSTER_COMMAND                0x81
#define ZCL_STA_INVALID_FIELD                        0x85
#define ZCL_STA_INSUFFICIENT_SPACE                   0x89
#define ZCL_STA_NOT_FOUND                            0x8b
#define ZCL_STA_ABORT                                0x95

#endif /* SDK_ZCL_CONST_H */
