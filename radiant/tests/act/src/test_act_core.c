/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_core against radiant_act_controller, both compiled unmodified:
 * sessions, the 14.1 check order (tag, counter, replay), procedures and
 * their results, supersession, the lock, a stale session's resend, sleep and
 * the retained block, the counter blocks, page 70, the rate cap, and the
 * section 28 pairing window end to end (RadiantPairer against the core).
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_profile_actuator.h>

#include "test_kind.h"
#include "../../act_rx_sweep.h"

#define PERIOD_MS 250    /* kind 0: 8192 counts, 4 Hz */

static const uint8_t K_SLOT[16] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
	0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
};

struct fx {
	struct radiant_act_core core;
	struct test_kind kind;
	struct radiant_act_config cfg;
	struct radiant_act_ctl ctl;
	int64_t now;
	uint32_t rng;
	uint32_t persisted[8];
	int npersist;
	int sends;
	uint8_t last_send[24];
	bool fail_persist;
};

static struct fx fx;

static uint32_t rnd(void *user, uint8_t bits)
{
	struct fx *f = user;

	f->rng ^= f->rng << 13;
	f->rng ^= f->rng >> 17;
	f->rng ^= f->rng << 5;
	return bits >= 32 ? f->rng : (f->rng & ((1u << bits) - 1u));
}

static int persist(void *user, uint32_t end)
{
	struct fx *f = user;

	if (f->fail_persist) {
		return -EIO;
	}
	if (f->npersist < 8) {
		f->persisted[f->npersist] = end;
	}
	f->npersist++;
	return 0;
}

static void send(void *user, const uint8_t burst[24], uint32_t counter)
{
	struct fx *f = user;

	(void)counter;
	f->sends++;
	memcpy(f->last_send, burst, 24);
	radiant_act_radiant_receive(&f->core, f->now, burst, 24);
}

static const struct radiant_act_io IO = { .user = &fx, .random = rnd };
static const struct radiant_act_ctl_io CTL_IO = {
	.user = &fx, .persist = persist, .send = send,
};

static void start(bool x_auth)
{
	memset(&fx, 0, sizeof(fx));
	fx.rng = 0x12345678u;
	fx.now = 1000;
	test_kind_config(&fx.cfg);
	fx.cfg.x_auth = x_auth;
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg, &test_kind_ops,
					 &fx.kind, &IO, fx.now));
}

static void step_to(int64_t t)
{
	while (fx.now + 5 <= t) {
		fx.now += 5;
		radiant_act_advance(&fx.core, fx.now);
	}
	if (fx.now < t) {
		fx.now = t;
		radiant_act_advance(&fx.core, fx.now);
	}
}

/* One message heard by the controller, then a period passes. */
static void message(struct radiant_act_tx *out)
{
	struct radiant_act_tx tx;
	uint8_t buf[16];

	radiant_act_radiant_message(&fx.core, fx.now, &tx);
	zassert_true(tx.npackets == 1 || tx.npackets == 2);
	memcpy(buf, tx.packets[0], 8);
	if (tx.npackets == 2) {
		memcpy(&buf[8], tx.packets[1], 8);
	}
	if (fx.ctl.devnum != 0) {
		radiant_act_ctl_hear(&fx.ctl, fx.now, buf, 8u * tx.npackets,
				     NULL);
	}
	if (out != NULL) {
		*out = tx;
	}
	step_to(fx.now + PERIOD_MS);
}

static void messages(int n)
{
	for (int i = 0; i < n; i++) {
		message(NULL);
	}
}

static int slot_paired_as(uint8_t role)
{
	int slot = radiant_act_pair_radiant(&fx.core, fx.now, K_SLOT,
					    RADIANT_ACT_ROUTE_APP, role, false);

	zassert_true(slot >= 0, "pair_radiant %d", slot);
	radiant_act_ctl_init(&fx.ctl, K_SLOT, (uint8_t)slot,
			     fx.core.device_type, fx.cfg.devnum, 0, &CTL_IO);
	messages(2);     /* page 48 first: the controller learns the session */
	zassert_true(fx.ctl.have_session);
	zassert_equal(fx.ctl.session_id, fx.core.session_id);
	return slot;
}

static int slot_paired(void)
{
	return slot_paired_as(RADIANT_ACT_ROLE_RIDER);
}

static uint32_t send_body(const uint8_t *body, size_t len)
{
	uint8_t burst[24];
	uint32_t counter;

	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, body, len, 0, burst,
					   &counter));
	radiant_act_radiant_receive(&fx.core, fx.now, burst, 24);
	return counter;
}

static void wait_result(uint32_t counter, uint8_t want_state,
			uint8_t want_reason)
{
	uint8_t state = RADIANT_ACT_STATE_NONE;
	uint8_t reason = 0;

	for (int i = 0; i < 40; i++) {
		if (radiant_act_ctl_result(&fx.ctl, counter, &state, &reason) &&
		    radiant_act_state_terminal(state)) {
			break;
		}
		message(NULL);
	}
	zassert_equal(state, want_state, "counter %u state %u reason %u",
		      counter, state, reason);
	zassert_equal(reason, want_reason, "counter %u reason %u", counter,
		      reason);
}

static const uint8_t RC[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 90, 0 };

static void request_control(void)
{
	wait_result(send_body(RC, sizeof(RC)), RADIANT_ACT_COMPLETED,
		    RADIANT_ACT_BASIS_MEASURED);
}

static uint32_t move_to(uint8_t target)
{
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, target };

	return send_body(body, sizeof(body));
}

ZTEST(act_core, test_first_message_is_page48)
{
	struct radiant_act_tx tx;
	struct radiant_act_p48 p;

	start(false);
	message(&tx);
	zassert_equal(tx.page, RADIANT_ACT_PAGE_DISCOVERY);
	zassert_ok(radiant_act_p48_decode(tx.packets[0], &p));
	zassert_equal(p.session_id, fx.core.session_id);
	zassert_equal(p.kind, 0);
}

ZTEST(act_core, test_request_control_and_motion)
{
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	n = move_to(40);
	wait_result(n, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(fx.kind.position, 40);
	zassert_equal(fx.kind.handled, 1);
}

ZTEST(act_core, test_repeat_is_answered_not_run)
{
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, 30 };
	uint8_t burst[24];
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, body, 2, 0, burst,
					   &n));
	radiant_act_radiant_receive(&fx.core, fx.now, burst, 24);
	radiant_act_radiant_receive(&fx.core, fx.now, burst, 24);
	step_to(fx.now + 30);
	zassert_ok(radiant_act_ctl_retransmit(&fx.ctl, fx.now, n, burst));
	zassert_equal(burst[7], 3, "age so far 30 ms");
	radiant_act_radiant_receive(&fx.core, fx.now, burst, 24);
	wait_result(n, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(fx.kind.handled, 1, "a repeat is never re-executed");
}

ZTEST(act_core, test_forged_tag_and_old_counter)
{
	uint8_t burst[24];
	uint32_t n;
	int slot;
	struct radiant_act_slot *s;

	start(false);
	slot = slot_paired();
	request_control();
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, RC, sizeof(RC), 0,
					   burst, &n));
	burst[23] ^= 0x01;
	zassert_is_null(radiant_act_radiant_receive(&fx.core, fx.now, burst,
						    24));
	s = radiant_act_slot_of(&fx.core, (uint8_t)slot);
	zassert_not_null(s);
	zassert_equal(s->failed_tags, 1);
	messages(8);
	zassert_false(radiant_act_ctl_result(&fx.ctl, n, NULL, NULL));

	/* a counter at or below the last accepted is refused unseen */
	n = move_to(10);
	wait_result(n, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	fx.ctl.counter = n - 1;      /* the forged one's: never accepted */
	n = move_to(20);
	messages(4);
	zassert_equal(fx.kind.handled, 1);
	zassert_equal(fx.kind.position, 10);
}

ZTEST(act_core, test_supersession)
{
	uint32_t a;
	uint32_t b;

	start(false);
	slot_paired();
	request_control();
	a = move_to(10);
	b = move_to(90);
	wait_result(a, RADIANT_ACT_SUPERSEDED, RADIANT_ACT_R_NONE);
	wait_result(b, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(fx.kind.position, 90);
}

ZTEST(act_core, test_lock_blocks_motion)
{
	static const uint8_t lock[] = { RADIANT_ACT_OP_LOCK };

	start(false);
	slot_paired();
	request_control();
	static const uint8_t unlock[] = { RADIANT_ACT_OP_UNLOCK };

	wait_result(send_body(lock, 1), RADIANT_ACT_COMPLETED,
		    RADIANT_ACT_BASIS_MEASURED);
	zassert_true(fx.core.locked);
	wait_result(move_to(50), RADIANT_ACT_BLOCKED, RADIANT_ACT_R_LOCKED);
	zassert_equal(fx.kind.handled, 0);
	/* the rider may lock but not unlock over the air (12.12) */
	wait_result(send_body(unlock, 1), RADIANT_ACT_REJECTED,
		    RADIANT_ACT_R_NOT_PERMITTED);
	zassert_true(fx.core.locked);
}

ZTEST(act_core, test_stale_session_is_resent)
{
	struct radiant_act_tx tx;
	uint8_t stale[8];
	uint8_t p48[8];
	bool have_stale = false;
	bool have_48 = false;
	uint16_t keep;
	uint32_t old;
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	old = fx.core.session_id;
	radiant_act_power_loss(&fx.core, fx.now, 0);
	zassert_not_equal(fx.core.session_id, old);
	n = send_body(RC, sizeof(RC));
	/* rejected: stale session in the clear, and page 48. The core sends
	 * page 48 first; a controller that hears the refusal before the new
	 * id (a lost page 48) resends under it. Heard here in that order. */
	keep = fx.ctl.devnum;
	fx.ctl.devnum = 0;          /* the controller hears nothing yet */
	for (int i = 0; i < 40 && !(have_stale && have_48); i++) {
		message(&tx);
		if (tx.page == RADIANT_ACT_PAGE_STATUS && tx.npackets == 1 &&
		    tx.packets[0][4] == RADIANT_ACT_R_STALE_SESSION) {
			memcpy(stale, tx.packets[0], 8);
			have_stale = true;
		}
		if (tx.page == RADIANT_ACT_PAGE_DISCOVERY) {
			memcpy(p48, tx.packets[0], 8);
			have_48 = true;
		}
	}
	fx.ctl.devnum = keep;
	zassert_true(have_stale && have_48);
	radiant_act_ctl_hear(&fx.ctl, fx.now, stale, 8, NULL);
	radiant_act_ctl_hear(&fx.ctl, fx.now, p48, 8, NULL);
	zassert_equal(fx.sends, 1, "resent under the new id");
	zassert_equal(fx.ctl.session_id, fx.core.session_id);
	zassert_false(radiant_act_ctl_result(&fx.ctl, n, NULL, NULL));
	wait_result(fx.ctl.counter - 1, RADIANT_ACT_COMPLETED,
		    RADIANT_ACT_BASIS_MEASURED);
}

ZTEST(act_core, test_forged_stale_refusal_is_not_resent)
{
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, 70 };
	uint8_t burst[24];
	uint8_t page[8];
	struct radiant_act_p33 st = {
		.state = RADIANT_ACT_REJECTED,
		.reason = RADIANT_ACT_R_STALE_SESSION,
		.progress = 0xFF, .remaining = 0xFF,
		.reason_class = 15,
	};
	struct radiant_act_p48 p48 = { .kind = 0 };
	uint32_t n;

	start(false);
	st.slot = (uint8_t)slot_paired();
	request_control();
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, body, 2, 0, burst,
					   &n));
	/* an untagged refusal naming it, then page 48 with the same id: the
	 * id has not changed, so nothing is resent */
	st.procedure = (uint16_t)n;
	radiant_act_p33_encode(&st, page);
	radiant_act_ctl_hear(&fx.ctl, fx.now, page, 8, NULL);
	p48.session_id = fx.core.session_id;
	radiant_act_p48_encode(&p48, page);
	radiant_act_ctl_hear(&fx.ctl, fx.now, page, 8, NULL);
	zassert_equal(fx.sends, 0);
	/* still outstanding: a retransmission goes */
	zassert_ok(radiant_act_ctl_retransmit(&fx.ctl, fx.now + 10, n, burst));
}

ZTEST(act_core, test_new_session_fails_outstanding)
{
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, 70 };
	uint8_t burst[24];
	uint8_t st;
	uint8_t rs;
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	/* sent but lost on the air */
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, body, 2, 0, burst,
					   &n));
	radiant_act_power_loss(&fx.core, fx.now, 0);
	messages(3);
	zassert_true(radiant_act_ctl_result(&fx.ctl, n, &st, &rs));
	zassert_equal(st, RADIANT_ACT_FAILED);
	zassert_equal(rs, RADIANT_ACT_R_RESTART);
}

ZTEST(act_core, test_sleep_keeps_session)
{
	uint32_t sid;

	start(false);
	sid = fx.core.session_id;
	radiant_act_sleep(&fx.core, fx.now);
	radiant_act_wake(&fx.core, fx.now + 1000, true);
	zassert_equal(fx.core.session_id, sid);
	radiant_act_sleep(&fx.core, fx.now);
	radiant_act_wake(&fx.core, fx.now + 2000, false);
	zassert_not_equal(fx.core.session_id, sid);
}

ZTEST(act_core, test_retained_block)
{
	struct radiant_act_retained block;
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, 5 };
	uint8_t burst[24];
	uint32_t n;
	uint32_t sid;
	int slot;

	start(false);
	slot = slot_paired();
	request_control();
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, body, 2, 0, burst,
					   &n));
	radiant_act_radiant_receive(&fx.core, fx.now, burst, 24);
	sid = fx.core.session_id;
	radiant_act_retain(&fx.core, &block);
	zassert_true(radiant_act_retained_ok(&block));

	/* the RAM is lost: a restart draws a new id, the block restores */
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg, &test_kind_ops,
					 &fx.kind, &IO, fx.now));
	zassert_equal(radiant_act_pair_radiant(&fx.core, fx.now, K_SLOT,
					       RADIANT_ACT_ROUTE_APP,
					       RADIANT_ACT_ROLE_RIDER, false),
		      slot);
	zassert_not_equal(fx.core.session_id, sid);
	zassert_true(radiant_act_resume(&fx.core, &block));
	zassert_equal(fx.core.session_id, sid);
	/* the control session resumes with the id (D1) */
	zassert_true(radiant_act_slot_of(&fx.core, (uint8_t)slot)->session_active);
	/* the old counter stays used: the same burst verifies (no bad tag
	 * counted, so the key and the session id are right) and is dropped
	 * as a replay, not run */
	{
		int handled = fx.kind.handled;
		uint32_t tags = radiant_act_slot_of(&fx.core,
						    (uint8_t)slot)->failed_tags;

		zassert_is_null(radiant_act_radiant_receive(&fx.core, fx.now,
							    burst, 24));
		zassert_equal(radiant_act_slot_of(&fx.core,
						  (uint8_t)slot)->failed_tags,
			      tags, "a replay, not a bad tag");
		zassert_equal(fx.kind.handled, handled);
	}
	/* and the next counter runs at once, with no Request Control */
	wait_result(move_to(66), RADIANT_ACT_COMPLETED,
		    RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(fx.kind.position, 66);

	/* a corrupted block is refused */
	block.last[0] ^= 1;
	zassert_false(radiant_act_retained_ok(&block));
	zassert_false(radiant_act_resume(&fx.core, &block));
}

ZTEST(act_core, test_controller_counter_blocks)
{
	uint8_t burst[24];
	uint32_t n;

	start(false);
	slot_paired();
	zassert_equal(fx.npersist, 0, "nothing reserved before use");
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, RC, sizeof(RC), 0,
					   burst, &n));
	zassert_equal(n, 1);
	zassert_equal(fx.npersist, 1);
	zassert_equal(fx.persisted[0], 65);
	for (int i = 0; i < 64; i++) {
		zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, RC,
						   sizeof(RC), 0, burst, &n));
	}
	zassert_equal(n, 65);
	zassert_equal(fx.npersist, 2);
	zassert_equal(fx.persisted[1], 129);

	/* a restart begins at the stored end */
	radiant_act_ctl_init(&fx.ctl, K_SLOT, 0, fx.core.device_type,
			     fx.cfg.devnum, 129, &CTL_IO);
	zassert_ok(radiant_act_ctl_set_session(&fx.ctl, fx.core.session_id));
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, RC, sizeof(RC), 0,
					   burst, &n));
	zassert_equal(n, 129);
	zassert_equal(fx.persisted[2], 193);

	/* a failed write refuses the command: no counter is used unstored */
	fx.ctl.counter = fx.ctl.reserved_end;
	fx.fail_persist = true;
	zassert_equal(radiant_act_ctl_command(&fx.ctl, fx.now, RC, sizeof(RC),
					      0, burst, &n), -EIO);
}

ZTEST(act_core, test_page70_parameter_answer)
{
	struct radiant_act_p70 req = {
		.command_type = RADIANT_ACT_REQ_DATA_PAGE,
		.serial = 0xFFFF,
		.descriptor_1 = 1,
		.descriptor_2 = 0xFF,
		.page = RADIANT_ACT_PAGE_VALUE,
		.times = 1,
	};
	uint8_t page[8];
	struct radiant_act_tx tx;
	bool seen = false;

	start(false);
	messages(2);
	zassert_ok(radiant_act_p70_encode(&req, page));
	radiant_act_radiant_receive(&fx.core, fx.now, page, 8);
	for (int i = 0; i < 8 && !seen; i++) {
		message(&tx);
		seen = tx.page == RADIANT_ACT_PAGE_VALUE &&
		       tx.packets[0][1] == 1;
	}
	zassert_true(seen, "page 51 parameter 1 answered");
}

ZTEST(act_core, test_rate_cap_without_lockout)
{
	uint8_t burst[24];
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, RC, sizeof(RC), 0,
					   burst, &n));
	burst[23] ^= 0x80;
	for (int i = 0; i < 250; i++) {
		radiant_act_radiant_receive(&fx.core, fx.now, burst, 24);
	}
	zassert_true(fx.core.rate.capped > 0, "frames past 200/s unverified");
	/* no lockout: a second later a good command runs */
	step_to(fx.now + 1100);
	wait_result(move_to(60), RADIANT_ACT_COMPLETED,
		    RADIANT_ACT_BASIS_MEASURED);
}

ZTEST(act_core, test_page1_byte7_without_xauth)
{
	uint8_t page[8];

	start(false);
	radiant_act_page1(&fx.core, page);
	zassert_equal(page[0], 1);
	zassert_equal(page[7], 0xFF, "no X_AUTH: byte 7 is 0xFF");
}

#if defined(CONFIG_RADIANT_SEC_X25519)

static struct radiant_act_root stored_root;
static int stored_roots;

static void keep_root(void *user, const struct radiant_act_root *root)
{
	(void)user;
	stored_root = *root;
	stored_roots++;
}

static void pair_window(bool x_auth)
{
	static const uint8_t scalar[32] = {
		0x77, 0x07, 0x6d, 0x0a, 0x73, 0x18, 0xa5, 0x7d,
		0x3c, 0x16, 0xc1, 0x72, 0x51, 0xb2, 0x66, 0x45,
		0xdf, 0x4c, 0x2f, 0x87, 0xeb, 0xc0, 0x99, 0x2a,
		0xb1, 0x77, 0xfb, 0xa5, 0x1d, 0xb9, 0x2c, 0x2a,
	};
	static const struct radiant_act_pairer_io pio = { .persist_root =
								  keep_root };
	static struct radiant_act_pairer p;
	bool sent = false;

	start(x_auth);
	stored_roots = 0;
	zassert_ok(radiant_act_open_window(&fx.core, fx.now,
					   RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(radiant_act_pairer_init(&p, fx.now,
					   RADIANT_ACT_WINDOW_REMOTE, 0, scalar,
					   NULL, &pio));
	zassert_true(radiant_act_pairer_candidate(&p, fx.now, fx.cfg.devnum));
	for (int i = 0; i < 600; i++) {
		struct radiant_act_tx tx;
		uint8_t reply[8];

		message(&tx);
		radiant_act_pairer_hear(&p, fx.now, fx.cfg.devnum,
					tx.packets[0]);
		if (radiant_act_pairer_next_reply(&p, reply)) {
			radiant_act_radiant_receive(&fx.core, fx.now, reply,
						    8);
			radiant_act_pairer_acked(&p, fx.now, true);
		}
		radiant_act_pairer_tick(&p, fx.now);
		if (p.state == RADIANT_ACT_PAIRER_CONFIRMING && !sent) {
			uint32_t n;

			radiant_act_ctl_init(&fx.ctl, p.k_slot, p.slot,
					     fx.core.device_type,
					     fx.cfg.devnum, 0, &CTL_IO);
			zassert_ok(radiant_act_ctl_set_session(
				&fx.ctl, fx.core.session_id));
			radiant_act_pairer_request_sent(&p, fx.now,
							fx.core.session_id,
							fx.ctl.counter);
			n = send_body(RC, sizeof(RC));
			wait_result(n, RADIANT_ACT_COMPLETED,
				    RADIANT_ACT_BASIS_MEASURED);
			radiant_act_pairer_answered(&p, true);
			sent = true;
		}
		if (p.state == RADIANT_ACT_PAIRER_FAILED ||
		    p.state == RADIANT_ACT_PAIRER_TABLE_FULL) {
			break;
		}
		if (p.state == RADIANT_ACT_PAIRER_JOINED &&
		    (!p.x_auth || p.root.have)) {
			break;
		}
	}
	zassert_equal(p.state, RADIANT_ACT_PAIRER_JOINED, "state %d",
		      p.state);
	zassert_equal(p.x_auth, x_auth);
	if (x_auth) {
		zassert_true(p.root.have, "the root set unwrapped");
		zassert_mem_equal(p.root.k_bcast, fx.core.s28.k_bcast, 16);
		zassert_equal(p.root.generation, fx.core.s28.generation);
		zassert_equal(stored_roots, 1);
	}
	/* the slot is confirmed and commands run */
	wait_result(move_to(25), RADIANT_ACT_COMPLETED,
		    RADIANT_ACT_BASIS_MEASURED);
}

ZTEST(act_core, test_pairing_window)
{
	pair_window(false);
}

ZTEST(act_core, test_pairing_window_with_root)
{
	pair_window(true);
}

static const uint8_t SCALAR[32] = { 9, 8, 7, 6, 5, 4, 3, 2, 1 };

ZTEST(act_core, test_pairer_table_full_and_timeouts)
{
	struct radiant_act_pairer p;
	struct radiant_act_p60_beacon b = {
		.kind = 0, .window = RADIANT_ACT_WINDOW_REMOTE, .room = 0,
		.remaining_s = 50,
	};
	uint8_t page[8];

	/* a beacon with no room: table full */
	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE, 0,
					   SCALAR, NULL, NULL));
	zassert_true(radiant_act_pairer_candidate(&p, 0, 0x1234));
	radiant_act_p60_beacon_encode(&b, page);
	zassert_equal(radiant_act_pairer_hear(&p, 10, 0x1234, page),
		      RADIANT_ACT_PAIRER_TABLE_FULL);

	/* a candidate that never beacons is excluded, then the search
	 * gives up after 30 s */
	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE, 0,
					   SCALAR, NULL, NULL));
	zassert_true(radiant_act_pairer_candidate(&p, 0, 0x1234));
	zassert_equal(radiant_act_pairer_tick(&p, 2500),
		      RADIANT_ACT_PAIRER_SEARCHING);
	zassert_false(radiant_act_pairer_candidate(&p, 2600, 0x1234));
	zassert_true(radiant_act_pairer_candidate(&p, 2600, 0x1235));
	zassert_equal(radiant_act_pairer_tick(&p, 30000),
		      RADIANT_ACT_PAIRER_FAILED);

	/* keys that never complete: failed after 20 s */
	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE, 0,
					   SCALAR, NULL, NULL));
	zassert_true(radiant_act_pairer_candidate(&p, 0, 0x1234));
	b.room = 2;
	radiant_act_p60_beacon_encode(&b, page);
	zassert_equal(radiant_act_pairer_hear(&p, 10, 0x1234, page),
		      RADIANT_ACT_PAIRER_KEYS);
	zassert_equal(radiant_act_pairer_tick(&p, 20009),
		      RADIANT_ACT_PAIRER_KEYS);
	zassert_equal(radiant_act_pairer_tick(&p, 20010),
		      RADIANT_ACT_PAIRER_FAILED);

	/* a beacon of another window is not ours: left at once */
	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_APP, 0,
					   SCALAR, NULL, NULL));
	zassert_true(radiant_act_pairer_candidate(&p, 0, 0x1234));
	zassert_equal(radiant_act_pairer_hear(&p, 10, 0x1234, page),
		      RADIANT_ACT_PAIRER_SEARCHING);
	zassert_false(radiant_act_pairer_candidate(&p, 20, 0x1234));
	/* nor is one of another kind */
	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_KIND_GEAR_CHANGER,
					   SCALAR, NULL, NULL));
	zassert_true(radiant_act_pairer_candidate(&p, 0, 0x1234));
	b.kind = RADIANT_ACT_KIND_FAN;
	radiant_act_p60_beacon_encode(&b, page);
	zassert_equal(radiant_act_pairer_hear(&p, 10, 0x1234, page),
		      RADIANT_ACT_PAIRER_SEARCHING);
	zassert_false(radiant_act_pairer_candidate(&p, 20, 0x1234));
}

static void key_page(uint8_t index, uint8_t page[8])
{
	static const uint8_t set[36] = { 9 };
	struct radiant_act_pair_decoded d;

	zassert_ok(radiant_act_key_frame_encode(RADIANT_ACT_PAGE_PAIRING, index,
						set, page));
	radiant_act_pair_decode(page, &d);
	zassert_equal(d.frame, RADIANT_ACT_PF_KEY);
}

/* Frame 0 is one page 60 frame in four, and is lost like any other: a
 * candidate that sends key frames has a window, and is kept while they come
 * (28.1.2; on the air a gap of 4.1 s, 2026-12-22). Not for ever: 10 s
 * without a frame 0 and it is left. */
ZTEST(act_core, test_pairer_key_frames_keep_the_candidate)
{
	struct radiant_act_pairer p;
	struct radiant_act_p60_beacon b = {
		.window = RADIANT_ACT_WINDOW_REMOTE, .room = 2,
		.remaining_s = 50,
	};
	uint8_t page[8];
	int64_t t;

	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE, 0,
					   SCALAR, NULL, NULL));
	zassert_true(radiant_act_pairer_candidate(&p, 0, 0x1234));
	for (t = 1100; t < 8000; t += 1100) {
		key_page((uint8_t)(1 + t / 1100 % 6), page);
		zassert_equal(radiant_act_pairer_hear(&p, t, 0x1234, page),
			      RADIANT_ACT_PAIRER_MATCHING, "at %d", (int)t);
		zassert_equal(radiant_act_pairer_tick(&p, t + 1099),
			      RADIANT_ACT_PAIRER_MATCHING);
	}
	radiant_act_p60_beacon_encode(&b, page);
	zassert_equal(radiant_act_pairer_hear(&p, 8800, 0x1234, page),
		      RADIANT_ACT_PAIRER_KEYS);

	/* key frames only */
	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE, 0,
					   SCALAR, NULL, NULL));
	zassert_true(radiant_act_pairer_candidate(&p, 0, 0x1234));
	for (t = 500; t < 10000; t += 500) {
		key_page(1, page);
		radiant_act_pairer_hear(&p, t, 0x1234, page);
		zassert_equal(radiant_act_pairer_tick(&p, t),
			      RADIANT_ACT_PAIRER_MATCHING);
	}
	radiant_act_pairer_hear(&p, 9999, 0x1234, page);
	zassert_equal(radiant_act_pairer_tick(&p, 10000),
		      RADIANT_ACT_PAIRER_SEARCHING);
	zassert_false(radiant_act_pairer_candidate(&p, 10000, 0x1234));

	/* the result of a window that is over does not keep it */
	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE, 0,
					   SCALAR, NULL, NULL));
	zassert_true(radiant_act_pairer_candidate(&p, 0, 0x1234));
	radiant_act_p60_result_encode(0, 1, 0x11223344u, page);
	zassert_equal(radiant_act_pairer_hear(&p, 2000, 0x1234, page),
		      RADIANT_ACT_PAIRER_MATCHING);
	zassert_equal(radiant_act_pairer_tick(&p, 2500),
		      RADIANT_ACT_PAIRER_SEARCHING);
}

/* Key frames heard before the window's frame 0 count, and the exchange still waits
 * for that frame. Not those of a window before this one, which had another key: frame 0
 * says how old its window is. Nor those of another master. */
ZTEST(act_core, test_pairer_key_frames_before_frame_0_count)
{
	static const struct {
		uint8_t remaining_s;
		uint8_t frames;
		uint8_t window;
		enum radiant_act_pair_state want;
	} T[] = {
		{ 50, 6, RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_PAIRER_SENDING },
		{ 50, 5, RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_PAIRER_KEYS },
		{ 57, 6, RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_PAIRER_SENDING },
		{ 58, 6, RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_PAIRER_KEYS },
		{ 60, 6, RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_PAIRER_KEYS },
		{ 0xFF, 6, RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_PAIRER_KEYS },
		{ 50, 6, RADIANT_ACT_WINDOW_APP, RADIANT_ACT_PAIRER_SEARCHING },
	};
	uint8_t pub[32];
	uint8_t set[36];
	uint8_t page[8];

	zassert_ok(radiant_act_public_key((const uint8_t[32]){ 77 }, pub));
	zassert_ok(radiant_act_key_set(pub, set));
	for (size_t t = 0; t < ARRAY_SIZE(T); t++) {
		struct radiant_act_pairer p;
		struct radiant_act_p60_beacon b = {
			.window = T[t].window, .room = 2, .remaining_s = T[t].remaining_s,
		};
		int64_t now = 100000;

		zassert_ok(radiant_act_pairer_init(&p, now, RADIANT_ACT_WINDOW_REMOTE, 0,
						   SCALAR, NULL, NULL));
		zassert_true(radiant_act_pairer_candidate(&p, now, 0x1234));
		for (uint8_t i = 1; i <= T[t].frames; i++) {
			now += 500;
			zassert_ok(radiant_act_key_frame_encode(RADIANT_ACT_PAGE_PAIRING, i,
								set, page));
			zassert_equal(radiant_act_pairer_hear(&p, now, 0x1234, page),
				      RADIANT_ACT_PAIRER_MATCHING);
		}
		now += T[t].frames == 6u ? 500 : 1000;
		radiant_act_p60_beacon_encode(&b, page);
		zassert_equal(radiant_act_pairer_hear(&p, now, 0x1234, page), T[t].want,
			      "case %u", (unsigned int)t);
		if (T[t].want == RADIANT_ACT_PAIRER_SEARCHING) {
			b.window = RADIANT_ACT_WINDOW_REMOTE;
			radiant_act_p60_beacon_encode(&b, page);
			zassert_true(radiant_act_pairer_candidate(&p, now, 0x4321));
			zassert_equal(radiant_act_pairer_hear(&p, now, 0x4321, page),
				      RADIANT_ACT_PAIRER_KEYS);
		}
	}
}

/* The slot's confirmation: the component keeps it 10 s, and the pairer
 * waits nearly as long for the answer to its Request Control (28.1.6). */
ZTEST(act_core, test_pairer_answer_wait)
{
	struct radiant_act_pairer p;

	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE, 0,
					   SCALAR, NULL, NULL));
	p.state = RADIANT_ACT_PAIRER_CONFIRMING;
	p.since_ms = 1000;
	zassert_equal(radiant_act_pairer_tick(&p, 10499),
		      RADIANT_ACT_PAIRER_CONFIRMING);
	zassert_equal(radiant_act_pairer_tick(&p, 10500),
		      RADIANT_ACT_PAIRER_FAILED);
}

ZTEST(act_core, test_pairer_keeps_highest_generation)
{
	static const uint8_t k_slot[16] = { 1, 2, 3 };
	static const uint8_t root_a[16] = { 0xAA };
	static const uint8_t root_b[16] = { 0xBB };
	struct radiant_act_root restored = { .have = true, .generation = 5,
					     .w = 4 };
	struct radiant_act_root_bind bind = { .session_id = 77, .counter = 9,
					      .slot = 2 };
	struct radiant_act_pairer p;
	uint8_t set[30];
	uint8_t page[8];

	memcpy(restored.k_bcast, root_a, 16);
	zassert_ok(radiant_act_pairer_init(&p, 0, RADIANT_ACT_WINDOW_REMOTE, 0,
					   SCALAR, &restored, NULL));
	/* joined by hand: the window's outcome */
	p.state = RADIANT_ACT_PAIRER_JOINED;
	p.have_devnum = true;
	p.devnum = 0x1234;
	p.slot = 2;
	p.x_auth = true;
	memcpy(p.k_slot, k_slot, 16);
	radiant_act_pairer_request_sent(&p, 100, 77, 9);

	/* G 4 is below the G 5 held: refused */
	zassert_ok(radiant_act_root_wrap(k_slot, 4, 0x1234, root_b, 4, &bind,
					 set));
	for (uint8_t i = 0; i < 5; i++) {
		zassert_ok(radiant_act_root_frame_encode(i, set, page));
		radiant_act_pairer_hear(&p, 200, 0x1234, page);
	}
	zassert_mem_equal(p.root.k_bcast, root_a, 16);
	zassert_equal(p.root.generation, 5);

	/* G 6 answering another Request Control: refused */
	bind.counter = 10;
	zassert_ok(radiant_act_root_wrap(k_slot, 6, 0x1234, root_b, 4, &bind,
					 set));
	for (uint8_t i = 0; i < 5; i++) {
		zassert_ok(radiant_act_root_frame_encode(i, set, page));
		radiant_act_pairer_hear(&p, 300, 0x1234, page);
	}
	zassert_equal(p.root.generation, 5);

	/* G 6 answering ours: taken */
	bind.counter = 9;
	zassert_ok(radiant_act_root_wrap(k_slot, 6, 0x1234, root_b, 8, &bind,
					 set));
	for (uint8_t i = 0; i < 5; i++) {
		zassert_ok(radiant_act_root_frame_encode(i, set, page));
		radiant_act_pairer_hear(&p, 400, 0x1234, page);
	}
	zassert_equal(p.root.generation, 6);
	zassert_equal(p.root.w, 8);
	zassert_mem_equal(p.root.k_bcast, root_b, 16);

	/* no further ask while the root is held; a generation mismatch on
	 * page 49 subpage 3 asks again, once per 256 periods */
	zassert_false(radiant_act_pairer_needs_root(&p, 100000, 250));
	{
		struct radiant_act_p49 sub = { .subpage = 3 };

		sub.anchor.generation = 7;
		zassert_ok(radiant_act_p49_encode(&sub, page));
		radiant_act_pairer_hear(&p, 500, 0x1234, page);
	}
	zassert_true(radiant_act_pairer_needs_root(&p, 600, 250));
	zassert_false(radiant_act_pairer_needs_root(&p, 700, 250));
	zassert_true(radiant_act_pairer_needs_root(&p, 600 + 256 * 250, 250));
}

#endif

/* ── A failed tagged burst (14.3, owner ruling 66, 2026-12-21) ──────────── */

/* The next message, lost on the air: the controller never hears it. */
static void message_lost(struct radiant_act_tx *out)
{
	radiant_act_radiant_message(&fx.core, fx.now, out);
	step_to(fx.now + PERIOD_MS);
}

static bool tagged_status(const struct radiant_act_tx *tx, uint32_t counter)
{
	return tx->npackets == 2u && tx->page == RADIANT_ACT_PAGE_STATUS &&
	       tx->counter == counter;
}

/* Messages lost until the tagged page 33 of `counter` in a terminal state
 * (or a non-terminal one, `terminal` false). */
static void lose_until(uint32_t counter, bool terminal, struct radiant_act_tx *out)
{
	for (int i = 0; i < 40; i++) {
		message_lost(out);
		if (tagged_status(out, counter) &&
		    radiant_act_state_terminal(out->packets[0][1] & 0x0Fu) == terminal) {
			return;
		}
	}
	zassert_unreachable("no tagged page 33 of %u", counter);
}

/* Heard messages until a tagged one: true and it in `out`. */
static bool next_tagged(int n, struct radiant_act_tx *out)
{
	for (int i = 0; i < n; i++) {
		message(out);
		if (out->npackets == 2u) {
			return true;
		}
	}
	return false;
}

/* The bench loss (2026-12-21): the *completed* burst failed and the
 * component never sent it again. A terminal answer now goes again once,
 * from its result; the procedure does not run again, and a failed resend
 * does not go a third time. */
ZTEST(act_core, test_failed_terminal_answer_goes_again_once)
{
	struct radiant_act_tx lost;
	struct radiant_act_tx tx;
	uint8_t state = 0;
	uint8_t reason = 0;
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	n = move_to(40);
	lose_until(n, true, &lost);
	zassert_false(radiant_act_ctl_result(&fx.ctl, n, &state, &reason) &&
		      radiant_act_state_terminal(state));
	zassert_true(radiant_act_tagged_failed(&fx.core, &lost));
	zassert_equal(fx.core.tagged_resent, 1u);
	zassert_true(next_tagged(8, &tx), "the answer goes again");
	zassert_true(tagged_status(&tx, n));
	zassert_mem_equal(tx.packets[0], lost.packets[0], 7, "the same answer");
	zassert_true(radiant_act_ctl_result(&fx.ctl, n, &state, &reason));
	zassert_equal(state, RADIANT_ACT_COMPLETED, "state %u", state);
	zassert_equal(reason, RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(fx.kind.handled, 1, "answered, never run again");
	/* the resend failed too: no third time */
	zassert_false(radiant_act_tagged_failed(&fx.core, &tx));
	zassert_false(next_tagged(16, &tx), "no answer after the one resend");
	zassert_equal(fx.core.tagged_resent, 1u);
}

/* The answer that never went on the air, the radio having no slot for it: it goes in
 * a later message, however often that happens and whatever its state, and has its one
 * resend still. Not when a newer command came. */
ZTEST(act_core, test_unsent_answer_goes_again)
{
	struct radiant_act_tx lost;
	struct radiant_act_tx tx;
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	n = move_to(40);
	lose_until(n, false, &lost);
	zassert_true(radiant_act_tagged_unsent(&fx.core, &lost));
	message_lost(&tx);
	zassert_mem_equal(tx.packets[0], lost.packets[0], 7, "a state that is not the last one");

	lose_until(n, true, &lost);
	for (int i = 0; i < 5; i++) {
		zassert_true(radiant_act_tagged_unsent(&fx.core, &lost));
		zassert_equal(fx.core.tagged_q.n, 1u);
		message_lost(&tx);
		zassert_mem_equal(tx.packets[0], lost.packets[0], 7, "the same answer");
	}
	zassert_equal(fx.core.tagged_resent, 0u, "not the one resend");
	zassert_true(radiant_act_tagged_failed(&fx.core, &tx), "that one is still there");
	zassert_true(next_tagged(8, &tx));
	zassert_equal(fx.kind.handled, 1, "never run again");

	tx.npackets = 1u;
	zassert_false(radiant_act_tagged_unsent(&fx.core, &tx), "not tagged");
	zassert_false(radiant_act_tagged_unsent(&fx.core, NULL));
	(void)move_to(50);
	zassert_false(radiant_act_tagged_unsent(&fx.core, &lost), "a newer command");
}

/* The answer that was taken for the next slot and not tried goes back, though a newer
 * command came since: the queue held it rightly. No answer that waits is lost for it when
 * the queue is full. The one the radio was refused has no room then. */
ZTEST(act_core, test_untried_answer_goes_back)
{
	struct radiant_act_queue *q = &fx.core.tagged_q;
	struct radiant_act_tx first;
	struct radiant_act_tx tx;
	uint32_t dropped;
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	n = move_to(40);
	(void)move_to(50);
	message_lost(&first);
	zassert_equal(first.npackets, 2u);
	zassert_equal(first.counter, n);
	zassert_false(radiant_act_tagged_unsent(&fx.core, &first), "superseded");
	zassert_true(radiant_act_tagged_back(&fx.core, &first));
	message_lost(&tx);
	zassert_mem_equal(tx.packets[0], first.packets[0], 7, "the same one, first again");

	zassert_true(q->n > 0u);
	for (; q->n < RADIANT_ACT_TAGGED_Q; q->n++) {
		fx.core.tagged[(q->head + q->n) % RADIANT_ACT_TAGGED_Q] =
			fx.core.tagged[q->head];
	}
	dropped = fx.core.dropped;
	message_lost(&tx);
	zassert_equal(tx.npackets, 2u);
	zassert_true(radiant_act_tagged_back(&fx.core, &tx), "there is room for it");
	zassert_equal(q->n, RADIANT_ACT_TAGGED_Q);
	zassert_equal(fx.core.dropped, dropped);
	tx.counter = fx.core.slots[tx.tagged_to].last_counter;
	zassert_false(radiant_act_tagged_unsent(&fx.core, &tx), "full");
	zassert_equal(fx.core.dropped, dropped + 1u);
	tx.npackets = 1u;
	zassert_false(radiant_act_tagged_back(&fx.core, &tx), "not tagged");
}

/* On the standby grid too, ahead of the answers that wait. The second copy of an
 * answer that failed on the air keeps to the slot its controller listens to. */
ZTEST(act_core, test_unsent_answer_on_the_grid)
{
	struct radiant_act_tx lost;
	struct radiant_act_tx tx;
	struct radiant_act_slot *s;
	uint32_t n;

	start(false);
	s = &fx.core.slots[slot_paired()];
	request_control();
	n = move_to(40);
	lose_until(n, true, &lost);
	fx.core.slot_index = 1u;
	zassert_true(radiant_act_tagged_unsent(&fx.core, &lost));
	zassert_false(s->late, "it need not wait");
	zassert_equal(fx.core.tagged_q.n, 1u);
	zassert_true(next_tagged(1, &tx));
	zassert_mem_equal(tx.packets[0], lost.packets[0], 7);

	zassert_true(radiant_act_tagged_failed(&fx.core, &tx));
	zassert_true(s->late);
	s->late = false;                /* taken for its slot, and refused */
	zassert_true(radiant_act_tagged_unsent(&fx.core, &tx));
	zassert_true(s->late);
	s->late = false;                /* or not tried */
	zassert_true(radiant_act_tagged_back(&fx.core, &tx));
	zassert_true(s->late);
	zassert_equal(fx.core.tagged_q.n, 0u);
	zassert_equal(fx.core.tagged_resent, 1u);
}

/* A non-terminal answer is not sent again (the terminal one follows), nor
 * an untagged page, nor a tagged page other than page 33. */
ZTEST(act_core, test_failed_nonterminal_answer_not_resent)
{
	struct radiant_act_tx tx;
	struct radiant_act_tx other;
	uint32_t n;

	start(false);
	slot_paired();
	request_control();
	n = move_to(40);
	lose_until(n, false, &tx);
	zassert_equal(tx.packets[0][1] & 0x0Fu, RADIANT_ACT_EXECUTING);
	zassert_false(radiant_act_tagged_failed(&fx.core, &tx));
	other = tx;
	other.npackets = 1u;
	other.tagged_to = 0xFFu;
	zassert_false(radiant_act_tagged_failed(&fx.core, &other));
	zassert_false(radiant_act_tagged_failed(&fx.core, NULL));
	wait_result(n, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
	zassert_equal(fx.core.tagged_resent, 0u);
}

/* A newer command from the slot supersedes the lost answer: it is not sent
 * again (the controller has moved on; its own ask still can). */
ZTEST(act_core, test_failed_answer_superseded_not_resent)
{
	struct radiant_act_tx lost;
	uint32_t a;
	uint32_t b;

	start(false);
	slot_paired();
	request_control();
	a = move_to(40);
	lose_until(a, true, &lost);
	b = move_to(60);
	zassert_false(radiant_act_tagged_failed(&fx.core, &lost));
	zassert_equal(fx.core.tagged_resent, 0u);
	wait_result(b, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
}

/* The controller asked again before the failure was known (a repeat under
 * the same counter, 14.1 check 6): its answer is queued already, so the
 * resend would only repeat it. One answer goes. */
ZTEST(act_core, test_failed_answer_already_asked_not_resent)
{
	uint8_t body[2] = { RADIANT_ACT_OP_MOVE_TO, 40 };
	struct radiant_act_tx lost;
	struct radiant_act_tx tx;
	uint8_t burst[24];
	uint32_t n;
	int tagged = 0;

	start(false);
	slot_paired();
	request_control();
	zassert_ok(radiant_act_ctl_command(&fx.ctl, fx.now, body, 2, 0, burst, &n));
	radiant_act_radiant_receive(&fx.core, fx.now, burst, 24);
	lose_until(n, true, &lost);
	radiant_act_radiant_receive(&fx.core, fx.now, burst, 24);   /* a repeat */
	zassert_false(radiant_act_tagged_failed(&fx.core, &lost));
	for (int i = 0; i < 16; i++) {
		message(&tx);
		tagged += tx.npackets == 2u ? 1 : 0;
	}
	zassert_equal(tagged, 1, "tagged %d", tagged);
	zassert_equal(fx.kind.handled, 1);
	wait_result(n, RADIANT_ACT_COMPLETED, RADIANT_ACT_BASIS_MEASURED);
}

/* Arbitrary frames and arbitrary commands (act_rx_sweep.h), with and without
 * the broadcast's authentication. */
ZTEST(act_core, test_arbitrary_input)
{
	start(false);
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
	start(true);
	act_rx_sweep(&fx.core, &fx.now, 6000u, NULL);
}

/* What a controller and a pairer hear, from any sender: no page without a good
 * tag gives a command a result, and no page 60 joins a pairing. */
ZTEST(act_core, test_controller_hears_anything)
{
	static const uint8_t pages_heard[] = {
		RADIANT_ACT_PAGE_STATUS, RADIANT_ACT_PAGE_STATUS, RADIANT_ACT_PAGE_DISCOVERY,
		RADIANT_ACT_PAGE_PAIRING, 49u,
	};
	/* page 60, byte 1: the beacon, a result, a key frame, a root frame */
	static const uint8_t frames[] = { 0x06u, 0x06u, 0x00u, 0x16u, 0x04u };
	static uint8_t data[16];
	static struct radiant_act_pairer p;
	uint8_t scalar[32];
	uint32_t seed = 0xC71u;
	uint32_t n = 0u;

	start(false);
	slot_paired();
	memset(scalar, 0x42, sizeof(scalar));
	for (unsigned int i = 0u; i < 20000u; i++) {
		size_t len = (sweep_rnd(&seed) & 1u) != 0u ? 16u : 8u;
		uint8_t *d = &data[sizeof(data) - len];
		uint8_t out[24];
		uint8_t reply[8];
		uint8_t state = 0u;
		uint8_t reason = 0u;
		enum radiant_act_pair_state st;

		sweep_at(i);
		if (i % 64u == 0u) {
			(void)radiant_act_ctl_command(&fx.ctl, fx.now, RC, sizeof(RC), 0, out, &n);
		}
		if (i % 128u == 0u) {
			zassert_ok(radiant_act_pairer_init(&p, fx.now, RADIANT_ACT_WINDOW_REMOTE,
							   0, scalar, NULL, NULL));
			(void)radiant_act_pairer_candidate(&p, fx.now, 0x1234u);
		}
		sweep_bytes(&seed, data, sizeof(data));
		sweep_body(&seed, pages_heard, ARRAY_SIZE(pages_heard), d);
		if (d[0] == RADIANT_ACT_PAGE_STATUS && (i & 3u) != 0u) {
			radiant_act_put_le(&d[2], n, 2u); /* our procedure */
			d[1] = (uint8_t)((d[1] & 0x0Fu) | (fx.ctl.slot << 4));
		}
		if (d[0] == RADIANT_ACT_PAGE_PAIRING && (i & 3u) != 0u) {
			d[1] = frames[sweep_rnd(&seed) % ARRAY_SIZE(frames)];
		}
		zassert_equal(radiant_act_ctl_hear(&fx.ctl, fx.now, d, len, NULL), 0);
		/* a forged page 48 may end it, with *restart* and nothing else */
		zassert_true(!radiant_act_ctl_result(&fx.ctl, n, &state, &reason) ||
				     (state == RADIANT_ACT_FAILED &&
				      reason == RADIANT_ACT_R_RESTART),
			     "a forged result %u/%u", state, reason);
		(void)sweep_took("restart", 0u, state == RADIANT_ACT_FAILED);
		(void)sweep_took("asked again", 0u,
				 radiant_act_ctl_ask(&fx.ctl, fx.now, &n) == 0);
		(void)radiant_act_ctl_ask_burst(&fx.ctl, fx.now, n, out);
		if (i % 256u == 255u) {
			zassert_ok(radiant_act_ctl_set_session(&fx.ctl, fx.core.session_id));
		}

		st = p.state;
		(void)radiant_act_pairer_hear(&p, fx.now, 0x1234u, d);
		(void)sweep_took("beacon wanted", 0u, st == RADIANT_ACT_PAIRER_MATCHING &&
						      p.state == RADIANT_ACT_PAIRER_KEYS);
		(void)sweep_took("table full", 0u, st == RADIANT_ACT_PAIRER_MATCHING &&
						   p.state == RADIANT_ACT_PAIRER_TABLE_FULL);
		(void)radiant_act_pairer_next_reply(&p, reply);
		zassert_not_equal(radiant_act_pairer_tick(&p, fx.now), RADIANT_ACT_PAIRER_JOINED);
		zassert_false(p.root.have, "a root from nobody");
		fx.now += 7;
	}
	sweep_reached(3u);
}

/* The decoders alone, each at every length it may be handed. Three pages in
 * four carry the header of one of them, and three bodies in four an opcode. */
ZTEST(act_core, test_decoders_take_anything)
{
	static const uint8_t pages[] = {
		RADIANT_ACT_PAGE_STATUS, RADIANT_ACT_PAGE_EVENT, RADIANT_ACT_PAGE_INPUT,
		RADIANT_ACT_PAGE_DISCOVERY, RADIANT_ACT_PAGE_DISCOVERY_2,
		RADIANT_ACT_PAGE_DESCRIPTOR, RADIANT_ACT_PAGE_REQUEST,
	};
	static uint8_t buf[RADIANT_ACT_BURST_BYTES];
	static uint8_t pg[8];
	struct radiant_act_burst_asm a;
	uint32_t seed = 0xDECu;
	unsigned int whole = 0u;

	radiant_act_burst_asm_reset(&a);
	for (unsigned int i = 0u; i < 60000u; i++) {
		size_t len = sweep_rnd(&seed) % (sizeof(buf) + 1u);
		uint8_t *b = &buf[sizeof(buf) - len];
		struct radiant_act_cmd_head h;
		struct radiant_act_fields f;
		struct radiant_act_p33 p33;
		struct radiant_act_p34 p34;
		struct radiant_act_p35 p35;
		struct radiant_act_p48 p48;
		struct radiant_act_p49 p49;
		struct radiant_act_p50_form p50;
		struct radiant_act_p70 p70;
		struct radiant_act_record rec;
		struct radiant_act_pair_decoded pd;
		uint32_t r;
		uint8_t seq;
		size_t got;
		bool ok;

		sweep_at(i);
		sweep_bytes(&seed, buf, sizeof(buf));
		if (len != 0u && (i & 1u) != 0u) {
			b[0] = RADIANT_ACT_PAGE_COMMAND;
		}
		(void)sweep_took("command head", 0u, radiant_act_cmd_decode(b, len, &h) == 0);
		len = len > 20u ? 20u : len;
		b = &buf[sizeof(buf) - len];
		if (len != 0u && (sweep_rnd(&seed) & 3u) != 0u) {
			b[0] = (uint8_t)(sweep_rnd(&seed) % (RADIANT_ACT_OP_HOLD + 1u));
		}
		ok = radiant_act_body_decode(b, len, (i & 1u) != 0u, NULL, NULL, NULL, &f) == 0;
		for (uint8_t op = 0u; op <= RADIANT_ACT_OP_HOLD; op++) {
			if (op < RADIANT_ACT_OP_KIND_FIRST || op > RADIANT_ACT_OP_KIND_LAST) {
				(void)sweep_took("whole body", op, ok && f.opcode == op &&
								   !f.no_layout && !f.incomplete);
			}
		}
		if (ok) {
			zassert_true(f.count <= RADIANT_ACT_FIELDS_MAX && f.value_len <= 5u,
				     "opcode 0x%02x count %u value %u", f.opcode, f.count,
				     f.value_len);
		}
		sweep_body(&seed, pages, ARRAY_SIZE(pages), pg);
		pg[1] &= (i & 2u) != 0u ? 3u : 0xFFu;
		if ((i & 4u) != 0u) {
			pg[7] = (i & 8u) != 0u ? RADIANT_ACT_REQ_DATA_PAGE
					       : RADIANT_ACT_REQ_RECORDS;
		}
		(void)sweep_took("page", 33u, radiant_act_p33_decode(pg, &p33) == 0);
		(void)sweep_took("page", 34u, radiant_act_p34_decode(pg, &p34) == 0);
		(void)sweep_took("page", 35u, radiant_act_p35_decode(pg, &p35) == 0);
		(void)sweep_took("page", 48u, radiant_act_p48_decode(pg, &p48) == 0);
		ok = radiant_act_p49_decode(pg, &p49) == 0;
		for (uint8_t sub = 0u; sub < 4u; sub++) {
			(void)sweep_took("page 49 subpage", sub, ok && p49.subpage == sub);
		}
		(void)sweep_took("page", 50u, radiant_act_p50_form_decode(pg, &p50) == 0);
		ok = radiant_act_p70_decode(pg, &p70) == 0;
		(void)sweep_took("page 70 type", RADIANT_ACT_REQ_DATA_PAGE,
				 ok && p70.command_type == RADIANT_ACT_REQ_DATA_PAGE);
		(void)sweep_took("page 70 type", RADIANT_ACT_REQ_RECORDS,
				 ok && p70.command_type == RADIANT_ACT_REQ_RECORDS);
		(void)radiant_act_record_decode(pg, &rec);
		pg[0] = (uint8_t)(RADIANT_ACT_PAGE_PAIRING + (i & 1u));
		if ((i & 6u) != 0u) { /* a count some frame has, a low index */
			r = sweep_rnd(&seed);
			pg[1] = (uint8_t)(((r % 8u) << 4) | ((r & 0x100u) != 0u ? 6u
							     : (r & 0x200u) != 0u ? 4u
							     : (r & 0x400u) != 0u ? 5u : 0u));
		}
		radiant_act_pair_decode(pg, &pd);
		zassert_true(pd.frame <= RADIANT_ACT_PF_ROOT);
		for (uint8_t fr = RADIANT_ACT_PF_BEACON; fr <= RADIANT_ACT_PF_ROOT; fr++) {
			(void)sweep_took("pairing frame", fr, pd.frame == fr);
		}
		/* mostly in order, else any sequence and any end */
		r = sweep_rnd(&seed);
		seq = (r & 0x30u) != 0u ? (uint8_t)(i % 3u) : (uint8_t)(r & 3u);
		got = radiant_act_burst_asm_feed(
			&a, seq, (r & 0xC0u) != 0u ? seq == 2u : (r & 0x100u) != 0u, pg);
		zassert_true(got <= RADIANT_ACT_BURST_BYTES && a.n <= RADIANT_ACT_BURST_BYTES);
		whole += got == RADIANT_ACT_BURST_BYTES;
	}
	sweep_reached(10u);
	zassert_true(whole > 100u, "%u whole bursts", whole);
}

ZTEST_SUITE(act_core, NULL, NULL, NULL, NULL, NULL);
