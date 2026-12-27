/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/equipment - one firmware for every kind of the Equipment Component
 * Service (docs/radiant-actuator.md): the kind-agnostic core
 * (radiant_act_core) on the kind eq_kind (src/kind_<x>.c), the component's
 * own RadiANT master channel, the stored records and the retained session.
 *
 * Provenance: this project's own specification; nothing here derives from
 * sdk-ant or an ANT+ document. Standard Zephyr application structure after
 * apps/bike_light.
 *
 * Contexts (eq_app.h): radiant's event thread runs radiant_ant_on_message(),
 * which copies each event into `evq` and returns; the `eq` thread takes
 * them in order, runs the core under `core_mutex`, and loads the radio after
 * it lets go. Between events it ticks the core every EQUIPMENT_TICK_MS.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/drivers/hwinfo.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#include "app_restart.h"
#include "eq_app.h"
#include "eq_evq.h"

LOG_MODULE_REGISTER(equipment, CONFIG_EQUIPMENT_LOG_LEVEL);

#define EQ_CH  0u
#define EQ_NET 0u

static K_MUTEX_DEFINE(core_mutex);
static struct eq_glue glue;
static struct eq_radio_counts counts;
static uint16_t devnum;

#if defined(CONFIG_EQUIPMENT_RETAINED_RAM)
/* Section 6: the session id and the last counter of each slot, kept through
 * a warm reset. __noinit: the C runtime leaves it as the last image left it,
 * and its check value tells a real block from power-up noise. Not used after
 * a crash or a hang (main()). */
static __noinit struct radiant_act_retained retained;
#endif

void eq_retain(void)
{
#if defined(CONFIG_EQUIPMENT_RETAINED_RAM)
	radiant_act_retain(&glue.core, &retained);
#endif
}

struct eq_glue *eq_lock(void)
{
	(void)k_mutex_lock(&core_mutex, K_FOREVER);
	return &glue;
}

void eq_unlock(void)
{
	(void)k_mutex_unlock(&core_mutex);
}

int64_t eq_now(void)
{
	return k_uptime_get();
}

const struct eq_radio_counts *eq_radio_counts(void)
{
	return &counts;
}

uint16_t eq_devnum(void)
{
	return devnum;
}

static uint32_t io_random(void *user, uint8_t bits)
{
	uint32_t v = 0;

	ARG_UNUSED(user);
	if (sys_csrand_get(&v, sizeof(v)) != 0) {
		/* No CSPRNG: refuse to run on a predictable session id. */
		k_panic();
	}
	return bits >= 32u ? v : (v & ((1u << bits) - 1u));
}

static uint16_t pick_devnum(void)
{
	uint8_t id[16];
	ssize_t n;
	uint16_t v = 0;

	if (CONFIG_EQUIPMENT_DEVICE_NUMBER != 0) {
		return (uint16_t)CONFIG_EQUIPMENT_DEVICE_NUMBER;
	}
	n = hwinfo_get_device_id(id, sizeof(id));
	for (ssize_t i = 0; i + 1 < n; i += 2) {
		v ^= (uint16_t)(id[i] | ((uint16_t)id[i + 1] << 8));
	}
	return v != 0u ? v : 1u;
}

/* ── The radio (EQUIPMENT_ANT) ──────────────────────────────────────────── */

enum ev_type {
	EV_TICK = 0,   /* eq_kick(): run the core now */
	EV_SLOT,       /* EVENT_TX: a slot went by */
	EV_XFER_END,   /* our burst ended (completed, or failed: `last` 1); `seq` 1: it
			* was on the air */
	EV_NEXT_BLOCK, /* the radio took the burst's first block */
	EV_FRAME,      /* an 8-byte frame from a controller */
	EV_BURST,      /* one packet of a controller's burst */
	EV_BURST_WAIT, /* eq_kind_burst_wait() is over */
};

struct ev {
	uint8_t type;
	uint8_t seq;
	uint8_t last;
	uint8_t data[8];
};

/* The end of a burst is never lost to frames (eq_evq.h), or it stays busy. */
EQ_EVQ_DEFINE(evq, struct ev, 32);

void eq_kick(void)
{
	struct ev e = { .type = EV_TICK };

	(void)eq_evq_put(&evq, &e, false); /* any event runs the core */
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	static bool on_air;     /* the burst with the radio: its first packet went out */
	struct ev e = { 0 };

	app_restart_radio_seen();
	if (!IS_ENABLED(CONFIG_EQUIPMENT_ANT) || msg == NULL || msg->data == NULL ||
	    msg->len < 1u) {
		return;
	}
	if (eq_kind.ant_message != NULL && eq_kind.ant_message(msg)) {
		return;                 /* the kind's own channel */
	}
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE &&
	    msg->data[1] == RADIANT_WIRE_MESG_EVENT_ID) {
		if (msg->data[0] != EQ_CH) {
			return;
		}
		switch (msg->data[2]) {
		case RADIANT_WIRE_EVENT_TX:
			e.type = EV_SLOT;
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_TX_START:
			on_air = true;
			return;
		case RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED:
		case RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED:
			e.type = EV_XFER_END;
			e.seq = on_air;
			on_air = false;
			e.last = msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED;
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_NEXT_DATA_BLOCK:
			e.type = EV_NEXT_BLOCK;
			break;
		default:
			return;
		}
	} else if (msg->len >= 9u &&
		   (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) == EQ_CH) {
		if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
		    msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) {
			e.type = EV_FRAME;
		} else if (msg->id == RADIANT_WIRE_MESG_BURST_DATA_ID) {
			e.type = EV_BURST;
			e.seq = (uint8_t)((msg->data[0] >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
					  RADIANT_WIRE_BURST_HEADER_SEQ_MASK);
			e.last = (msg->data[0] & RADIANT_WIRE_BURST_HEADER_LAST) != 0u;
		} else {
			return;
		}
		memcpy(e.data, &msg->data[1], 8u);
	} else {
		return;
	}
	if (!eq_evq_put(&evq, &e, e.type == EV_XFER_END || e.type == EV_NEXT_BLOCK)) {
		counts.queue_full++;
	}
}

#if defined(CONFIG_EQUIPMENT_ANT)

/* A kind's work items run the radio's scheduler. The real depth is checked on
 * the linked image (scripts/check_workq_stack.py). */
BUILD_ASSERT(CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE >= 4096,
	     "the system work queue's stack is too small for the radio");

static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45,
};

/* A tagged message: its two packets as one burst. The radio owns the blocks
 * from an accepted burst_tx() until the transfer's end (radiant_ant.h, the
 * buffer contract), so they are static and one burst is in flight at most.
 * Only the eq thread touches these. */
static uint8_t tx_blk[2][8];
static bool burst_busy;
static bool blk1_pending;
/* The tagged message in flight in tx_blk (a failed one may go again once,
 * radiant_act_tagged_failed()); false while the kind's burst or nothing is
 * in flight. */
static struct radiant_act_tx tagged_tx;
static bool tagged_inflight;
/* The last page the radio took. */
static struct radiant_act_tx page_tx;

#if defined(CONFIG_EQUIPMENT_KIND_BURST)
/* The kind's 3-packet burst (eq_kind_burst_take()): the radio owns the
 * blocks until the transfer ends, as tx_blk; kb_next is the next block to
 * hand over (3: all given), the rest after NEXT_DATA_BLOCK. */
static uint8_t kb_blk[24];
static uint8_t kb_next = 3u;
static bool kb_inflight;         /* the burst with the radio is the kind's */

static void kb_feed(void)
{
	while (kb_next < 3u) {
		uint8_t seg = kb_next == 0u ? RADIANT_ANT_BURST_SEGMENT_START
			      : kb_next == 2u ? RADIANT_ANT_BURST_SEGMENT_END
					      : RADIANT_ANT_BURST_SEGMENT_CONTINUE;

		if (radiant_ant_burst_tx(EQ_CH, 8u, &kb_blk[8u * kb_next], seg) != 0) {
			if (kb_next == 0u) {
				counts.load_refused++;
				burst_busy = false;
				kb_inflight = false;
				kb_next = 3u;
			}
			return;
		}
		if (kb_next == 0u) {
			counts.loaded++;
		}
		kb_next++;
	}
}

static void kb_wait_fn(struct k_timer *t)
{
	struct ev e = { .type = EV_BURST_WAIT };

	ARG_UNUSED(t);
	(void)eq_evq_put(&evq, &e, true);
}

static K_TIMER_DEFINE(kb_wait, kb_wait_fn, NULL);

/* A slot: the kind's burst if it has one (under the lock). */
static bool kb_slot(int64_t now)
{
	int32_t wait;

	if (burst_busy) {
		return false;
	}
	if (!eq_kind_burst_take(now, kb_blk)) {
		/* at the standby rate every slot is a kept one */
		wait = glue.every > 1u ? -1 : eq_kind_burst_wait(now);
		if (wait >= 0) {
			k_timer_start(&kb_wait, K_MSEC(wait), K_NO_WAIT);
		}
		return false;
	}
	k_timer_stop(&kb_wait);
	radiant_act_advance(&glue.core, now);
	return true;
}
#endif

#if defined(CONFIG_EQUIPMENT_SHIFTING_RELAY) && defined(CONFIG_EQUIPMENT_KIND_BURST)
/* A slot: the kind's page if it has one (under the lock). */
static bool page_slot(int64_t now, struct radiant_act_tx *tx)
{
	if (!eq_kind_page_take(now, tx->packets[0])) {
		return false;
	}
	tx->npackets = 1u;
	tx->page = tx->packets[0][0];
	tx->tagged_to = 0xFFu;
	tx->counter = 0u;
	radiant_act_advance(&glue.core, now);
	return true;
}
#else
static bool page_slot(int64_t now, struct radiant_act_tx *tx)
{
	ARG_UNUSED(now);
	ARG_UNUSED(tx);
	return false;
}
#endif /* CONFIG_EQUIPMENT_SHIFTING_RELAY && CONFIG_EQUIPMENT_KIND_BURST */

static void load(const struct radiant_act_tx *tx)
{
	int rc;

	if (tx->npackets == 1u) {
		rc = radiant_ant_broadcast_message_tx(EQ_CH, 8u, (uint8_t *)tx->packets[0]);
	} else if (tx->npackets == 2u && !burst_busy) {
		memcpy(tx_blk, tx->packets, sizeof(tx_blk));
		rc = radiant_ant_burst_tx(EQ_CH, 8u, tx_blk[0], RADIANT_ANT_BURST_SEGMENT_START);
		if (rc == 0) {
			burst_busy = true;
			tagged_tx = *tx;
			tagged_inflight = true;
			rc = radiant_ant_burst_tx(EQ_CH, 8u, tx_blk[1],
						  RADIANT_ANT_BURST_SEGMENT_END);
			if (rc == RADIANT_WIRE_TRANSFER_IN_PROGRESS) {
				blk1_pending = true; /* after NEXT_DATA_BLOCK */
				rc = 0;
			}
		}
	} else {
		rc = -EBUSY;
	}
	if (rc == 0) {
		if (tx->npackets == 1u) {
			page_tx = *tx;
		}
		counts.loaded++;
	} else {
		counts.load_refused++;
	}
}

static int open_channel(void)
{
	struct radiant_act_tx tx;
	bool have;
	int rc;

	rc = radiant_ant_init();
	if (rc == 0) {
		rc = radiant_ant_network_address_set(EQ_NET, ant_plus_key);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_assign(EQ_CH, RADIANT_WIRE_CHANNEL_TYPE_MASTER, EQ_NET, 0u);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_id_set(EQ_CH, devnum, glue.core.device_type,
						EQ_TRANS_TYPE);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(EQ_CH, glue.period);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(EQ_CH, EQ_RF_CHANNEL);
	}
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	if (rc == 0 && glue.grid) {
		/* 120 Hz while awake: two of these on one frequency must not
		 * stay side by side */
		rc = radiant_ant_fast_offset_set(EQ_CH, true);
	}
#endif
	if (rc == 0) {
		rc = radiant_ant_channel_open(EQ_CH);
	}
	if (rc != 0) {
		return rc;
	}
	/* The first payload once it is open (a write before is refused). */
	(void)eq_lock();
	have = eq_glue_slot(&glue, k_uptime_get(), &tx);
	eq_unlock();
	if (have) {
		load(&tx);
	}
	return 0;
}

static void set_every(uint8_t want)
{
#if defined(CONFIG_RADIANT_MASTER_STANDBY)
	if (radiant_ant_master_slot_every_set(EQ_CH, want) == 0) {
		(void)eq_lock();
		eq_glue_set_every(&glue, want);
		eq_unlock();
		counts.every_set++;
	}
#else
	ARG_UNUSED(want);
#endif
}

#else

static bool page_slot(int64_t now, struct radiant_act_tx *tx)
{
	ARG_UNUSED(now);
	ARG_UNUSED(tx);
	return false;
}

#endif /* CONFIG_EQUIPMENT_ANT */

#if defined(CONFIG_EQUIPMENT_BATTERY)
/* The default battery source: none (-ENOTSUP, eq_kind.h). A kind or the
 * board that measures one overrides it. */
__weak int eq_battery_percent(void)
{
	return -ENOTSUP;
}
#endif

static void eq_thread_fn(void *a, void *b, void *c)
{
#if defined(CONFIG_EQUIPMENT_BATTERY)
	int64_t battery_next = 0;
#endif

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		struct ev e;
		struct radiant_act_tx tx;
		struct radiant_act_proc *p = NULL;
		bool have = false;
		bool unsent = false;
		uint8_t want;
		uint8_t now_every;
		int64_t now;
#if defined(CONFIG_EQUIPMENT_KIND_BURST)
		bool kb = false;
#endif
		/* late_have: this thread's own (eq_glue_late()) */
		int rc = eq_evq_get(&evq, &e,
				    K_MSEC(glue.late_have
						   ? MIN(EQ_GLUE_LATE_MS,
							 CONFIG_EQUIPMENT_TICK_MS)
						   : CONFIG_EQUIPMENT_TICK_MS));
#if defined(CONFIG_EQUIPMENT_BATTERY)
		int battery = -ENOTSUP;
		bool battery_read;
#endif

		now = k_uptime_get();
		app_restart_alive(now, IS_ENABLED(CONFIG_EQUIPMENT_ANT));
#if defined(CONFIG_EQUIPMENT_BATTERY)
		battery_read = now >= battery_next;
		if (battery_read) {
			/* outside the lock: the source may sleep on an ADC */
			battery_next = now + CONFIG_EQUIPMENT_BATTERY_MS;
			battery = eq_battery_percent();
		}
#endif
		(void)eq_lock();
#if defined(CONFIG_EQUIPMENT_BATTERY)
		if (battery_read) {
			(void)eq_glue_battery(&glue, battery);
		}
#endif
		if (rc != 0) {
			e.type = EV_TICK;
		}
		switch (e.type) {
		case EV_SLOT:
			counts.slot_events++;
#if defined(CONFIG_EQUIPMENT_KIND_BURST)
			kb = kb_slot(now);
			if (kb) {
				break;
			}
#endif
			have = page_slot(now, &tx) || eq_glue_slot(&glue, now, &tx);
			break;
		case EV_XFER_END:
#if defined(CONFIG_EQUIPMENT_ANT)
			burst_busy = false;
			blk1_pending = false;
			unsent = tagged_inflight && e.last != 0u && e.seq == 0u;
			if (unsent) {
				/* below, once the next slot is filled */
			} else if (tagged_inflight && e.last != 0u) {
				/* a terminal answer goes again, once */
				(void)eq_glue_tagged_failed(&glue, &tagged_tx);
			} else if (tagged_inflight) {
				eq_glue_tagged_done(&glue, now, &tagged_tx);
			}
			tagged_inflight = false;
#endif
#if defined(CONFIG_EQUIPMENT_KIND_BURST)
			kb_next = 3u;
			if (kb_inflight) {
				kb_inflight = false;
				eq_kind_burst_done(now, e.last == 0u);
			}
#endif
			counts.slot_events++;
#if defined(CONFIG_EQUIPMENT_KIND_BURST)
			kb = kb_slot(now);
			if (kb) {
				break;
			}
#endif
			have = page_slot(now, &tx) || eq_glue_slot(&glue, now, &tx);
			break;
#if defined(CONFIG_EQUIPMENT_KIND_BURST)
		case EV_BURST_WAIT:
			/* no slot went by: the payload loaded stays */
			kb = glue.every == 1u && kb_slot(now);
			break;
#endif
		case EV_FRAME:
			p = eq_glue_frame(&glue, now, e.data);
			break;
		case EV_BURST:
			p = eq_glue_burst(&glue, now, e.seq, e.last != 0u, e.data);
			break;
		case EV_NEXT_BLOCK:
		case EV_TICK:
		default:
			radiant_act_advance(&glue.core, now);
			break;
		}
#if defined(CONFIG_EQUIPMENT_ANT)
		if (unsent) {
			/* The radio was refused the slot, and can be asked for the same
			 * one again right now: a page goes there, no other answer, and
			 * the answers with the slot after it. When there is no new page,
			 * the last one is written again: eq_glue_late() only watches
			 * over a slot that has one, and without it the beacon stayed
			 * away for up to 0.8 s. */
			if (have && tx.npackets == 2u) {
				(void)radiant_act_tagged_back(&glue.core, &tx);
				tx = page_tx;
			}
			(void)radiant_act_tagged_unsent(&glue.core, &tagged_tx);
		}
#endif
		if (p != NULL) {
			/* A command ran: the slot's last counter moved. */
			eq_retain();
		}
		want = eq_glue_every(&glue);
		now_every = glue.every;
#if defined(CONFIG_EQUIPMENT_KIND_BURST)
		if (now_every > 1u && want == 1u && !have && !kb && !burst_busy) {
			/* A wake: a forwarded command goes out from the first slot
			 * on, in place of the page loaded in standby. A member that
			 * is searching finds this component by that slot. The page
			 * does not tell it that this component is awake, so it
			 * listened at that place of the grid 250 ms later, for up to
			 * 2 s. A second master of this component (the 0x22 leader)
			 * can have that slot each time. */
			have = page_slot(now, &tx);
		}
#endif
		eq_unlock();

#if defined(CONFIG_EQUIPMENT_ANT)
		if (e.type == EV_NEXT_BLOCK && blk1_pending) {
			if (radiant_ant_burst_tx(EQ_CH, 8u, tx_blk[1],
						 RADIANT_ANT_BURST_SEGMENT_END) == 0) {
				blk1_pending = false;
			}
		}
#if defined(CONFIG_EQUIPMENT_KIND_BURST)
		if (e.type == EV_NEXT_BLOCK) {
			kb_feed();
		}
		if (kb) {
			burst_busy = true;
			kb_inflight = true;
			kb_next = 0u;
			kb_feed();
			/* Refused, as the channel is receiving: a page loaded before
			 * is still the next one, and eq_glue_late() watches it. */
			kb = kb_inflight;
			if (!kb && e.type != EV_BURST_WAIT && page_tx.npackets == 1u) {
				/* A slot went by, and this one has nothing: the last
				 * page is written again, as after an unsent answer. */
				tx = page_tx;
				have = true;
			}
		}
#endif
		if (have) {
			load(&tx);
		}
#if defined(CONFIG_EQUIPMENT_KIND_BURST)
		if (kb || have || e.type == EV_SLOT || e.type == EV_XFER_END) {
			eq_glue_loaded(&glue, now, have && tx.npackets == 1u
							   ? tx.packets[0]
							   : NULL);
		} else {
			uint8_t page[8];

			if (eq_glue_late(&glue, now, page)) {
				(void)radiant_ant_broadcast_message_tx(EQ_CH, 8u, page);
			}
		}
#endif
		if (want != now_every) {
			set_every(want);
		}
#else
		ARG_UNUSED(have);
		ARG_UNUSED(want);
		ARG_UNUSED(now_every);
#endif
	}
}

K_THREAD_DEFINE(eq_thread, 4096, eq_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(2), 0,
		SYS_FOREVER_MS);

int main(void)
{
	struct radiant_act_config cfg;
	struct radiant_act_io io = { .user = NULL, .random = io_random };
	bool fault;
	int rc;

	fault = app_restart_begin();
	/* After repeated crashes: still, under the lock, so that no `eq` command
	 * but `eq status` and `eq uf2` reaches a core that has not started. */
	(void)eq_lock();
	app_restart_wait();
	eq_unlock();

	devnum = pick_devnum();
	eq_glue_config(&eq_kind, &cfg);
	cfg.devnum = devnum;
	cfg.has_radiant = IS_ENABLED(CONFIG_EQUIPMENT_ANT);
	cfg.has_ble = false;
#if defined(CONFIG_EQUIPMENT_BLE)
	cfg.has_ble = eq_ble_init() == 0;
#endif
	cfg.retains_ram = IS_ENABLED(CONFIG_EQUIPMENT_RETAINED_RAM);
#if defined(CONFIG_EQUIPMENT_SETTINGS)
	io.nvm_write = eq_store_note;
	io.pair_scalar = eq_store_pair_scalar;
	rc = eq_store_load(&cfg);
	if (rc != 0) {
		LOG_WRN("settings: load %d, starting unpaired", rc);
	}
#endif
	if (!cfg.has_radiant && !cfg.has_ble) {
		LOG_WRN("no transport: build with ant.conf, ble.conf or dual.conf");
	}

	(void)eq_lock();
	rc = eq_glue_init(&glue, &eq_kind, &cfg, &io, k_uptime_get());
	if (rc == 0) {
#if defined(CONFIG_EQUIPMENT_SETTINGS)
		eq_store_apply(&glue.core);
#endif
#if defined(CONFIG_EQUIPMENT_RETAINED_RAM)
		counts.resumed = eq_glue_restart(&glue, &retained, fault) ? 1u : 0u;
		radiant_act_retain(&glue.core, &retained);
#endif
		if (eq_kind.init != NULL) {
			rc = eq_kind.init(&glue.core);
		}
	}
	eq_unlock();
	if (rc != 0) {
		LOG_ERR("%s: start failed (%d), staying off the air", eq_kind.name, rc);
		app_restart_idle();
		return 0;
	}
#if defined(CONFIG_EQUIPMENT_SETTINGS)
	if (eq_store_reset_due()) {
		(void)eq_reset_finish();
	}
#endif

#if defined(CONFIG_EQUIPMENT_ANT)
	rc = open_channel();
	if (rc != 0) {
		LOG_ERR("RadiANT channel refused (0x%02x)", rc);
		app_restart_idle();
		return 0;
	}
	if (eq_kind.ant_opened != NULL) {
		eq_kind.ant_opened();
	}
#endif
#if defined(CONFIG_EQUIPMENT_BLE)
	if (cfg.has_ble && eq_ble_start(&glue) != 0) {
		/* no service: the core must not declare one (page 49, beacon) */
		(void)eq_lock();
		eq_glue_ble_down(&glue);
		eq_unlock();
		LOG_ERR("BLE: the service did not start, BLE not declared");
	}
#endif
	k_thread_start(eq_thread);
#if defined(CONFIG_EQUIPMENT_BUTTON)
	eq_button_start();
#endif
	LOG_INF("equipment: kind %s (%u), device type 0x%02x #%u, period %u%s, session %08x%s",
		eq_kind.name, eq_kind.kind, glue.core.device_type, devnum, glue.period,
		glue.grid ? " (standby grid)" : "", glue.core.session_id,
		counts.resumed ? " (resumed)" : "");
	return 0;
}
