/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rd_link.c - an HR-RD strap's running dynamics, on a channel linked to its
 * heart-rate binding (CONFIG_ANT_DONGLE_RD_LINK).
 *
 * An HR-RD strap (D00001679 Rev 1.1 section 4.2; a Garmin HRM-Pro is one)
 * sends running dynamics on a SECOND channel: device type 0x1E, period 8070,
 * the heart-rate channel's device number, on one of four frequencies that
 * heart-rate page 4 byte [1] names (1 = 2403, 2 = 2439, 3 = 2475,
 * 4 = 2461 MHz; 0 = RD capable but closed; anything else = not an RD strap).
 * No discovery row can find it - wrong period, wrong frequency, and a
 * wildcard search there would take any strap's - so this file follows ONE
 * paired heart-rate source to it, on one channel reserved just below the self
 * channels (ANT_BRIDGE_RD_LINK_CHANNEL).
 *
 * WHERE TO LISTEN is radiant_profile_rd_hunt's decision (pure, tested in
 * radiant/tests): byte [1]'s frequency when it names one; closed when it says
 * not-RD; otherwise a step through the four, because on the bench the
 * HRM-Pro moved its RD channel and sent no page 4 at all for minutes while a
 * watch led (docs/evidence/device-profiles/rd-hrm-pro-onair-2026-12-11.md).
 * The slave searches with the strap's device number and type 0x1E, any
 * transmission type (the HRM-Pro reuses its heart-rate one; the profile says
 * 1), so it can only ever acquire that strap's RD channel.
 *
 * RECEIVE ONLY by default: nothing here transmits unless
 * CONFIG_ANT_DONGLE_RD_REQUEST, which adds the active display of Fig 4-6
 * (radiant_profile_rd_hrrd): page 0x4A only when this strap's own page 4
 * said byte [1] = 0; page 70 and the 1 Hz ping only while it names a
 * frequency (1-4).
 *
 * The RD source is a binding of its own (rx_tap.c's 0x1E arm decodes it),
 * labelled like its heart-rate parent, and never stored: it is derived again
 * whenever the parent is paired. It goes when the parent goes.
 *
 * CONTEXTS. rd_link_on_hr_page() and rd_link_on_event() run on the RX tap
 * (radiant's event thread) and only copy into atomics and one small mailbox.
 * Everything else, and every radiant_ant_* call, is rd_link_poll() on
 * self_channels.c's polling thread, once a second.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#if defined(CONFIG_HWINFO)
#include <zephyr/drivers/hwinfo.h>
#endif

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>
#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_profile_rd.h>
#include <radiant/radiant_profile_rd_session.h>

#include "ant_serial_bridge.h"
#include "bridge_app.h"
#include "rd_link.h"

LOG_MODULE_REGISTER(rd_link, LOG_LEVEL_INF);

#define LINK_CH      ((uint8_t)ANT_BRIDGE_RD_LINK_CHANNEL)
#define LINK_NETWORK 0u /* self_channels.c's SELF_NETWORK: the ANT+ key */
#define HR_TYPE      0x78u
#define NO_CHANNEL   0xFFu

#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
BUILD_ASSERT(CONFIG_ANT_DONGLE_RD_RF == RADIANT_PROFILE_RD_RF_2403 ||
	     CONFIG_ANT_DONGLE_RD_RF == RADIANT_PROFILE_RD_RF_2439 ||
	     CONFIG_ANT_DONGLE_RD_RF == RADIANT_PROFILE_RD_RF_2461 ||
	     CONFIG_ANT_DONGLE_RD_RF == RADIANT_PROFILE_RD_RF_2475,
	     "CONFIG_ANT_DONGLE_RD_RF must be 3, 39, 61 or 75");
#endif

/* ── What the tap copies ──────────────────────────────────────────────── */

/*
 * Page 4 byte [1] per heart-rate source: bit 31 "seen", bits 8-30 a count of
 * page 4s (so the poll can tell a fresh one from the same one), bits 0-7 the
 * byte. One writer, the tap; read by the poll.
 */
#define B1_SEEN 0x80000000u
static atomic_t hr_byte1[RADIANT_BINDING_MAX];

/* The parent's channel, for the tap's event filter; NO_CHANNEL when none. */
static atomic_t parent_ch_tap = ATOMIC_INIT(NO_CHANNEL);
static atomic_t parent_src_tap = ATOMIC_INIT((atomic_val_t)RADIANT_BINDING_NONE);

#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
static struct k_spinlock mb_lock;
static uint8_t mb_reply[8];
static bool    mb_reply_pending;
/* 0 none, 1 acknowledged, 2 failed: the page 0x4A transfer's outcome. */
static atomic_t mb_tx_result;
#endif

void rd_link_on_hr_page(uint32_t source, uint8_t page, const uint8_t *body)
{
	if (source >= RADIANT_BINDING_MAX || body == NULL) {
		return;
	}
	if (page == 0x04u) {
		uint32_t old = (uint32_t)atomic_get(&hr_byte1[source]);
		uint32_t seq = ((old >> 8) + 1u) & 0x7FFFFFu;

		(void)atomic_set(&hr_byte1[source],
				 (atomic_val_t)(B1_SEEN | (seq << 8) | body[1]));
		return;
	}
#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
	if (page == RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL &&
	    source == (uint32_t)atomic_get(&parent_src_tap)) {
		k_spinlock_key_t key = k_spin_lock(&mb_lock);

		memcpy(mb_reply, body, sizeof(mb_reply));
		mb_reply_pending = true;
		k_spin_unlock(&mb_lock, key);
	}
#endif
}

void rd_link_source_bound(uint32_t source)
{
	if (source < RADIANT_BINDING_MAX) {
		(void)atomic_set(&hr_byte1[source], 0);
	}
}

void rd_link_on_event(const struct radiant_ant_msg *msg)
{
#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
	/* data[0] channel, data[2] the code. The transfer outcomes are only
	 * ever events, so the code alone identifies them. */
	if (msg->len >= 3u &&
	    msg->data[0] == (uint8_t)atomic_get(&parent_ch_tap)) {
		if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED) {
			(void)atomic_set(&mb_tx_result, 1);
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED) {
			(void)atomic_set(&mb_tx_result, 2);
		}
	}
#else
	ARG_UNUSED(msg);
#endif
}

/* ── The poll's state (polling thread only) ───────────────────────────── */

static uint32_t parent = RADIANT_BINDING_NONE;
static uint8_t  parent_ch = NO_CHANNEL;
static uint16_t parent_devnum;
static uint32_t fed_seq;
static uint32_t rd_source = RADIANT_BINDING_NONE;
static struct radiant_profile_rd_hunt hunt;
#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
static struct radiant_profile_rd_hrrd disp;
static bool disp_ok;
#endif

static bool     owned;      /* we assigned LINK_CH in generation owned_gen */
static uint32_t owned_gen;
static uint8_t  tuned;      /* the frequency the open search is on, or 0 */
static bool     refusal_logged;

/* A byte [1] that says "not an RD strap": seen, and neither 0 nor 1-4. */
static bool says_not_rd(uint32_t source)
{
	uint32_t v = (uint32_t)atomic_get(&hr_byte1[source]);
	uint8_t b1 = (uint8_t)(v & 0xFFu);

	return (v & B1_SEEN) != 0u && b1 != RADIANT_PROFILE_RD_RF_ENUM_INVALID &&
	       radiant_profile_rd_rf_enum_index(b1) == 0u;
}

/* The self channel `source` is bound to, or NO_CHANNEL. */
static uint8_t channel_of(uint32_t source)
{
	for (int ch = ANT_BRIDGE_SELF_CHANNEL_TOP; ch > (int)LINK_CH; ch--) {
		if (ant_bridge_channel_source((uint8_t)ch) == source) {
			return (uint8_t)ch;
		}
	}
	return NO_CHANNEL;
}

static uint32_t leader_id_24(void)
{
	uint32_t id = 0u;
#if defined(CONFIG_HWINFO)
	uint8_t buf[8];
	ssize_t n = hwinfo_get_device_id(buf, sizeof(buf));

	for (ssize_t i = 0; i < n; i++) {
		id ^= (uint32_t)buf[i] << (8u * ((uint32_t)i % 3u));
	}
	id &= 0xFFFFFFu;
#endif
	/* Never 0: the strap's "reset" leader (MD_HRR_002). */
	return (id != 0u) ? id : 0x00A5D1u;
}

static void radio_close(void)
{
	(void)radiant_ant_channel_close(LINK_CH);
	tuned = 0u;
}

static void unbind_rd(void)
{
	if (rd_source == RADIANT_BINDING_NONE) {
		return;
	}
	ant_bridge_channel_unbind(LINK_CH);
	(void)radiant_binding_unbind(rd_source);
	radiant_bridge_binding_changed(rd_source, NULL);
	LOG_INF("running dynamics source %u released", rd_source);
	rd_source = RADIANT_BINDING_NONE;
}

static void drop_parent(const char *why)
{
	if (parent == RADIANT_BINDING_NONE) {
		return;
	}
	LOG_INF("RD link: stop following source %u (%s)", parent, why);
	(void)atomic_set(&parent_ch_tap, NO_CHANNEL);
	(void)atomic_set(&parent_src_tap, (atomic_val_t)RADIANT_BINDING_NONE);
	if (owned && tuned != 0u) {
		radio_close();
	}
	unbind_rd();
	parent = RADIANT_BINDING_NONE;
	parent_ch = NO_CHANNEL;
}

/* Follow the first paired heart-rate strap that has not said it is not an RD
 * strap. One link, so a second RD strap waits for the first to go. */
static void pick_parent(void)
{
	for (int ch = ANT_BRIDGE_SELF_CHANNEL_TOP; ch > (int)LINK_CH; ch--) {
		uint32_t s = ant_bridge_channel_source((uint8_t)ch);
		const struct radiant_binding *b;

		if (s == RADIANT_BINDING_NONE || s >= RADIANT_BINDING_MAX) {
			continue;
		}
		b = radiant_binding_get(s);
		if (b == NULL || b->devtype != HR_TYPE ||
		    b->transport != RADIANT_BINDING_TRANSPORT_ANT || says_not_rd(s)) {
			continue;
		}
		parent = s;
		parent_ch = (uint8_t)ch;
		parent_devnum = b->devnum;
		fed_seq = 0u;
		radiant_profile_rd_hunt_init(&hunt);
#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
		{
			struct radiant_profile_rd_hrrd_cfg cfg = {
				.passive = false,
				.leader_24 = leader_id_24(),
				.rf_freq = CONFIG_ANT_DONGLE_RD_RF,
			};

			disp_ok = radiant_profile_rd_hrrd_init(&disp, &cfg) == 0;
			(void)atomic_set(&mb_tx_result, 0);
			k_spinlock_key_t key = k_spin_lock(&mb_lock);

			mb_reply_pending = false;
			k_spin_unlock(&mb_lock, key);
		}
#endif
		(void)atomic_set(&parent_src_tap, (atomic_val_t)s);
		(void)atomic_set(&parent_ch_tap, (atomic_val_t)ch);
		LOG_INF("RD link: following heart rate source %u (device %u, "
			"channel %u)", s, parent_devnum, ch);
		return;
	}
}

#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
static void do_action(const struct radiant_profile_rd_hrrd_action *a, bool tracking,
		      uint32_t now)
{
	radiant_ant_err_t rc;

	switch (a->kind) {
	case RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD:
		/* Only this transfer's outcome may reach the session. */
		(void)atomic_set(&mb_tx_result, 0);
		rc = radiant_ant_acknowledge_message_tx(parent_ch, 8u, a->body);
		LOG_INF("RD link: asking device %u for running dynamics on RF %u (%d)",
			parent_devnum, CONFIG_ANT_DONGLE_RD_RF, (int)rc);
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			radiant_profile_rd_hrrd_on_open_cmd_result(&disp, false, now);
		}
		break;
	case RADIANT_PROFILE_RD_HRRD_REQUEST_4A:
		/* D00001679 6.10.1: page 70 goes acknowledged (the reply comes
		 * back broadcast). Its result lands while the session is in
		 * VERIFY, which ignores transfer results. */
		(void)radiant_ant_acknowledge_message_tx(parent_ch, 8u, a->body);
		break;
	case RADIANT_PROFILE_RD_HRRD_PING:
		if (tracking) {
			(void)radiant_ant_broadcast_message_tx(LINK_CH, 8u, a->body);
		}
		break;
	default:
		/* OPEN/CLOSE_RD_SLAVE: disp.rd_freq carries them into want. */
		break;
	}
}
#endif

/* Bring LINK_CH to `want` (0 = closed). Returns the radio state read. */
static uint8_t reconcile(uint8_t want, uint32_t reset_gen)
{
	uint8_t status = 0u;
	uint8_t state;

	if (radiant_ant_channel_status_get(LINK_CH, &status) != 0u) {
		status = RADIANT_WIRE_STATUS_UNASSIGNED_CHANNEL;
	}
	state = status & RADIANT_WIRE_STATUS_CHANNEL_STATE_MASK;

	if (want == 0u) {
		if (owned && (state == RADIANT_WIRE_STATUS_SEARCHING_CHANNEL ||
			      state == RADIANT_WIRE_STATUS_TRACKING_CHANNEL)) {
			radio_close();
		}
		return state;
	}

	if (!owned || state == RADIANT_WIRE_STATUS_UNASSIGNED_CHANNEL) {
		radiant_ant_err_t rc = radiant_ant_channel_assign(
			LINK_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, LINK_NETWORK, 0u);

		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			if (!refusal_logged) {
				LOG_WRN("RD link channel %u refused (%d): the host "
					"holds it?", LINK_CH, (int)rc);
				refusal_logged = true;
			}
			owned = false;
			return state;
		}
		refusal_logged = false;
		owned = true;
		owned_gen = reset_gen;
		tuned = 0u;
		state = RADIANT_WIRE_STATUS_ASSIGNED_CHANNEL;
	}

	if (state == RADIANT_WIRE_STATUS_SEARCHING_CHANNEL ||
	    state == RADIANT_WIRE_STATUS_TRACKING_CHANNEL) {
		if (tuned != want) {
			radio_close(); /* the close lands; the next poll retunes */
		}
		return state;
	}

	/* Assigned and closed: configure and open on `want`. */
	if (radiant_ant_channel_id_set(LINK_CH, parent_devnum, RADIANT_PROFILE_RD_DEVICE_TYPE,
				       0u) != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_period_set(LINK_CH, RADIANT_PROFILE_RD_PERIOD_HR_RD) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_radio_freq_set(LINK_CH, want) != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    /* Low priority, forever, and no high-priority phase: the link
	     * may search for minutes and must never interrupt the self
	     * channels' tracking (on radiant the two share one budget; the
	     * choice still says what is meant). */
	    radiant_ant_channel_low_priority_rx_search_timeout_set(LINK_CH, 255u) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_search_timeout_set(LINK_CH, 0u) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_open(LINK_CH) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_WRN("RD link: could not open channel %u on RF %u", LINK_CH, want);
		return state;
	}
	tuned = want;
	LOG_DBG("RD link: listening for device %u on RF %u", parent_devnum, want);
	return RADIANT_WIRE_STATUS_SEARCHING_CHANNEL;
}

/* The strap's RD channel is being received: give it a binding and the tap a
 * map entry. Once per parent; kept across retunes (the strap moves). */
static void bind_rd(void)
{
	uint16_t devnum = 0u;
	uint8_t devtype = 0u;
	uint8_t trans = 0u;
	const struct radiant_binding *pb = radiant_binding_get(parent);
	const char *label = (pb != NULL && pb->label[0] != '\0') ? pb->label : NULL;

	if (rd_source != RADIANT_BINDING_NONE) {
		if (ant_bridge_channel_source(LINK_CH) == RADIANT_BINDING_NONE) {
			(void)ant_bridge_channel_bind(LINK_CH, rd_source);
		}
		return;
	}
	if (radiant_ant_channel_id_get(LINK_CH, &devnum, &devtype, &trans) != 0u ||
	    devtype != RADIANT_PROFILE_RD_DEVICE_TYPE || devnum != parent_devnum) {
		return;
	}
	if (radiant_binding_bind(devnum, devtype, trans, label, &rd_source) != 0) {
		LOG_ERR("binding table full: running dynamics of device %u not bound",
			devnum);
		rd_source = RADIANT_BINDING_NONE;
		return;
	}
	(void)radiant_binding_set_period(rd_source, RADIANT_PROFILE_RD_PERIOD_HR_RD);
	/* Sinks first, then the tap (self_channels.c's try_bind() says why). */
	radiant_bridge_binding_changed(rd_source, radiant_binding_get(rd_source));
	(void)ant_bridge_channel_bind(LINK_CH, rd_source);
	LOG_INF("RD link: running dynamics of device %u (trans %u) bound as source %u, "
		"linked to source %u", devnum, trans, rd_source, parent);
}

void rd_link_poll(uint32_t now_ms, uint32_t reset_gen)
{
	uint8_t want;
	uint8_t state;
	uint32_t v;

	/* A host reset wiped the channel: it is not ours until reassigned. */
	if (owned && reset_gen != owned_gen) {
		owned = false;
		tuned = 0u;
		ant_bridge_channel_unbind(LINK_CH);
	}

	if (parent != RADIANT_BINDING_NONE) {
		if (channel_of(parent) != parent_ch) {
			drop_parent("heart rate unpaired");
		} else if (radiant_binding_get(parent) == NULL ||
			   radiant_binding_get(parent)->devnum != parent_devnum) {
			drop_parent("heart rate rebound to another strap");
		} else if (says_not_rd(parent)) {
			drop_parent("page 4 byte 1 is not an RD value");
		}
	}
	if (parent == RADIANT_BINDING_NONE) {
		pick_parent();
	}
	if (parent == RADIANT_BINDING_NONE) {
		(void)reconcile(0u, reset_gen);
		return;
	}

	v = (uint32_t)atomic_get(&hr_byte1[parent]);
	if ((v & B1_SEEN) != 0u && (v >> 8) != fed_seq) {
		fed_seq = v >> 8;
		radiant_profile_rd_hunt_on_byte1(&hunt, (uint8_t)(v & 0xFFu));
#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
		if (disp_ok) {
			struct radiant_profile_rd_hrrd_action a;

			radiant_profile_rd_hrrd_on_page4(&disp, (uint8_t)(v & 0xFFu), now_ms, &a);
			do_action(&a, false, now_ms);
		}
#endif
	}

#if defined(CONFIG_ANT_DONGLE_RD_REQUEST)
	if (disp_ok) {
		struct radiant_profile_rd_hrrd_action a;
		atomic_val_t r = atomic_set(&mb_tx_result, 0);
		uint8_t reply[8];
		bool have_reply = false;
		k_spinlock_key_t key = k_spin_lock(&mb_lock);

		if (mb_reply_pending) {
			memcpy(reply, mb_reply, sizeof(reply));
			mb_reply_pending = false;
			have_reply = true;
		}
		k_spin_unlock(&mb_lock, key);

		if (r != 0) {
			radiant_profile_rd_hrrd_on_open_cmd_result(&disp, r == 1, now_ms);
		}
		if (have_reply) {
			radiant_profile_rd_hrrd_on_open_cmd_reply(&disp, reply);
			if (disp.state == RADIANT_PROFILE_RD_HRRD_LEADER) {
				LOG_INF("RD link: the bridge leads device %u's session",
					parent_devnum);
			}
		}
		radiant_profile_rd_hrrd_tick(&disp, now_ms, &a);
		do_action(&a, tuned != 0u, now_ms);
	}
	want = (disp_ok && disp.rd_freq != 0u) ? disp.rd_freq
					       : radiant_profile_rd_hunt_tick(&hunt, now_ms);
#else
	want = radiant_profile_rd_hunt_tick(&hunt, now_ms);
#endif

	state = reconcile(want, reset_gen);
	if (state == RADIANT_WIRE_STATUS_TRACKING_CHANNEL && tuned != 0u) {
		radiant_profile_rd_hunt_on_heard(&hunt, now_ms);
		bind_rd();
	}
}
