/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_light_controller.c - the ANT+ Bike Lights controller for one
 * light (L2). See radiant_light_controller.h; spec sections are Bike
 * Lights Rev 2.0.
 */

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <radiant/radiant_light_controller.h>

static bool due(uint32_t now, uint32_t since, uint32_t ms)
{
	return (uint32_t)(now - since) >= ms;
}

static void finish(struct radiant_light_ctrl *c, enum radiant_light_ctrl_result r)
{
	enum radiant_light_ctrl_cmd cmd = c->cmd;

	c->cmd = RADIANT_LIGHT_CTRL_NONE;
	c->send_now = false;
	/* A transfer still out stays pending until its event: the channel
	 * takes one acknowledged transfer at a time. */
	if (c->cfg.done != NULL) {
		c->cfg.done(c->cfg.ctx, cmd, r);
	}
}

int radiant_light_ctrl_init(struct radiant_light_ctrl *c,
			    const struct radiant_light_ctrl_cfg *cfg, uint32_t now_ms)
{
	struct radiant_light_ctrl_cfg k;

	if (c == NULL || cfg == NULL) {
		return -EINVAL;
	}
	/* Validated on a copy: a refused cfg leaves the controller as it was. */
	k = *cfg;
	if (k.keepalive_ms == 0u) {
		k.keepalive_ms = RADIANT_LIGHT_CTRL_KEEPALIVE_MS;
	}
	if (k.confirm_ms == 0u) {
		k.confirm_ms = RADIANT_LIGHT_CTRL_CONFIRM_MS;
	}
	if (k.tries == 0u) {
		k.tries = RADIANT_LIGHT_CTRL_TRIES;
	}
	if (k.keepalive_ms > RADIANT_LIGHT_CTRL_KEEPALIVE_MAX_MS ||
	    k.keepalive_ms <= k.confirm_ms) {
		return -EINVAL;
	}
	memset(c, 0, sizeof(*c));
	c->cfg = k;
	c->last_tx = now_ms;
	return 0;
}

int radiant_light_ctrl_set_light(struct radiant_light_ctrl *c, uint16_t device_number,
				 uint8_t trans_type)
{
	if (c == NULL || device_number == 0u) {
		return -EINVAL;
	}
	c->device_number = device_number;
	c->trans_type = trans_type;
	return 0;
}

bool radiant_light_ctrl_busy(const struct radiant_light_ctrl *c)
{
	return c != NULL && c->cmd != RADIANT_LIGHT_CTRL_NONE;
}

static void start(struct radiant_light_ctrl *c, enum radiant_light_ctrl_cmd cmd)
{
	c->cmd = cmd;
	c->sends = 0u;
	c->send_now = true;
}

int radiant_light_ctrl_connect(struct radiant_light_ctrl *c, uint8_t state)
{
	struct radiant_profile_light_connect k;

	if (c == NULL || state > RADIANT_PROFILE_LIGHT_CONNECT_STATE_STEADY) {
		return -EINVAL;
	}
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE) {
		return -EBUSY;
	}
	if (c->device_number == 0u) {
		return -ENODEV;
	}
	if (!c->state_valid) {
		/* 7.17.6: the light takes the type it is sent; send its own. */
		return -EAGAIN;
	}
	memset(&k, 0, sizeof(k));
	k.light_index = RADIANT_PROFILE_LIGHT_INDEX_MAIN;
	k.n_secondaries = 0xFFu; /* none: the field's invalid value */
	k.controller_id = c->cfg.controller_id;
	k.state = state;
	k.light_type = c->state.light_type;
	/* 7.17.7: the main light's channel ID; the Edge puts the SHARED
	 * channel's trans type in byte 7 (0x76 for a 0x75 light). */
	k.main_device = c->device_number;
	k.main_trans = (uint8_t)((c->trans_type & 0xF0u) | RADIANT_PROFILE_LIGHT_SHARED_TT_LSN);
	if (radiant_profile_light_encode_connect(&k, c->body) != 0) {
		return -EINVAL;
	}
	start(c, RADIANT_LIGHT_CTRL_CONNECT);
	return 0;
}

int radiant_light_ctrl_settings(struct radiant_light_ctrl *c,
				const struct radiant_profile_light_settings *s)
{
	struct radiant_profile_light_settings k;

	if (c == NULL || s == NULL || s->light_index > RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
		return -EINVAL;
	}
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE) {
		return -EBUSY;
	}
	k = *s;
	k.controller_id = c->cfg.controller_id;
	/* 7.18: a new number per command, 255 invalid. Never the one page 1
	 * shows now, so an old echo cannot confirm a new command. */
	if (c->next_seq == RADIANT_PROFILE_LIGHT_SEQ_UNINIT) {
		c->next_seq = 0u;
	}
	if (c->state_valid && c->next_seq == c->state.seq) {
		c->next_seq = (uint8_t)((c->next_seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
	}
	k.seq = c->next_seq;
	if (radiant_profile_light_encode_settings(&k, c->body) != 0) {
		return -EINVAL;
	}
	c->seq = k.seq;
	c->next_seq = (uint8_t)((c->next_seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
	start(c, RADIANT_LIGHT_CTRL_SETTINGS);
	return 0;
}

int radiant_light_ctrl_disconnect(struct radiant_light_ctrl *c)
{
	if (c == NULL) {
		return -EINVAL;
	}
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE) {
		return -EBUSY;
	}
	/* 5.5: index 0, every light of the network. */
	(void)radiant_profile_light_encode_disconnect(0u, c->cfg.controller_id, c->body);
	start(c, RADIANT_LIGHT_CTRL_DISCONNECT);
	return 0;
}

static bool confirms(const struct radiant_light_ctrl *c)
{
	const struct radiant_profile_light_state *st = &c->state;

	switch (c->cmd) {
	case RADIANT_LIGHT_CTRL_CONNECT:
		/* 7.4.7: page 1 carries the controller ID of the last Connect. */
		return st->light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN &&
		       st->seq == c->cfg.controller_id;
	case RADIANT_LIGHT_CTRL_SETTINGS:
		return st->seq == c->seq;
	case RADIANT_LIGHT_CTRL_DISCONNECT:
		return st->light_index == 0u;
	default:
		return false;
	}
}

void radiant_light_ctrl_rx(struct radiant_light_ctrl *c, const uint8_t *body,
			   uint32_t now_ms)
{
	struct radiant_profile_light_state st;

	(void)now_ms;
	if (c == NULL || body == NULL ||
	    body[0] != RADIANT_PROFILE_LIGHT_PAGE_STATE ||
	    radiant_profile_light_decode_state(body, &st) != 0 ||
	    st.light_index > RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
		/* Not this light's own page 1 (a relayed secondary's, 7.3.3). */
		return;
	}
	c->state = st;
	c->state_valid = true;
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE && c->sends > 0u && confirms(c)) {
		if (c->cmd == RADIANT_LIGHT_CTRL_CONNECT) {
			c->connected = true;
		} else if (c->cmd == RADIANT_LIGHT_CTRL_DISCONNECT) {
			c->connected = false;
		}
		finish(c, RADIANT_LIGHT_CTRL_OK);
		return;
	}
	if (c->connected && st.light_index == 0u) {
		/* It left on its own: its timeout, a button, another controller. */
		c->connected = false;
	}
}

int radiant_light_ctrl_next(struct radiant_light_ctrl *c, uint32_t now_ms, uint8_t *body)
{
	if (c == NULL || body == NULL) {
		return 0;
	}
	if (c->tx != RADIANT_LIGHT_CTRL_TX_NONE) {
		if (!due(now_ms, c->t_tx, c->cfg.confirm_ms)) {
			return 0;
		}
		/* Its event never came: count it as failed. */
		radiant_light_ctrl_tx_result(c, false, now_ms);
	}
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE && !c->send_now &&
	    due(now_ms, c->t_sent, c->cfg.confirm_ms)) {
		/* Delivered (or so it seemed) but not echoed: 5.4.1 retry. */
		c->send_now = true;
	}
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE && c->send_now) {
		if (c->sends >= c->cfg.tries) {
			finish(c, RADIANT_LIGHT_CTRL_FAILED);
			return 0;
		}
		c->sends++;
		c->send_now = false;
		c->t_sent = now_ms;
		c->tx = RADIANT_LIGHT_CTRL_TX_CMD;
		c->t_tx = now_ms;
		c->last_tx = now_ms;
		memcpy(body, c->body, 8u);
		return 1;
	}
	if (c->connected && c->cmd == RADIANT_LIGHT_CTRL_NONE &&
	    due(now_ms, c->last_tx, c->cfg.keepalive_ms)) {
		/* 5.2.4: page 18 when nothing else went out. */
		(void)radiant_profile_light_encode_main_id(c->device_number, c->trans_type, body);
		c->tx = RADIANT_LIGHT_CTRL_TX_KEEPALIVE;
		c->t_tx = now_ms;
		c->last_tx = now_ms;
		return 1;
	}
	return 0;
}

void radiant_light_ctrl_tx_result(struct radiant_light_ctrl *c, bool ok, uint32_t now_ms)
{
	if (c == NULL) {
		return;
	}
	switch (c->tx) {
	case RADIANT_LIGHT_CTRL_TX_CMD:
		if (!ok && c->cmd != RADIANT_LIGHT_CTRL_NONE) {
			/* 5.4.1: retry at once, same sequence number. */
			c->send_now = true;
		}
		break;
	case RADIANT_LIGHT_CTRL_TX_KEEPALIVE:
		if (!ok) {
			/* Again after confirm_ms, not at every call. */
			c->last_tx = now_ms - (c->cfg.keepalive_ms - c->cfg.confirm_ms);
		}
		break;
	default:
		break;
	}
	c->tx = RADIANT_LIGHT_CTRL_TX_NONE;
}

void radiant_light_ctrl_lost(struct radiant_light_ctrl *c)
{
	if (c == NULL) {
		return;
	}
	c->connected = false;
	c->state_valid = false;
	c->tx = RADIANT_LIGHT_CTRL_TX_NONE;
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE) {
		finish(c, RADIANT_LIGHT_CTRL_LOST);
	}
}
