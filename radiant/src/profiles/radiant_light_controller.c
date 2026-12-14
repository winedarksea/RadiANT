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
#include <radiant/radiant_light_sync.h>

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

static int connect_to(struct radiant_light_ctrl *c, uint8_t state, uint8_t index,
		      uint8_t n_field, uint16_t main_device, uint8_t main_trans)
{
	struct radiant_profile_light_connect k;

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
	k.light_index = index;
	k.n_secondaries = n_field;
	k.controller_id = c->cfg.controller_id;
	k.state = state;
	k.light_type = c->state.light_type;
	/* 7.17.7: the main light's channel ID; the Edge puts the SHARED
	 * channel's trans type in byte 7 (0x76 for a 0x75 light), in the
	 * main's Connect and in each secondary's alike. */
	k.main_device = main_device;
	k.main_trans = (uint8_t)((main_trans & 0xF0u) | RADIANT_PROFILE_LIGHT_SHARED_TT_LSN);
	if (radiant_profile_light_encode_connect(&k, c->body) != 0) {
		return -EINVAL;
	}
	c->target = index;
	start(c, RADIANT_LIGHT_CTRL_CONNECT);
	return 0;
}

int radiant_light_ctrl_connect_main(struct radiant_light_ctrl *c, uint8_t state,
				    uint8_t n_secondaries)
{
	if (c == NULL || state > RADIANT_PROFILE_LIGHT_CONNECT_STATE_STEADY ||
	    n_secondaries > 62u ||
	    c->role == RADIANT_LIGHT_CTRL_ROLE_SECONDARY ||
	    (c->role == RADIANT_LIGHT_CTRL_ROLE_MAIN && n_secondaries < c->n_secondaries) ||
	    (c->max_secondaries != 0u && n_secondaries > c->max_secondaries)) {
		return -EINVAL;
	}
	return connect_to(c, state, RADIANT_PROFILE_LIGHT_INDEX_MAIN,
			  n_secondaries == 0u ? 0xFFu : n_secondaries,
			  c->device_number, c->trans_type);
}

int radiant_light_ctrl_connect_secondary(struct radiant_light_ctrl *c, uint8_t state,
					 uint8_t index, uint16_t main_device,
					 uint8_t main_trans_type)
{
	if (c == NULL || state > RADIANT_PROFILE_LIGHT_CONNECT_STATE_STEADY ||
	    index < 2u || index > RADIANT_PROFILE_LIGHT_INDEX_MAX || main_device == 0u ||
	    c->role == RADIANT_LIGHT_CTRL_ROLE_MAIN) {
		return -EINVAL;
	}
	/* The Edge sends 0xFF ("no change") in a secondary's count field. */
	return connect_to(c, state, index, 0xFFu, main_device, main_trans_type);
}

int radiant_light_ctrl_connect(struct radiant_light_ctrl *c, uint8_t state)
{
	return radiant_light_ctrl_connect_main(c, state, 0u);
}

/* 7.18: a new number per command, 255 invalid. Never the one page 1 shows
 * now, so an old echo cannot confirm a new command. Taken by use_seq() once
 * the command encodes: a refused one does not use it up. */
static uint8_t new_seq(const struct radiant_light_ctrl *c)
{
	uint8_t seq = c->next_seq == RADIANT_PROFILE_LIGHT_SEQ_UNINIT ? 0u : c->next_seq;

	if (c->state_valid && seq == c->state.seq) {
		seq = (uint8_t)((seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
	}
	return seq;
}

static void use_seq(struct radiant_light_ctrl *c, uint8_t seq)
{
	c->seq = seq;
	c->next_seq = (uint8_t)((seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
}

int radiant_light_ctrl_settings(struct radiant_light_ctrl *c,
				const struct radiant_profile_light_settings *s)
{
	struct radiant_profile_light_settings k;

	if (c == NULL || s == NULL || s->light_index > RADIANT_PROFILE_LIGHT_INDEX_MAX ||
	    (s->light_index > RADIANT_PROFILE_LIGHT_INDEX_MAIN &&
	     c->role != RADIANT_LIGHT_CTRL_ROLE_MAIN && s->light_index != c->own_index) ||
	    (s->light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN &&
	     c->role == RADIANT_LIGHT_CTRL_ROLE_SECONDARY)) {
		/* Another light's index needs the main light to forward it. */
		return -EINVAL;
	}
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE) {
		return -EBUSY;
	}
	if (!c->state_valid) {
		/* No page 1 yet: new_seq() cannot step past the light's echo,
		 * and an old echo of the same number would confirm a command
		 * that never arrived. */
		return -EAGAIN;
	}
	k = *s;
	k.controller_id = c->cfg.controller_id;
	k.seq = new_seq(c);
	if (radiant_profile_light_encode_settings(&k, c->body) != 0) {
		return -EINVAL;
	}
	use_seq(c, k.seq);
	/* 0 (every light) and this light's own index are echoed by its own
	 * page 1 (the main light's, 5.4.1); a secondary's by its relayed one. */
	c->target = (k.light_index >= 2u && k.light_index != c->own_index) ? k.light_index : 0u;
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
	c->target = 0u;
	start(c, RADIANT_LIGHT_CTRL_DISCONNECT);
	return 0;
}

int radiant_light_ctrl_group_sync(struct radiant_light_ctrl *c, bool on)
{
	struct radiant_light_group_cmd k;

	if (c == NULL) {
		return -EINVAL;
	}
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE) {
		return -EBUSY;
	}
	if (!c->state_valid) {
		return -EAGAIN; /* as radiant_light_ctrl_settings() */
	}
	/* A main light takes it for its network under 1 (or 0); a secondary
	 * under its own index; a light we hold no role for under 0. A main
	 * light does not forward it: each light's own page 1 echoes it. */
	k.index = c->role != 0u ? c->own_index : 0u;
	k.seq = new_seq(c);
	k.on = on;
	if (radiant_light_group_cmd_encode(&k, c->body) != 0) {
		return -EINVAL;
	}
	use_seq(c, k.seq);
	c->target = 0u;
	start(c, RADIANT_LIGHT_CTRL_GROUP_SYNC);
	return 0;
}

/* `own`: the light's own page 1 (else one it relays, 7.3.3). */
static bool confirms(const struct radiant_light_ctrl *c,
		     const struct radiant_profile_light_state *st, bool own)
{
	switch (c->cmd) {
	case RADIANT_LIGHT_CTRL_CONNECT:
		/* 7.4.7: page 1 carries the controller ID of the last Connect. */
		return own && st->light_index == c->target &&
		       st->seq == c->cfg.controller_id;
	case RADIANT_LIGHT_CTRL_SETTINGS:
	case RADIANT_LIGHT_CTRL_GROUP_SYNC: /* target 0: its own page 1 */
		return c->target == 0u ? own && st->seq == c->seq
				       : !own && st->light_index == c->target &&
						 st->seq == c->seq;
	case RADIANT_LIGHT_CTRL_DISCONNECT:
		return own && st->light_index == 0u;
	default:
		return false;
	}
}

/* Is a page 1 with this index the light's own? A main light sends its own
 * under 1 and relays its secondaries' under 2-63; a secondary sends its own
 * under its index (0 once it left). A light we hold no role for is a main
 * once index 1 was heard on its channel, else a secondary of another
 * controller's network (or about to become ours). */
static bool own_page(const struct radiant_light_ctrl *c, uint8_t index)
{
	if (index <= RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
		return c->role != RADIANT_LIGHT_CTRL_ROLE_SECONDARY || index == 0u;
	}
	if (c->role == 0u) {
		return !c->seen_main;
	}
	return index == c->own_index;
}

static void unconnected(struct radiant_light_ctrl *c)
{
	c->connected = false;
	c->role = 0u;
	c->own_index = 0u;
	c->n_secondaries = 0u;
}

void radiant_light_ctrl_rx(struct radiant_light_ctrl *c, const uint8_t *body,
			   uint32_t now_ms)
{
	struct radiant_profile_light_state st;
	bool own;

	(void)now_ms;
	if (c == NULL || body == NULL) {
		return;
	}
	if (body[0] == RADIANT_PROFILE_LIGHT_PAGE_CAPS) {
		struct radiant_profile_light_caps caps;

		/* Never relayed (7.3.3 relays pages 1 and 3): its own. */
		if (radiant_profile_light_decode_caps(body, &caps) == 0) {
			c->max_secondaries = caps.n_secondaries;
		}
		return;
	}
	if (body[0] != RADIANT_PROFILE_LIGHT_PAGE_STATE ||
	    radiant_profile_light_decode_state(body, &st) != 0) {
		return;
	}
	own = own_page(c, st.light_index);
	if (own) {
		c->state = st;
		c->state_valid = true;
		if (st.light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
			c->seen_main = true;
		} else if (st.light_index == 0u) {
			c->seen_main = false;
		}
	}
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE && c->sends > 0u && confirms(c, &st, own)) {
		if (c->cmd == RADIANT_LIGHT_CTRL_CONNECT) {
			c->connected = true;
			c->own_index = c->target;
			if (c->target == RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
				c->role = RADIANT_LIGHT_CTRL_ROLE_MAIN;
				/* Byte 2, the count the light took. */
				c->n_secondaries = c->body[2] == 0xFFu ? 0u : c->body[2];
			} else {
				c->role = RADIANT_LIGHT_CTRL_ROLE_SECONDARY;
			}
		} else if (c->cmd == RADIANT_LIGHT_CTRL_DISCONNECT) {
			unconnected(c);
		}
		finish(c, RADIANT_LIGHT_CTRL_OK);
		return;
	}
	if (own && c->connected && st.light_index == 0u) {
		/* It left on its own: its timeout, a button, another controller. */
		unconnected(c);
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
	if (c->connected && c->role == RADIANT_LIGHT_CTRL_ROLE_MAIN &&
	    c->cmd == RADIANT_LIGHT_CTRL_NONE &&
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
	unconnected(c);
	c->state_valid = false;
	c->seen_main = false;
	c->max_secondaries = 0u;
	c->tx = RADIANT_LIGHT_CTRL_TX_NONE;
	if (c->cmd != RADIANT_LIGHT_CTRL_NONE) {
		finish(c, RADIANT_LIGHT_CTRL_LOST);
	}
}

static uint8_t capacity(const struct radiant_light_seen *l)
{
	return l->max_secondaries != 0u ? l->max_secondaries
					: RADIANT_LIGHT_NET_DEFAULT_SECONDARIES;
}

/* Index of the strongest light, among those that can poll `need` others when
 * `need_cap`; first seen wins a tie and an unknown RSSI. 0xFF for none. */
static uint8_t strongest(const struct radiant_light_seen *seen, uint8_t n, uint8_t need,
			 bool need_cap)
{
	uint8_t best = 0xFFu;

	for (uint8_t i = 0u; i < n; i++) {
		if (need_cap && capacity(&seen[i]) < need) {
			continue;
		}
		if (best == 0xFFu || seen[i].rssi > seen[best].rssi) {
			best = i;
		}
	}
	return best;
}

int radiant_light_net_plan(const struct radiant_light_seen *seen, uint8_t n,
			   uint32_t now_ms, struct radiant_light_plan *p)
{
	uint8_t connected = 0u;
	uint8_t main = 0xFFu;
	uint8_t any_connected = 0xFFu;
	bool settling = false;

	if (seen == NULL || p == NULL || n > RADIANT_LIGHT_NET_MAX) {
		return -EINVAL;
	}
	memset(p, 0, sizeof(*p));
	if (n == 0u) {
		return 0;
	}
	for (uint8_t i = 0u; i < n; i++) {
		if (seen[i].light_index != 0u) {
			connected++;
			if (any_connected == 0xFFu) {
				any_connected = i;
			}
			if (seen[i].light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN &&
			    main == 0xFFu) {
				main = i;
			}
		}
		if ((uint32_t)(now_ms - seen[i].changed_ms) < RADIANT_LIGHT_NET_SETTLE_MS) {
			settling = true;
		}
	}
	if (connected == 0u) {
		uint8_t m = strongest(seen, n, (uint8_t)(n - 1u), true);
		uint8_t cap;

		if (m == 0xFFu) {
			m = strongest(seen, n, 0u, false);
		}
		cap = capacity(&seen[m]);
		p->kind = RADIANT_LIGHT_PLAN_FORM;
		p->main = m;
		for (uint8_t i = 0u; i < n && p->n_secondaries < cap; i++) {
			if (i != m) {
				p->secondary[p->n_secondaries++] = i;
			}
		}
		return 0;
	}
	if (connected < n && settling) {
		p->kind = RADIANT_LIGHT_PLAN_WAIT;
		return 0;
	}
	/* 5.2.2: one connected light is enough to join, not to form. */
	if (main != 0xFFu) {
		p->kind = RADIANT_LIGHT_PLAN_JOIN;
		p->main = main;
	} else {
		p->kind = RADIANT_LIGHT_PLAN_ASK_MAIN;
		p->main = any_connected;
	}
	return 0;
}
