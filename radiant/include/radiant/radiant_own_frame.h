/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_own_frame.h - RADIANT_OWN_FRAME: on a bare-metal build, a function the
 * compiler must not merge into its caller.
 *
 * Merged, its locals would take stack for as long as the caller runs, with the
 * deepest calls and an interrupt on top. The PHY62xx light has about 2 KB for all
 * of that (port/phy62xx/README.md). Zephyr builds leave the choice to the compiler.
 */

#ifndef RADIANT_OWN_FRAME_H_
#define RADIANT_OWN_FRAME_H_

#if defined(CONFIG_RADIANT_PORT_BAREMETAL)
#define RADIANT_OWN_FRAME __attribute__((noinline))
#else
#define RADIANT_OWN_FRAME
#endif

#endif /* RADIANT_OWN_FRAME_H_ */
