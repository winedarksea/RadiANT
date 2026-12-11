/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_rd_session.c - see radiant_profile_rd_session.h.
 *
 * No cryptography, no kernel call, no radiant_sec. Every time comparison is
 * `(uint32_t)(now - then) >= limit`, which is right across a wrap of the
 * caller's millisecond clock.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_rd.h>
#include <radiant/radiant_profile_rd_session.h>

static bool elapsed(uint32_t now_ms, uint32_t then_ms, uint32_t limit_ms)
{
	return (uint32_t)(now_ms - then_ms) >= limit_ms;
}

/* ── The HR-RD strap ──────────────────────────────────────────────────── */

void radiant_profile_rd_session_init(struct radiant_profile_rd_session *s)
{
	if (s != NULL) {
		memset(s, 0, sizeof(*s));
	}
}

static enum radiant_profile_rd_session_action
session_close(struct radiant_profile_rd_session *s)
{
	if (!s->open) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
	/* Fig 4-5: stop transmitting run data, set byte [1] to 0, release the
	 * leader. */
	memset(s, 0, sizeof(*s));
	return RADIANT_PROFILE_RD_SESSION_CLOSE;
}

enum radiant_profile_rd_session_action
radiant_profile_rd_session_on_open_cmd(struct radiant_profile_rd_session *s,
				       const uint8_t *body, uint32_t now_ms)
{
	uint8_t  page[8];
	uint32_t leader;
	uint8_t  freq;
	uint16_t period;

	if (s == NULL || body == NULL) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
	/* The first display to ask leads; later ones - including the leader
	 * repeating itself after a lost acknowledgement - change nothing. */
	if (s->open) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
	/* Device type 30 is checked by the decoder; the frequency and period
	 * rules (6.9.1.3, 6.9.1.4) here. */
	/* Heard on the heart-rate channel, whose pages carry the toggle in
	 * byte [0] bit 7: a display that sets it on its own 0x4A is still
	 * asking. */
	memcpy(page, body, sizeof(page));
	page[0] &= 0x7Fu;
	if (radiant_profile_rd_decode_open_channel(page, &leader, &freq, &period) != 0) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
	/* Leader id 0 is the strap's own "reset" value (MD_HRR_002), never a
	 * display's. */
	if (leader == 0u ||
	    radiant_profile_rd_rf_index_enum(freq) == RADIANT_PROFILE_RD_RF_ENUM_INVALID ||
	    period != RADIANT_PROFILE_RD_PERIOD_HR_RD) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}

	s->open = true;
	s->pinged = false;
	s->leader_24 = leader;
	s->rf_freq = freq;
	s->since_ms = now_ms;
	return RADIANT_PROFILE_RD_SESSION_OPEN;
}

enum radiant_profile_rd_session_action
radiant_profile_rd_session_on_backchannel(struct radiant_profile_rd_session *s,
					  const uint8_t *body, uint32_t now_ms)
{
	if (s == NULL || body == NULL || !s->open) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
	switch (body[0]) {
	case RADIANT_PROFILE_RD_PAGE_SPEED:
		s->pinged = true;
		s->since_ms = now_ms;
		return RADIANT_PROFILE_RD_SESSION_NONE;
	case RADIANT_PROFILE_RD_PAGE_CLOSE_SESSION:
		/* No layout in the document: byte [0] alone. "Must be from
		 * session leader" cannot be checked without one; only the
		 * leader transmits on this channel. */
		return session_close(s);
	default:
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
}

enum radiant_profile_rd_session_action
radiant_profile_rd_session_tick(struct radiant_profile_rd_session *s, uint32_t now_ms)
{
	uint32_t limit;

	if (s == NULL || !s->open) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
	limit = s->pinged ? RADIANT_PROFILE_RD_SESSION_PING_MS
			  : RADIANT_PROFILE_RD_SESSION_FIRST_PING_MS;
	if (!elapsed(now_ms, s->since_ms, limit)) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
	return session_close(s);
}

enum radiant_profile_rd_session_action
radiant_profile_rd_session_end(struct radiant_profile_rd_session *s)
{
	if (s == NULL) {
		return RADIANT_PROFILE_RD_SESSION_NONE;
	}
	return session_close(s);
}

uint8_t radiant_profile_rd_session_rf_enum(const struct radiant_profile_rd_session *s)
{
	if (s == NULL || !s->open) {
		return RADIANT_PROFILE_RD_RF_ENUM_INVALID;
	}
	return radiant_profile_rd_rf_index_enum(s->rf_freq);
}

int radiant_profile_rd_session_open_cmd_body(const struct radiant_profile_rd_session *s,
					     uint8_t *out)
{
	if (s == NULL || out == NULL) {
		return -EINVAL;
	}
	if (s->open) {
		return radiant_profile_rd_encode_open_channel(s->leader_24, s->rf_freq,
							      RADIANT_PROFILE_RD_PERIOD_HR_RD, out);
	}
	/* Closed: leader reset to 0 and no frequency. Built by hand because
	 * the encoder (rightly) refuses a frequency outside the four. */
	out[0] = RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL;
	out[1] = 0u;
	out[2] = 0u;
	out[3] = 0u;
	out[4] = RADIANT_PROFILE_RD_DEVICE_TYPE;
	out[5] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[6] = (uint8_t)(RADIANT_PROFILE_RD_PERIOD_HR_RD & 0xFFu);
	out[7] = (uint8_t)((RADIANT_PROFILE_RD_PERIOD_HR_RD >> 8) & 0xFFu);
	return 0;
}

/* ── The HR-RD display ────────────────────────────────────────────────── */

static void act_none(struct radiant_profile_rd_hrrd_action *act)
{
	if (act != NULL) {
		memset(act, 0, sizeof(*act));
	}
}

int radiant_profile_rd_hrrd_init(struct radiant_profile_rd_hrrd *d,
				 const struct radiant_profile_rd_hrrd_cfg *cfg)
{
	if (d == NULL || cfg == NULL) {
		return -EINVAL;
	}
	if (!cfg->passive &&
	    (radiant_profile_rd_rf_index_enum(cfg->rf_freq) == RADIANT_PROFILE_RD_RF_ENUM_INVALID ||
	     cfg->leader_24 == 0u || cfg->leader_24 > 0xFFFFFFu)) {
		return -EINVAL;
	}
	memset(d, 0, sizeof(*d));
	d->cfg = *cfg;
	d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
	d->speed_256 = RADIANT_PROFILE_RD_SPEED_INVALID;
	return 0;
}

/* Close the RD slave if it is open; the session it belonged to is over, so
 * an active display may ask afresh. */
static bool hrrd_close(struct radiant_profile_rd_hrrd *d,
		       struct radiant_profile_rd_hrrd_action *act)
{
	if (d->rd_freq == 0u) {
		return false;
	}
	d->rd_freq = 0u;
	d->open_tries = 0u;
	d->request_tries = 0u;
	act->kind = RADIANT_PROFILE_RD_HRRD_CLOSE_RD_SLAVE;
	return true;
}

void radiant_profile_rd_hrrd_on_page4(struct radiant_profile_rd_hrrd *d, uint8_t byte1,
				      uint32_t now_ms,
				      struct radiant_profile_rd_hrrd_action *act)
{
	uint8_t freq;

	act_none(act);
	if (d == NULL || act == NULL) {
		return;
	}

	freq = radiant_profile_rd_rf_enum_index(byte1);

	if (freq != 0u) {
		if (d->rd_freq == freq) {
			return;
		}
		if (d->rd_freq != 0u) {
			/* The strap moved: close, and reopen on the next page 4. */
			(void)hrrd_close(d, act);
			d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
			return;
		}
		d->rd_freq = freq;
		act->kind = RADIANT_PROFILE_RD_HRRD_OPEN_RD_SLAVE;
		act->rf_freq = freq;
		if (d->cfg.passive) {
			d->state = RADIANT_PROFILE_RD_HRRD_FOLLOW;
		} else {
			/* Fig 4-6: open, then ask the strap who leads. Backdated
			 * so the first tick asks at once. */
			d->state = RADIANT_PROFILE_RD_HRRD_VERIFY;
			d->request_tries = 0u;
			d->last_ms = now_ms - RADIANT_PROFILE_RD_PING_INTERVAL_MS;
		}
		return;
	}

	if (byte1 != RADIANT_PROFILE_RD_RF_ENUM_INVALID) {
		/* 0xFF or manufacturer data: not ours to interpret, and never a
		 * reason to send anything. */
		(void)hrrd_close(d, act);
		d->state = RADIANT_PROFILE_RD_HRRD_NOT_RD;
		return;
	}

	/* byte1 == 0: RD-capable, RD channel closed. */
	if (hrrd_close(d, act)) {
		d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
		return;
	}
	if (d->cfg.passive) {
		d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
		return;
	}
	if (d->state != RADIANT_PROFILE_RD_HRRD_WAIT &&
	    d->state != RADIANT_PROFILE_RD_HRRD_NOT_RD) {
		return; /* SENDING / WAIT_ENUM: the tick and the result drive it */
	}
	d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
	if (d->open_tries >= RADIANT_PROFILE_RD_OPEN_CMD_TRIES) {
		/* A round of tries failed. Follow byte [1] meanwhile (another
		 * display may ask), and start a new round after a pause - a
		 * strap that was out of range comes back. */
		if (!elapsed(now_ms, d->last_ms, RADIANT_PROFILE_RD_OPEN_ROUND_MS)) {
			return;
		}
		d->open_tries = 0u;
	}
	if (radiant_profile_rd_encode_open_channel(d->cfg.leader_24, d->cfg.rf_freq,
						   RADIANT_PROFILE_RD_PERIOD_HR_RD,
						   act->body) != 0) {
		return;
	}
	d->open_tries++;
	d->state = RADIANT_PROFILE_RD_HRRD_SENDING;
	d->last_ms = now_ms;
	act->kind = RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD;
}

void radiant_profile_rd_hrrd_on_open_cmd_result(struct radiant_profile_rd_hrrd *d, bool acked,
						uint32_t now_ms)
{
	if (d == NULL || d->state != RADIANT_PROFILE_RD_HRRD_SENDING) {
		return;
	}
	if (acked) {
		d->state = RADIANT_PROFILE_RD_HRRD_WAIT_ENUM;
		d->last_ms = now_ms;
	} else {
		/* The next page 4 still reading 0 retries, tries permitting. */
		d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
	}
}

void radiant_profile_rd_hrrd_on_open_cmd_reply(struct radiant_profile_rd_hrrd *d,
					       const uint8_t *body)
{
	uint8_t  page[8];
	uint32_t leader;

	if (d == NULL || body == NULL) {
		return;
	}
	if (d->state != RADIANT_PROFILE_RD_HRRD_VERIFY &&
	    d->state != RADIANT_PROFILE_RD_HRRD_FOLLOW) {
		return;
	}
	/* Heard on the heart-rate channel, where bit 7 of byte [0] is the
	 * page-change toggle. */
	memcpy(page, body, sizeof(page));
	page[0] &= 0x7Fu;
	if (radiant_profile_rd_decode_open_channel(page, &leader, NULL, NULL) != 0) {
		return;
	}
	if (!d->cfg.passive && leader == d->cfg.leader_24) {
		d->state = RADIANT_PROFILE_RD_HRRD_LEADER;
	} else {
		d->state = RADIANT_PROFILE_RD_HRRD_FOLLOW;
	}
}

void radiant_profile_rd_hrrd_on_rd_closed(struct radiant_profile_rd_hrrd *d)
{
	if (d == NULL) {
		return;
	}
	d->rd_freq = 0u;
	d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
}

void radiant_profile_rd_hrrd_set_speed(struct radiant_profile_rd_hrrd *d, uint16_t speed_256)
{
	if (d != NULL) {
		d->speed_256 = speed_256;
	}
}

void radiant_profile_rd_hrrd_tick(struct radiant_profile_rd_hrrd *d, uint32_t now_ms,
				  struct radiant_profile_rd_hrrd_action *act)
{
	act_none(act);
	if (d == NULL || act == NULL || d->cfg.passive) {
		return;
	}

	switch (d->state) {
	case RADIANT_PROFILE_RD_HRRD_SENDING:
		/* The outcome should always come (TRANSFER_TX_COMPLETED or
		 * _FAILED); if it is lost, count the attempt as failed rather
		 * than wait for ever. */
		if (elapsed(now_ms, d->last_ms, RADIANT_PROFILE_RD_OPEN_WAIT_MS)) {
			d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
		}
		return;

	case RADIANT_PROFILE_RD_HRRD_WAIT_ENUM:
		/* Acknowledged but byte [1] never named a frequency: let the
		 * next page 4 reading 0 send again. */
		if (elapsed(now_ms, d->last_ms, RADIANT_PROFILE_RD_OPEN_WAIT_MS)) {
			d->state = RADIANT_PROFILE_RD_HRRD_WAIT;
		}
		return;

	case RADIANT_PROFILE_RD_HRRD_VERIFY:
		if (!elapsed(now_ms, d->last_ms, RADIANT_PROFILE_RD_PING_INTERVAL_MS)) {
			return;
		}
		if (d->request_tries >= RADIANT_PROFILE_RD_REQUEST_4A_TRIES) {
			/* Fig 4-6 "number of requests > 3": receive only. */
			d->state = RADIANT_PROFILE_RD_HRRD_FOLLOW;
			return;
		}
		/* Broadcast copies, as 6.10.1.2 asks of displays. */
		if (radiant_profile_common_encode_70(RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL, 1u,
						     act->body) != 0) {
			return;
		}
		d->request_tries++;
		d->last_ms = now_ms;
		act->kind = RADIANT_PROFILE_RD_HRRD_REQUEST_4A;
		return;

	case RADIANT_PROFILE_RD_HRRD_LEADER:
		if (!elapsed(now_ms, d->last_ms, RADIANT_PROFILE_RD_PING_INTERVAL_MS)) {
			return;
		}
		if (radiant_profile_rd_encode_speed(d->speed_256, act->body) != 0) {
			/* Out of range: ping anyway, as "no speed". */
			(void)radiant_profile_rd_encode_speed(RADIANT_PROFILE_RD_SPEED_INVALID,
							      act->body);
		}
		d->last_ms = now_ms;
		act->kind = RADIANT_PROFILE_RD_HRRD_PING;
		return;

	default:
		return;
	}
}

/* ── The standalone pod display ───────────────────────────────────────── */

/* Messages to wait, after an acknowledged page 0x20, for page 0x01 to name
 * us before asking again: the pod's next page 0x01 may already be built. */
#define POD_HOLD_MESSAGES 8u

int radiant_profile_rd_pod_init(struct radiant_profile_rd_pod *d, bool request, uint16_t my_id)
{
	if (d == NULL || (request && my_id == RADIANT_PROFILE_RD_LEADER_NONE)) {
		return -EINVAL;
	}
	memset(d, 0, sizeof(*d));
	d->request = request;
	d->my_id = my_id;
	d->speed_256 = RADIANT_PROFILE_RD_SPEED_INVALID;
	return 0;
}

void radiant_profile_rd_pod_on_page(struct radiant_profile_rd_pod *d, const uint8_t *body,
				    struct radiant_profile_rd_pod_action *act)
{
	struct radiant_profile_rd_metrics m;
	uint16_t leader = RADIANT_PROFILE_RD_LEADER_NONE;
	bool     leader_heard = false;

	if (act != NULL) {
		memset(act, 0, sizeof(*act));
	}
	if (d == NULL || body == NULL || act == NULL) {
		return;
	}

	if (body[0] == RADIANT_PROFILE_RD_PAGE_A) {
		(void)radiant_profile_rd_decode_a(body, &m, &d->bidirectional);
	} else if (body[0] == RADIANT_PROFILE_RD_PAGE_B &&
		   radiant_profile_rd_decode_b(body, &m, &leader) == 0) {
		leader_heard = true;
		d->leader = d->request && (leader == d->my_id);
		if (d->leader) {
			/* Leadership won: a fresh budget for when it is lost. */
			d->tries = 0u;
		}
	}
	if (d->hold != 0u) {
		d->hold--;
	}

	if (d->leader) {
		/* SD_RD_004: at least ~2 Hz, "in response to 1/2 messages". */
		d->rx_count++;
		if ((d->rx_count & 1u) == 0u &&
		    radiant_profile_rd_encode_speed(d->speed_256, act->body) == 0) {
			act->kind = RADIANT_PROFILE_RD_POD_SEND_SPEED;
		}
		return;
	}
	d->rx_count = 0u;

	/* SD_RD_001: nothing to a pod without the bidirectional flag. Fig 4-4:
	 * ask only when page 0x01 says no leader is set. */
	if (!d->request || !d->bidirectional || !leader_heard ||
	    leader != RADIANT_PROFILE_RD_LEADER_NONE || d->in_flight || d->hold != 0u ||
	    d->tries >= RADIANT_PROFILE_RD_LEADER_REQ_TRIES) {
		return;
	}
	if (radiant_profile_rd_encode_leader_request(d->my_id, act->body) != 0) {
		return;
	}
	d->tries++;
	d->in_flight = true;
	act->kind = RADIANT_PROFILE_RD_POD_SEND_LEADER_REQUEST;
}

void radiant_profile_rd_pod_on_ack_result(struct radiant_profile_rd_pod *d, bool acked)
{
	if (d == NULL || !d->in_flight) {
		return;
	}
	d->in_flight = false;
	if (acked) {
		d->hold = POD_HOLD_MESSAGES;
	}
}

void radiant_profile_rd_pod_set_speed(struct radiant_profile_rd_pod *d, uint16_t speed_256)
{
	if (d != NULL) {
		d->speed_256 = speed_256;
	}
}

/* ── The passive RD-channel hunt ──────────────────────────────────────── */

static const uint8_t hunt_freqs[4] = {
	RADIANT_PROFILE_RD_RF_2403, RADIANT_PROFILE_RD_RF_2439,
	RADIANT_PROFILE_RD_RF_2461, RADIANT_PROFILE_RD_RF_2475,
};

void radiant_profile_rd_hunt_init(struct radiant_profile_rd_hunt *h)
{
	if (h != NULL) {
		memset(h, 0, sizeof(*h));
		h->index = (uint8_t)(sizeof(hunt_freqs) - 1u); /* first step: 2403 */
	}
}

void radiant_profile_rd_hunt_on_byte1(struct radiant_profile_rd_hunt *h, uint8_t byte1)
{
	if (h == NULL) {
		return;
	}
	h->byte1_freq = radiant_profile_rd_rf_enum_index(byte1);
	h->not_rd = (h->byte1_freq == 0u && byte1 != RADIANT_PROFILE_RD_RF_ENUM_INVALID);
}

void radiant_profile_rd_hunt_on_heard(struct radiant_profile_rd_hunt *h, uint32_t now_ms)
{
	if (h != NULL) {
		h->heard = true;
		h->heard_ms = now_ms;
		h->misses = 0u;
	}
}

static void hunt_tune(struct radiant_profile_rd_hunt *h, uint8_t freq, uint32_t now_ms)
{
	h->freq = freq;
	h->since_ms = now_ms;
	h->heard = false;
}

uint8_t radiant_profile_rd_hunt_tick(struct radiant_profile_rd_hunt *h, uint32_t now_ms)
{
	if (h == NULL) {
		return 0u;
	}
	if (h->byte1_freq != 0u) {
		h->paused = false;
		if (h->freq != h->byte1_freq) {
			hunt_tune(h, h->byte1_freq, now_ms);
		}
		return h->freq;
	}
	if (h->not_rd) {
		h->freq = 0u;
		return 0u;
	}
	if (h->freq != 0u && h->heard &&
	    !elapsed(now_ms, h->heard_ms, RADIANT_PROFILE_RD_HUNT_LOST_MS)) {
		return h->freq;
	}
	if (h->paused) {
		if (!elapsed(now_ms, h->since_ms, RADIANT_PROFILE_RD_HUNT_PAUSE_MS)) {
			return 0u;
		}
		h->paused = false;
		h->misses = 0u;
	} else if (h->freq != 0u) {
		if (!h->heard && !elapsed(now_ms, h->since_ms, RADIANT_PROFILE_RD_HUNT_DWELL_MS)) {
			return h->freq;
		}
		h->misses++;
		if (h->misses >= sizeof(hunt_freqs)) {
			h->paused = true;
			h->since_ms = now_ms;
			h->freq = 0u;
			return 0u;
		}
	}
	h->index = (uint8_t)((h->index + 1u) % sizeof(hunt_freqs));
	hunt_tune(h, hunt_freqs[h->index], now_ms);
	return h->freq;
}
