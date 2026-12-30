/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Forced into the SDK's files that off mode compiles (CMakeLists.txt). The SDK
 * puts every function that runs from SRAM into the one section ".highcode", so
 * the link would keep them all, about 2 KB of a 12 KB SRAM. Here each gets its
 * own, and the unused ones are dropped. With LIGHT_GROUP_SYNC they go where
 * light_chip.c puts off mode's own code: over .bss, just before the sleep.
 */
#include "light_config.h"
#if LIGHT_GROUP_SYNC
#define OFF_SECTION ".offcode"
#else
#define OFF_SECTION ".highcode"
#endif
#define SDK_STR_(x)  #x
#define SDK_STR(x)   SDK_STR_(x)
#define __HIGH_CODE  __attribute__((section(OFF_SECTION ".sdk" SDK_STR(__COUNTER__))))
