/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Weak defaults for the hooks in radiant_port.h that a chip port may leave
 * out. radiant_port_uptime_ms() has none: a port must say what time it is.
 */

#include <stdarg.h>

#include <radiant/radiant_port.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

__weak void radiant_port_busy_wait_us(uint32_t us)
{
	uint32_t start = radiant_port_uptime_ms();
	uint32_t ms = (us + 999u) / 1000u;

	while ((uint32_t)(radiant_port_uptime_ms() - start) < ms) {
	}
}

__weak int radiant_port_device_id(uint8_t *buf, size_t len)
{
	ARG_UNUSED(buf);
	ARG_UNUSED(len);
	return -1;
}

__weak void radiant_port_vlog(int level, const char *fmt, va_list ap)
{
	ARG_UNUSED(level);
	ARG_UNUSED(fmt);
	ARG_UNUSED(ap);
}

void radiant_port_log(int level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	radiant_port_vlog(level, fmt, ap);
	va_end(ap);
}

__weak void radiant_port_fatal(const char *what)
{
	ARG_UNUSED(what);
	(void)radiant_port_irq_lock();
	for (;;) {
	}
}
