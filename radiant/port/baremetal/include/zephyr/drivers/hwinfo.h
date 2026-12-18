/* SPDX-License-Identifier: Apache-2.0 */
/* Bare-metal stand-in for <zephyr/drivers/hwinfo.h>: the chip id from the port. */

#ifndef RADIANT_PORT_ZEPHYR_DRIVERS_HWINFO_H_
#define RADIANT_PORT_ZEPHYR_DRIVERS_HWINFO_H_

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <radiant/radiant_port.h>

static inline ssize_t hwinfo_get_device_id(uint8_t *buf, size_t len)
{
	return (ssize_t)radiant_port_device_id(buf, len);
}

#endif /* RADIANT_PORT_ZEPHYR_DRIVERS_HWINFO_H_ */
