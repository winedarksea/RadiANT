/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bare-metal stand-in for the few <zephyr/sys/util.h> and toolchain macros
 * RadiANT's sources use. Not Zephyr's file: see radiant/port/README.md.
 */

#ifndef RADIANT_PORT_ZEPHYR_SYS_UTIL_H_
#define RADIANT_PORT_ZEPHYR_SYS_UTIL_H_

#include <stddef.h>
#include <stdint.h>

#ifndef ARG_UNUSED
#define ARG_UNUSED(x) (void)(x)
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
#ifndef BIT
#define BIT(n) (1UL << (n))
#endif
#ifndef BIT64
#define BIT64(n) (1ULL << (n))
#endif
#ifndef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#endif
#ifndef CLAMP
#define CLAMP(v, lo, hi) (((v) < (lo)) ? (lo) : (((v) > (hi)) ? (hi) : (v)))
#endif
#ifndef ROUND_UP
#define ROUND_UP(x, a) ((((x) + ((a) - 1)) / (a)) * (a))
#endif
#ifndef DIV_ROUND_UP
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#endif
#ifndef CONTAINER_OF
#define CONTAINER_OF(ptr, type, field) ((type *)(((char *)(ptr)) - offsetof(type, field)))
#endif

/* BUILD_ASSERT(expr) or BUILD_ASSERT(expr, "message"). */
#ifndef BUILD_ASSERT
#define BUILD_ASSERT(expr, ...) _Static_assert((expr), "" __VA_ARGS__)
#endif

/*
 * IS_ENABLED(CONFIG_X): 1 when CONFIG_X is defined as 1, else 0, usable in
 * both `if` and `#if`. The usual preprocessor trick: a macro defined as 1
 * pastes into RADIANT_PORT_ON_1, which expands to a comma and shifts the
 * argument list by one.
 */
#define RADIANT_PORT_ON_1 ,
#define RADIANT_PORT_SECOND(ignored, val, ...) val
#define RADIANT_PORT_ON3(comma_or_not) RADIANT_PORT_SECOND(comma_or_not 1, 0, 0)
#define RADIANT_PORT_ON2(v) RADIANT_PORT_ON3(RADIANT_PORT_ON_##v)
#ifndef IS_ENABLED
#define IS_ENABLED(cfg) RADIANT_PORT_ON2(cfg)
#endif

#ifndef __weak
#define __weak __attribute__((weak))
#endif
#ifndef __aligned
#define __aligned(x) __attribute__((aligned(x)))
#endif
#ifndef __packed
#define __packed __attribute__((packed))
#endif
#ifndef __maybe_unused
#define __maybe_unused __attribute__((unused))
#endif
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef __noinline
#define __noinline __attribute__((noinline))
#endif
#ifndef __fallthrough
#define __fallthrough __attribute__((fallthrough))
#endif
#ifndef compiler_barrier
#define compiler_barrier() __asm__ volatile("" ::: "memory")
#endif
#ifndef likely
#define likely(x) __builtin_expect(!!(x), 1)
#endif
#ifndef unlikely
#define unlikely(x) __builtin_expect(!!(x), 0)
#endif

#endif /* RADIANT_PORT_ZEPHYR_SYS_UTIL_H_ */
