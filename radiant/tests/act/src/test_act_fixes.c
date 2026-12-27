/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_core: the Phase 3 review fixes, each with the case that shows
 * it. The X_AUTH key epoch kept and advanced before use across a restart,
 * and its fail-closed state; Remove Controller and the root rotation; the
 * stale-session answer's whole clear window; the age checked before the
 * opcode's own checks; Set Parameter at the length its type fixes; page 70
 * work bounded by the queue; a power loss ending the window; key hygiene;
 * the pairing-scalar hook; page 53's slot rows; the mains declaration; the
 * rate cap's saturation; the input map and teach; the procedure pool's
 * size.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_profile_actuator.h>

#include "test_kind.h"

#define PERIOD_MS 250

static const uint8_t K_A[16] = { 0xA0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const uint8_t K_B[16] = { 0xB0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

static struct {
	struct radiant_act_core core;
	struct test_kind kind;
	struct radiant_act_config cfg;
	struct radiant_act_ctl ctl;
	int64_t now;
	uint32_t rng;
	int xauth_writes;
	int other_writes;
	int slot_writes;
	int map_writes;
	uint8_t slots_blank; /* the slots last stored as unused, a bit each */
	bool slot_pending;  /* the slot as the last of them would store it */
	bool slot_desc;
	bool fail_xauth;
	int scalars;
	int scalar_rc;
	uint32_t counter;   /* the last command run() sent */
} f;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	f.rng ^= f.rng << 13;
	f.rng ^= f.rng >> 17;
	f.rng ^= f.rng << 5;
	return bits >= 32 ? f.rng : (f.rng & ((1u << bits) - 1u));
}

static int nvm(void *user, uint8_t record, uint8_t index)
{
	(void)user;
	if (record == RADIANT_ACT_NVM_SLOT) {
		f.slot_writes++;
		f.slots_blank &= (uint8_t)~(1u << index);
		f.slots_blank |= f.core.slots[index].used ? 0u : (uint8_t)(1u << index);
		f.slot_pending = f.core.slots[index].pending;
		f.slot_desc = f.core.slots[index].has_desc_rev;
	}
	if (record == RADIANT_ACT_NVM_XAUTH) {
		f.xauth_writes++;
		return f.fail_xauth ? -EIO : 0;
	}
	f.map_writes += record == RADIANT_ACT_NVM_INPUT_MAP ? 1 : 0;
	f.other_writes++;
	return 0;
}

static int scalar(void *user, uint8_t out[32])
{
	(void)user;
	f.scalars++;
	if (f.scalar_rc != 0) {
		return f.scalar_rc;
	}
	memset(out, 0x42, 32);
	return 0;
}

static const struct radiant_act_io IO = { .random = rnd, .nvm_write = nvm };
static const struct radiant_act_io IO_SCALAR = {
	.random = rnd, .nvm_write = nvm, .pair_scalar = scalar,
};

static void start_io(bool x_auth, const struct radiant_act_io *io)
{
	memset(&f, 0, sizeof(f));
	f.rng = 0x9E3779B9u;
	f.now = 1000;
	test_kind_config(&f.cfg);
	f.cfg.x_auth = x_auth;
	zassert_ok(radiant_act_core_init(&f.core, &f.cfg, &test_kind_ops, &f.kind, io,
					 f.now));
}

static void start(bool x_auth)
{
	start_io(x_auth, &IO);
}

static void step_to(int64_t t)
{
	while (f.now < t) {
		f.now += (t - f.now) < 5 ? (t - f.now) : 5;
		radiant_act_advance(&f.core, f.now);
	}
}

static void message(struct radiant_act_tx *out)
{
	struct radiant_act_tx tx;
	uint8_t buf[16];

	radiant_act_radiant_message(&f.core, f.now, &tx);
	memcpy(buf, tx.packets[0], 8);
	if (tx.npackets == 2) {
		memcpy(&buf[8], tx.packets[1], 8);
	}
	if (f.ctl.devnum != 0) {
		(void)radiant_act_ctl_hear(&f.ctl, f.now, buf, 8u * tx.npackets, NULL);
	}
	if (out != NULL) {
		*out = tx;
	}
	step_to(f.now + PERIOD_MS);
}

static void messages(int n)
{
	for (int i = 0; i < n; i++) {
		message(NULL);
	}
}

/* A controller on a new slot of `role`, its control session open. */
static int controller(const uint8_t k[16], uint8_t role)
{
	int slot = radiant_act_pair_radiant(&f.core, f.now, k, RADIANT_ACT_ROUTE_APP,
					    role, false);
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 90, 0 };
	uint8_t burst[24];
	uint32_t n;

	zassert_true(slot >= 0, "pair %d", slot);
	radiant_act_ctl_init(&f.ctl, k, (uint8_t)slot, f.core.device_type, f.cfg.devnum, 0,
			     NULL);
	zassert_ok(radiant_act_ctl_set_session(&f.ctl, f.core.session_id));
	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, rc, sizeof(rc), 0, burst, &n));
	zassert_not_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24));
	zassert_true(radiant_act_slot_of(&f.core, (uint8_t)slot)->session_active);
	return slot;
}

/* A command's procedure as the core ran it (no air in between). */
static struct radiant_act_proc *run(const uint8_t *body, size_t len, uint8_t code)
{
	uint8_t burst[24];
	uint32_t n;

	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, body, len, code, burst, &n));
	f.counter = n;
	return radiant_act_radiant_receive(&f.core, f.now, burst, 24);
}

/* A lookup for the decoder: parameter 2 is one byte, the rest unknown. */
static bool one_byte_p2(void *user, uint8_t pid, uint8_t *type, uint8_t *value_len,
			bool *is_list)
{
	(void)user;
	if (pid != 2u) {
		return false;
	}
	*type = 0u;
	*value_len = 1u;
	*is_list = false;
	return true;
}

/* ── R-D 1 / D2: the key epoch kept, advanced before first use ─────────── */

ZTEST(act_fixes, test_xauth_epoch_survives_restart)
{
	struct radiant_act_config cfg;
	uint8_t root[16];
	uint32_t gen;

	start(true);
	zassert_equal(f.core.s28.epoch, 0);
	zassert_true(f.xauth_writes >= 1, "root and E written before first use");
	zassert_true(f.core.s28.flash_ok);

	radiant_act_power_loss(&f.core, f.now, 0);
	zassert_equal(f.core.s28.epoch, 1, "a new session advances E");
	zassert_equal(f.xauth_writes, 2, "and writes it");

	/* a cold restart from the stored record: E advances past the stored
	 * value, never back to 0 under the same root */
	memcpy(root, f.core.s28.k_bcast, 16);
	gen = f.core.s28.generation;
	test_kind_config(&cfg);
	cfg.x_auth = true;
	cfg.has_root = true;
	memcpy(cfg.k_bcast, root, 16);
	cfg.generation = gen;
	cfg.has_epoch = true;
	cfg.epoch = 1;
	zassert_ok(radiant_act_core_init(&f.core, &cfg, &test_kind_ops, &f.kind, &IO, f.now));
	zassert_equal(f.core.s28.epoch, 2);
	zassert_mem_equal(f.core.s28.k_bcast, root, 16, "the root is kept");
	zassert_equal(f.core.s28.generation, gen);

	/* an epoch with no root is not one: a fresh root starts at 0 */
	cfg.has_root = false;
	zassert_ok(radiant_act_core_init(&f.core, &cfg, &test_kind_ops, &f.kind, &IO, f.now));
	zassert_equal(f.core.s28.epoch, 0);
}

/* R-D 2: a failed write fails closed (byte 7 0xFF, no subpage 3) until a
 * write succeeds. */
ZTEST(act_fixes, test_xauth_fails_closed_until_written)
{
	uint8_t page[8];

	start(true);
	radiant_act_page1(&f.core, page);
	zassert_not_equal(page[7], 0xFF, "keyed: byte 7 is a tag byte (0 first)");

	f.fail_xauth = true;
	radiant_act_power_loss(&f.core, f.now, 0);
	zassert_false(f.core.s28.flash_ok);
	step_to(f.now + 10);
	radiant_act_page1(&f.core, page);
	zassert_equal(page[7], 0xFF, "fail closed");
	radiant_act_page49(&f.core, 3, page);
	{
		struct radiant_act_p49 p;

		zassert_ok(radiant_act_p49_decode(page, &p));
		zassert_equal(p.anchor.message_index, 0, "no anchor while closed");
	}

	f.fail_xauth = false;
	radiant_act_power_loss(&f.core, f.now, 0);
	zassert_true(f.core.s28.flash_ok, "the next good write reopens");
	radiant_act_page1(&f.core, page);
	zassert_not_equal(page[7], 0xFF);
}

/* R-D 2: Remove Controller, by a service slot and by a slot on itself,
 * rotates the root (G + 1, a new K_bcast); a removal that cannot be
 * written ends failed, reason 7, and the slot stays. */
ZTEST(act_fixes, test_remove_controller_rotates_root)
{
	uint8_t rm[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0 };
	struct radiant_act_proc *p;
	uint8_t root[16];
	uint32_t gen;
	int b;

	start(true);
	b = radiant_act_pair_radiant(&f.core, f.now, K_B, RADIANT_ACT_ROUTE_APP,
				     RADIANT_ACT_ROLE_RIDER, false);
	zassert_true(b >= 0);
	(void)controller(K_A, RADIANT_ACT_ROLE_SERVICE);
	memcpy(root, f.core.s28.k_bcast, 16);
	gen = f.core.s28.generation;

	/* the write fails: nothing changes */
	f.fail_xauth = true;
	radiant_act_set_flash_ok(&f.core, false);
	rm[1] = (uint8_t)b;
	p = run(rm, sizeof(rm), 0);
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_FAILED);
	zassert_equal(p->reason, RADIANT_ACT_R_FAULT);
	zassert_not_null(radiant_act_slot_of(&f.core, (uint8_t)b), "the slot stays");
	zassert_equal(f.core.s28.generation, gen);

	/* written: removed, rotated, the freed entry holds no key */
	f.fail_xauth = false;
	radiant_act_set_flash_ok(&f.core, true);
	p = run(rm, sizeof(rm), 0);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_is_null(radiant_act_slot_of(&f.core, (uint8_t)b));
	zassert_equal(f.core.s28.generation, gen + 1u);
	zassert_equal(f.core.s28.epoch, 0);
	zassert_true(memcmp(f.core.s28.k_bcast, root, 16) != 0, "a new root");
	zassert_equal(f.core.s28.rotations, 1);
	{
		static const uint8_t zero[16];

		zassert_mem_equal(f.core.slots[b].k_slot, zero, 16, "K_slot wiped (C6)");
		zassert_false(f.core.slots[b].has_key);
	}

	/* a slot that is not there: out of range */
	p = run(rm, sizeof(rm), 0);
	zassert_equal(p->state, RADIANT_ACT_REJECTED);
	zassert_equal(p->reason, RADIANT_ACT_R_OUT_OF_RANGE);

	/* any role removes its own slot (28.1.6): a rider on itself */
	start(true);
	b = controller(K_B, RADIANT_ACT_ROLE_RIDER);
	gen = f.core.s28.generation;
	rm[1] = (uint8_t)b;
	p = run(rm, sizeof(rm), 0);
	zassert_equal(p->state, RADIANT_ACT_COMPLETED);
	zassert_equal(f.core.s28.generation, gen + 1u);
	/* its answer still goes out, tagged under the removed slot's key: the
	 * controller (holding that key) verifies it */
	zassert_true(f.core.removed_key_valid);
	{
		uint8_t st = 0, rs = 0;

		messages(12);
		zassert_true(radiant_act_ctl_result(&f.ctl, f.counter, &st, &rs),
			     "the removal's answer verified under the removed key");
		zassert_equal(st, RADIANT_ACT_COMPLETED);
	}
}

/* B3: a stale-session answer takes one whole clear window. Without X_AUTH:
 * the next 4 messages, page 48 and the answer only, even with a public
 * answer and a tagged answer waiting. */
ZTEST(act_fixes, test_stale_window_clear)
{
	static const uint8_t mv[] = { RADIANT_ACT_OP_MOVE_TO, 10 };
	struct radiant_act_p70 req = {
		.command_type = RADIANT_ACT_REQ_DATA_PAGE, .serial = 0xFFFF,
		.descriptor_1 = 0xFF, .descriptor_2 = 0xFF,
		.page = RADIANT_ACT_PAGE_MANUFACTURER, .times = 2,
	};
	uint8_t frame[8];
	uint8_t burst[24];
	uint32_t n;
	struct radiant_act_tx tx;

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	messages(6);
	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, mv, sizeof(mv), 0, burst, &n));
	burst[2] ^= 0x01; /* a wrong session byte: check 3 */
	zassert_ok(radiant_act_p70_encode(&req, frame));
	(void)radiant_act_radiant_receive(&f.core, f.now, frame, 8);
	zassert_is_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24));
	zassert_true(f.core.public_q.n > 0);

	for (int i = 0; i < (int)RADIANT_ACT_STALE_MESSAGES; i++) {
		message(&tx);
		zassert_equal(tx.npackets, 1);
		zassert_equal(tx.page, i % 2 == 0 ? RADIANT_ACT_PAGE_DISCOVERY
						 : RADIANT_ACT_PAGE_STATUS,
			      "message %d: page %u", i, tx.page);
		if (tx.page == RADIANT_ACT_PAGE_STATUS) {
			zassert_equal(tx.packets[0][4], RADIANT_ACT_R_STALE_SESSION);
		}
	}
	message(&tx);
	zassert_equal(tx.page, RADIANT_ACT_PAGE_MANUFACTURER, "the window is over");

	/* at most one window in 16 messages: a second wrong byte now is not
	 * answered */
	zassert_is_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24));
	zassert_false(f.core.stale);
}

/* B3 with X_AUTH: the window starts at a W boundary of the message index and
 * holds W messages. */
ZTEST(act_fixes, test_stale_window_keyed_aligned)
{
	static const uint8_t mv[] = { RADIANT_ACT_OP_MOVE_TO, 10 };
	uint8_t burst[24];
	uint8_t page[8];
	uint32_t n;
	struct radiant_act_tx tx;
	struct radiant_act_p49 sub;
	int run_len = 0;
	int first = -1;

	start(true);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	messages(5); /* off a boundary: index 5 */
	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, mv, sizeof(mv), 0, burst, &n));
	burst[2] ^= 0x01;
	(void)radiant_act_radiant_receive(&f.core, f.now, burst, 24);
	zassert_true(f.core.stale);
	for (int i = 0; i < 16; i++) {
		radiant_act_page49(&f.core, 3, page);
		zassert_ok(radiant_act_p49_decode(page, &sub));
		message(&tx);
		if (tx.page == RADIANT_ACT_PAGE_STATUS &&
		    tx.packets[0][4] == RADIANT_ACT_R_STALE_SESSION) {
			run_len++;
		}
		if ((tx.page == RADIANT_ACT_PAGE_DISCOVERY ||
		     (tx.page == RADIANT_ACT_PAGE_STATUS &&
		      tx.packets[0][4] == RADIANT_ACT_R_STALE_SESSION)) &&
		    f.core.stale_on && first < 0) {
			first = (int)sub.anchor.message_index;
		}
	}
	zassert_true(first >= 0, "the window was sent");
	zassert_equal(first % f.core.s28.w, 0, "starts at a window boundary (%d)", first);
	zassert_equal(run_len, f.core.s28.w / 2, "W messages: page 48 and the answer, alternating");
	zassert_false(f.core.stale);
}

/* B4: the age (14.1 check 7) before the role and the parameters. */
ZTEST(act_fixes, test_age_before_opcode_checks)
{
	/* a rider may not Set Parameter, and parameter 0x63 does not exist:
	 * both would refuse it, but it expired first */
	static const uint8_t sp[] = { RADIANT_ACT_OP_SET_PARAMETER, 0x63, 1 };
	uint8_t burst[24];
	uint32_t n;
	struct radiant_act_proc *p;

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	/* max age code 1 = 10 ms; sent, lost, retransmitted 50 ms later */
	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, sp, sizeof(sp), 1, burst, &n));
	step_to(f.now + 50);
	zassert_ok(radiant_act_ctl_retransmit(&f.ctl, f.now, n, burst));
	p = radiant_act_radiant_receive(&f.core, f.now, burst, 24);
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_EXPIRED, "state %u reason %u", p->state,
		      p->reason);

	/* fresh, the same command meets the role check */
	p = run(sp, sizeof(sp), 0);
	zassert_equal(p->state, RADIANT_ACT_REJECTED);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_PERMITTED);
}

/* A pending slot and its controller, session known, nothing sent yet. */
static void pending_controller(void)
{
	int slot;

	start(false);
	slot = radiant_act_pair_radiant(&f.core, f.now, K_A, RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_RIDER, true);
	zassert_true(slot >= 0, "pair %d", slot);
	radiant_act_ctl_init(&f.ctl, K_A, (uint8_t)slot, f.core.device_type,
			     f.cfg.devnum, 0, NULL);
	zassert_ok(radiant_act_ctl_set_session(&f.ctl, f.core.session_id));
}

/* 28.1.6: the confirmation is stored (a slot stored as pending is refused
 * everything after a reboot), and so is the description when it is whole;
 * a second Request Control and an input store nothing. */
ZTEST(act_fixes, test_confirmed_slot_is_stored)
{
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 90, 0 };
	static const uint8_t rc_rev[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 5, 90, 0 };
	static const uint8_t head[] = { RADIANT_ACT_OP_DESCRIBE, 0, 5, 1u << 2,
					255, 0, 0, 0 };
	static const uint8_t ctls[] = { RADIANT_ACT_OP_DESCRIBE, 1, 0,
					RADIANT_ACT_FN_INCREASE, 0xFF, 0xFF, 0xFF, 0xFF };
	static const uint8_t ident[] = { RADIANT_ACT_OP_DESCRIBE, 7, 1, 2, 3, 4,
					 0xFF, 0xFF };
	uint8_t frame[8];
	uint32_t n;
	int w;

	pending_controller();
	w = f.slot_writes;
	zassert_equal(run(rc_rev, sizeof(rc_rev), 0)->reason,
		      RADIANT_ACT_R_NOT_CONFIGURED);
	zassert_equal(f.slot_writes, w + 1, "confirmed whatever its result");
	zassert_false(f.slot_pending);

	(void)run(head, sizeof(head), 0);
	(void)run(ctls, sizeof(ctls), 0);
	zassert_equal(f.slot_writes, w + 1, "a part of it is not stored");
	(void)run(ident, sizeof(ident), 0);
	zassert_equal(f.slot_writes, w + 2);
	zassert_true(f.slot_desc);

	zassert_equal(run(rc_rev, sizeof(rc_rev), 0)->state, RADIANT_ACT_COMPLETED);
	zassert_equal(run(rc, sizeof(rc), 0)->state, RADIANT_ACT_COMPLETED);
	zassert_ok(radiant_act_ctl_ri(&f.ctl, f.now, 0, RADIANT_ACT_ACTION_PRESSED, 1,
				      0, frame, &n));
	(void)radiant_act_radiant_receive(&f.core, f.now, frame, 8);
	zassert_equal(f.slot_writes, w + 2, "no write per command or press");
}

/* The same when that Request Control came too late to run. */
ZTEST(act_fixes, test_slot_confirmed_by_an_expired_request_is_stored)
{
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 90, 0 };
	uint8_t burst[24];
	uint32_t n;
	struct radiant_act_proc *p;
	int w;

	pending_controller();
	w = f.slot_writes;
	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, rc, sizeof(rc), 1, burst, &n));
	step_to(f.now + 50);
	zassert_ok(radiant_act_ctl_retransmit(&f.ctl, f.now, n, burst));
	p = radiant_act_radiant_receive(&f.core, f.now, burst, 24);
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_EXPIRED);
	zassert_equal(f.slot_writes, w + 1);
	zassert_false(f.slot_pending);
}

/* R-D 3: Set Parameter's value is the length its type fixes. */
ZTEST(act_fixes, test_set_parameter_length)
{
	const struct radiant_act_param_def *pd;
	struct radiant_act_fields fl;
	struct radiant_act_proc *p;
	uint8_t pid = 0;

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_SERVICE);
	/* a writable one-byte parameter */
	for (uint8_t i = 1; i <= 10 && pid == 0; i++) {
		pd = radiant_act_param_def(&f.core, i);
		if (pd != NULL && (pd->flags & RADIANT_ACT_PD_WRITABLE) &&
		    !(pd->flags & RADIANT_ACT_PD_LIST) && pd->value_length == 1) {
			pid = i;
		}
	}
	zassert_true(pid != 0, "a one-byte writable parameter");
	pd = radiant_act_param_def(&f.core, pid);
	{
		/* two bytes where its type fixes one: the second is not 0xFF */
		uint8_t sp[] = { RADIANT_ACT_OP_SET_PARAMETER, pid,
				 (uint8_t)pd->def, 0x00 };

		p = run(sp, sizeof(sp), 0);
		zassert_equal(p->state, RADIANT_ACT_REJECTED);
		zassert_equal(p->reason, RADIANT_ACT_R_INVALID_PARAMETER);
	}
	{
		uint8_t sp[] = { RADIANT_ACT_OP_SET_PARAMETER, pid, (uint8_t)pd->def };

		p = run(sp, sizeof(sp), 0);
		zassert_not_equal(p->reason, RADIANT_ACT_R_INVALID_PARAMETER,
				  "its own length (the 0xFF padding) is taken");
	}
	/* the decoder, a one-byte parameter: on BLE any byte past its value is
	 * malformed, padding or not; on RadiANT 0xFF padding is not */
	{
		uint8_t body[] = { RADIANT_ACT_OP_SET_PARAMETER, 2, 1, 0xFF };
		uint8_t exact[] = { RADIANT_ACT_OP_SET_PARAMETER, 2, 1 };
		uint8_t other[] = { RADIANT_ACT_OP_SET_PARAMETER, 2, 1, 0x00 };

		zassert_ok(radiant_act_body_decode(body, sizeof(body), false, NULL,
						   one_byte_p2, NULL, &fl));
		zassert_true(fl.incomplete, "BLE: one byte too many");
		zassert_ok(radiant_act_body_decode(exact, sizeof(exact), false, NULL,
						   one_byte_p2, NULL, &fl));
		zassert_false(fl.incomplete, "BLE: its own length");
		zassert_ok(radiant_act_body_decode(body, sizeof(body), true, NULL,
						   one_byte_p2, NULL, &fl));
		zassert_false(fl.incomplete, "RadiANT: 0xFF padding");
		zassert_ok(radiant_act_body_decode(other, sizeof(other), true, NULL,
						   one_byte_p2, NULL, &fl));
		zassert_true(fl.incomplete, "RadiANT: a byte that is not padding");
	}
}

/* C1: an unauthenticated page 70 buys no more work than the public queue
 * holds: 127 repeats of a 240-entry list are cut where it fills. */
ZTEST(act_fixes, test_page70_bounded)
{
	struct radiant_act_p70 req = {
		.command_type = RADIANT_ACT_REQ_DATA_PAGE, .serial = 0xFFFF,
		.descriptor_1 = RADIANT_ACT_P_RESOLVED, .descriptor_2 = 0xFF,
		.page = RADIANT_ACT_PAGE_VALUE, .times = 127,
	};
	uint8_t frame[8];
	uint32_t dropped;
	int i;

	start(false);
	zassert_ok(radiant_act_p70_encode(&req, frame));
	dropped = f.core.dropped;
	for (i = 0; i < 64 && f.core.dropped == dropped; i++) {
		(void)radiant_act_radiant_receive(&f.core, f.now, frame, 8);
		zassert_true(f.core.public_q.n <= RADIANT_ACT_PUBLIC_Q);
	}
	zassert_true(i < 64, "the queue filled");
	zassert_equal(f.core.public_q.n, RADIANT_ACT_PUBLIC_Q, "filled, not past");
	zassert_equal(f.core.dropped, dropped + 1u, "the cut is counted once");
	/* another while full builds nothing, and is counted */
	(void)radiant_act_radiant_receive(&f.core, f.now, frame, 8);
	zassert_equal(f.core.public_q.n, RADIANT_ACT_PUBLIC_Q);
	zassert_equal(f.core.dropped, dropped + 2u);
}

/* C5, C6, B2: a power loss ends an open window unseen and wipes its key;
 * the port's scalar hook supplies the key, and its failure opens no
 * RadiANT window. */
ZTEST(act_fixes, test_window_scalar_and_power_loss)
{
	static const uint8_t zero[32];

	start_io(false, &IO_SCALAR);
	zassert_ok(radiant_act_open_window(&f.core, f.now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_equal(f.scalars, 1, "the hook gave the window's key");
	zassert_equal(f.core.s28.win, RADIANT_ACT_WIN_TAKING);
	zassert_equal(f.core.s28.scalar[0], 0x42);
	{
		uint8_t pub[32];
		uint8_t set[36];

		zassert_ok(radiant_act_public_key(f.core.s28.scalar, pub));
		zassert_ok(radiant_act_key_set(pub, set));
		zassert_mem_equal(set, f.core.s28.pub_set, 36);
	}

	radiant_act_power_loss(&f.core, f.now, 0);
	zassert_equal(f.core.window, RADIANT_ACT_WINDOW_CLOSED);
	zassert_equal(f.core.s28.win, RADIANT_ACT_WIN_NONE);
	zassert_mem_equal(f.core.s28.scalar, zero, 32, "the private key is wiped");

	/* the counter could not be written: no RadiANT side */
	f.scalar_rc = -EIO;
	zassert_ok(radiant_act_open_window(&f.core, f.now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_equal(f.core.s28.win, RADIANT_ACT_WIN_NONE);
	zassert_mem_equal(f.core.s28.scalar, zero, 32);
}

/* B1: page 53's slot rows carry 0xFF in byte 6 (the total row's only). */
ZTEST(act_fixes, test_page53_slot_rows)
{
	/* Query, page 53 descriptor 1: the private failed-tag rows */
	struct radiant_act_p70 req = {
		.command_type = RADIANT_ACT_REQ_DATA_PAGE, .serial = 0xFFFF,
		.descriptor_1 = 1, .descriptor_2 = 0xFF,
		.page = RADIANT_ACT_PAGE_FAULTS, .times = 1,
	};
	uint8_t page[8];
	uint8_t q[8];
	bool total = false, row = false;
	struct radiant_act_tx tx;

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_SERVICE);
	f.core.rate.capped = 7;
	zassert_ok(radiant_act_p70_encode(&req, page));
	q[0] = RADIANT_ACT_OP_QUERY;
	memcpy(&q[1], &page[1], 7);
	(void)run(q, sizeof(q), 0);
	for (int i = 0; i < 8; i++) {
		message(&tx);
		if (tx.npackets == 2 && tx.page == RADIANT_ACT_PAGE_FAULTS &&
		    (tx.packets[0][1] >> 4) == 1u) {
			if (tx.packets[0][2] == 0xFF) {
				zassert_equal(tx.packets[0][6], 7, "the total row's count");
				total = true;
			} else {
				zassert_equal(tx.packets[0][6], 0xFF, "a slot row's byte 6");
				row = true;
			}
		}
	}
	zassert_true(total && row);
}

/* X1: a component with no battery declares mains (2) in declaration 4. */
ZTEST(act_fixes, test_mains_declaration)
{
	uint8_t page[8];

	start(false);
	zassert_true(radiant_act_declaration(&f.core, 1, page));
	zassert_equal(page[1], 4);
	zassert_equal(page[2], 1, "a battery");
	f.core.has_battery = false;
	zassert_true(radiant_act_declaration(&f.core, 1, page));
	zassert_equal(page[2], 2, "mains, not unknown");
	zassert_equal(page[3] & 1u, 0, "no page 82");
}

/* X4: declaration 1 is the scheme (byte 2) and the position in it (byte 3),
 * the same two bytes as the beacon's position (FC 2.12): scheme 1 wheel,
 * 2 centre rear. */
ZTEST(act_fixes, test_position_declaration_scheme)
{
	uint8_t page[8];
	struct radiant_act_pair_decoded b;

	start(false);
	zassert_true(radiant_act_declaration(&f.core, 0, page));
	zassert_equal(page[1], 1);
	zassert_equal(page[2], 0, "unspecified");
	zassert_equal(page[3], 0, "byte 3 is then 0");

	f.cfg.position = 0x0201u;
	zassert_ok(radiant_act_core_init(&f.core, &f.cfg, &test_kind_ops, &f.kind, &IO,
					 f.now));
	zassert_true(radiant_act_declaration(&f.core, 0, page));
	zassert_equal(page[2], 1, "scheme 1, wheel or axle");
	zassert_equal(page[3], 2, "centre rear");
	radiant_act_pairing_beacon(&f.core, page);
	radiant_act_pair_decode(page, &b);
	zassert_equal(b.frame, RADIANT_ACT_PF_BEACON);
	zassert_equal(b.beacon.position, 0x0201u);
}

/* 28.1.1 (follow-up accepted 2026-12-19): a page 60 frame repeats over the
 * 30 slots of its step, as a page below 32 does, so a search at 8190 counts
 * (one slot in 30) meets frame 0 whichever slot of the step it lands on.
 * Before, only pages below 32 were held and page 60 moved on every slot. */
ZTEST(act_fixes, test_page60_held_over_a_step)
{
	for (uint32_t phase = 0; phase < 30u; phase += 7u) {
		struct radiant_act_pair_decoded b;
		uint8_t last[8] = { 0 };
		bool beacon = false;
		int run = 0;
		int longest = 0;

		start(false);
		zassert_ok(radiant_act_open_window(&f.core, f.now,
						   RADIANT_ACT_WINDOW_REMOTE,
						   RADIANT_ACT_LOCAL));
		for (uint32_t i = 0; i < 30u * 40u; i++) {
			struct radiant_act_tx tx;

			radiant_act_radiant_slot(&f.core, f.now, &tx);
			step_to(f.now + 8); /* about 273 counts */
			if (tx.npackets == 0u ||
			    tx.packets[0][0] != RADIANT_ACT_PAGE_PAIRING) {
				run = 0;
				continue;
			}
			run = run > 0 && memcmp(tx.packets[0], last, 8) == 0
				      ? run + 1 : 1;
			memcpy(last, tx.packets[0], 8);
			longest = run > longest ? run : longest;
			if (i % 30u == phase) {
				radiant_act_pair_decode(tx.packets[0], &b);
				beacon = beacon || b.frame == RADIANT_ACT_PF_BEACON;
			}
		}
		zassert_true(beacon, "phase %u never met frame 0", phase);
		zassert_equal(longest, 30, "phase %u: a run of %d", phase,
			      longest);
	}
}

/* R-D 10: the rate cap's count saturates at 0xFC, and a second later
 * frames are verified again. */
ZTEST(act_fixes, test_rate_cap_saturates)
{
	static const uint8_t mv[] = { RADIANT_ACT_OP_MOVE_TO, 33 };
	uint8_t burst[24];
	uint32_t n;

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, mv, sizeof(mv), 0, burst, &n));
	burst[23] ^= 0x01;
	for (int i = 0; i < 600; i++) {
		(void)radiant_act_radiant_receive(&f.core, f.now, burst, 24);
	}
	zassert_equal(f.core.rate.capped, 0xFC);
	step_to(f.now + 1100);
	burst[23] ^= 0x01;
	zassert_not_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24));
}

/* R-D 4: the input map written by Set Parameter (parameter 9), read back,
 * a bad entry refused, and teach writing an entry from a press. */
ZTEST(act_fixes, test_input_map_and_teach)
{
	struct radiant_act_proc *p;
	int slot;

	start(false);
	slot = controller(K_A, RADIANT_ACT_ROLE_SERVICE);
	radiant_act_confirm_stationary(&f.core, f.now);
	{
		/* entry 0: this slot, control 2, any function: step +1 */
		uint8_t sp[] = { RADIANT_ACT_OP_SET_PARAMETER, RADIANT_ACT_P_INPUT_MAP, 0,
				 (uint8_t)slot, 2, 0xFF, 0x01, 1 };

		p = run(sp, sizeof(sp), 0);
		zassert_equal(p->state, RADIANT_ACT_COMPLETED, "state %u reason %u",
			      p->state, p->reason);
		zassert_true((f.core.map_used & 1u) != 0u);
		zassert_equal(f.core.input_map[0][1], 2);
		zassert_true(f.other_writes > 0, "the map is stored");
	}
	{
		/* a reserved action (15) is invalid */
		uint8_t sp[] = { RADIANT_ACT_OP_SET_PARAMETER, RADIANT_ACT_P_INPUT_MAP, 1,
				 (uint8_t)slot, 2, 0xFF, 0x0F, 1 };

		p = run(sp, sizeof(sp), 0);
		zassert_equal(p->state, RADIANT_ACT_REJECTED);
		zassert_equal(p->reason, RADIANT_ACT_R_INVALID_PARAMETER);
		zassert_true((f.core.map_used & 2u) == 0u);
	}
	{
		/* an index past the list */
		uint8_t sp[] = { RADIANT_ACT_OP_SET_PARAMETER, RADIANT_ACT_P_INPUT_MAP,
				 RADIANT_ACT_MAP_ENTRIES, (uint8_t)slot, 2, 0xFF, 1, 1 };

		p = run(sp, sizeof(sp), 0);
		zassert_equal(p->reason, RADIANT_ACT_R_OUT_OF_RANGE);
	}

	/* teach at the component: open, then a rider's press is captured (a
	 * service slot's Input is motion, refused outside service mode) */
	(void)controller(K_B, RADIANT_ACT_ROLE_RIDER);
	radiant_act_local_teach(&f.core, f.now, 0);
	zassert_true(f.core.teach);
	{
		uint8_t in[] = { RADIANT_ACT_OP_INPUT, 1, 3, 1, 1, 1, 0 };

		p = run(in, sizeof(in), 0);
		zassert_not_null(p);
		zassert_true(f.core.teach_has_heard, "the press is the one taught");
		zassert_equal(f.core.teach_heard_control, 3);
	}
	radiant_act_local_teach(&f.core, f.now, 3); /* abandon */
	zassert_false(f.core.teach);
	/* teach times out by itself too */
	radiant_act_local_teach(&f.core, f.now, 0);
	step_to(f.now + RADIANT_ACT_TEACH_TIMEOUT_MS + 100);
	zassert_false(f.core.teach);
}

/* C8: the pool holds every procedure something refers to (the kept
 * results, a gesture's press and momentary, the motion and the last), with
 * room to spare; a compile-time bound, as the header's default is. */
BUILD_ASSERT(RADIANT_ACT_PROCS > RADIANT_ACT_SLOTS * RADIANT_ACT_RESULTS_KEPT +
				 2u * RADIANT_ACT_GESTURES + 2u);
BUILD_ASSERT(RADIANT_ACT_PROCS < 0xFFu);

/* C6: radiant_act_ctl_destroy leaves no key behind. */
ZTEST(act_fixes, test_ctl_destroy_wipes)
{
	static const uint8_t zero[16];

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	radiant_act_ctl_destroy(&f.ctl);
	zassert_mem_equal(f.ctl.k_slot, zero, 16);
	zassert_false(f.ctl.have_session);
}

/* Phase 4 review M1/S1 (12.12, 9): the lock, a degrading fault and a low
 * battery end the motion in flight, failed with the reason; a notice and
 * a fault that does not degrade leave it. */
ZTEST(act_fixes, test_end_motion_rule)
{
	static const uint8_t mv[] = { RADIANT_ACT_OP_MOVE_TO, 10 };
	struct radiant_act_fault notice = { .severity = 0, .part = 1,
					    .failure = 1, .maker_code = 0xFF };
	struct radiant_act_fault mild = { .severity = 2, .part = 1, .failure = 2,
					  .maker_code = 0xFF };
	struct radiant_act_fault bad = { .severity = 2, .part = 1, .failure = 3,
					 .maker_code = 0xFF };
	struct radiant_act_proc *p;

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	p = run(mv, sizeof(mv), 0);
	zassert_equal(p->state, RADIANT_ACT_EXECUTING);
	radiant_act_lock_now(&f.core, RADIANT_ACT_LOCAL);
	zassert_equal(p->state, RADIANT_ACT_FAILED);
	zassert_equal(p->reason, RADIANT_ACT_R_LOCKED);

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	p = run(mv, sizeof(mv), 0);
	radiant_act_raise_fault(&f.core, &notice, true);
	radiant_act_raise_fault(&f.core, &mild, false);
	zassert_equal(p->state, RADIANT_ACT_EXECUTING, "%u", p->state);
	radiant_act_raise_fault(&f.core, &bad, true);
	zassert_equal(p->state, RADIANT_ACT_FAILED);
	zassert_equal(p->reason, RADIANT_ACT_R_FAULT);

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	radiant_act_set_battery(&f.core, 90);
	p = run(mv, sizeof(mv), 0);
	/* owner ruling 44: a low battery is a warning, the rider's motion
	 * goes on (5 % is low, not critical: critical is low / 2 = 5, owner
	 * ruling 45); a critical one ends it */
	radiant_act_set_battery(&f.core, 5);
	zassert_equal(p->state, RADIANT_ACT_EXECUTING, "%u", p->state);
	radiant_act_set_battery(&f.core, 4);
	zassert_equal(p->state, RADIANT_ACT_FAILED);
	zassert_equal(p->reason, RADIANT_ACT_R_BATTERY);
}

/* Owner ruling 45 (2026-12-19): the manufacturer sets the critical
 * threshold; unset, it is half of low (rounded down, at least 1 when low
 * is), and follows low; an explicit one is clamped below low. */
ZTEST(act_fixes, test_r45_critical_threshold)
{
	static const uint8_t low[] = { 10, 11, 3, 2, 1, 0, 100 };
	static const uint8_t half[] = { 5, 5, 1, 1, 1, 0, 50 };

	start(false);
	zassert_equal(f.cfg.critical_battery, RADIANT_ACT_CRITICAL_DERIVED);
	for (size_t i = 0; i < ARRAY_SIZE(low); i++) {
		f.core.cfg.low_battery = low[i];
		zassert_equal(radiant_act_critical_threshold(&f.core), half[i],
			      "low %u", low[i]);
	}
	/* explicit: kept below low, clamped (1 when low is 1) */
	f.core.cfg.low_battery = 10;
	f.core.cfg.critical_battery = 7;
	zassert_equal(radiant_act_critical_threshold(&f.core), 7);
	f.core.cfg.critical_battery = 10;
	zassert_equal(radiant_act_critical_threshold(&f.core), 9);
	f.core.cfg.critical_battery = 0;
	zassert_equal(radiant_act_critical_threshold(&f.core), 0);
	radiant_act_set_battery(&f.core, 0);
	zassert_true(radiant_act_battery_low(&f.core));
	zassert_false(radiant_act_battery_critical(&f.core), "0: never");
	f.core.cfg.critical_battery = 5;
	f.core.cfg.low_battery = 1;
	zassert_equal(radiant_act_critical_threshold(&f.core), 1);
	f.core.cfg.low_battery = 0;
	zassert_equal(radiant_act_critical_threshold(&f.core), 0);
}

/* Owner ruling 44: LOW takes the rider's move, CRITICAL refuses it (the
 * test kind's MOVE_TO is powered and never to the safe state). */
ZTEST(act_fixes, test_r44_low_accepts_critical_refuses)
{
	static const uint8_t mv[] = { RADIANT_ACT_OP_MOVE_TO, 10 };
	struct radiant_act_proc *p;

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	radiant_act_set_battery(&f.core, 8);
	zassert_true(radiant_act_battery_warns(&f.core));
	p = run(mv, sizeof(mv), 0);
	zassert_equal(p->state, RADIANT_ACT_EXECUTING, "%u", p->state);
	radiant_act_set_battery(&f.core, 2);
	zassert_false(radiant_act_battery_warns(&f.core));
	p = run(mv, sizeof(mv), 0);
	zassert_equal(p->state, RADIANT_ACT_BLOCKED);
	zassert_equal(p->reason, RADIANT_ACT_R_BATTERY);
}

/* Phase 4 review fan 1 (9): *at fallback* is a current state; a rider-rank
 * command clears it, and the timer runs again from there. */
ZTEST(act_fixes, test_at_fallback_rearms)
{
	static const uint8_t mv[] = { RADIANT_ACT_OP_MOVE_TO, 10 };

	memset(&f, 0, sizeof(f));
	f.rng = 0x9E3779B9u;
	f.now = 1000;
	test_kind_config(&f.cfg);
	f.cfg.comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
	f.cfg.comm_loss_t_s = 2;
	zassert_ok(radiant_act_core_init(&f.core, &f.cfg, &test_kind_ops, &f.kind,
					 &IO, f.now));
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	(void)run(mv, sizeof(mv), 0);
	step_to(f.now + 3000);
	zassert_true(f.core.at_fallback);
	(void)run(mv, sizeof(mv), 0);
	zassert_false(f.core.at_fallback);
	step_to(f.now + 3000);
	zassert_true(f.core.at_fallback);
}

/* Owner ruling R16 (2026-12-19, actuator 12.13): a battery whose reading is
 * lost while the component is powered reports *low* on page 82 (byte 7
 * 0xCF), a page 53 notice (no fault bit) says why, and nothing is refused
 * for it; a reading again clears both. */
ZTEST(act_fixes, test_battery_reading_lost)
{
	static const uint8_t mv[] = { RADIANT_ACT_OP_MOVE_TO, 10 };
	struct radiant_act_tx tx;
	struct radiant_act_proc *p;
	bool seen = false;

	start(false);
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	radiant_act_battery_unavailable(&f.core);
	zassert_true(f.core.has_battery);
	zassert_true(f.core.battery_unknown);
	zassert_false(radiant_act_battery_low(&f.core), "nothing refused");
	zassert_equal(f.core.nfaults, 1);
	zassert_equal(f.core.faults[0].severity, 0, "a notice");
	zassert_equal(f.core.faults[0].part, 1, "battery or supply");
	zassert_equal(f.core.faults[0].failure, 3, "no signal");
	zassert_equal(f.core.mode, RADIANT_ACT_MODE_MANUAL, "not degraded");
	/* the second call changes nothing */
	radiant_act_battery_unavailable(&f.core);
	zassert_equal(f.core.nfaults, 1);
	p = run(mv, sizeof(mv), 0);
	zassert_equal(p->state, RADIANT_ACT_EXECUTING, "%u/%u", p->state,
		      p->reason);
	for (int i = 0; i < 400 && !seen; i++) {
		message(&tx);
		if (tx.page == RADIANT_ACT_PAGE_BATTERY) {
			zassert_equal(tx.packets[0][7], 0xCF);
			seen = true;
		}
	}
	zassert_true(seen, "page 82 sent");
	/* a CLEAR_FAULT takes the notice; the next lost reading brings it back
	 * (the reading is still lost) */
	radiant_act_clear_faults(&f.core);
	zassert_equal(f.core.nfaults, 0);
	radiant_act_battery_unavailable(&f.core);
	zassert_equal(f.core.nfaults, 1, "the notice back");
	radiant_act_set_battery(&f.core, 80);
	zassert_false(f.core.battery_unknown);
	zassert_equal(f.core.nfaults, 0);
	zassert_equal(f.core.battery, 80);
}

/* The 15 s hold (guideline 5.5, owner ruling 114): a full table, a pending slot
 * of an open window among it, a controller's map entry and its keys all go,
 * each slot is stored empty, and the root is replaced once. What is the
 * component's own stays. */
static void remove_one(int slot);

static void fill_table(void)
{
	uint8_t k[16];

	for (uint8_t i = 0; i < 8u; i++) {
		memcpy(k, K_A, 16);
		k[1] = (uint8_t)(0x40u + i);
		zassert_equal(radiant_act_pair_radiant(&f.core, f.now, k,
						       RADIANT_ACT_ROUTE_APP,
						       i == 7u ? RADIANT_ACT_ROLE_CONFIG_APP
							       : RADIANT_ACT_ROLE_RIDER,
						       i == 6u), i);
	}
	zassert_equal(radiant_act_used_slots(&f.core), 8);
}

/* The next tagged message, or false in `n`. */
static bool next_tagged(int n, struct radiant_act_tx *tx)
{
	for (int i = 0; i < n; i++) {
		step_to(f.now + PERIOD_MS);
		radiant_act_radiant_message(&f.core, f.now, tx);
		if (tx->npackets == 2u) {
			return true;
		}
	}
	return false;
}

/* The answer to a slot's removal of itself went lost: it goes once more by itself
 * (14.3), and to each repeat of that command (14.1 check 6), byte for byte. The key of
 * the slot answers nothing else, and nothing at all once the place is another's. */
ZTEST(act_fixes, test_own_removal_is_answered_again)
{
	uint8_t rm[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0 };
	uint8_t burst[24];
	struct radiant_act_tx first;
	struct radiant_act_tx again;
	uint32_t counter;
	uint32_t generation;
	int b;

	start(true);
	b = controller(K_B, RADIANT_ACT_ROLE_RIDER);
	messages(12);
	rm[1] = (uint8_t)b;
	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, rm, sizeof(rm), 0u, burst, &counter));
	zassert_not_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24));
	zassert_equal(radiant_act_used_slots(&f.core), 0);
	generation = f.core.s28.generation;
	zassert_true(next_tagged(12, &first));
	zassert_equal(first.tagged_to, b);
	zassert_equal(first.counter, counter);

	zassert_true(radiant_act_tagged_failed(&f.core, &first));
	zassert_true(next_tagged(12, &again));
	zassert_mem_equal(first.packets, again.packets, 16);
	zassert_false(radiant_act_tagged_failed(&f.core, &again), "once");
	zassert_false(next_tagged(12, &again));

	for (int i = 0; i < 3; i++) {
		zassert_is_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24), "not run");
		zassert_true(next_tagged(12, &again), "repeat %d", i);
		zassert_mem_equal(first.packets, again.packets, 16);
		zassert_false(next_tagged(12, &again));
	}
	zassert_equal(f.core.s28.generation, generation, "removed once");

	/* another command under the old key, and the same one with a wrong tag */
	{
		uint8_t other[24];
		uint8_t rc[4] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 0xFF, 0xFF };

		zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, rc, sizeof(rc), 0u, other,
						   &counter));
		zassert_is_null(radiant_act_radiant_receive(&f.core, f.now, other, 24));
		memcpy(other, burst, sizeof(other));
		other[23] ^= 1u;
		zassert_is_null(radiant_act_radiant_receive(&f.core, f.now, other, 24));
		zassert_false(next_tagged(12, &again));
	}

	/* the place is another's, while an answer to the one that left waits */
	zassert_is_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24));
	zassert_equal(f.core.tagged_q.n, 1u);
	zassert_equal(radiant_act_pair_radiant(&f.core, f.now, K_A, RADIANT_ACT_ROUTE_APP,
					       RADIANT_ACT_ROLE_RIDER, false), b);
	zassert_false(next_tagged(12, &again), "not under the new key");
	zassert_is_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24));
	zassert_false(next_tagged(12, &again));
}

/* The second copy of a removal's answer waits for its slot on the grid; another slot
 * removed meanwhile ends it, as the key kept is then the other one's. */
ZTEST(act_fixes, test_late_answer_of_a_removal_ends_with_the_next)
{
	uint8_t rm[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, 0 };
	uint8_t burst[24];
	static const uint8_t k[16] = { 0xC0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
	struct radiant_act_tx first;
	struct radiant_act_ctl app;
	uint32_t counter;
	int other;
	int b;

	start(true);
	other = radiant_act_pair_radiant(&f.core, f.now, k, RADIANT_ACT_ROUTE_APP,
					 RADIANT_ACT_ROLE_RIDER, false);
	(void)controller(K_A, RADIANT_ACT_ROLE_CONFIG_APP);
	app = f.ctl;
	b = controller(K_B, RADIANT_ACT_ROLE_RIDER);
	messages(12);
	rm[1] = (uint8_t)b;
	zassert_ok(radiant_act_ctl_command(&f.ctl, f.now, rm, sizeof(rm), 0u, burst, &counter));
	zassert_not_null(radiant_act_radiant_receive(&f.core, f.now, burst, 24));
	zassert_true(next_tagged(12, &first));
	f.core.slot_index = 1u;         /* on the grid the copy waits */
	zassert_true(radiant_act_tagged_failed(&f.core, &first));
	zassert_true(f.core.removed_late);
	f.ctl = app;
	remove_one(other);
	zassert_equal(f.core.removed_slot, other);
	zassert_false(f.core.removed_late);
}

/* ── STOP and CANCEL are always obeyed (8, 9; owner ruling 2026-12-27) ──── */

static const uint8_t MOVE[] = { RADIANT_ACT_OP_MOVE_TO, 50, 0xFF };
static const uint8_t STOPS[][2] = {
	{ RADIANT_ACT_OP_STOP, 0xFF }, { RADIANT_ACT_OP_CANCEL, 0xFF },
};

/* The rider's move, by `rider`, with f.ctl left as it was. */
static struct radiant_act_proc *riders_move(struct radiant_act_ctl *rider)
{
	struct radiant_act_ctl other = f.ctl;
	struct radiant_act_proc *p;

	f.ctl = *rider;
	p = run(MOVE, sizeof(MOVE), 0);
	*rider = f.ctl;
	f.ctl = other;
	zassert_equal(p->state, RADIANT_ACT_EXECUTING);
	return p;
}

/* A controller of `role` may not move the component (`reason`), but its STOP and its
 * CANCEL end the move of a rider. */
static void only_stops(uint8_t role, int8_t sensor, uint8_t activity, uint8_t reason)
{
	struct radiant_act_ctl rider;

	start(false);
	(void)controller(K_B, RADIANT_ACT_ROLE_RIDER);
	rider = f.ctl;
	(void)controller(K_A, role);
	radiant_act_set_sensor(&f.core, f.now, sensor);
	zassert_equal(radiant_act_activity(&f.core), activity);
	for (size_t i = 0; i < ARRAY_SIZE(STOPS); i++) {
		struct radiant_act_proc *m = riders_move(&rider);
		struct radiant_act_proc *p = run(MOVE, sizeof(MOVE), 0);

		zassert_equal(p->state, RADIANT_ACT_BLOCKED);
		zassert_equal(p->reason, reason);
		p = run(STOPS[i], sizeof(STOPS[i]), 0);
		zassert_equal(p->state, RADIANT_ACT_COMPLETED, "role %u, %u: %u, %u", role,
			      STOPS[i][0], p->state, p->reason);
		zassert_equal(m->state, RADIANT_ACT_CANCELLED);
	}
}

ZTEST(act_fixes, test_config_app_stops_while_riding)
{
	only_stops(RADIANT_ACT_ROLE_CONFIG_APP, -1, RADIANT_ACT_UNKNOWN,
		   RADIANT_ACT_R_NOT_STATIONARY);
	only_stops(RADIANT_ACT_ROLE_CONFIG_APP, 1, RADIANT_ACT_ACTIVE,
		   RADIANT_ACT_R_NOT_STATIONARY);
}

ZTEST(act_fixes, test_service_tool_stops_outside_service_mode)
{
	only_stops(RADIANT_ACT_ROLE_SERVICE, -1, RADIANT_ACT_UNKNOWN, RADIANT_ACT_R_MODE);
	only_stops(RADIANT_ACT_ROLE_SERVICE, 0, RADIANT_ACT_STATIONARY, RADIANT_ACT_R_MODE);
}

/* A rider's override refuses every other motion command of a lower rank. */
ZTEST(act_fixes, test_stop_and_cancel_through_an_override)
{
	struct radiant_act_ctl rider;

	start(false);
	(void)controller(K_B, RADIANT_ACT_ROLE_RIDER);
	rider = f.ctl;
	(void)controller(K_A, RADIANT_ACT_ROLE_HEAD_UNIT);
	f.core.mode = RADIANT_ACT_MODE_AUTOMATIC;
	for (size_t i = 0; i < ARRAY_SIZE(STOPS); i++) {
		struct radiant_act_proc *m = riders_move(&rider);
		struct radiant_act_proc *p = run(MOVE, sizeof(MOVE), 0);

		zassert_equal(p->state, RADIANT_ACT_BLOCKED);
		zassert_equal(p->reason, RADIANT_ACT_R_OVERRIDDEN);
		zassert_equal(run(STOPS[i], sizeof(STOPS[i]), 0)->state,
			      RADIANT_ACT_COMPLETED, "%u", STOPS[i][0]);
		zassert_equal(m->state, RADIANT_ACT_CANCELLED);
	}
}

/* Teach refuses every other motion command. */
ZTEST(act_fixes, test_stop_and_cancel_in_teach)
{
	for (size_t i = 0; i < ARRAY_SIZE(STOPS); i++) {
		struct radiant_act_proc *m;
		struct radiant_act_proc *p;

		start(false);
		(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
		m = run(MOVE, sizeof(MOVE), 0);
		zassert_equal(m->state, RADIANT_ACT_EXECUTING);
		radiant_act_local_teach(&f.core, f.now, 0);
		p = run(MOVE, sizeof(MOVE), 0);
		zassert_equal(p->state, RADIANT_ACT_BLOCKED);
		zassert_equal(p->reason, RADIANT_ACT_R_MODE);
		zassert_equal(run(STOPS[i], sizeof(STOPS[i]), 0)->state,
			      RADIANT_ACT_COMPLETED, "%u", STOPS[i][0]);
		zassert_equal(m->state, RADIANT_ACT_CANCELLED);
		zassert_true(f.core.teach);
	}
}

ZTEST(act_fixes, test_observer_cannot_stop)
{
	struct radiant_act_ctl rider;
	struct radiant_act_proc *m;

	start(false);
	(void)controller(K_B, RADIANT_ACT_ROLE_RIDER);
	rider = f.ctl;
	(void)controller(K_A, RADIANT_ACT_ROLE_OBSERVER);
	m = riders_move(&rider);
	for (size_t i = 0; i < ARRAY_SIZE(STOPS); i++) {
		struct radiant_act_proc *p = run(STOPS[i], sizeof(STOPS[i]), 0);

		zassert_equal(p->state, RADIANT_ACT_REJECTED);
		zassert_equal(p->reason, RADIANT_ACT_R_NOT_PERMITTED);
	}
	zassert_equal(m->state, RADIANT_ACT_EXECUTING);
}

/* A STOP or CANCEL of a lower rank that ended nothing did not set the target: the
 * rider's next command starts no override (8 rule 2). One that ended a move did. */
ZTEST(act_fixes, test_stop_that_ended_nothing_sets_no_target)
{
	static const uint8_t roles[] = { RADIANT_ACT_ROLE_CONFIG_APP,
					 RADIANT_ACT_ROLE_HEAD_UNIT };

	for (size_t k = 0; k < ARRAY_SIZE(roles) * ARRAY_SIZE(STOPS); k++) {
		const uint8_t *stop = STOPS[k % ARRAY_SIZE(STOPS)];
		struct radiant_act_ctl rider;
		struct radiant_act_proc *m;

		start(false);
		(void)controller(K_B, RADIANT_ACT_ROLE_RIDER);
		rider = f.ctl;
		(void)controller(K_A, roles[k / ARRAY_SIZE(STOPS)]);
		m = riders_move(&rider);
		step_to(f.now + 2000);
		zassert_equal(m->state, RADIANT_ACT_COMPLETED);
		zassert_equal(run(stop, 2, 0)->state, RADIANT_ACT_COMPLETED);
		m = riders_move(&rider);
		zassert_false(f.core.override, "%u: %u", (unsigned int)k, stop[0]);
		zassert_equal(run(stop, 2, 0)->state, RADIANT_ACT_COMPLETED);
		zassert_equal(m->state, RADIANT_ACT_CANCELLED);
		(void)riders_move(&rider);
		zassert_true(f.core.override, "%u: %u", (unsigned int)k, stop[0]);
	}
}

/* While a reset is not all written no window opens, and the app that asks is told. */
ZTEST(act_fixes, test_held_windows_refuse_an_app)
{
	static const uint8_t open[] = { RADIANT_ACT_OP_OPEN_WINDOW, RADIANT_ACT_WINDOW_REMOTE };
	struct radiant_act_proc *p;

	start(true);
	(void)controller(K_A, RADIANT_ACT_ROLE_CONFIG_APP);
	f.core.windows_held = true;
	p = run(open, sizeof(open), 0);
	zassert_equal(p->state, RADIANT_ACT_REJECTED);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_PERMITTED);
	zassert_equal(f.core.window, RADIANT_ACT_WINDOW_CLOSED);
	f.core.windows_held = false;
	zassert_equal(run(open, sizeof(open), 0)->state, RADIANT_ACT_COMPLETED);
}

/* The rest of a reset that has begun: a root that cannot be written keeps no slot. */
ZTEST(act_fixes, test_forget_all_forced)
{
	uint8_t page[8];

	start(true);
	fill_table();
	f.fail_xauth = true;
	zassert_equal(radiant_act_forget_all(&f.core, f.now, true), -EIO);
	zassert_equal(radiant_act_used_slots(&f.core), 0);
	radiant_act_page1(&f.core, page);
	zassert_equal(page[7], 0xFF, "fails closed (28.2.4)");
	f.core.windows_held = true;
	zassert_equal(radiant_act_open_window(&f.core, f.now, RADIANT_ACT_WINDOW_REMOTE,
					      RADIANT_ACT_LOCAL), -EIO);
	zassert_equal(f.core.window, RADIANT_ACT_WINDOW_CLOSED);
}

ZTEST(act_fixes, test_forget_all_clears_a_full_table)
{
	static const uint8_t none[16];
	uint8_t root[16];
	uint32_t generation;
	uint32_t session;
	int writes;

	start(true);
	fill_table();
	f.core.input_map[3][0] = 0x02u; /* slot 2 */
	f.core.map_used |= BIT(3);
	zassert_ok(radiant_act_open_window(&f.core, f.now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	f.core.locked = true;
	memcpy(root, f.core.s28.k_bcast, 16);
	generation = f.core.s28.generation;
	session = f.core.session_id;
	writes = f.xauth_writes;

	zassert_false(radiant_act_forget_refused(&f.core, f.now));
	zassert_ok(radiant_act_forget_all(&f.core, f.now, false));
	zassert_equal(radiant_act_used_slots(&f.core), 0);
	zassert_equal(f.slots_blank, 0xFFu, "every slot stored empty");
	for (uint8_t i = 0; i < 8u; i++) {
		zassert_mem_equal(f.core.slots[i].k_slot, none, 16, "key %u", i);
		zassert_false(f.core.slots[i].has_key);
	}
	zassert_equal(f.core.map_used, 0u);
	zassert_equal(f.map_writes, 1, "the map stored without its entry");
	zassert_equal(f.core.window, RADIANT_ACT_WINDOW_CLOSED);
	zassert_equal(f.core.s28.win, RADIANT_ACT_WIN_NONE);
	zassert_equal(f.core.s28.generation, generation + 1u, "G goes on, by one");
	zassert_equal(f.xauth_writes, writes + 1);
	zassert_true(memcmp(root, f.core.s28.k_bcast, 16) != 0);
	zassert_false(f.core.s28.freeing);
	zassert_equal(f.core.session_id, session);
	zassert_true(f.core.locked, "a locked component stays locked");
	/* and the table takes 8 again, under the rules it had */
	fill_table();
	zassert_true(radiant_act_pair_radiant(&f.core, f.now, K_A, RADIANT_ACT_ROUTE_APP,
					      RADIANT_ACT_ROLE_RIDER, false) < 0);
}

/* The root cannot be written: every slot stays (28.2.5). */
ZTEST(act_fixes, test_forget_all_failed_write_removes_nothing)
{
	start(true);
	fill_table();
	f.fail_xauth = true;
	f.slots_blank = 0u;
	zassert_equal(radiant_act_forget_all(&f.core, f.now, false), -EIO);
	zassert_equal(radiant_act_used_slots(&f.core), 8);
	zassert_equal(f.slots_blank, 0u);
	f.fail_xauth = false;
	zassert_ok(radiant_act_forget_all(&f.core, f.now, false), "the next one writes it");
	zassert_equal(radiant_act_used_slots(&f.core), 0);
}

/* Refused by a sensor that says *active*, and by a motion that runs: the hold
 * confirms *stationary* as the pairing window does, and no more. */
ZTEST(act_fixes, test_forget_refused_in_use)
{
	static const uint8_t mv[] = { RADIANT_ACT_OP_MOVE_TO, 10 };

	start(false);
	f.core.cfg.activity_gated = true;
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	zassert_false(radiant_act_forget_refused(&f.core, f.now), "unknown, confirmed");
	radiant_act_set_sensor(&f.core, f.now, 1);
	zassert_true(radiant_act_forget_refused(&f.core, f.now));
	radiant_act_set_sensor(&f.core, f.now, 0);
	zassert_false(radiant_act_forget_refused(&f.core, f.now));
	zassert_equal(run(mv, sizeof(mv), 0)->state, RADIANT_ACT_EXECUTING);
	zassert_true(radiant_act_forget_refused(&f.core, f.now), "it moves");
	step_to(f.now + TEST_KIND_MOVE_MS + 10);
	zassert_false(radiant_act_forget_refused(&f.core, f.now));
}

static void start_after_t(void)
{
	start(false);
	f.cfg.comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
	f.cfg.comm_loss_t_s = 2;
	zassert_ok(radiant_act_core_init(&f.core, &f.cfg, &test_kind_ops, &f.kind, &IO,
					 f.now));
}

/* More than T passes, then a power loss and more than T again: true, it fell back
 * both times; false, neither time. */
static bool falls_back(void)
{
	bool fell;

	step_to(f.now + 10000);
	fell = f.core.at_fallback;
	radiant_act_power_loss(&f.core, f.now, 0);
	step_to(f.now + 10000);
	zassert_equal(f.core.at_fallback, fell, "not the same after a power loss");
	return fell;
}

static void remove_one(int slot)
{
	uint8_t rm[2] = { RADIANT_ACT_OP_REMOVE_CONTROLLER, (uint8_t)slot };

	zassert_equal(run(rm, sizeof(rm), 0)->state, RADIANT_ACT_COMPLETED);
	zassert_is_null(radiant_act_slot_of(&f.core, (uint8_t)slot));
}

/* Owner ruling 115: after a reset the communication-loss rule waits for a controller
 * whose role may command motion, over a power loss too. */
ZTEST(act_fixes, test_reset_waits_for_a_controller)
{
	start_after_t();
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	zassert_ok(radiant_act_forget_all(&f.core, f.now, false));
	zassert_false(falls_back());
	(void)controller(K_B, RADIANT_ACT_ROLE_SERVICE);
	zassert_false(falls_back(), "a service tool");
	(void)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	zassert_true(falls_back(), "heard, then lost");
}

/* Owner ruling 121: a new component waits as well, also with a remote that is paired
 * and was never heard. That it was heard is stored, once. */
ZTEST(act_fixes, test_new_component_waits_for_a_controller)
{
	int slot, w;

	start_after_t();
	zassert_false(falls_back(), "never paired");
	slot = radiant_act_pair_radiant(&f.core, f.now, K_B, RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_RIDER, false);
	zassert_true(slot >= 0);
	zassert_false(falls_back(), "paired, not heard");
	w = f.slot_writes;
	slot = controller(K_A, RADIANT_ACT_ROLE_COORDINATOR);
	zassert_true(f.core.slots[slot].heard);
	zassert_equal(f.slot_writes, w + 2, "the slot, and that it was heard");
	(void)run((const uint8_t[]){ RADIANT_ACT_OP_MOVE_TO, 10 }, 2, 0);
	zassert_equal(f.slot_writes, w + 2, "once");
	zassert_true(falls_back(), "heard, then lost");
}

/* Owner ruling 121: the last controller that may command motion is removed. One that
 * stays and may not is none to lose; one that stays and may still is. */
ZTEST(act_fixes, test_last_controller_removed_waits)
{
	int first, second;

	start_after_t();
	remove_one(controller(K_A, RADIANT_ACT_ROLE_RIDER)); /* it gives its slot back */
	zassert_equal(radiant_act_used_slots(&f.core), 0);
	zassert_false(falls_back());

	start_after_t();
	first = controller(K_A, RADIANT_ACT_ROLE_RIDER);
	second = controller(K_B, RADIANT_ACT_ROLE_CONFIG_APP);
	step_to(f.now + 1500);
	remove_one(first);              /* T was running */
	zassert_false(falls_back(), "an app is left");
	zassert_not_null(radiant_act_slot_of(&f.core, (uint8_t)second));

	start_after_t();
	first = controller(K_A, RADIANT_ACT_ROLE_RIDER);
	second = controller(K_B, RADIANT_ACT_ROLE_HEAD_UNIT);
	remove_one(second);
	zassert_not_null(radiant_act_slot_of(&f.core, (uint8_t)first));
	zassert_true(falls_back(), "one is left that may be lost");

	/* removed after the rule has run: it is where the rule put it, once */
	start_after_t();
	first = controller(K_A, RADIANT_ACT_ROLE_RIDER);
	(void)controller(K_B, RADIANT_ACT_ROLE_CONFIG_APP);
	step_to(f.now + 3000);
	zassert_true(f.core.at_fallback);
	remove_one(first);
	step_to(f.now + 10000);
	zassert_true(f.core.at_fallback);
	radiant_act_power_loss(&f.core, f.now, 0);
	step_to(f.now + 10000);
	zassert_false(f.core.at_fallback);
}

/* The slot's role decides (9): made a configuration app it is none to lose, and made
 * one that may command motion only once it is heard as such. */
ZTEST(act_fixes, test_changed_role_waits)
{
	uint8_t role[3] = { RADIANT_ACT_OP_SET_ROLE, 0, RADIANT_ACT_ROLE_CONFIG_APP };

	start_after_t();
	role[1] = (uint8_t)controller(K_A, RADIANT_ACT_ROLE_RIDER);
	(void)controller(K_B, RADIANT_ACT_ROLE_CONFIG_APP);
	zassert_equal(run(role, sizeof(role), 0)->state, RADIANT_ACT_COMPLETED);
	zassert_false(falls_back());

	start_after_t();
	role[1] = (uint8_t)controller(K_A, RADIANT_ACT_ROLE_CONFIG_APP);
	(void)controller(K_B, RADIANT_ACT_ROLE_CONFIG_APP);
	role[2] = RADIANT_ACT_ROLE_HEAD_UNIT;
	zassert_equal(run(role, sizeof(role), 0)->state, RADIANT_ACT_COMPLETED);
	zassert_false(falls_back(), "not heard as a head unit");
}

/* Open pairing: a new controller takes the place of the oldest open one. It counts
 * once it is heard. */
ZTEST(act_fixes, test_replaced_controller_waits)
{
	static const uint8_t rc[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 90, 0 };
	int slot;

	start_after_t();
	f.cfg.policy = RADIANT_ACT_POLICY_OPEN;
	f.cfg.open_role = RADIANT_ACT_ROLE_RIDER;
	f.cfg.table_size = 3;           /* one open slot */
	zassert_ok(radiant_act_core_init(&f.core, &f.cfg, &test_kind_ops, &f.kind, &IO,
					 f.now));
	for (int i = 0; i < 2; i++) {
		const uint8_t *k = i == 0 ? K_A : K_B;

		slot = radiant_act_pair_radiant(&f.core, f.now, k, RADIANT_ACT_ROUTE_OPEN,
						RADIANT_ACT_ROLE_NONE, false);
		zassert_true(slot >= 0, "%d", slot);
		zassert_equal(radiant_act_used_slots(&f.core), 1, "it replaces");
		radiant_act_power_loss(&f.core, f.now, 0);
		zassert_false(falls_back(), "not heard: %d", i);
		radiant_act_ctl_init(&f.ctl, k, (uint8_t)slot, f.core.device_type,
				     f.cfg.devnum, 0, NULL);
		zassert_ok(radiant_act_ctl_set_session(&f.ctl, f.core.session_id));
		zassert_equal(run(rc, sizeof(rc), 0)->state, RADIANT_ACT_COMPLETED);
		step_to(f.now + 3000);
		zassert_true(f.core.at_fallback, "heard, then lost: %d", i);
	}
}

ZTEST_SUITE(act_fixes, NULL, NULL, NULL, NULL, NULL);
