/*
 * sdk_string.h -- the SDK's memory routines.
 *
 * Restates memcmp, memset and memcpy as proj/common/string.h declares them.
 * All three are defined in proj/common/string.c, which the build compiles
 * from the SDK sources.
 *
 * Library units do not include the SDK's string.h (it would bring the rest
 * of the SDK's types with it), so this is their one declaration, and every
 * unit that calls one of them includes it: an implicit declaration would
 * take an `int' return. The name is deliberate: src/ is first on every -I
 * path, SDK units included, and a src/string.h would shadow the SDK's.
 *
 * The length is `unsigned int', exactly as defined -- u32 is the same type on
 * this target -- and GCC keeps treating all three as the builtins they are.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (the Telink Zigbee SDK's proj/common/string.h, whose declarations this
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

#ifndef SDK_STRING_H
#define SDK_STRING_H

/*
 * SDK_STRING_HOST_LEN_T is the length type: `unsigned int' on the target. A
 * host build (unit tests that compile firmware units with the PC's gcc,
 * where these are also the C library's names) uses size_t instead, so the
 * declarations agree with <string.h> -- unless the test has renamed the
 * function with a macro (`#define memcpy fw_memcpy') to supply the
 * firmware's own semantics, in which case the firmware's type is what its
 * replacement is written with. TC32 defines none of the host macros tested
 * here.
 */
#if defined(__x86_64__) || defined(__i386__) || defined(_WIN32) || defined(__linux__)
#include <stddef.h>
#define SDK_STRING_HOST_LEN_T size_t
#else
#define SDK_STRING_HOST_LEN_T unsigned int
#endif

#ifdef memcmp
int   memcmp(const void *m1, const void *m2, unsigned int n);
#else
int   memcmp(const void *m1, const void *m2, SDK_STRING_HOST_LEN_T n);
#endif
#ifdef memset
void *memset(void *dest, int val, unsigned int len);
#else
void *memset(void *dest, int val, SDK_STRING_HOST_LEN_T len);
#endif
#ifdef memcpy
void *memcpy(void *out, const void *in, unsigned int length);
#else
void *memcpy(void *out, const void *in, SDK_STRING_HOST_LEN_T length);
#endif

#endif /* SDK_STRING_H */
