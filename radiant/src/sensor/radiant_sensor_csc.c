/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The speed/cadence snapshot both radios read. Pure: no kernel, no radio. See
 * <radiant/radiant_sensor_csc.h> for the rules; radiant/tests/sensor states
 * each one as a test.
 */

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <radiant/radiant_sensor_csc.h>

/* Modular "now has reached t", valid for differences under 2^31 ms. */
static bool reached(uint32_t now_ms, uint32_t t_ms)
{
	return (int32_t)(now_ms - t_ms) >= 0;
}

void radiant_sensor_csc_init(struct radiant_sensor_csc *p, bool has_wheel, bool has_crank)
{
	if (p == NULL) {
		return;
	}
	memset(p, 0, sizeof(*p));
	p->has_wheel = has_wheel;
	p->has_crank = has_crank;
}

int radiant_sensor_csc_wheel(struct radiant_sensor_csc *p, uint16_t revs, uint16_t event_time_1024)
{
	if (p == NULL) {
		return -EINVAL;
	}
	if (!p->has_wheel) {
		return -ENOTSUP;
	}
	if (revs == 0u) {
		return 0;
	}
	p->wheel_total += revs;                        /* wraps at 2^32 */
	p->wheel_ant = (uint16_t)(p->wheel_ant + revs); /* wraps at 2^16 */
	p->wheel_time = event_time_1024;
	return 0;
}

int radiant_sensor_csc_crank(struct radiant_sensor_csc *p, uint16_t revs, uint16_t event_time_1024)
{
	if (p == NULL) {
		return -EINVAL;
	}
	if (!p->has_crank) {
		return -ENOTSUP;
	}
	if (revs == 0u) {
		return 0;
	}
	p->crank_revs = (uint16_t)(p->crank_revs + revs);
	p->crank_time = event_time_1024;
	return 0;
}

int radiant_sensor_csc_set_cumulative(struct radiant_sensor_csc *p, uint32_t wheel_revs)
{
	if (p == NULL) {
		return -EINVAL;
	}
	if (!p->has_wheel) {
		return -ENOTSUP;
	}
	p->wheel_total = wheel_revs;
	return 0;
}

int radiant_sensor_csc_set_cumulative_cb(uint32_t wheel_revs, void *ctx)
{
	return radiant_sensor_csc_set_cumulative((struct radiant_sensor_csc *)ctx, wheel_revs);
}

uint32_t radiant_sensor_csc_wheel_total(const struct radiant_sensor_csc *p)
{
	return (p == NULL) ? 0u : p->wheel_total;
}

void radiant_sensor_csc_bsc_wheel(const struct radiant_sensor_csc *p,
				  struct radiant_profile_bsc_event *ev)
{
	if (p == NULL || ev == NULL) {
		return;
	}
	ev->time_1024 = p->wheel_time;
	ev->revs = p->wheel_ant;
}

void radiant_sensor_csc_bsc_crank(const struct radiant_sensor_csc *p,
				  struct radiant_profile_bsc_event *ev)
{
	if (p == NULL || ev == NULL) {
		return;
	}
	ev->time_1024 = p->crank_time;
	ev->revs = p->crank_revs;
}

void radiant_sensor_csc_meas(const struct radiant_sensor_csc *p, struct radiant_ble_cscs_meas *m)
{
	if (p == NULL || m == NULL) {
		return;
	}
	memset(m, 0, sizeof(*m));
	m->wheel_present = p->has_wheel;
	m->wheel_revs = p->wheel_total;
	m->wheel_time_1024 = p->wheel_time;
	m->crank_present = p->has_crank;
	m->crank_revs = p->crank_revs;
	m->crank_time_1024 = p->crank_time;
}

bool radiant_sensor_csc_ble_step(struct radiant_sensor_csc *p, uint32_t now_ms, bool subscribed,
				 struct radiant_ble_cscs_meas *m)
{
	if (p == NULL || m == NULL) {
		return false;
	}
	if (!subscribed) {
		p->notifying = false;
		return false;
	}
	if (p->notifying && !reached(now_ms, p->next_notify_ms)) {
		return false;
	}
	p->notifying = true;
	p->next_notify_ms = now_ms + RADIANT_SENSOR_CSC_NOTIFY_MS;
	radiant_sensor_csc_meas(p, m);
	return true;
}
