/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_radio_simple.c against radiant_radio_hal.h's contract, on a fake
 * chip. The clock is in microseconds and moves on when it is read, so that the
 * engine's spins end. Alarms and chip events run only when a test says so.
 *
 * Every chip function checks that it was called with the lock held or from an
 * interrupt, and every event is checked against the operations accepted: one
 * terminal each, nothing after it.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "radiant_radio_simple.c"

#define ALEN      5u
#define BLEN      10u
#define TXL       RS_TX_LEAD_US(ALEN)
#define RXL       RS_RX_LEAD_US(ALEN)
/* reachable()'s floor past the trigger's own lead. */
#define ARM_SLACK (RS_ISR_LEAD_US + 20u)

/* ── The fake chip ────────────────────────────────────────────────────── */

enum running { RUN_NONE, RUN_TX, RUN_RX };

static struct {
	uint64_t now;
	uint32_t step;      /* added at every read */
	uint64_t last_read;

	bool alarm_on;
	uint64_t alarm_t;
	uint64_t reach;     /* the timer's reach; 0: any */

	int locked;
	int in_isr;

	enum running run;
	bool load_fail;
	int enable_rc;

	unsigned int n_init, n_enable, n_disable, n_tx_load, n_rx_load;
	unsigned int n_tx_go, n_rx_go, n_stop;
	uint64_t go_read;   /* the clock's last reading before a go */
	uint32_t span[8];   /* of the first rx_go()s */

	uint8_t rf_index, addr[5], addr_len, data[RS_FRAME_MAX], len;
	struct radiant_tx_power power;
} fc;

static void locked_or_isr(const char *who)
{
	zassert_true(fc.locked > 0 || fc.in_isr > 0, "%s called unlocked from a thread", who);
}

unsigned int radiant_port_irq_lock(void)
{
	return (unsigned int)fc.locked++;
}

void radiant_port_irq_unlock(unsigned int key)
{
	zassert_true(fc.locked > 0, "unlock without a lock");
	fc.locked--;
	zassert_equal(key, (unsigned int)fc.locked, "unlocked out of order");
}

bool radiant_port_in_isr(void)
{
	return fc.in_isr > 0;
}

radiant_time_t radiant_radio_now(void)
{
	fc.last_read = fc.now;
	fc.now += fc.step;
	return fc.last_read;
}

static const enum radiant_phy phys[] = {RADIANT_PHY_1M_GFSK};

const struct radiant_radio_caps rs_chip_caps = {
	.name = "fake",
	.max_filters = 1,
	.max_addr_groups = 1,
	.addr_len_hw_max = 5,
	.max_body_len = RS_FRAME_MAX - 2u,
	.phys = phys,
	.n_phys = 1,
	.min_arm_lead_us = 400,
	.has_sync_timestamp = true,
	.has_rssi = true,
	.has_rx_crc = true,
};

void rs_chip_alarm_at(radiant_time_t t)
{
	locked_or_isr("rs_chip_alarm_at");
	if (fc.reach != 0u && t > fc.now + fc.reach) {
		t = fc.now + fc.reach;
	}
	fc.alarm_on = true;
	fc.alarm_t = t;
}

void rs_chip_alarm_stop(void)
{
	locked_or_isr("rs_chip_alarm_stop");
	fc.alarm_on = false;
}

/* init and enable are not checked for the lock: they come before any
 * interrupt of the radio's. */
void rs_chip_init(void)
{
	fc.n_init++;
}

int rs_chip_enable(void)
{
	fc.n_enable++;
	return fc.enable_rc;
}

void rs_chip_disable(void)
{
	locked_or_isr("rs_chip_disable");
	zassert_equal(fc.run, RUN_NONE, "disabled with the radio running");
	fc.n_disable++;
}

bool rs_chip_tx_load(uint8_t rf_index, const struct radiant_tx_power *power, const uint8_t *addr,
		     uint8_t addr_len, const uint8_t *data, uint8_t len)
{
	locked_or_isr("rs_chip_tx_load");
	zassert_equal(fc.run, RUN_NONE, "loaded while running");
	zassert_true(addr_len <= sizeof(fc.addr) && len <= sizeof(fc.data));
	fc.n_tx_load++;
	fc.rf_index = rf_index;
	fc.power = *power;
	memcpy(fc.addr, addr, addr_len);
	fc.addr_len = addr_len;
	memcpy(fc.data, data, len);
	fc.len = len;
	return !fc.load_fail;
}

bool rs_chip_rx_load(uint8_t rf_index, const uint8_t *addr, uint8_t addr_len, uint8_t len)
{
	locked_or_isr("rs_chip_rx_load");
	zassert_equal(fc.run, RUN_NONE, "loaded while running");
	zassert_true(addr_len <= sizeof(fc.addr));
	fc.n_rx_load++;
	fc.rf_index = rf_index;
	memcpy(fc.addr, addr, addr_len);
	fc.addr_len = addr_len;
	fc.len = len;
	return !fc.load_fail;
}

void rs_chip_tx_go(void)
{
	locked_or_isr("rs_chip_tx_go");
	zassert_equal(fc.run, RUN_NONE, "tx_go while running");
	fc.run = RUN_TX;
	fc.go_read = fc.last_read;
	fc.n_tx_go++;
}

void rs_chip_rx_go(uint32_t span_us)
{
	locked_or_isr("rs_chip_rx_go");
	zassert_equal(fc.run, RUN_NONE, "rx_go while running");
	fc.run = RUN_RX;
	fc.go_read = fc.last_read;
	if (fc.n_rx_go < ARRAY_SIZE(fc.span)) {
		fc.span[fc.n_rx_go] = span_us;
	}
	fc.n_rx_go++;
}

void rs_chip_stop(void)
{
	locked_or_isr("rs_chip_stop");
	fc.n_stop++;
	fc.run = RUN_NONE;
}

/* ── What the chip does to the engine ─────────────────────────────────── */

static void isr_alarm(void)
{
	fc.alarm_on = false;
	fc.in_isr++;
	rs_alarm_isr();
	fc.in_isr--;
}

/* Every alarm due by `t`, then the clock at `t`. */
static void run_until(uint64_t t)
{
	int n = 0;

	while (fc.alarm_on && fc.alarm_t <= t) {
		zassert_true(++n < 1000, "alarm loop");
		if (fc.alarm_t > fc.now) {
			fc.now = fc.alarm_t;
		}
		isr_alarm();
	}
	if (t > fc.now) {
		fc.now = t;
	}
}

static void chip_tx_done(void)
{
	fc.run = RUN_NONE;
	fc.in_isr++;
	rs_on_tx_done();
	fc.in_isr--;
}

static void chip_rx_none(void)
{
	fc.run = RUN_NONE;
	fc.in_isr++;
	rs_on_rx_none();
	fc.in_isr--;
}

static void chip_frame(const uint8_t *data, uint64_t t_sync)
{
	fc.run = RUN_NONE;
	fc.in_isr++;
	rs_on_rx_frame(data, t_sync, true, -55);
	fc.in_isr--;
}

/* ── The core's side ──────────────────────────────────────────────────── */

#define MAX_OPS    64
#define MAX_EVENTS 64

static struct {
	uint32_t op;
	bool is_tx, stop_first;
	int terminals;
} ops[MAX_OPS];
static int n_ops;

struct ev {
	bool is_tx, terminal;
	uint32_t op;
	enum radiant_radio_status status;
	radiant_time_t t_sync;
	bool exact;
	bool has_body;
	uint8_t body[RADIANT_RADIO_BODY_MAX], body_len;
	bool has_rssi;
	int8_t rssi;
	bool has_crc_rx, has_noise;
	uint32_t crc_rx;
	uint8_t filter_index, wild_value;
	int depth;
};
static struct ev evs[MAX_EVENTS];
static int n_evs;
static int cb_depth;
static void (*on_event)(const struct ev *e);
static int user_token;

static int op_index(uint32_t op)
{
	for (int i = n_ops - 1; i >= 0; i--) {
		if (ops[i].op == op) {
			return i;
		}
	}
	return -1;
}

static void record(struct ev *e)
{
	int i = op_index(e->op);

	zassert_true(i >= 0, "event for operation %u, which was not accepted", e->op);
	zassert_equal(ops[i].is_tx, e->is_tx, "wrong callback for operation %u", e->op);
	zassert_equal(ops[i].terminals, 0, "event after the terminal of operation %u", e->op);
	e->terminal = e->is_tx ||
		      (e->status != RADIANT_RADIO_STATUS_OK &&
		       e->status != RADIANT_RADIO_STATUS_CRC_FAIL) ||
		      (e->status == RADIANT_RADIO_STATUS_OK && ops[i].stop_first);
	if (e->terminal) {
		ops[i].terminals++;
	}
	e->depth = cb_depth;
	zassert_true(n_evs < MAX_EVENTS);
	evs[n_evs++] = *e;
}

static void deliver(struct ev *e)
{
	struct ev copy;

	cb_depth++;
	record(e);
	copy = *e;
	if (on_event != NULL) {
		on_event(&copy);
	}
	cb_depth--;
}

static void rx_cb(const struct radiant_rx_event *r, void *user)
{
	struct ev e = {
		.op = r->op, .status = r->status, .t_sync = r->t_sync, .exact = r->t_sync_exact,
		.has_body = r->body != NULL, .body_len = r->body_len, .has_rssi = r->has_rssi,
		.rssi = r->rssi_dbm, .has_crc_rx = r->has_crc_rx, .crc_rx = r->crc_rx,
		.has_noise = r->has_noise, .filter_index = r->filter_index,
		.wild_value = r->wild_value,
	};

	zassert_equal_ptr(user, &user_token);
	if (r->body != NULL) {
		zassert_true(r->body_len <= sizeof(e.body));
		memcpy(e.body, r->body, r->body_len);
	}
	deliver(&e);
}

static void tx_cb(const struct radiant_tx_event *t, void *user)
{
	struct ev e = {
		.is_tx = true, .op = t->op, .status = t->status, .t_sync = t->t_sync,
		.exact = t->t_sync_exact,
	};

	zassert_equal_ptr(user, &user_token);
	deliver(&e);
}

static const struct radiant_radio_cbs cbs = {.rx = rx_cb, .tx = tx_cb};

static const struct radiant_pkt_format fmt5 = {
	.phy = RADIANT_PHY_1M_GFSK,
	.addr_len = ALEN,
	.len_mode = RADIANT_LEN_FIXED,
	.body_len = BLEN,
	.max_body_len = BLEN,
	.crc = {.width_bits = 16, .poly = 0x1021, .init = 0xFFFF, .cover_addr = true},
};

static const struct radiant_rx_filter filt5 = {.addr = {0xA6, 0xC5, 0x34, 0x12, 0x78},
					       .addr_len = ALEN};
static const uint8_t body_tx[BLEN] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};

static struct radiant_tx_req txreq(uint64_t at)
{
	struct radiant_tx_req r = {
		.fmt = &fmt5, .rf_index = 57, .addr_len = ALEN, .body = body_tx,
		.body_len = BLEN, .t_sync_at = at, .power = {.dbm = 4},
	};

	memcpy(r.addr, filt5.addr, ALEN);
	return r;
}

static struct radiant_rx_req rxreq(uint64_t open, uint64_t close, uint32_t flags)
{
	struct radiant_rx_req r = {
		.fmt = &fmt5, .rf_index = 57, .filters = &filt5, .n_filters = 1,
		.t_open = open, .t_close = close, .flags = flags,
	};

	return r;
}

static void accepted(uint32_t op, bool is_tx, uint32_t flags)
{
	zassert_true(n_ops < MAX_OPS);
	zassert_not_equal(op, 0u);
	ops[n_ops].op = op;
	ops[n_ops].is_tx = is_tx;
	ops[n_ops].stop_first = (flags & RADIANT_RX_STOP_ON_FIRST) != 0u;
	ops[n_ops].terminals = 0;
	n_ops++;
}

static int try_tx(uint64_t at, uint32_t *op)
{
	struct radiant_tx_req r = txreq(at);
	int rc = radiant_radio_tx(&r, op);

	if (rc == 0) {
		accepted(*op, true, 0u);
	}
	return rc;
}

static int try_rx(uint64_t open, uint64_t close, uint32_t flags, uint32_t *op)
{
	struct radiant_rx_req r = rxreq(open, close, flags);
	int rc = radiant_radio_rx(&r, op);

	if (rc == 0) {
		accepted(*op, false, flags);
	}
	return rc;
}

static uint32_t arm_tx(uint64_t at)
{
	uint32_t op = 0u;

	zassert_equal(try_tx(at, &op), 0);
	return op;
}

static uint32_t arm_rx(uint64_t open, uint64_t close, uint32_t flags)
{
	uint32_t op = 0u;

	zassert_equal(try_rx(open, close, flags, &op), 0);
	return op;
}

/* Run to the window's trigger: the chip listens. */
static void to_air_rx(uint64_t open)
{
	run_until(open - RXL);
	zassert_equal(fc.run, RUN_RX, "not listening");
}

static void to_air_tx(uint64_t at)
{
	run_until(at - TXL);
	zassert_equal(fc.run, RUN_TX, "not sending");
}

static void all_ended(void)
{
	for (int i = 0; i < n_ops; i++) {
		zassert_equal(ops[i].terminals, 1, "operation %u ended %d times", ops[i].op,
			      ops[i].terminals);
	}
	zassert_equal(fc.locked, 0, "the lock is held");
}

static void one_event(uint32_t op, enum radiant_radio_status status)
{
	zassert_equal(n_evs, 1, "%d events", n_evs);
	zassert_equal(evs[0].op, op);
	zassert_equal(evs[0].status, status, "status %d", evs[0].status);
	all_ended();
}

/* CRC-16/CCITT-FALSE a bit at a time, apart from the engine's. */
static uint16_t ref_crc(uint16_t c, const uint8_t *p, size_t n)
{
	while (n-- > 0u) {
		c ^= (uint16_t)(*p++ << 8);
		for (int i = 0; i < 8; i++) {
			c = (c & 0x8000u) != 0u ? (uint16_t)((c << 1) ^ 0x1021u)
						: (uint16_t)(c << 1);
		}
	}
	return c;
}

/* A frame for filt5 as the chip hands it up: body, then CRC. */
static const uint8_t *air_frame(uint8_t first, bool good)
{
	static uint8_t f[BLEN + 2u];
	uint16_t c;

	for (unsigned int i = 0; i < BLEN; i++) {
		f[i] = (uint8_t)(first + i);
	}
	c = ref_crc(ref_crc(0xFFFFu, filt5.addr, ALEN), f, BLEN);
	if (!good) {
		c ^= 0x0100u;
	}
	f[BLEN] = (uint8_t)(c >> 8);
	f[BLEN + 1u] = (uint8_t)c;
	return f;
}

static void fresh(void)
{
	memset(&g, 0, sizeof(g));
	memset(&fc, 0, sizeof(fc));
	memset(ops, 0, sizeof(ops));
	memset(evs, 0, sizeof(evs));
	n_ops = 0;
	n_evs = 0;
	cb_depth = 0;
	on_event = NULL;
	fc.now = 10000u;
	fc.step = 1u;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	fresh();
	zassert_equal(radiant_radio_init(&cbs, &user_token), 0);
	zassert_equal(radiant_radio_enable(), 0);
}

ZTEST_SUITE(radio_simple, NULL, NULL, before, NULL, NULL);

/* ── Lifecycle and refusals ───────────────────────────────────────────── */

ZTEST(radio_simple, test_init_refusals)
{
	static const struct radiant_radio_cbs no_rx = {.tx = tx_cb};
	static const struct radiant_radio_cbs no_tx = {.rx = rx_cb};

	fresh();
	zassert_equal(radiant_radio_init(NULL, NULL), RADIANT_RADIO_EINVAL);
	zassert_equal(radiant_radio_init(&no_rx, NULL), RADIANT_RADIO_EINVAL);
	zassert_equal(radiant_radio_init(&no_tx, NULL), RADIANT_RADIO_EINVAL);
	zassert_equal(fc.n_init, 0u);
	zassert_equal(radiant_radio_init(&cbs, &user_token), 0);
	zassert_equal(radiant_radio_init(&cbs, &user_token), RADIANT_RADIO_ESTATE);
	zassert_equal(fc.n_init, 1u);
	zassert_equal_ptr(radiant_radio_caps_get(), &rs_chip_caps);
}

ZTEST(radio_simple, test_calls_before_init_and_enable)
{
	uint32_t op = 0u;

	fresh();
	zassert_equal(radiant_radio_enable(), RADIANT_RADIO_ESTATE);
	zassert_equal(radiant_radio_disable(), RADIANT_RADIO_ESTATE);
	zassert_equal(radiant_radio_abort(), RADIANT_RADIO_ESTATE);
	zassert_equal(try_tx(20000u, &op), RADIANT_RADIO_ESTATE);
	zassert_equal(try_rx(20000u, 21000u, 0u, &op), RADIANT_RADIO_ESTATE);

	zassert_equal(radiant_radio_init(&cbs, &user_token), 0);
	zassert_equal(try_tx(20000u, &op), RADIANT_RADIO_ESTATE);
	zassert_equal(try_rx(20000u, 21000u, 0u, &op), RADIANT_RADIO_ESTATE);
	zassert_equal(radiant_radio_abort(), RADIANT_RADIO_OK_RC);
	zassert_equal(op, 0u);
	zassert_equal(n_evs, 0);
}

ZTEST(radio_simple, test_enable_is_idempotent_and_reports_failure)
{
	uint32_t op = 0u;

	zassert_equal(radiant_radio_enable(), 0);
	zassert_equal(fc.n_enable, 1u);
	zassert_equal(radiant_radio_disable(), 0);
	zassert_equal(radiant_radio_disable(), 0);
	zassert_equal(fc.n_disable, 1u);
	zassert_equal(try_tx(20000u, &op), RADIANT_RADIO_ESTATE);
	fc.enable_rc = RADIANT_RADIO_EIO;
	zassert_equal(radiant_radio_enable(), RADIANT_RADIO_EIO);
	zassert_equal(try_tx(20000u, &op), RADIANT_RADIO_ESTATE);
	fc.enable_rc = 0;
	zassert_equal(radiant_radio_enable(), 0);
	zassert_equal(try_tx(20000u, &op), 0);
}

ZTEST(radio_simple, test_malformed_requests_are_einval)
{
	struct radiant_tx_req t = txreq(50000u);
	struct radiant_rx_req r = rxreq(50000u, 51000u, 0u);
	struct radiant_pkt_format empty = fmt5;
	uint32_t op = 0u;

	empty.body_len = 0u;
	zassert_equal(radiant_radio_tx(NULL, &op), RADIANT_RADIO_EINVAL);
	zassert_equal(radiant_radio_tx(&t, NULL), RADIANT_RADIO_EINVAL);
	t.fmt = NULL;
	zassert_equal(radiant_radio_tx(&t, &op), RADIANT_RADIO_EINVAL);
	t = txreq(50000u);
	t.body = NULL;
	zassert_equal(radiant_radio_tx(&t, &op), RADIANT_RADIO_EINVAL);
	t = txreq(50000u);
	t.fmt = &empty;
	t.body_len = 0u;
	zassert_equal(radiant_radio_tx(&t, &op), RADIANT_RADIO_EINVAL);
	t = txreq(50000u);
	t.rf_index = RADIANT_RF_INDEX_MAX + 1;
	zassert_equal(radiant_radio_tx(&t, &op), RADIANT_RADIO_EINVAL);

	zassert_equal(radiant_radio_rx(NULL, &op), RADIANT_RADIO_EINVAL);
	zassert_equal(radiant_radio_rx(&r, NULL), RADIANT_RADIO_EINVAL);
	r.fmt = NULL;
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_EINVAL);
	r = rxreq(50000u, 51000u, 0u);
	r.filters = NULL;
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_EINVAL);
	r = rxreq(50000u, 51000u, 0u);
	r.n_filters = 0u;
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_EINVAL);
	r = rxreq(50000u, 51000u, 0u);
	r.fmt = &empty;
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_EINVAL);
	r = rxreq(50000u, 49999u, 0u);
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_EINVAL);
	r = rxreq(50000u, 51000u, 0u);
	r.rf_index = RADIANT_RF_INDEX_MAX + 1;
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_EINVAL);

	zassert_equal(fc.n_tx_load + fc.n_rx_load, 0u);
	zassert_equal(op, 0u);
	zassert_equal(n_evs, 0);
}

static void refused_format(const struct radiant_pkt_format *f, const char *what)
{
	struct radiant_tx_req t = txreq(50000u);
	struct radiant_rx_req r = rxreq(50000u, 51000u, 0u);
	struct radiant_rx_filter flt = filt5;
	static const uint8_t big[64];
	uint32_t op = 0u;

	t.fmt = f;
	t.addr_len = f->addr_len;
	t.body = big;
	t.body_len = f->body_len;
	r.fmt = f;
	flt.addr_len = f->addr_len;
	r.filters = &flt;
	zassert_equal(radiant_radio_tx(&t, &op), RADIANT_RADIO_ENOTSUP, "tx: %s", what);
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_ENOTSUP, "rx: %s", what);
}

#define REFUSED(change)                                                                            \
	do {                                                                                       \
		struct radiant_pkt_format f = fmt5;                                                \
		f.change;                                                                          \
		refused_format(&f, #change);                                                       \
	} while (0)

ZTEST(radio_simple, test_formats_it_cannot_express_are_enotsup)
{
	REFUSED(phy = RADIANT_PHY_LR_CODED);
	REFUSED(len_mode = RADIANT_LEN_FROM_BODY);
	REFUSED(addr_len = 2u);
	REFUSED(addr_len = 6u);
	REFUSED(body_len = RS_FRAME_MAX - 1u);
	REFUSED(crc.width_bits = 0u);
	REFUSED(crc.width_bits = 24u);
	REFUSED(crc.poly = 0x8005u);
	REFUSED(crc.init = 0u);
	REFUSED(crc.xor_out = 0xFFFFu);
	REFUSED(crc.reflect_in = true);
	REFUSED(crc.reflect_out = true);
	REFUSED(crc.cover_addr = false);
	zassert_equal(fc.n_tx_load + fc.n_rx_load, 0u);
}

ZTEST(radio_simple, test_request_shapes_it_cannot_do_are_enotsup)
{
	struct radiant_rx_filter two[2] = {filt5, filt5};
	struct radiant_rx_filter flt = filt5;
	struct radiant_rx_req r = rxreq(50000u, 51000u, 0u);
	struct radiant_tx_req t = txreq(50000u);
	struct radiant_ed_req ed = {.rf_index_lo = 1, .rf_index_hi = 2, .dwell_us = 100,
				    .t_start = 50000u};
	uint32_t op = 0u;

	r.filters = two;
	r.n_filters = 2u;
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_ENOTSUP);
	r = rxreq(50000u, 51000u, 0u);
	r.filters = &flt;
	flt.wild_last = true;
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_ENOTSUP);
	flt = filt5;
	flt.addr_len = 4u;
	zassert_equal(radiant_radio_rx(&r, &op), RADIANT_RADIO_ENOTSUP);
	t.addr_len = 4u;
	zassert_equal(radiant_radio_tx(&t, &op), RADIANT_RADIO_ENOTSUP);
	t = txreq(50000u);
	t.body_len = BLEN - 1u;
	zassert_equal(radiant_radio_tx(&t, &op), RADIANT_RADIO_ENOTSUP);
	zassert_equal(radiant_radio_ed(&ed, &op), RADIANT_RADIO_ENOTSUP);
	zassert_equal(radiant_radio_held_until(), 0u);
	zassert_equal(n_evs, 0);
}

ZTEST(radio_simple, test_longest_and_shortest_frames_are_taken)
{
	static const uint8_t big[RS_FRAME_MAX];
	struct radiant_pkt_format f = fmt5;
	struct radiant_tx_req t = txreq(50000u);
	uint32_t op = 0u;

	f.body_len = RS_FRAME_MAX - 2u;
	f.addr_len = 3u;
	t.fmt = &f;
	t.addr_len = 3u;
	t.body = big;
	t.body_len = f.body_len;
	zassert_equal(radiant_radio_tx(&t, &op), 0);
	zassert_equal(fc.len, RS_FRAME_MAX);
	zassert_equal(fc.addr_len, 3u);
}

ZTEST(radio_simple, test_a_load_the_chip_refuses_arms_nothing)
{
	uint32_t op = 0u;

	fc.load_fail = true;
	zassert_equal(try_tx(50000u, &op), RADIANT_RADIO_ENOTSUP);
	zassert_equal(try_rx(50000u, 51000u, 0u, &op), RADIANT_RADIO_ENOTSUP);
	fc.load_fail = false;
	run_until(60000u);
	zassert_equal(n_evs, 0);
	zassert_equal(fc.n_tx_go + fc.n_rx_go, 0u);
	(void)arm_tx(80000u);
}

ZTEST(radio_simple, test_ed_and_refusals_leave_an_armed_operation_alone)
{
	uint32_t op = arm_tx(50000u);
	uint32_t other = 0u;

	zassert_equal(try_tx(70000u, &other), RADIANT_RADIO_EBUSY);
	zassert_equal(try_rx(70000u, 71000u, 0u, &other), RADIANT_RADIO_EBUSY);
	to_air_tx(50000u);
	zassert_equal(try_tx(70000u, &other), RADIANT_RADIO_EBUSY);
	zassert_equal(try_rx(70000u, 71000u, 0u, &other), RADIANT_RADIO_EBUSY);
	zassert_equal(fc.n_tx_load, 1u);
	zassert_equal(fc.n_rx_load, 0u);
	chip_tx_done();
	one_event(op, RADIANT_RADIO_STATUS_OK);
}

ZTEST(radio_simple, test_op_ids_rise_and_skip_zero)
{
	uint32_t a = arm_tx(50000u);
	uint32_t b;

	zassert_equal(radiant_radio_abort(), 0);
	b = arm_tx(60000u);
	zassert_true(b > a);
	zassert_equal(radiant_radio_abort(), 0);
	g.next_op = UINT32_MAX;
	b = arm_tx(70000u);
	zassert_not_equal(b, 0u);
}

/* ── Arm floor ────────────────────────────────────────────────────────── */

ZTEST(radio_simple, test_tx_late_arm_is_etime)
{
	uint32_t op = 0u;

	fc.step = 0u;
	zassert_equal(try_tx(fc.now + TXL + ARM_SLACK - 1u, &op), RADIANT_RADIO_ETIME);
	zassert_equal(try_tx(fc.now - 1u, &op), RADIANT_RADIO_ETIME);
	zassert_equal(try_tx(0u, &op), RADIANT_RADIO_ETIME);
	zassert_equal(fc.n_tx_load, 0u);
	zassert_equal(try_tx(fc.now + TXL + ARM_SLACK, &op), 0);
	fc.step = 1u;
	run_until(fc.now + ARM_SLACK);
	chip_tx_done();
	one_event(op, RADIANT_RADIO_STATUS_OK);
}

ZTEST(radio_simple, test_rx_late_arm_is_etime)
{
	uint32_t op = 0u;

	fc.step = 0u;
	zassert_equal(try_rx(fc.now + RXL + ARM_SLACK - 1u, fc.now + 5000u, 0u, &op),
		      RADIANT_RADIO_ETIME);
	/* Opened already, closing later: still unreachable. */
	zassert_equal(try_rx(fc.now - 1u, fc.now + 5000u, 0u, &op), RADIANT_RADIO_ETIME);
	zassert_equal(fc.n_rx_load, 0u);
	zassert_equal(try_rx(fc.now + RXL + ARM_SLACK, fc.now + 5000u, 0u, &op), 0);
}

/* ── Transmit ─────────────────────────────────────────────────────────── */

ZTEST(radio_simple, test_tx_trigger_instant_bytes_and_t_sync)
{
	static const uint8_t check[] = "123456789";
	uint8_t want[BLEN + 2u];
	uint16_t crc;
	uint32_t op;

	zassert_equal(ref_crc(0xFFFFu, check, 9u), 0x29B1u);
	zassert_equal(rs_crc16(0xFFFFu, check, 9u), 0x29B1u);
	op = arm_tx(50000u);
	zassert_equal(fc.rf_index, 57u);
	zassert_equal(fc.power.dbm, 4);
	zassert_equal(fc.addr_len, ALEN);
	zassert_mem_equal(fc.addr, filt5.addr, ALEN);
	crc = ref_crc(ref_crc(0xFFFFu, filt5.addr, ALEN), body_tx, BLEN);
	memcpy(want, body_tx, BLEN);
	want[BLEN] = (uint8_t)(crc >> 8);
	want[BLEN + 1u] = (uint8_t)crc;
	zassert_equal(fc.len, sizeof(want));
	zassert_mem_equal(fc.data, want, sizeof(want));

	zassert_true(fc.alarm_on);
	zassert_equal(fc.alarm_t, 50000u - TXL - RS_ISR_LEAD_US);
	to_air_tx(50000u);
	zassert_equal(fc.go_read, 50000u - TXL, "sent at %llu", fc.go_read);
	zassert_equal(n_evs, 0);
	chip_tx_done();
	one_event(op, RADIANT_RADIO_STATUS_OK);
	zassert_equal(evs[0].t_sync, 50000u);
	zassert_true(evs[0].exact);
	zassert_equal(rs_stats_get()->tx_ok, 1u);
}

ZTEST(radio_simple, test_tx_alarm_late_within_the_limit_is_sent)
{
	uint32_t op = arm_tx(50000u);

	fc.now = 50000u - TXL + RS_LATE_LIMIT_US;
	isr_alarm();
	zassert_equal(fc.n_tx_go, 1u);
	chip_tx_done();
	one_event(op, RADIANT_RADIO_STATUS_OK);
	zassert_equal(rs_stats_get()->late, 0u);
	zassert_equal(rs_stats_get()->late_max_us, RS_LATE_LIMIT_US);
}

ZTEST(radio_simple, test_late_tx_is_not_sent)
{
	uint32_t op = arm_tx(50000u);

	fc.now = 50000u - TXL + RS_LATE_LIMIT_US + 1u;
	isr_alarm();
	zassert_equal(fc.n_tx_go, 0u);
	one_event(op, RADIANT_RADIO_STATUS_FAILED);
	zassert_equal(evs[0].t_sync, 50000u);
	zassert_false(evs[0].exact);
	zassert_equal(rs_stats_get()->late, 1u);
	zassert_equal(rs_stats_get()->tx_failed, 1u);
	/* And the slot is free. */
	(void)arm_tx(80000u);
}

ZTEST(radio_simple, test_tx_the_chip_never_ends)
{
	uint32_t op = arm_tx(50000u);

	to_air_tx(50000u);
	run_until(50000u - TXL + RS_DONE_GUARD_US - 1u);
	zassert_equal(n_evs, 0);
	run_until(50000u - TXL + RS_DONE_GUARD_US);
	zassert_equal(fc.n_stop, 1u);
	one_event(op, RADIANT_RADIO_STATUS_FAILED);
	zassert_false(evs[0].exact);
	zassert_equal(rs_stats_get()->engine_lost, 1u);
	/* The end that was lost turns up after all. */
	chip_tx_done();
	zassert_equal(n_evs, 1);
	zassert_equal(rs_stats_get()->spurious, 1u);
}

/* ── Receive windows ──────────────────────────────────────────────────── */

ZTEST(radio_simple, test_rx_trigger_instant_span_and_empty_timeout)
{
	uint32_t op = arm_rx(50000u, 52000u, 0u);

	zassert_equal(fc.len, BLEN + 2u);
	zassert_mem_equal(fc.addr, filt5.addr, ALEN);
	zassert_equal(fc.alarm_t, 50000u - RXL - RS_ISR_LEAD_US);
	to_air_rx(50000u);
	zassert_equal(fc.n_rx_go, 1u);
	/* The span is from the trigger to the close and its margin. */
	zassert_within(fc.span[0], 2000u + RXL + RS_WIN_MARGIN_US, 2u);
	run_until(52000u + RS_WIN_MARGIN_US);
	zassert_equal(n_evs, 0);
	chip_rx_none();
	one_event(op, RADIANT_RADIO_STATUS_TIMEOUT);
	zassert_equal(evs[0].t_sync, 52000u);
	zassert_false(evs[0].exact);
	zassert_false(evs[0].has_body);
	zassert_false(evs[0].has_noise);
	zassert_false(evs[0].has_crc_rx);
}

ZTEST(radio_simple, test_a_good_frame_in_a_continuing_window)
{
	uint32_t op = arm_rx(50000u, 52000u, 0u);
	const uint8_t *f = air_frame(0x40, true);

	to_air_rx(50000u);
	run_until(50500u);
	chip_frame(f, 50400u);
	zassert_equal(n_evs, 1);
	zassert_equal(evs[0].status, RADIANT_RADIO_STATUS_OK);
	zassert_equal(evs[0].op, op);
	zassert_false(evs[0].terminal);
	zassert_equal(evs[0].t_sync, 50400u);
	zassert_true(evs[0].exact);
	zassert_equal(evs[0].body_len, BLEN);
	zassert_mem_equal(evs[0].body, f, BLEN);
	zassert_true(evs[0].has_rssi);
	zassert_equal(evs[0].rssi, -55);
	zassert_false(evs[0].has_crc_rx);
	zassert_equal(evs[0].filter_index, 0u);
	zassert_equal(evs[0].wild_value, 0u);
	zassert_equal(fc.run, RUN_RX, "the window goes on");

	run_until(51000u);
	chip_frame(air_frame(0x60, true), 50900u);
	zassert_equal(n_evs, 2);
	zassert_equal(evs[1].body[0], 0x60);
	run_until(52000u + RS_WIN_MARGIN_US);
	chip_rx_none();
	zassert_equal(n_evs, 3);
	zassert_equal(evs[2].status, RADIANT_RADIO_STATUS_TIMEOUT);
	zassert_equal(evs[2].t_sync, 52000u);
	all_ended();
}

ZTEST(radio_simple, test_stop_on_first_ends_at_the_good_frame)
{
	uint32_t op = arm_rx(50000u, 52000u, RADIANT_RX_STOP_ON_FIRST);

	to_air_rx(50000u);
	run_until(50500u);
	chip_frame(air_frame(1, true), 50400u);
	one_event(op, RADIANT_RADIO_STATUS_OK);
	zassert_true(evs[0].terminal);
	zassert_equal(fc.run, RUN_NONE);
	run_until(60000u);
	chip_rx_none();
	zassert_equal(n_evs, 1);
}

static void one_edge(uint64_t t_sync, bool inside)
{
	uint32_t op;

	before(NULL);
	op = arm_rx(50000u, 52000u, RADIANT_RX_STOP_ON_FIRST);
	to_air_rx(50000u);
	/* Heard just after its address, the frame's tail still inside the
	 * margin. */
	chip_frame(air_frame(1, true), t_sync);
	if (inside) {
		one_event(op, RADIANT_RADIO_STATUS_OK);
		zassert_equal(evs[0].t_sync, t_sync);
		zassert_equal(rs_stats_get()->window_drops, 0u);
	} else {
		zassert_equal(n_evs, 0, "delivered t_sync %llu", t_sync);
		zassert_equal(rs_stats_get()->window_drops, 1u);
		zassert_equal(fc.run, RUN_RX, "a dropped frame ended the window");
		run_until(52000u + RS_WIN_MARGIN_US);
		chip_rx_none();
		one_event(op, RADIANT_RADIO_STATUS_TIMEOUT);
	}
}

ZTEST(radio_simple, test_window_edges)
{
	one_edge(50000u, true);
	one_edge(52000u, true);
	one_edge(49999u, false);
	one_edge(52001u, false);
}

ZTEST(radio_simple, test_window_edges_in_a_continuing_window_with_crc_reports)
{
	uint32_t op = arm_rx(50000u, 52000u, RADIANT_RX_REPORT_CRC_FAIL);

	to_air_rx(50000u);
	chip_frame(air_frame(1, false), 49999u);
	chip_frame(air_frame(1, true), 52001u);
	zassert_equal(n_evs, 0);
	run_until(52000u + RS_WIN_MARGIN_US);
	chip_rx_none();
	one_event(op, RADIANT_RADIO_STATUS_TIMEOUT);
}

ZTEST(radio_simple, test_a_window_of_no_width)
{
	uint32_t op = arm_rx(50000u, 50000u, RADIANT_RX_STOP_ON_FIRST);

	to_air_rx(50000u);
	chip_frame(air_frame(1, true), 50000u);
	one_event(op, RADIANT_RADIO_STATUS_OK);
}

ZTEST(radio_simple, test_a_frame_dropped_past_the_margin_closes_the_window)
{
	uint32_t op = arm_rx(50000u, 52000u, 0u);

	to_air_rx(50000u);
	run_until(52100u);
	chip_frame(air_frame(1, true), 52050u);
	one_event(op, RADIANT_RADIO_STATUS_TIMEOUT);
	zassert_equal(evs[0].t_sync, 52000u);
}

ZTEST(radio_simple, test_crc_fail_is_silent_unless_asked_for)
{
	uint32_t op = arm_rx(50000u, 52000u, RADIANT_RX_STOP_ON_FIRST);

	to_air_rx(50000u);
	chip_frame(air_frame(1, false), 50400u);
	zassert_equal(n_evs, 0);
	zassert_equal(fc.run, RUN_RX);
	zassert_equal(rs_stats_get()->rx_crc_fail, 1u);
	chip_frame(air_frame(2, true), 50900u);
	one_event(op, RADIANT_RADIO_STATUS_OK);
}

ZTEST(radio_simple, test_crc_fail_reported_does_not_end_stop_on_first)
{
	uint32_t op = arm_rx(50000u, 52000u,
			     RADIANT_RX_STOP_ON_FIRST | RADIANT_RX_REPORT_CRC_FAIL);
	const uint8_t *f = air_frame(1, false);
	uint16_t on_air = (uint16_t)((f[BLEN] << 8) | f[BLEN + 1u]);

	to_air_rx(50000u);
	chip_frame(f, 50400u);
	zassert_equal(n_evs, 1);
	zassert_equal(evs[0].status, RADIANT_RADIO_STATUS_CRC_FAIL);
	zassert_false(evs[0].terminal);
	zassert_equal(evs[0].t_sync, 50400u);
	zassert_true(evs[0].has_crc_rx);
	zassert_equal(evs[0].crc_rx, on_air);
	zassert_equal(evs[0].body_len, BLEN);
	zassert_equal(fc.run, RUN_RX);
	chip_frame(air_frame(2, true), 50900u);
	zassert_equal(n_evs, 2);
	zassert_equal(evs[1].status, RADIANT_RADIO_STATUS_OK);
	zassert_equal(evs[1].op, op);
	all_ended();
}

ZTEST(radio_simple, test_a_bad_byte_anywhere_fails_the_crc)
{
	uint32_t op = arm_rx(50000u, 90000u, RADIANT_RX_REPORT_CRC_FAIL);
	uint8_t f[BLEN + 2u];

	to_air_rx(50000u);
	for (unsigned int i = 0; i < BLEN + 2u; i++) {
		memcpy(f, air_frame(7, true), sizeof(f));
		f[i] ^= 1u;
		chip_frame(f, 50400u + i * 200u);
		zassert_equal(evs[n_evs - 1].status, RADIANT_RADIO_STATUS_CRC_FAIL, "byte %u", i);
	}
	zassert_equal(radiant_radio_abort(), 0);
	zassert_equal(evs[n_evs - 1].op, op);
	all_ended();
}

ZTEST(radio_simple, test_a_window_longer_than_one_hardware_receive)
{
	const uint64_t open = 50000u, close = open + 1200000u;
	uint32_t op = arm_rx(open, close, 0u);
	uint64_t go;

	to_air_rx(open);
	zassert_equal(fc.span[0], RS_HW_RX_MAX_US);
	go = fc.go_read;
	run_until(go + RS_HW_RX_MAX_US);
	chip_rx_none();
	zassert_equal(fc.n_rx_go, 2u);
	zassert_equal(fc.span[1], RS_HW_RX_MAX_US);
	run_until(go + 2u * RS_HW_RX_MAX_US);
	chip_rx_none();
	zassert_equal(fc.n_rx_go, 3u);
	zassert_within(fc.span[2], close + RS_WIN_MARGIN_US - (go + 2u * RS_HW_RX_MAX_US), 4u);
	zassert_equal(n_evs, 0, "a chunk's end is no event");
	run_until(close + RS_WIN_MARGIN_US);
	chip_rx_none();
	one_event(op, RADIANT_RADIO_STATUS_TIMEOUT);
	zassert_equal(evs[0].t_sync, close);
	zassert_equal(rs_stats_get()->windows, 1u);
}

ZTEST(radio_simple, test_rx_the_chip_never_ends)
{
	uint32_t op = arm_rx(50000u, 52000u, 0u);
	uint64_t go;

	to_air_rx(50000u);
	go = fc.go_read;
	run_until(go + fc.span[0] + RS_DONE_GUARD_US - 1u);
	zassert_equal(n_evs, 0);
	run_until(go + fc.span[0] + RS_DONE_GUARD_US + 2u);
	zassert_equal(fc.n_stop, 1u);
	one_event(op, RADIANT_RADIO_STATUS_FAILED);
	zassert_equal(evs[0].t_sync, 52000u);
	zassert_false(evs[0].exact);
	zassert_equal(rs_stats_get()->engine_lost, 1u);
	(void)arm_rx(80000u, 81000u, 0u);
}

ZTEST(radio_simple, test_an_rx_alarm_after_the_close_times_out_without_listening)
{
	uint32_t op = arm_rx(50000u, 52000u, 0u);

	fc.now = 52000u + RS_WIN_MARGIN_US;
	isr_alarm();
	zassert_equal(fc.n_rx_go, 0u);
	one_event(op, RADIANT_RADIO_STATUS_TIMEOUT);
}

/* ── Alarms that come early ───────────────────────────────────────────── */

ZTEST(radio_simple, test_an_early_alarm_is_set_again_not_spun_out)
{
	uint32_t op = arm_tx(500000u);
	uint64_t t;

	fc.now = 100000u;
	t = fc.now;
	isr_alarm();
	zassert_true(fc.now - t < 10u, "spun %llu us", fc.now - t);
	zassert_equal(fc.n_tx_go, 0u);
	zassert_true(fc.alarm_on);
	zassert_equal(fc.alarm_t, 500000u - TXL - RS_ISR_LEAD_US);
	to_air_tx(500000u);
	zassert_equal(fc.go_read, 500000u - TXL);
	chip_tx_done();
	one_event(op, RADIANT_RADIO_STATUS_OK);
}

ZTEST(radio_simple, test_a_timer_of_short_reach_still_triggers_exactly)
{
	uint32_t op;

	fc.reach = 3000u;
	op = arm_tx(500000u);
	to_air_tx(500000u);
	zassert_equal(fc.go_read, 500000u - TXL);
	chip_tx_done();
	one_event(op, RADIANT_RADIO_STATUS_OK);
}

/*
 * The chip contract (radiant_radio_simple.h): rs_chip_alarm_at() "may come
 * early if t is out of the timer's reach". The guard alarm of a long receive
 * is such a t.
 */
ZTEST(radio_simple, test_an_early_alarm_on_air_is_not_a_lost_chip)
{
	uint32_t op;

	fc.reach = 100000u;
	op = arm_rx(50000u, 1050000u, 0u);
	to_air_rx(50000u);
	run_until(200000u);
	zassert_equal(rs_stats_get()->engine_lost, 0u, "given up %u us into a %u us receive",
		      (unsigned int)fc.reach, fc.span[0]);
	zassert_equal(n_evs, 0);
	ARG_UNUSED(op);
}

/* ── Abort and disable ────────────────────────────────────────────────── */

ZTEST(radio_simple, test_abort_when_idle)
{
	zassert_equal(radiant_radio_abort(), 0);
	zassert_equal(n_evs, 0);
	zassert_equal(fc.n_stop, 0u);
	zassert_equal(rs_stats_get()->aborts, 0u);
}

ZTEST(radio_simple, test_abort_armed)
{
	uint32_t op = arm_tx(50000u);

	zassert_equal(radiant_radio_abort(), 0);
	one_event(op, RADIANT_RADIO_STATUS_ABORTED);
	zassert_equal(evs[0].t_sync, 50000u);
	zassert_false(evs[0].exact);
	zassert_equal(fc.n_stop, 0u);
	zassert_equal(radiant_radio_abort(), 0);
	run_until(60000u);
	zassert_equal(fc.n_tx_go, 0u);
	zassert_equal(n_evs, 1);

	op = arm_rx(70000u, 71000u, 0u);
	zassert_equal(radiant_radio_abort(), 0);
	zassert_equal(n_evs, 2);
	zassert_equal(evs[1].status, RADIANT_RADIO_STATUS_ABORTED);
	zassert_equal(evs[1].t_sync, 71000u);
	zassert_false(evs[1].exact);
	run_until(80000u);
	zassert_equal(fc.n_rx_go, 0u);
	all_ended();
}

ZTEST(radio_simple, test_abort_on_air)
{
	uint32_t op = arm_tx(50000u);

	to_air_tx(50000u);
	zassert_equal(radiant_radio_abort(), 0);
	zassert_equal(fc.n_stop, 1u);
	one_event(op, RADIANT_RADIO_STATUS_ABORTED);
	run_until(60000u);
	zassert_equal(n_evs, 1);
	zassert_equal(rs_stats_get()->engine_lost, 0u);

	(void)arm_rx(70000u, 71000u, 0u);
	to_air_rx(70000u);
	zassert_equal(radiant_radio_abort(), 0);
	zassert_equal(fc.n_stop, 2u);
	zassert_equal(evs[1].status, RADIANT_RADIO_STATUS_ABORTED);
	run_until(80000u);
	zassert_equal(n_evs, 2);
	all_ended();
}

static int again_rc;
static uint32_t again_op;
static bool again_tx;

/* From a frame's callback: abort, then arm the next. */
static void abort_and_arm(const struct ev *e)
{
	int before_abort = n_evs;

	if (e->status != RADIANT_RADIO_STATUS_OK || e->is_tx) {
		return;
	}
	zassert_equal(radiant_radio_abort(), 0);
	/* The terminal has run already, nested. */
	zassert_equal(n_evs, before_abort + 1);
	zassert_equal(evs[n_evs - 1].status, RADIANT_RADIO_STATUS_ABORTED);
	zassert_equal(evs[n_evs - 1].op, e->op);
	zassert_equal(evs[n_evs - 1].depth, 2);
	zassert_false(evs[n_evs - 1].has_body);
	again_rc = again_tx ? try_tx(60000u, &again_op)
			    : try_rx(60000u, 61000u, RADIANT_RX_STOP_ON_FIRST, &again_op);
}

ZTEST(radio_simple, test_abort_from_the_rx_callback_and_arm_again)
{
	for (int tx = 0; tx < 2; tx++) {
		before(NULL);
		again_tx = tx != 0;
		on_event = abort_and_arm;
		(void)arm_rx(50000u, 52000u, 0u);
		to_air_rx(50000u);
		chip_frame(air_frame(1, true), 50400u);
		zassert_equal(again_rc, 0);
		zassert_equal(n_evs, 2);
		/* The old window is not started over on top of the new one. */
		zassert_equal(fc.n_rx_go, 1u);
		zassert_equal(fc.run, RUN_NONE);
		on_event = NULL;
		if (tx != 0) {
			to_air_tx(60000u);
			chip_tx_done();
		} else {
			to_air_rx(60000u);
			chip_frame(air_frame(2, true), 60400u);
		}
		zassert_equal(n_evs, 3);
		zassert_equal(evs[2].op, again_op);
		zassert_equal(evs[2].status, RADIANT_RADIO_STATUS_OK);
		all_ended();
	}
}

static void abort_only(const struct ev *e)
{
	if (e->status == RADIANT_RADIO_STATUS_OK) {
		zassert_equal(radiant_radio_abort(), 0);
	}
}

ZTEST(radio_simple, test_abort_from_the_rx_callback_alone)
{
	uint32_t op = arm_rx(50000u, 52000u, 0u);

	on_event = abort_only;
	to_air_rx(50000u);
	chip_frame(air_frame(1, true), 50400u);
	zassert_equal(n_evs, 2);
	zassert_equal(fc.n_rx_go, 1u);
	run_until(60000u);
	zassert_equal(n_evs, 2);
	zassert_equal(evs[1].op, op);
	all_ended();

	/* On a STOP_ON_FIRST window there is nothing left to abort. */
	(void)arm_rx(70000u, 72000u, RADIANT_RX_STOP_ON_FIRST);
	to_air_rx(70000u);
	chip_frame(air_frame(1, true), 70400u);
	zassert_equal(n_evs, 3);
	all_ended();
}

static int chain;

/* Each terminal arms the next: from the alarm, the chip and abort(). */
static void arm_from_terminal(const struct ev *e)
{
	uint32_t op = 0u;
	uint64_t t = fc.now + 10000u;

	if (!e->terminal || chain == 0) {
		return;
	}
	chain--;
	if (e->is_tx) {
		zassert_equal(try_rx(t, t + 1000u, 0u, &op), 0);
	} else {
		zassert_equal(try_tx(t, &op), 0);
	}
}

ZTEST(radio_simple, test_each_terminal_may_arm_the_next)
{
	on_event = arm_from_terminal;
	chain = 4;
	(void)arm_tx(50000u);
	to_air_tx(50000u);
	chip_tx_done();                 /* -> rx */
	run_until(fc.alarm_t);
	run_until(fc.now + RS_ISR_LEAD_US + 5u);
	zassert_equal(fc.run, RUN_RX);
	fc.now += 2000u;
	chip_rx_none();                 /* -> tx */
	zassert_equal(radiant_radio_abort(), 0); /* -> rx */
	zassert_equal(radiant_radio_abort(), 0); /* -> tx */
	run_until(fc.now + 20000u);     /* sent, never ended: FAILED */
	zassert_equal(n_evs, 5);
	zassert_equal(evs[4].status, RADIANT_RADIO_STATUS_FAILED);
	all_ended();
}

ZTEST(radio_simple, test_disable_with_an_operation_armed_or_on_air)
{
	uint32_t op = arm_tx(50000u);

	zassert_equal(radiant_radio_disable(), 0);
	one_event(op, RADIANT_RADIO_STATUS_ABORTED);
	zassert_equal(fc.n_disable, 1u);
	run_until(3000000u);
	zassert_equal(fc.n_tx_go, 0u);
	zassert_equal(n_evs, 1);
	zassert_true(fc.alarm_on, "the clock is left unread");

	zassert_equal(radiant_radio_enable(), 0);
	(void)arm_rx(fc.now + 10000u, fc.now + 12000u, 0u);
	run_until(fc.now + 10500u);
	zassert_equal(fc.run, RUN_RX);
	zassert_equal(radiant_radio_disable(), 0);
	zassert_equal(evs[1].status, RADIANT_RADIO_STATUS_ABORTED);
	zassert_equal(fc.n_disable, 2u);
	zassert_equal(n_evs, 2);
	all_ended();
}

static bool rearm_once;

static void rearm_on_abort(const struct ev *e)
{
	uint32_t op = 0u;

	if (rearm_once && e->status == RADIANT_RADIO_STATUS_ABORTED) {
		rearm_once = false;
		/* May be taken or refused; if taken it must still end. */
		(void)try_tx(fc.now + 10000u, &op);
	}
}

/*
 * A callback may arm (radiant_radio_hal.h, "A callback MAY"), and
 * radiant_radio_disable() aborts, delivers and powers down. Nothing may be
 * left armed on a radio that is off.
 */
ZTEST(radio_simple, test_disable_leaves_nothing_a_callback_armed)
{
	(void)arm_tx(50000u);
	rearm_once = true;
	on_event = rearm_on_abort;
	zassert_equal(radiant_radio_disable(), 0);
	all_ended();
}

/*
 * radiant_radio_abort() (radiant_radio_hal.h): "The caller may assume, on
 * return: ... the slot is free, so it may re-arm".
 */
ZTEST(radio_simple, test_the_slot_is_free_when_abort_returns)
{
	uint32_t op = 0u;

	(void)arm_rx(50000u, 52000u, 0u);
	to_air_rx(50000u);
	zassert_equal(radiant_radio_abort(), 0);
	zassert_equal(try_tx(60000u, &op), 0, "EBUSY after abort returned");
}

/* ── Stray events, time ───────────────────────────────────────────────── */

ZTEST(radio_simple, test_stray_chip_events)
{
	uint32_t op;

	/* Idle. */
	chip_tx_done();
	chip_rx_none();
	chip_frame(air_frame(1, true), fc.now);
	zassert_equal(n_evs, 0);
	zassert_equal(rs_stats_get()->spurious, 3u);
	/* Armed, not yet on the air. */
	op = arm_rx(50000u, 52000u, 0u);
	chip_tx_done();
	chip_rx_none();
	chip_frame(air_frame(1, true), 50000u);
	zassert_equal(n_evs, 0);
	zassert_equal(fc.n_rx_go, 0u);
	/* The other kind's end. */
	to_air_rx(50000u);
	fc.in_isr++;
	rs_on_tx_done();
	fc.in_isr--;
	zassert_equal(n_evs, 0);
	zassert_equal(rs_stats_get()->spurious, 7u);
	run_until(52030u);
	chip_rx_none();
	one_event(op, RADIANT_RADIO_STATUS_TIMEOUT);

	(void)arm_tx(70000u);
	to_air_tx(70000u);
	fc.in_isr++;
	rs_on_rx_none();
	rs_on_rx_frame(air_frame(1, true), 70000u, false, 0);
	fc.in_isr--;
	zassert_equal(n_evs, 1);
	chip_tx_done();
	zassert_equal(n_evs, 2);
	all_ended();
}

ZTEST(radio_simple, test_keepalive_while_idle)
{
	zassert_true(fc.alarm_on);
	zassert_within(fc.alarm_t, fc.now + RS_KEEPALIVE_US, 4u);
	for (int i = 0; i < 3; i++) {
		uint64_t t = fc.alarm_t;

		run_until(t);
		zassert_true(fc.alarm_on, "no next alarm");
		zassert_within(fc.alarm_t, t + RS_KEEPALIVE_US, 4u);
	}
	/* After an operation, too. */
	(void)arm_tx(fc.now + 10000u);
	zassert_equal(radiant_radio_abort(), 0);
	zassert_within(fc.alarm_t, fc.now + RS_KEEPALIVE_US, 4u);
	/* And with the radio off. */
	zassert_equal(radiant_radio_disable(), 0);
	run_until(fc.alarm_t);
	zassert_true(fc.alarm_on);
	zassert_equal(fc.n_tx_go + fc.n_rx_go, 0u);
}

ZTEST(radio_simple, test_a_clock_past_32_bits)
{
	const uint64_t wrap = 1ull << 32;
	uint32_t op;

	fc.now = wrap - 5000u;
	op = arm_tx(wrap + 50u);
	to_air_tx(wrap + 50u);
	zassert_equal(fc.go_read, wrap + 50u - TXL);
	chip_tx_done();
	one_event(op, RADIANT_RADIO_STATUS_OK);
	zassert_equal(evs[0].t_sync, wrap + 50u);

	fc.now = 2u * wrap - 3000u;
	(void)arm_rx(2u * wrap - 1000u, 2u * wrap + 1000u, 0u);
	to_air_rx(2u * wrap - 1000u);
	zassert_within(fc.span[0], 2000u + RXL + RS_WIN_MARGIN_US, 2u);
	run_until(2u * wrap + 100u);
	chip_frame(air_frame(1, true), 2u * wrap + 50u);
	zassert_equal(n_evs, 2);
	zassert_equal(evs[1].t_sync, 2u * wrap + 50u);
	run_until(2u * wrap + 1030u);
	chip_rx_none();
	zassert_equal(evs[2].status, RADIANT_RADIO_STATUS_TIMEOUT);
	zassert_equal(evs[2].t_sync, 2u * wrap + 1000u);
	all_ended();
}

/* rs_quiet_us(): how long a flash erase may stop the CPU. */
ZTEST(radio_simple, test_quiet_time)
{
	fc.step = 0u;
	zassert_equal(rs_quiet_us(), UINT32_MAX);
	(void)arm_tx(50000u);
	zassert_equal(rs_quiet_us(), 50000u - TXL - RS_ISR_LEAD_US - (uint32_t)fc.now);
	fc.now = 50000u - TXL - RS_ISR_LEAD_US - 1u;
	zassert_equal(rs_quiet_us(), 1u);
	fc.now++;
	zassert_equal(rs_quiet_us(), 0u);
	fc.step = 1u;
	to_air_tx(50000u);
	zassert_equal(rs_quiet_us(), 0u);
	chip_tx_done();
	zassert_equal(rs_quiet_us(), UINT32_MAX);
	zassert_equal(fc.locked, 0);
	all_ended();
}
