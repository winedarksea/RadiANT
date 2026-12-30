/* SPDX-License-Identifier: Apache-2.0 */
/* Of radiant/port/baremetal's header, what light_main.c names: this build is
 * Zephyr's, and that header's folder has headers that hide Zephyr's own. */
#include <stddef.h>
#include <stdint.h>

int radiant_port_device_id(uint8_t *buf, size_t len);
