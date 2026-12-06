/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The channel owner and off-body standby. Kernel-free; see hrm_standby.h.
 */

#include <string.h>

#include "hrm_standby.h"

void hrm_standby_init(struct hrm_standby *s, const struct hrm_standby_cfg *cfg,
		      uint32_t now_ms)
{
	memset(s, 0, sizeof(*s));
	s->cfg = *cfg;
	s->ch = HRM_CH_CLOSED;
	s->contact = true;
	s->op_ms = now_ms;
	s->op_mark_ms = now_ms;
}

bool hrm_standby_contact(struct hrm_standby *s, bool detected, uint32_t now_ms)
{
	if (detected == s->contact) {
		return false;
	}
	s->contact = detected;
	if (!detected) {
		s->lost_ms = now_ms;
		return false;
	}
	return s->asleep;
}

void hrm_standby_ble(struct hrm_standby *s, bool connected)
{
	s->ble_connected = connected;
}

bool hrm_standby_want_open(const struct hrm_standby *s)
{
	if (s->asleep) {
		return false;
	}
	return !(s->cfg.suppress_when_connected && s->ble_connected);
}

/* Awake time since the last awake step. The delta is at most a tick (or a
 * stalled workqueue) long, so uint32 modular arithmetic is exact. */
static void op_advance(struct hrm_standby *s, uint32_t now_ms)
{
	if (!s->asleep) {
		s->op_ms += (uint32_t)(now_ms - s->op_mark_ms);
	}
	s->op_mark_ms = now_ms;
}

uint32_t hrm_standby_step(struct hrm_standby *s, uint32_t now_ms)
{
	uint32_t act = 0u;
	bool want;

	op_advance(s, now_ms);

	if (s->cfg.standby) {
		if (!s->asleep && !s->contact &&
		    (uint32_t)(now_ms - s->lost_ms) >= s->cfg.grace_ms) {
			s->asleep = true;
			act |= HRM_SB_ENTER;
		} else if (s->asleep && s->contact) {
			s->asleep = false;
			act |= HRM_SB_LEAVE;
		}
	} else if (s->asleep) {
		/* Not reachable with a constant cfg; never strand the node. */
		s->asleep = false;
		act |= HRM_SB_LEAVE;
	}

	want = hrm_standby_want_open(s);
	if (want && s->ch == HRM_CH_CLOSED) {
		act |= HRM_SB_OPEN_ANT;
	} else if (!want && s->ch == HRM_CH_OPEN) {
		act |= HRM_SB_CLOSE_ANT;
	}
	/* CLOSING: wait for EVENT_CHANNEL_CLOSED, then decide again. */
	return act;
}

void hrm_standby_ch_opened(struct hrm_standby *s)
{
	if (s->ch == HRM_CH_CLOSED) {
		s->ch = HRM_CH_OPEN;
	}
}

void hrm_standby_ch_closing(struct hrm_standby *s)
{
	if (s->ch == HRM_CH_OPEN) {
		s->ch = HRM_CH_CLOSING;
	}
}

void hrm_standby_ch_close_refused(struct hrm_standby *s)
{
	if (s->ch == HRM_CH_CLOSING) {
		s->ch = HRM_CH_OPEN;
	}
}

void hrm_standby_ch_closed(struct hrm_standby *s)
{
	if (s->ch == HRM_CH_CLOSING) {
		s->ch = HRM_CH_CLOSED;
	}
}

bool hrm_standby_ticking(const struct hrm_standby *s)
{
	return !s->asleep || s->ch != HRM_CH_CLOSED;
}

uint32_t hrm_standby_operating_s(const struct hrm_standby *s, uint32_t now_ms)
{
	uint64_t ms = s->op_ms;

	if (!s->asleep) {
		ms += (uint32_t)(now_ms - s->op_mark_ms);
	}
	return (uint32_t)(ms / 1000u);
}
