/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mqtt_sink.c - one RADIANT_SINK_DEFINE onto a plain MQTT broker.
 *
 * docs/radiant-bridge.md section 9. Plain MQTT over TCP, not MQTT-SN: section
 * 9.0 rejects MQTT-SN because it needs a gateway daemon that nothing in a
 * Thread network, a border router or Home Assistant provides, and because the
 * constraint it was designed for (a network with no TCP) does not apply -
 * OpenThread sits under Zephyr's native IP stack, so CONFIG_NET_TCP plus
 * CONFIG_MQTT_LIB is an ordinary configuration.
 *
 * ---------------------------------------------------------------------------
 * THIS IS WHY THERE IS A SEPARATE bridge.conf
 * ---------------------------------------------------------------------------
 *
 * CONFIG_NET_TCP is deliberately ABSENT from thread.conf, and that file says
 * why in its own words: flash the gate image does not need, plus air time the
 * gate would then have to account for. Section 7.4's coexistence numbers were
 * taken on a TCP-free image. Folding MQTT into thread.conf would silently
 * invalidate them - the gate arms would be measuring a different image from
 * the one the recorded numbers came from - so MQTT lives in its own fragment
 * and the gate arms stay TCP-free. Do not merge them.
 *
 * ---------------------------------------------------------------------------
 * LAZY CONNECT, AND THE 31-SECOND TRAP IT AVOIDS
 * ---------------------------------------------------------------------------
 *
 * Nothing here runs at boot. The first publish() that finds no connection
 * REQUESTS one, and the keepalive thread opens the socket within 500 ms - as
 * it also does, on a bridge with nothing left publishing, to deliver a
 * released sensor's owed "offline" (see mqtt_keepalive_fn()). Either way it
 * is a bind that comes first, never the boot.
 * CONFIG_ANT_DONGLE_MQTT_PAIRING is the exception: that bridge connects from
 * this same thread as soon as it can, sensors or none.
 *
 * The obvious alternative is CONFIG_NET_CONFIG_NEED_IPV6, so that the stack is
 * addressable before the application starts. That makes net_config_init()
 * BLOCK until the interface has an IPv6 address, up to
 * CONFIG_NET_CONFIG_INIT_TIMEOUT (30 s by default) - and a Thread MTD has no
 * address until it has found a parent and attached. It runs before main(), so
 * the board produces no console output, no ANT stack and no answer for the
 * host for the whole wait. Measured on this bench: boot banner at
 * 00:48:16.891, application init at 00:48:47.936 - 31.04 s, reproducible to
 * the tenth, and read as a hung image by both a human and by ant_verify.py.
 * Several runs were scored against a board that was merely still waiting.
 *
 * So: no boot-time connect, no NEED_IPV6, and a connect attempt that fails is
 * retried later rather than being fatal.
 *
 * ---------------------------------------------------------------------------
 * WHAT IS DEFERRED, DELIBERATELY
 * ---------------------------------------------------------------------------
 *
 * Section 9.0a's DNS-SD discovery of the broker rests on two things nobody has
 * verified on real hardware (whether HA's OTBR add-on enables the Discovery
 * Proxy, and whether the Mosquitto add-on advertises _mqtt._tcp), and the
 * WebSerial credential page is a browser application. Both are their own
 * phase. For v1 the broker address is a Kconfig string and it is a numeric
 * IPv6 literal - there is no resolver call here at all, so there is no name
 * lookup to hang on.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/mqtt.h>
#include <zephyr/net/socket.h>

#include <radiant/radiant_ant.h> /* RADIANT_ANT_HOST_THREAD_PRIORITY */

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_naming.h>
#include <radiant/radiant_owed.h>

#include "bridge_app.h"
#include "mqtt_avail.h"
#include "mqtt_backoff.h"
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
#include "light_ctrl.h"
#endif
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
#include "act_ctrl.h"
#endif
#ifdef CONFIG_ANT_DONGLE_MQTT_PAIRING
#include "self_rows.h"
#endif

LOG_MODULE_REGISTER(mqtt_sink, LOG_LEVEL_INF);

/* ── Topics (section 9.1) ──────────────────────────────────────────────────── */

/*
 * radiant/<bridge_id>/status                     retained, LWT
 * radiant/<bridge_id>/<binding_uuid>/status      retained, per-sensor liveness
 * radiant/<bridge_id>/<binding_uuid>/<field_key> the value ("d"-prefixed when
 *                                                the sample is derived - see
 *                                                field_key() below)
 *
 * binding_uuid, NEVER a device number. Section 5 is unambiguous about this and
 * gives three reasons: a device number is 16 bits, it is re-rollable by
 * design, and a collision across two straps in one room is a one-in-65535
 * event that will happen at a trade show. An MQTT topic has to survive a
 * battery change. There is no path in this file from a struct radiant_binding
 * to a topic that reads ::devnum, and that is the property to preserve.
 *
 * THE DISCOVERY *NAME* DOES CARRY THE DEVICE NUMBER, and that is not a
 * loosening of the rule above: a name is what a human reads on a card in Home
 * Assistant and the number is printed on the strap, while a topic is an
 * identity that automations and history are keyed on. A re-rolled device
 * number changes the displayed name and nothing else. See radiant_naming.h.
 */
#define TOPIC_MAX 96

static char bridge_status_topic[TOPIC_MAX];

static void uuid_str(uint64_t uuid, char *out, size_t out_len)
{
	(void)snprintf(out, out_len, "%08x%08x", (unsigned int)(uuid >> 32),
		       (unsigned int)(uuid & 0xFFFFFFFFu));
}

/*
 * ── The field key, and why it is not just the field id ──────────────────────
 *
 * A field id is unique per source ONLY within one producer. radiant_bridge.h
 * allocates 0x00-0x1F to whichever profile adapter owns the source and
 * 0x20-0x3F to the common-page adapter - but radiant_rules.c posts its derived
 * booleans onto THE SAME SOURCE starting from id 0 (RADIANT_RULE_FIELD_WORN),
 * straight over the top of the profile block.
 *
 * MEASURED ON REAL HARDWARE, nine collisions in one 210 s capture:
 *
 *   heart-rate strap #8265, id 0x00 = computed bpm AND "worn"
 *                           id 0x01 = beat count  AND "active"
 *                           id 0x02 = beat time   AND "at rest"
 *   FE-C trainer #52233,    id 0x00 = active power AND "worn"
 *
 * Keyed on the id alone, each of those pairs shared one state topic, one
 * unique_id and one bit of `announced` - so a strap published its bpm and its
 * worn boolean to the same topic, alternating a heart rate with a 0/1, and only
 * whichever arrived first was ever announced to Home Assistant.
 *
 * The derived samples are the ones that do not own the id space, so they are
 * the ones that move: they get a "d" prefix and everything else keeps the topic
 * it already had. THE MATTER PLANE HAD THE SAME COLLISION and used to claim it
 * could not: an Environment sensor's temperature is profile-block id 0, the
 * id WORN is posted on, and both are types radiant_matter.c maps. It now keys
 * endpoints and deadbands on (source, field_id, field_type), adds the type to
 * a measured endpoint's UniqueID, and the WORN rule skips a source bound as
 * Environment (device type 0x19). This key is unchanged: the "d" prefix
 * already separates the two.
 */
static void field_key(const struct radiant_sample *s, char *out, size_t out_len)
{
	(void)snprintf(out, out_len, "%s%u",
		       ((s->flags & RADIANT_SAMPLE_DERIVED) != 0u) ? "d" : "",
		       s->field_id);
}

/* ── The Home Assistant discovery table (section 9.2) ──────────────────────── */

/*
 * THE ONE CONTRACT IN THE BRIDGE THAT THIS PROJECT DOES NOT OWN. Section 9.2
 * says so in as many words: Home Assistant versions its discovery schema and
 * it will move. The mitigation it prescribes is exactly this - keep the
 * generator in ONE place, keep it table-driven off the vocabulary, and treat a
 * schema change as a table edit. So every field below is a row here and
 * nothing about HA's JSON is spelled out anywhere else in the tree.
 *
 * device_class is omitted where HA has no matching class rather than guessed
 * at: an unknown device_class makes HA reject the whole discovery message, so
 * a guess costs the entity rather than costing precision.
 */
struct ha_row {
	uint8_t     field_type;
	const char *unit;         /* unit_of_measurement; NULL to omit */
	const char *device_class; /* NULL to omit */
};

static const struct ha_row ha_table[] = {
	/* Booleans and enums: no unit, no class. Published as sensors rather
	 * than binary_sensors because the rule outputs travel as 0/1 integers
	 * on the same path as everything else, and one entity component means
	 * one discovery generator. */
	{ RADIANT_FIELD_BOOLEAN_STATE,      NULL,     NULL },
	{ RADIANT_FIELD_OCCUPANCY,          NULL,     NULL },
	{ RADIANT_FIELD_CONTACT,            NULL,     NULL },
	{ RADIANT_FIELD_ONOFF,              NULL,     NULL },

	{ RADIANT_FIELD_TEMPERATURE,        "K",      "temperature" },
	{ RADIANT_FIELD_HUMIDITY,           "%",      "humidity" },
	{ RADIANT_FIELD_PRESSURE,           "Pa",     "pressure" },
	{ RADIANT_FIELD_ILLUMINANCE,        "lx",     "illuminance" },
	/*
	 * WIND TAKES THIS PLANE AND ONLY THIS PLANE (package D, finding 7).
	 * Common page 84 subpages 4 and 5 carry wind speed and direction, and
	 * the Matter data model has flow, pressure, humidity, temperature,
	 * occupancy and air-quality clusters and no wind anything - so
	 * radiant_matter.c gets no row for either and they surface here
	 * instead. That is the SECOND instance of section 1's rule, after heart
	 * rate below, and it is the same rule for the same reason: mapping a
	 * quantity onto a cluster that means something else is worse than not
	 * mapping it.
	 *
	 * Speed already had a row (it is a bicycle speed as much as a wind
	 * speed). Direction is an angle in radians, and HA has no
	 * wind-direction device_class in the canonical list - the schema's
	 * `wind_direction` is degrees-only - so it goes out with a unit and no
	 * class, per this table's own "a guess costs the entity" rule.
	 */
	{ RADIANT_FIELD_SPEED,              "m/s",    "speed" },
	{ RADIANT_FIELD_ANGLE,              "rad",    NULL },
	{ RADIANT_FIELD_ACTIVE_POWER,       "W",      "power" },
	{ RADIANT_FIELD_VOLTAGE,            "V",      "voltage" },
	{ RADIANT_FIELD_CURRENT,            "A",      "current" },
	{ RADIANT_FIELD_FREQUENCY,          "Hz",     "frequency" },
	{ RADIANT_FIELD_BATTERY_SOC,        "%",      "battery" },

	/* The stated non-SI exceptions (radiant_bridge.h): heart rate is bpm,
	 * cadence is 1/min. HA has no device_class for either. */
	{ RADIANT_FIELD_HEART_RATE,         "bpm",    NULL },
	{ RADIANT_FIELD_CADENCE,            "1/min",  NULL },

	{ RADIANT_FIELD_ENERGY,             "J",      "energy" },
	{ RADIANT_FIELD_DISTANCE,           "m",      "distance" },
	{ RADIANT_FIELD_DURATION,           "s",      "duration" },
	/* Beat count and revolutions are dimensionless counters. */
	{ RADIANT_FIELD_EVENT_COUNT,        NULL,     NULL },
	{ RADIANT_FIELD_REVOLUTIONS,        NULL,     NULL },
};

static const struct ha_row *ha_row_for(uint8_t field_type)
{
	size_t i;

	for (i = 0u; i < ARRAY_SIZE(ha_table); i++) {
		if (ha_table[i].field_type == field_type) {
			return &ha_table[i];
		}
	}
	return NULL;
}

/* ── Client state ──────────────────────────────────────────────────────────── */

static struct mqtt_client   client;
static struct sockaddr_in6  broker;
static uint8_t              rx_buffer[256];
static uint8_t              tx_buffer[512];
/* Statically initialised, not k_mutex_init()'d from a thread: publish() runs
 * on the pump thread and the keepalive thread runs on its own, and whichever
 * of the two the scheduler starts first must find a usable mutex. */
static K_MUTEX_DEFINE(lock);
static bool                 connected;
static bool                 online_published;

/*
 * Both under `lock`. `connecting` is true only while the keepalive thread is
 * inside keepalive_connect()'s blocking phase, with `lock` RELEASED - see that
 * function for what that permits. `connect_wanted` is the sample path's
 * request for a connect, which it no longer makes itself.
 */
static bool                 connecting;
static bool                 connect_wanted;

/* Publishing is a JSON assembly job and the buffer is not small; it is static
 * and mutex-protected rather than on a stack, because the pump thread's stack
 * would otherwise have to carry a discovery message's worth of it. */
static char work_topic[TOPIC_MAX];
static char work_payload[512];

static struct {
	uint32_t published;
	uint32_t publish_failed;
	uint32_t connect_attempts;
	uint32_t connect_failed;
} mqtt_stats;

/* The worst wall time of one publish() since the last stats line, INCLUDING
 * its wait on `lock`: the direct measure of how long this sink held the drain
 * thread. The bus's `dropped` is not enough on its own - the ring holds 32
 * records, so a 3 s stall at eight samples a second fits in it and drops
 * nothing. Atomic because it is raised after `lock` is released and read and
 * reset by the keepalive thread. */
static atomic_t max_pub_ms;

/*
 * Which (source, field_id) pairs have had their retained discovery message
 * sent. One bit per field, cleared for a source when its binding changes, so a
 * re-pair re-announces.
 *
 * SECTION 9.2 SAYS DISCOVERY IS "GENERATED FROM binding_changed", AND THIS IS
 * A DEVIATION FROM THAT WORDING - recorded here rather than quietly done. The
 * reason is that a binding does not know which fields its source will produce:
 * struct radiant_binding carries devnum/devtype/trans_type, and field_type
 * arrives with the first sample. Announcing at binding time would mean
 * hardcoding "an 0x78 binding produces these three fields", which is exactly
 * the per-profile knowledge the adapter layer exists to keep out of the sinks.
 * So binding_changed() ARMS the announcement - through the owed ledger below,
 * applied by drain_owed() - and the first sample of each field emits it. The
 * per-binding availability topic goes out lazily too (avail_state).
 */
/*
 * 64 BITS, NOT 32, AND THE WIDTH IS THE WHOLE POINT. radiant_bridge.h allocates
 * field ids 0x00-0x1F to the profile adapter and 0x20-0x3F to the common-page
 * adapter, so the id space is exactly 64 wide. This was a uint32_t guarded by
 * `field_id < 32`, which silently announced nothing at all for the entire
 * common-page block: page 84's temperature, humidity and pressure published
 * their values to topics Home Assistant had never been told about, so no entity
 * ever appeared for them and the values were discarded at the broker. Nothing
 * failed and nothing logged - the guard just skipped, which is why a bitmap
 * narrower than its index needs to be impossible rather than merely correct
 * today. The BUILD_ASSERT below is what makes it impossible.
 */
static uint64_t announced[RADIANT_BINDING_MAX];

/* The derived booleans re-use the profile block's ids (see field_key()), so
 * they need their own plane or one would mask the other. */
static uint64_t announced_derived[RADIANT_BINDING_MAX];

BUILD_ASSERT((RADIANT_FIELD_ID_COMMON_MAX + 1u) <= (sizeof(announced[0]) * 8u),
	     "the announce bitmap is narrower than the field id space it indexes");

/*
 * The FE-C equipment type per source, for radiant_naming_format(). One byte,
 * fed from the bus by publish() below rather than read out of the binding
 * table: it is a fact learned from traffic, not one read off the channel at
 * bind time - see radiant_naming.h.
 *
 * A RE-ANNOUNCE IS WHAT MAKES A LATE ARRIVAL VISIBLE HERE. Discovery is
 * retained and sent once per (source, field), so an entity announced before
 * the first page 16 keeps the "Fitness Equip" name until something re-arms
 * `announced`. That is what the subtype-changed branch in publish() does, and
 * it is the MQTT analogue of ant_bridge.cpp's labelDirty.
 *
 * Field id 0x0D is RADIANT_POWER_FIELD_FEC_TYPE, hardcoded with the citation
 * rather than by including radiant_power_adapter.h - the same line
 * radiant_rules.c draws for the FE state code, and this file is a sink, which
 * is even further from the page codecs.
 */
static uint8_t subtype[RADIANT_BINDING_MAX];

/*
 * Subtype re-arms per source this boot (security review 2026-11-22). The
 * adapter already debounces the equipment type (RADIANT_POWER_FEC_TYPE_CONFIRM),
 * and this caps what is left at the Matter sink's budget
 * (LabelPersist::kMaxPersistedRenamesPerSource in bridge_storage_codec.h, 4):
 * a spoofed trainer cannot make this sink re-send a source's retained
 * discovery more than SUBTYPE_REARM_MAX times per boot. The first type learned
 * after a bind (subtype_known false) is not a change and is not charged; a
 * flag rather than "subtype 0", because 0 is a value a transmitter can send.
 * The count is not cleared by a re-arm or a re-bind: only a reboot refills it.
 */
#define SUBTYPE_REARM_MAX 4u
static bool subtype_known[RADIANT_BINDING_MAX];
static uint8_t subtype_rearms[RADIANT_BINDING_MAX];

/* Per-source availability as last PUBLISHED (enum mqtt_avail, mqtt_avail.h).
 * Re-sent lazily on the first fresh sample after a STALE, after a bind made
 * while disconnected (the first sample is what requests a connect, and it
 * cannot precede the first bind), and after every (re)connect. It used to be
 * written once, at bind, so HA kept a sensor unavailable for good after its
 * first STALE (review 2026-10-31, C3-3). "offline" goes out once per STALE
 * burst, not once per field the burst re-posts (bench B2, 2026-12-21). */
static uint8_t avail_state[RADIANT_BINDING_MAX];

/*
 * Per-source RADIANT_SAMPLE_PRESENCE value as last PUBLISHED: 0 none since the
 * last (re)connect or rebind, else 1 + the value. A presence marker repeats as
 * a keepalive (an Equipment Component's "available" 1 about once a second,
 * owner ruling 68) to hold liveness; on the broker only a change is news, so
 * a repeat is not published - it still brings the status topic back "online"
 * after a STALE, as any fresh sample does.
 */
static uint8_t presence_pub[RADIANT_BINDING_MAX];

/*
 * ── What binding_changed() owes, and why it is not done there ───────────────
 *
 * binding_changed() runs on the self-channel thread (1536 B stack), and it
 * used to publish: "offline" for the released sensor, "online" for the new
 * one, each under `lock` taken K_FOREVER. A broker that is connected but not
 * reading (a wedged Wi-Fi bridge, a broker host gone to sleep) blocks a send
 * for CONFIG_NET_SOCKET_MAX_SEND_WAIT - 10 s on this image - per publish, for
 * the ~100 s TCP takes to give up on it. That stalled the thread which polls
 * every self channel, AND the pump thread waiting behind it on `lock`, with
 * the whole IPv6/TCP/OpenThread send path running on the self thread's small
 * stack (CONFIG_NET_TC_TX_COUNT=0). Review 2026-11-05 item 3.
 *
 * So binding_changed() only records what is owed, under a spinlock that no
 * I/O is ever done under, and never touches `lock`. drain_owed() - on the
 * keepalive thread every 500 ms, and at the top of every publish - applies it:
 *
 *   rearm         clear the per-source announce/subtype/availability state. A
 *                 re-pair after an eviction gets a new uuid (binding_store.h),
 *                 so its retained discovery messages are new topics and must
 *                 be sent again, and the slot may now hold a different
 *                 physical machine. A re-pair that kept its uuid re-announces
 *                 the same topics, which is harmless.
 *   owed_offline  the released sensor's status still reads "online" on the
 *                 broker and must be overwritten. Kept until a publish of it
 *                 SUCCEEDS; it used to be dropped. A release made while
 *                 disconnected does not wait for some other sensor's sample to
 *                 bring the connection back: the keepalive thread connects
 *                 for it (offline_owed()), at the reconnect backoff's pace.
 *
 * "online" is not owed at all: the lazy avail_state path in publish() sends
 * it on the new binding's first fresh sample.
 */
static struct k_spinlock owed_lock;

/* Per-source re-announce flag. */
static bool owed_rearm[RADIANT_BINDING_MAX];

/* The owed "offline"s, one list of sensor uuids NOT tied to a source (see
 * radiant_owed.h): release A, bind B, release B on one source during an outage
 * owes both. Under owed_lock. Every release adds a distinct uuid, so more
 * than RADIANT_OWED_MAX (16) releases in ONE outage overflow, whatever the
 * binding table size, and the newest offline is the one lost; that is what the
 * overflow counter reports, and it is logged. */
static struct radiant_owed owed_offline;

/* The uuid each source was last bound with, 0 for none. A release
 * (binding_changed(source, NULL), the self channels evicting a sensor) arrives
 * after the row is freed, so this is the only place the topic of the status
 * that must now read "offline" can still be found. Under owed_lock:
 * binding_changed() is its only reader and writer. */
static uint64_t bound_uuid[RADIANT_BINDING_MAX];

#define FEC_TYPE_FIELD_ID 0x0Du
#define FEC_DEVICE_TYPE   0x11u

/* ── Connection ────────────────────────────────────────────────────────────── */

static void arm_backoff(void);

/* -- Bike light commands (CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL) --------------
 *
 * In: radiant/<bridge>/<uuid>/light/set, parsed in the event handler (on this
 * file's keepalive thread, inside mqtt_input) and queued to light_ctrl.c. Out:
 * the result, handed over by the self-channel thread through light_res[] and
 * published by the keepalive thread, so no radio thread waits on a socket.
 */
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
static int publish_raw(const char *topic, const char *payload, bool retain);

#define LIGHT_RESULTS 4u

struct light_res {
	uint32_t source;
	uint64_t uuid; /* the request's; 0: the binding's at publish time */
	uint8_t  op;
	char     result[10];
};

static struct k_spinlock light_lock;
static struct light_res light_res[LIGHT_RESULTS];
static uint8_t light_n;
static bool light_sub_wanted;

void light_ctrl_publish_result(uint32_t source, uint64_t uuid, uint8_t op,
			       const char *result)
{
	k_spinlock_key_t key = k_spin_lock(&light_lock);

	if (light_n < LIGHT_RESULTS) {
		light_res[light_n].source = source;
		light_res[light_n].uuid = uuid;
		light_res[light_n].op = op;
		(void)strncpy(light_res[light_n].result, result,
			      sizeof(light_res[light_n].result) - 1u);
		light_res[light_n].result[sizeof(light_res[light_n].result) - 1u] = '\0';
		light_n++;
		k_spin_unlock(&light_lock, key);
		return;
	}
	k_spin_unlock(&light_lock, key);
	LOG_WRN("light %u: result \"%s %s\" dropped, %u pending", source,
		light_ctrl_op_name(op), result, LIGHT_RESULTS);
}

/* A PUBLISH from the broker: read its whole payload (the stream must stay
 * in step whatever it is), then queue the command if it is one. */
static void light_on_publish(struct mqtt_client *c, const struct mqtt_publish_param *p)
{
	char payload[32]; /* "join " and 16 hex digits, with room */
	size_t len = p->message.payload.len;
	size_t got = 0u;
	struct light_ctrl_req r;
	uint64_t uuid;

	while (got < len) {
		uint8_t chunk[16];
		size_t n = MIN(len - got, sizeof(chunk));
		int rc = mqtt_read_publish_payload_blocking(c, chunk, n);

		if (rc <= 0) {
			return;
		}
		if (got < sizeof(payload)) {
			memcpy(&payload[got], chunk, MIN((size_t)rc, sizeof(payload) - got));
		}
		got += (size_t)rc;
	}
	if (len > sizeof(payload) ||
	    light_ctrl_topic_uuid((const char *)p->message.topic.topic.utf8,
				  p->message.topic.topic.size,
				  CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, &uuid) != 0 ||
	    light_ctrl_parse(payload, len, &r) != 0) {
		LOG_WRN("light: ignored a command (%u bytes)", (unsigned int)len);
		return;
	}
	r.source = RADIANT_BINDING_NONE;
	for (uint32_t i = 0u; i < RADIANT_BINDING_MAX; i++) {
		const struct radiant_binding *b = radiant_binding_get(i);

		if (b != NULL && b->uuid == uuid) {
			r.source = i;
			break;
		}
	}
	if (r.source == RADIANT_BINDING_NONE) {
		LOG_WRN("light: no binding for that uuid");
		return;
	}
	r.uuid = uuid;
	r.main_source = RADIANT_BINDING_NONE;
	if (r.op == LIGHT_CTRL_OP_JOIN) {
		for (uint32_t i = 0u; i < RADIANT_BINDING_MAX; i++) {
			const struct radiant_binding *b = radiant_binding_get(i);

			if (b != NULL && b->uuid == r.main_uuid) {
				r.main_source = i;
				break;
			}
		}
		/* No such binding: light_ctrl answers "no_network". */
	}
	(void)light_ctrl_request(&r);
}

/* Keepalive thread, `lock` held, connected. */
static void light_service(void)
{
	struct light_res out[LIGHT_RESULTS];
	uint8_t n;
	k_spinlock_key_t key;

	if (light_sub_wanted) {
		static char sub_topic[TOPIC_MAX];
		struct mqtt_topic t;
		struct mqtt_subscription_list list;

		(void)snprintf(sub_topic, sizeof(sub_topic), "radiant/%s/+/light/set",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID);
		t.topic.utf8 = (const uint8_t *)sub_topic;
		t.topic.size = strlen(sub_topic);
		t.qos = MQTT_QOS_0_AT_MOST_ONCE;
		list.list = &t;
		list.list_count = 1u;
		list.message_id = 1u;
		if (mqtt_subscribe(&client, &list) == 0) {
			light_sub_wanted = false;
		}
	}
	key = k_spin_lock(&light_lock);
	n = light_n;
	memcpy(out, light_res, sizeof(out));
	light_n = 0u;
	k_spin_unlock(&light_lock, key);
	for (uint8_t i = 0u; i < n; i++) {
		const struct radiant_binding *b = radiant_binding_get(out[i].source);
		char uuid[17];
		char payload[24];

		/* Under the uuid the command named: the binding at that
		 * index may be another light's by now. */
		if (out[i].uuid != 0u) {
			uuid_str(out[i].uuid, uuid, sizeof(uuid));
		} else if (b != NULL) {
			uuid_str(b->uuid, uuid, sizeof(uuid));
		} else {
			continue;
		}
		(void)snprintf(work_topic, sizeof(work_topic), "radiant/%s/%s/light/result",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid);
		(void)snprintf(payload, sizeof(payload), "%s %s",
			       light_ctrl_op_name(out[i].op), out[i].result);
		if (publish_raw(work_topic, payload, false) != 0) {
			LOG_WRN("light %u: result \"%s\" not published", out[i].source,
				payload);
		}
	}
}
#endif /* CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL */

/* -- Equipment Components (CONFIG_ANT_DONGLE_ECOMP_CONTROL) -----------------
 *
 * In: radiant/<bridge>/<uuid>/act/set and radiant/<bridge>/act/group/<g>/set
 * (act_text.h), read here and queued to act_ctrl.c. Out: whatever act_ctrl.c
 * has due (results, group outcomes, retained state documents), published by
 * this file's keepalive thread.
 */
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
static int publish_raw(const char *topic, const char *payload, bool retain);

static bool ecomp_sub_wanted;

static void ecomp_on_publish(struct mqtt_client *c, const struct mqtt_publish_param *p)
{
	static char payload[160];
	size_t len = p->message.payload.len;
	size_t got = 0u;

	while (got < len) {
		uint8_t chunk[16];
		size_t n = MIN(len - got, sizeof(chunk));
		int rc = mqtt_read_publish_payload_blocking(c, chunk, n);

		if (rc <= 0) {
			return;
		}
		if (got < sizeof(payload)) {
			memcpy(&payload[got], chunk, MIN((size_t)rc, sizeof(payload) - got));
		}
		got += (size_t)rc;
	}
	if (p->retain_flag) {
		/* A retained command is the broker replaying an old one at
		 * every (re)subscribe: never a command (act_text.h). */
		LOG_WRN("ecomp: a retained command dropped");
		return;
	}
	act_ctrl_mqtt_in((const char *)p->message.topic.topic.utf8, p->message.topic.topic.size,
			 payload, len);
}

/* Keepalive thread, `lock` held, connected. */
static void ecomp_service(void)
{
	if (ecomp_sub_wanted) {
		struct mqtt_topic t[2];
		struct mqtt_subscription_list list;

		for (uint8_t i = 0u; i < 2u; i++) {
			t[i].topic.utf8 = (const uint8_t *)act_ctrl_mqtt_sub(i);
			t[i].topic.size = strlen(act_ctrl_mqtt_sub(i));
			t[i].qos = MQTT_QOS_0_AT_MOST_ONCE;
		}
		list.list = t;
		list.list_count = 2u;
		list.message_id = 2u;
		if (mqtt_subscribe(&client, &list) == 0) {
			ecomp_sub_wanted = false;
		}
	}
	act_ctrl_mqtt_out(publish_raw);
}
#endif /* CONFIG_ANT_DONGLE_ECOMP_CONTROL */

/* -- The pairing window (CONFIG_ANT_DONGLE_MQTT_PAIRING) ---------------------
 *
 * In: radiant/<bridge>/pairing/set ("open", "open <profile>", "close";
 * self_pairing_cmd_parse()), acted on in the event handler: opening and
 * closing the window are atomics (bridge_app.h), so nothing waits. Out: the
 * answer on radiant/<bridge>/pairing/result, published by the keepalive
 * thread. One answer is kept; a second command before it is published
 * replaces it (the window is the later command's anyway).
 */
#ifdef CONFIG_ANT_DONGLE_MQTT_PAIRING
static int publish_raw(const char *topic, const char *payload, bool retain);

static bool pairing_sub_wanted;
static char pairing_sub_topic[TOPIC_MAX];
static char pairing_res_topic[TOPIC_MAX];
/* "open " + a profile word or number + " unknown_profile". */
static char pairing_res[48];

static void pairing_topics(void)
{
	if (pairing_sub_topic[0] == '\0') {
		(void)snprintf(pairing_sub_topic, sizeof(pairing_sub_topic),
			       "radiant/%s/pairing/set", CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID);
		(void)snprintf(pairing_res_topic, sizeof(pairing_res_topic),
			       "radiant/%s/pairing/result", CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID);
	}
}

static bool pairing_topic(const char *topic, size_t len)
{
	pairing_topics();
	return len == strlen(pairing_sub_topic) && memcmp(topic, pairing_sub_topic, len) == 0;
}

/* A PUBLISH on pairing/set: read its whole payload (the stream must stay in
 * step whatever it is), then act on it. */
static void pairing_on_publish(struct mqtt_client *c, const struct mqtt_publish_param *p)
{
	char payload[32];
	size_t len = p->message.payload.len;
	size_t got = 0u;
	enum self_pairing_cmd cmd;
	uint8_t type = 0u;
	int rc;

	while (got < len) {
		uint8_t chunk[16];
		size_t n = MIN(len - got, sizeof(chunk));
		int r = mqtt_read_publish_payload_blocking(c, chunk, n);

		if (r <= 0) {
			return;
		}
		if (got < sizeof(payload)) {
			memcpy(&payload[got], chunk, MIN((size_t)r, sizeof(payload) - got));
		}
		got += (size_t)r;
	}
	if (p->retain_flag) {
		/* The broker replaying an old command at every (re)subscribe
		 * would open a window at every reconnect. */
		LOG_WRN("pairing: a retained command dropped");
		return;
	}
	rc = (len > sizeof(payload)) ? -EINVAL
				     : self_pairing_cmd_parse(payload, len, &cmd, &type);
	if (rc == 0 && cmd == SELF_PAIRING_CLOSE) {
		self_channels_close_pairing_window();
		(void)snprintf(pairing_res, sizeof(pairing_res), "close ok");
	} else if (rc == 0 && type == 0u) {
		self_channels_open_pairing_window();
		(void)snprintf(pairing_res, sizeof(pairing_res), "open ok");
	} else if (rc == 0 && self_channels_open_pairing_window_for(type) == 0) {
		(void)snprintf(pairing_res, sizeof(pairing_res), "open %s ok",
			       self_row_key(type));
	} else if (rc == -ENOENT) {
		/* Well formed, no row of it here: echo the word asked for. */
		size_t n = len;

		while (n > 0u && (payload[n - 1u] == '\n' || payload[n - 1u] == '\r')) {
			n--;
		}
		(void)snprintf(pairing_res, sizeof(pairing_res), "open %.*s unknown_profile",
			       (int)MIN(n - 5u, (size_t)20u), &payload[5]);
	} else {
		(void)snprintf(pairing_res, sizeof(pairing_res), "refused");
	}
	LOG_INF("pairing/set: %s", pairing_res);
}

/* Keepalive thread, `lock` held, connected. */
static void pairing_service(void)
{
	if (pairing_sub_wanted) {
		struct mqtt_topic t;
		struct mqtt_subscription_list list;

		pairing_topics();
		t.topic.utf8 = (const uint8_t *)pairing_sub_topic;
		t.topic.size = strlen(pairing_sub_topic);
		t.qos = MQTT_QOS_0_AT_MOST_ONCE;
		list.list = &t;
		list.list_count = 1u;
		list.message_id = 3u;
		if (mqtt_subscribe(&client, &list) == 0) {
			pairing_sub_wanted = false;
		}
	}
	/* Written by the event handler, which runs inside mqtt_input() on
	 * this same thread with `lock` held: no other writer. */
	if (pairing_res[0] != '\0') {
		if (publish_raw(pairing_res_topic, pairing_res, false) != 0) {
			LOG_WRN("pairing: result \"%s\" not published", pairing_res);
		}
		pairing_res[0] = '\0';
	}
}
#endif /* CONFIG_ANT_DONGLE_MQTT_PAIRING */

static void mqtt_evt_handler(struct mqtt_client *c, const struct mqtt_evt *evt)
{
	ARG_UNUSED(c);

	switch (evt->type) {
	case MQTT_EVT_CONNACK:
		if (evt->result != 0) {
			LOG_ERR("CONNACK refused: %d", evt->result);
			connected = false;
		} else {
			connected = true;
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
			light_sub_wanted = true;
#endif
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
			ecomp_sub_wanted = true;
#endif
#ifdef CONFIG_ANT_DONGLE_MQTT_PAIRING
			pairing_sub_wanted = true;
#endif
			LOG_INF("connected to broker %s:%d",
				CONFIG_ANT_DONGLE_MQTT_BROKER,
				CONFIG_ANT_DONGLE_MQTT_PORT);
		}
		break;
	case MQTT_EVT_DISCONNECT:
		LOG_WRN("broker disconnected: %d", evt->result);
		connected = false;
		online_published = false;
		/* A broker that accepts and then drops us (a duplicate client
		 * id: two units on the default "radiant0") must not be
		 * reconnected on every sample. Every caller of mqtt_input/
		 * publish/abort holds `lock`, as arm_backoff() requires - except
		 * keepalive_connect()'s blocking phase, where no other thread
		 * touches any of this (see there). */
		arm_backoff();
		break;
#if defined(CONFIG_ANT_DONGLE_ECOMP_CONTROL) || defined(CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL) || \
	defined(CONFIG_ANT_DONGLE_MQTT_PAIRING)
	case MQTT_EVT_PUBLISH:
#ifdef CONFIG_ANT_DONGLE_MQTT_PAIRING
		/* The one topic of the three planes with no uuid in it, so
		 * tested first and exactly. Without the other planes it is the
		 * only subscription, and pairing_on_publish() reads (and
		 * drops) whatever arrives. */
#if defined(CONFIG_ANT_DONGLE_ECOMP_CONTROL) || defined(CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL)
		if (pairing_topic((const char *)evt->param.publish.message.topic.topic.utf8,
				  evt->param.publish.message.topic.topic.size))
#endif
		{
			pairing_on_publish(c, &evt->param.publish);
			break;
		}
#endif
#if defined(CONFIG_ANT_DONGLE_ECOMP_CONTROL)
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
		if (!act_ctrl_mqtt_topic(
			    (const char *)evt->param.publish.message.topic.topic.utf8,
			    evt->param.publish.message.topic.topic.size)) {
			light_on_publish(c, &evt->param.publish);
			break;
		}
#endif
		ecomp_on_publish(c, &evt->param.publish);
#elif defined(CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL)
		light_on_publish(c, &evt->param.publish);
#endif
		break;
#endif
	default:
		break;
	}
}

static struct mqtt_backoff backoff = {
	.interval_ms = MQTT_BACKOFF_MIN_MS,
};

/* Caller holds `lock`. Every successful publish counts towards the session's
 * backoff reset (mqtt_backoff.h). */
static int publish_raw(const char *topic, const char *payload, bool retain)
{
	struct mqtt_publish_param p;
	int rc;

	memset(&p, 0, sizeof(p));
	p.message.topic.qos = MQTT_QOS_0_AT_MOST_ONCE;
	p.message.topic.topic.utf8 = (const uint8_t *)topic;
	p.message.topic.topic.size = strlen(topic);
	p.message.payload.data = (uint8_t *)payload;
	p.message.payload.len = strlen(payload);
	p.message_id = 0u;
	p.dup_flag = 0u;
	p.retain_flag = retain ? 1u : 0u;

	rc = mqtt_publish(&client, &p);
	return rc;
}

/*
 * ── The reconnect backoff, and the bug it exists for ────────────────────────
 *
 * The CONNACK wait below is bounded, and its comment says why: this runs on the
 * bridge's drain thread, so "an unbounded wait here would stop the bus being
 * drained for as long as a broker is unreachable, and the ring would fill and
 * start dropping". That reasoning was right and the guard was in the wrong
 * place - mqtt_connect() ITSELF blocks, doing the TCP handshake synchronously,
 * and against an unreachable broker it returns -ETIMEDOUT only when the stack
 * gives up.
 *
 * MEASURED ON THIS BENCH with no Thread parent and the placeholder broker
 * address: one attempt per sample, each taking 3.0 s, forever. Sensors were
 * producing roughly eight samples a second, so the bus drained at about a
 * thirtieth of its input and the ring dropped the rest - precisely the outcome
 * the bounded wait was written to prevent, reached one line above it.
 *
 * IT IS NOT AN MQTT-ONLY FAULT, WHICH IS WHY IT MATTERS. Sinks are drained
 * serially on one thread, so a stalled MQTT sink also starves the Matter sink
 * and radiant_rules.c. In a 240 s capture with a real strap on air, not one
 * derived occupancy boolean was ever posted: the rule never saw a coherent
 * accumulating series because most of them had been dropped.
 *
 * So a failed attempt now costs one comparison per sample instead of a TCP
 * timeout, and attempts are spaced out to a cap. A broker that is simply not
 * there yet - the normal state during Thread attach - must not be able to hold
 * the whole bus down.
 *
 * That bounded how OFTEN the drain thread stalled, not for how long: each
 * attempt still held `lock` for the whole 3 s, and early in an outage that is
 * one stall every 5-10 s. So the attempt itself has moved off the drain thread
 * (keepalive_connect(), with `lock` released while it blocks): the backoff
 * bounds the retry rate, and the thread split bounds who pays for it.
 *
 * The policy itself - the doubling, the cap, and when a session has earned a
 * reset (not at CONNACK: only after 60 s connected) - is mqtt_backoff.h,
 * tested on native_sim by tests/mqtt_backoff.
 */

/* The longest any one send may block - see keepalive_connect(). An MQTT publish
 * here is a few hundred bytes, but the link under it is Thread: 16 TX packets
 * and 32 net buffers, shared with every other sender on the node. One second
 * was too tight for that during a discovery burst - a burst of retained config
 * messages can legitimately queue behind a slow radio for longer, and a send
 * that times out drops the whole session and arms the backoff. Three seconds
 * still bounds a peer that has stopped reading: one 3 s stall, then cheap
 * refusals, against ~100 s of 10 s ones without it. */
#define MQTT_SEND_TIMEOUT_MS 3000

/* Caller holds `lock`, or is keepalive_connect() in its blocking phase (via
 * the event handler). Doubling rather than fixed, so a broker that is down for
 * an hour costs a handful of stalls rather than 720 of them. Once per attempt;
 * see mqtt_backoff_arm(). */
static void arm_backoff(void)
{
	mqtt_backoff_arm(&backoff, k_uptime_get());
}

/*
 * Keepalive thread ONLY: the one place this file connects. Called and returns
 * with `lock` held, but RELEASES it for the blocking phase - mqtt_connect()
 * (the TCP handshake, 3 s against an unreachable broker) and the CONNACK wait -
 * so the drain thread is never parked behind a connect. Returns true if the
 * client is usable afterwards.
 *
 * WHY THE UNLOCKED PHASE IS SAFE. `connecting` is set before `lock` is dropped,
 * and while it is set no other thread touches `client`: publish() and
 * drain_owed() both test it before anything else and back off. Everything
 * written in that phase - `connected` and `online_published` (by the event
 * handler, from mqtt_input()/mqtt_abort()), the backoff state, mqtt_stats - is
 * written only by this thread and read elsewhere only after `connecting` has
 * been seen false under `lock`. Zephyr's client takes its own mutex inside
 * each call, so this is about our state, not the library's.
 */
static bool keepalive_connect(void)
{
	static struct mqtt_utf8 will_message;
	static struct mqtt_topic will_topic;
	int rc;
	int waited_ms;
	int64_t now;

	if (connected) {
		return true;
	}

	/* Cheap refusal. Deliberately BEFORE connect_wanted is cleared: a
	 * request that arrives during the backoff must survive it, or a bridge
	 * whose only sample landed in the window would never connect. */
	now = k_uptime_get();
	if (!mqtt_backoff_may_attempt(&backoff, now)) {
		return false;
	}

	/* Cleared at the attempt, not at success, so a bridge whose samples
	 * have stopped does not keep retrying for them forever. */
	connect_wanted = false;

	if (bridge_status_topic[0] == '\0') {
		(void)snprintf(bridge_status_topic, sizeof(bridge_status_topic),
			       "radiant/%s/status",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID);
	}

	mqtt_stats.connect_attempts++;

	memset(&broker, 0, sizeof(broker));
	broker.sin6_family = AF_INET6;
	broker.sin6_port = htons(CONFIG_ANT_DONGLE_MQTT_PORT);
	if (zsock_inet_pton(AF_INET6, CONFIG_ANT_DONGLE_MQTT_BROKER,
			    &broker.sin6_addr) != 1) {
		/* Loud, and it stays loud: an unparseable broker address means
		 * this sink will publish NOTHING for the life of the image,
		 * and a silent version of that is indistinguishable from "no
		 * sensors in range". Section 9.0a's DNS-SD discovery is
		 * deferred, so a hostname here is not a supported input, not
		 * merely an unimplemented one. */
		LOG_ERR("CONFIG_ANT_DONGLE_MQTT_BROKER='%s' is not a numeric "
			"IPv6 address - this sink will publish nothing",
			CONFIG_ANT_DONGLE_MQTT_BROKER);
		mqtt_stats.connect_failed++;
		/* Straight to the cap: a misconfigured address cannot start
		 * working, so retrying it on a short interval buys nothing. */
		mqtt_backoff_set_max(&backoff);
		arm_backoff();
		return false;
	}

	mqtt_client_init(&client);

	client.broker = &broker;
	client.evt_cb = mqtt_evt_handler;
	client.client_id.utf8 = (const uint8_t *)CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID;
	client.client_id.size = strlen(CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID);
	client.password = NULL;
	client.user_name = NULL;
	client.protocol_version = MQTT_VERSION_3_1_1;
	client.rx_buf = rx_buffer;
	client.rx_buf_size = sizeof(rx_buffer);
	client.tx_buf = tx_buffer;
	client.tx_buf_size = sizeof(tx_buffer);
	client.transport.type = MQTT_TRANSPORT_NON_SECURE;

	/*
	 * The LWT, section 9.3's first of three availability levels. It is set
	 * at connect time because that is the only time a broker will accept
	 * it - a will registered after the CONNECT is not a will. The bridge
	 * can be up while a strap is gone (that is the per-binding status
	 * topic) and a strap can be present while one field has stopped
	 * advancing (that is expire_after); none of the three substitutes for
	 * another.
	 */
	will_topic.topic.utf8 = (const uint8_t *)bridge_status_topic;
	will_topic.topic.size = strlen(bridge_status_topic);
	will_topic.qos = MQTT_QOS_0_AT_MOST_ONCE;
	will_message.utf8 = (const uint8_t *)"offline";
	will_message.size = 7u;
	client.will_topic = &will_topic;
	client.will_message = &will_message;
	client.will_retain = 1u;

	/* ── The blocking phase: `lock` released (see above) ── */
	connecting = true;
	k_mutex_unlock(&lock);

	rc = mqtt_connect(&client);
	if (rc == 0) {
		/*
		 * Wait for the CONNACK, bounded. mqtt_connect() only opens the
		 * socket and sends CONNECT; `connected` is set by the event
		 * handler, which runs from mqtt_input(). It no longer stalls the
		 * drain thread, but it still has to be bounded: this thread is
		 * also the one that sends PINGREQs and delivers the owed
		 * "offline", and a broker that never answers must cost one
		 * backoff interval, not this thread for good.
		 */
		for (waited_ms = 0; waited_ms < 5000 && !connected;
		     waited_ms += 50) {
			(void)mqtt_input(&client);
			if (connected) {
				break;
			}
			k_sleep(K_MSEC(50));
		}
		if (!connected) {
			(void)mqtt_abort(&client);
		}
	}

	k_mutex_lock(&lock, K_FOREVER);
	connecting = false;
	/* ── `lock` held again ── */

	if (rc != 0) {
		mqtt_stats.connect_failed++;
		arm_backoff();
		LOG_WRN("mqtt_connect: %d (next attempt in %u ms)", rc,
			mqtt_backoff_wait_ms(&backoff, k_uptime_get()));
		return false;
	}

	if (!connected) {
		mqtt_stats.connect_failed++;
		arm_backoff();
		LOG_WRN("no CONNACK within 5 s (next attempt in %u ms)",
			mqtt_backoff_wait_ms(&backoff, k_uptime_get()));
		return false;
	}

	/* Not a reset: the session has to earn one (mqtt_backoff.h). A broker
	 * that drops us straight after the CONNACK keeps doubling the
	 * interval instead of being reconnected every 5 s. */
	mqtt_backoff_session_start(&backoff, k_uptime_get());

	/*
	 * Bound every send on this connection. Without this the socket's send
	 * timeout is K_FOREVER and a full TCP window blocks a publish for
	 * CONFIG_NET_SOCKET_MAX_SEND_WAIT (10 s here) - per publish, for the
	 * ~100 s TCP takes to drop a silent peer. With it, the first blocked
	 * send fails after MQTT_SEND_TIMEOUT_MS, Zephyr's client_write() calls
	 * mqtt_client_disconnect(), MQTT_EVT_DISCONNECT clears `connected` and
	 * arms the backoff: one short stall, then cheap refusals.
	 *
	 * NEEDS CONFIG_NET_CONTEXT_SNDTIMEO, which the Kconfig defaults on for
	 * this sink; without it the option is not handled and this fails.
	 * Loud rather than ignored: a send timeout that is silently missing
	 * looks exactly like one that works until a broker wedges.
	 */
	{
		struct zsock_timeval tv = {
			.tv_sec = MQTT_SEND_TIMEOUT_MS / 1000,
			.tv_usec = (MQTT_SEND_TIMEOUT_MS % 1000) * 1000,
		};

		if (zsock_setsockopt(client.transport.tcp.sock, ZSOCK_SOL_SOCKET,
				     ZSOCK_SO_SNDTIMEO, &tv, sizeof(tv)) != 0) {
			LOG_ERR("SO_SNDTIMEO refused (errno %d): a wedged broker "
				"will block each publish for up to %d ms",
				errno, CONFIG_NET_SOCKET_MAX_SEND_WAIT);
		}
	}

	/* A new session: the broker may have lost every retained message, and
	 * nothing per-sensor is known to be on it. Re-announce lazily. */
	memset(announced, 0, sizeof(announced));
	memset(announced_derived, 0, sizeof(announced_derived));
	memset(avail_state, 0, sizeof(avail_state));
	memset(presence_pub, 0, sizeof(presence_pub));

	/*
	 * Marked published only if the send succeeded. A failed send
	 * disconnects synchronously inside mqtt_publish(), and the handler
	 * clears online_published - which setting it true unconditionally
	 * afterwards used to undo: the broker fired the LWT ("offline",
	 * retained) and the next session skipped "online", so the bridge read
	 * offline for the whole of it. The handler's arm_backoff() finds this
	 * attempt's deadline already passed (the attempt was allowed), so the
	 * retry is paced like any other - and, the session having earned no
	 * reset, at the doubled interval.
	 */
	if (!online_published) {
		if (publish_raw(bridge_status_topic, "online", true) == 0) {
			online_published = true;
			mqtt_stats.published++;
		} else {
			mqtt_stats.publish_failed++;
		}
	}

	/* A failed send above has already torn the session down. */
	return connected;
}

/* ── Discovery ─────────────────────────────────────────────────────────────── */

/*
 * expire_after (section 9.2): "the sparse heartbeat interval, or the channel
 * period x 8" (it was x 3; see radiant_liveness.c's STALE_MULTIPLE). This is the ONE key section 9.2 singles out as the one to get
 * right, because it is the MQTT expression of the envelope's rule that "no
 * data" must never be produced silently - and without it a strap that walks
 * out of range leaves its last reading on screen indefinitely, which for a
 * heart-rate-driven AC is not a stale number, it is a wrong actuator.
 *
 * The same 8x rule radiant_liveness.c applies, from the same
 * struct radiant_binding::period, so the two cannot disagree. Rounded UP to a
 * whole second, and never to zero: HA reads expire_after 0 as "never expire",
 * so rounding a sub-second expiry down would turn the one key that matters into its exact
 * opposite. A binding with no period gets no expire_after key at all rather
 * than a guessed one.
 */
static uint32_t expire_after_s(uint16_t period_32k)
{
	uint64_t us;

	if (period_32k == 0u) {
		return 0u;
	}
	us = ((uint64_t)period_32k * 8u * 15625u) / 512u;
	return (uint32_t)((us + 999999u) / 1000000u);
}

/*
 * Fills work_topic and work_payload with the retained discovery message, and
 * publishes nothing. Split out from publish_discovery() so that a bench build
 * can SEE the payload: this sink cannot reach a broker without a Thread network
 * and a border router, so until now the only evidence for the JSON's content
 * was that the code appeared to build it correctly. Caller holds `lock`.
 */
static bool compose_discovery(uint32_t source, const struct radiant_sample *s)
{
	const struct radiant_binding *b = radiant_binding_get(source);
	const struct ha_row *row;
	char name[RADIANT_NAMING_MAX];
	char uuid[17];
	char key[8];
	char avail[TOPIC_MAX];
	char state[TOPIC_MAX];
	uint32_t expire;
	int n;

	if (b == NULL) {
		return false;
	}

	uuid_str(b->uuid, uuid, sizeof(uuid));
	field_key(s, key, sizeof(key));
	row = ha_row_for(s->field_type);

	/*
	 * NO expire_after ON A DERIVED OR ROTATED FIELD, and both halves are
	 * corrections made against a measurement.
	 *
	 * expire_after_s() is the channel period x 8 - "eight consecutive misses
	 * and the reading is stale" - which is right for a series that
	 * republishes at the channel rate. radiant_rules.c publishes its
	 * booleans ONLY WHEN THE DEBOUNCED STATE CHANGES, which on a worn strap
	 * is minutes apart and on a resting one is never.
	 *
	 * Observed in the composed payload on this bench: every derived entity
	 * carried "expire_after":1, so Home Assistant would have marked "Worn",
	 * "Active" and "At Rest" unavailable one second after each change and
	 * left them there - the four endpoints the whole naming change exists to
	 * make usable, permanently greyed out.
	 *
	 * Omitting the key is the honest answer rather than guessing a longer
	 * one: section 9.3's SECOND level already covers "this sensor is gone"
	 * through the per-binding availability topic, which is published from
	 * RADIANT_SAMPLE_STALE and does not depend on a field's update rate.
	 *
	 * ROTATED is the same mistake in a second disguise, and it took a real
	 * FE-C trainer to see it. A field carried on an interleaved page repeats
	 * at the ROTATION's rate, not the channel's: the Wahoo's speed, FE state
	 * and equipment type each arrive about once a second on a 4 Hz channel,
	 * and a common page as rarely as one message in 121. Every one of them
	 * was published with "expire_after":1, so Home Assistant would have
	 * greyed out the trainer's entire entity set between its own pages,
	 * forever. The channel period says nothing about these fields and the
	 * decoder is the only layer that knows which page a value came off,
	 * which is why the flag is set there (radiant_bridge.h).
	 */
	expire = ((s->flags & (RADIANT_SAMPLE_DERIVED | RADIANT_SAMPLE_ROTATED))
		  != 0u)
			 ? 0u
			 : expire_after_s(b->period);

	(void)snprintf(avail, sizeof(avail), "radiant/%s/%s/status",
		       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid);
	(void)snprintf(state, sizeof(state), "radiant/%s/%s/%s",
		       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid, key);

	(void)snprintf(work_topic, sizeof(work_topic),
		       "homeassistant/sensor/%s_%s/config", uuid, key);

	/*
	 * The entity name. This used to be `label` or the literal "RadiANT",
	 * followed by the raw field id - so a Home Assistant user saw
	 * "RadiANT 4" and had five of them for one heart-rate strap, all
	 * indistinguishable. The composition lives in radiant_naming.c, shared
	 * with the Matter bridge, so the two planes cannot drift into naming
	 * the same endpoint two different things.
	 */
	(void)radiant_naming_format(name, sizeof(name), b->devtype, b->devnum,
				    subtype[source], b->label, s->field_type,
				    s->field_id);

	n = snprintf(work_payload, sizeof(work_payload),
		     "{\"name\":\"%s\","
		     "\"unique_id\":\"%s_%s\","
		     "\"state_topic\":\"%s\","
		     "\"availability_topic\":\"%s\","
		     "\"payload_available\":\"online\","
		     "\"payload_not_available\":\"offline\","
		     /* state_class: total_increasing if the accumulate bit is
		      * set, else measurement - section 9.2's table, verbatim.
		      * The bit is the vocabulary's, so this needs no per-field
		      * knowledge. */
		     "\"state_class\":\"%s\"",
		     name, uuid, key, state, avail,
		     ((s->flags & RADIANT_SAMPLE_ACCUMULATING) != 0u)
			     ? "total_increasing"
			     : "measurement");

	if (row != NULL && row->unit != NULL && n > 0 &&
	    n < (int)sizeof(work_payload)) {
		n += snprintf(work_payload + n, sizeof(work_payload) - n,
			      ",\"unit_of_measurement\":\"%s\"", row->unit);
	}
	if (row != NULL && row->device_class != NULL && n > 0 &&
	    n < (int)sizeof(work_payload)) {
		n += snprintf(work_payload + n, sizeof(work_payload) - n,
			      ",\"device_class\":\"%s\"", row->device_class);
	}
	if (expire != 0u && n > 0 && n < (int)sizeof(work_payload)) {
		n += snprintf(work_payload + n, sizeof(work_payload) - n,
			      ",\"expire_after\":%u", expire);
	}
	/* suggested_display_precision from the field's own exp: a sample with
	 * exp -2 is hundredths, so two decimals. Positive exponents carry no
	 * fractional digits at all. */
	if (n > 0 && n < (int)sizeof(work_payload)) {
		n += snprintf(work_payload + n, sizeof(work_payload) - n,
			      ",\"suggested_display_precision\":%d",
			      (s->exp < 0) ? -s->exp : 0);
	}
	if (n > 0 && n < (int)sizeof(work_payload) - 2) {
		work_payload[n++] = '}';
		work_payload[n] = '\0';
		return true;
	}

	/* Truncated rather than malformed: publishing a half-written JSON
	 * object would leave a broken retained message on the broker that
	 * survives a reboot of this device. */
	LOG_ERR("discovery message for source %u field %u did not fit", source,
		s->field_id);
	return false;
}

/* Caller holds `lock`. True when there is nothing left to do for this field:
 * published, or it can never fit (already logged - retrying would not help).
 * A failed publish returns false so the next sample tries again. */
static bool publish_discovery(uint32_t source, const struct radiant_sample *s)
{
	if (!compose_discovery(source, s)) {
		return true;
	}
	return publish_raw(work_topic, work_payload, true) == 0;
}

/* The send half of radiant_owed_drain(): the lock ops and one publish. */
static k_spinlock_key_t owed_key;

static void owed_ops_lock(void *ctx)
{
	ARG_UNUSED(ctx);
	owed_key = k_spin_lock(&owed_lock);
}

static void owed_ops_unlock(void *ctx)
{
	ARG_UNUSED(ctx);
	k_spin_unlock(&owed_lock, owed_key);
}

/* Non-zero keeps the uuid owed. */
static int owed_ops_send(void *ctx, uint64_t off)
{
	char uuid[17];

	ARG_UNUSED(ctx);

	/* `connecting` first: during keepalive_connect()'s blocking phase
	 * `connected` is written without `lock`. A failed send below disconnects,
	 * so every later slot is refused here without a publish attempt. */
	if (connecting || !connected) {
		return 1;
	}

	uuid_str(off, uuid, sizeof(uuid));
	(void)snprintf(work_topic, sizeof(work_topic), "radiant/%s/%s/status",
		       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid);
	if (publish_raw(work_topic, "offline", true) != 0) {
		/* Still owed. A failed send has already disconnected the client
		 * and armed the backoff, so the retry waits for the next connect -
		 * which the keepalive thread makes for it (offline_owed()). */
		mqtt_stats.publish_failed++;
		return 1;
	}
	mqtt_stats.published++;
	return 0;
}

/*
 * Apply what binding_changed() recorded. Caller holds `lock`. The per-source
 * re-announce flags are snapshotted and cleared under owed_lock; the owed
 * offlines go through radiant_owed_drain() (the code radiant/tests runs), which
 * publishes outside owed_lock and clears only the uuid it sent. A binding change
 * that lands meanwhile is seen by the next drain.
 */
static void drain_owed(void)
{
	static const struct radiant_owed_ops ops = {
		.lock = owed_ops_lock,
		.unlock = owed_ops_unlock,
		.send = owed_ops_send,
	};
	uint32_t s;

	for (s = 0u; s < RADIANT_BINDING_MAX; s++) {
		k_spinlock_key_t key = k_spin_lock(&owed_lock);
		bool rearm = owed_rearm[s];

		owed_rearm[s] = false;
		k_spin_unlock(&owed_lock, key);

		if (rearm) {
			announced[s] = 0u;
			announced_derived[s] = 0u;
			subtype[s] = 0u;
			subtype_known[s] = false;
			avail_state[s] = MQTT_AVAIL_UNKNOWN;
			presence_pub[s] = 0u;
		}
	}

	(void)radiant_owed_drain(&owed_offline, &ops);
}

/*
 * True if any source still owes an "offline". Caller holds `lock`; owed_lock
 * is taken here and held only for the scan - the answer is acted on (a
 * connect, a publish) after it is dropped, never under it. A release that
 * lands just after the scan is picked up by the next one.
 */
static bool offline_owed(void)
{
	k_spinlock_key_t key = k_spin_lock(&owed_lock);
	bool any = radiant_owed_any(&owed_offline);

	k_spin_unlock(&owed_lock, key);

	return any;
}

/* ── The sink ──────────────────────────────────────────────────────────────── */

static bool mqtt_want(const struct radiant_sample *s)
{
	/* The bus's own drop counter is diagnostics, not telemetry, and a
	 * broker is not where it belongs; it also has no binding and therefore
	 * no uuid to build a topic from. */
	return s->source < RADIANT_BINDING_MAX;
}

static void publish_sample(const struct radiant_sample *s)
{
	const struct radiant_binding *b;
	char uuid[17];

	k_mutex_lock(&lock, K_FOREVER);

	/* Before anything reads the per-source state: a re-arm owed for a new
	 * binding must be applied before that binding's first sample is looked
	 * at, or the old binding's `announced` bits would suppress its
	 * discovery. The offline publish inside still waits for `connected`. */
	drain_owed();

	/*
	 * NO CONNECT ON THIS THREAD. It is the bus's drain thread, which also
	 * feeds the Matter sink and radiant_rules.c, and a connect blocks for
	 * 3 s against an unreachable broker (see the backoff block). So it
	 * only asks, and the keepalive thread connects within 500 ms.
	 *
	 * THE COST: the samples before the connect completes are not
	 * published - including the one that asked, which the old in-line
	 * connect did publish once it succeeded. For a value series that is
	 * a few hundred milliseconds of a stream that repeats at the channel
	 * rate, and discovery and availability go out on the first sample
	 * after. A STALE that lands in that gap is lost, as one landing in a
	 * backoff interval always was. `connecting` is tested first because
	 * `connected` is written without `lock` while it is set.
	 */
	if (connecting || !connected) {
		connect_wanted = true;
		k_mutex_unlock(&lock);
		return;
	}

	b = radiant_binding_get(s->source);
	if (b == NULL) {
		k_mutex_unlock(&lock);
		return;
	}

	/*
	 * The equipment type, cached for the discovery name. Gated on the
	 * binding's device type as well as the field id, because ids 0x00-0x1F
	 * belong to whichever profile adapter owns the source
	 * (radiant_bridge.h's allocation block) - 0x0D is only "equipment type"
	 * on an FE-C binding.
	 *
	 * A CHANGE RE-ARMS DISCOVERY for this source, which is the whole point:
	 * the retained config message is sent once, so an entity announced
	 * before the first page 16 would otherwise carry the generic name
	 * forever. Only on a change - the value repeats at 4 Hz, and
	 * re-publishing a retained config four times a second would be a
	 * broker-side storm. And at most SUBTYPE_REARM_MAX changes per source
	 * per boot; past that the change is ignored and the names stay.
	 */
	if (s->field_type == RADIANT_FIELD_ENUM_GENERIC &&
	    s->field_id == FEC_TYPE_FIELD_ID && b->devtype == FEC_DEVICE_TYPE &&
	    s->raw >= 0 && s->raw <= (int64_t)UINT8_MAX &&
	    (!subtype_known[s->source] ||
	     (subtype[s->source] != (uint8_t)s->raw &&
	      subtype_rearms[s->source] < SUBTYPE_REARM_MAX))) {
		if (subtype_known[s->source]) {
			subtype_rearms[s->source]++;
		}
		subtype_known[s->source] = true;
		subtype[s->source] = (uint8_t)s->raw;
		announced[s->source] = 0u;
		announced_derived[s->source] = 0u;
	}

	/* Two planes, for the same reason field_key() has a "d" prefix: a
	 * derived boolean and a profile field can carry the same id, and one
	 * bitmap would announce whichever arrived first and silently skip the
	 * other for the life of the binding. */
	if (s->field_id <= RADIANT_FIELD_ID_COMMON_MAX) {
		uint64_t *bits = ((s->flags & RADIANT_SAMPLE_DERIVED) != 0u)
					 ? &announced_derived[s->source]
					 : &announced[s->source];

		if ((*bits & BIT64(s->field_id)) == 0u &&
		    publish_discovery(s->source, s)) {
			*bits |= BIT64(s->field_id);
		}
	}

	uuid_str(b->uuid, uuid, sizeof(uuid));

	/*
	 * STALE is carried as the per-sensor availability topic going
	 * "offline", not as a value. Section 9.3's three levels again: the
	 * value topic keeps the last reading (HA's expire_after is what ages
	 * it out on its own), while availability is how the bridge SAYS the
	 * sensor is gone rather than leaving it to a timeout that the broker
	 * and HA have to agree about. A presence marker's 0 says the same;
	 * any other sample brings it back "online". Each only when the topic
	 * does not already say so (mqtt_avail.h).
	 */
	{
		bool stale = (s->flags & RADIANT_SAMPLE_STALE) != 0u;
		enum mqtt_avail want = mqtt_avail_wanted(
			stale, (s->flags & RADIANT_SAMPLE_PRESENCE) != 0u, s->raw);
		const char *status = mqtt_avail_payload(
			(enum mqtt_avail)avail_state[s->source], want);

		if (status != NULL) {
			(void)snprintf(work_topic, sizeof(work_topic),
				       "radiant/%s/%s/status",
				       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid);
			if (publish_raw(work_topic, status, true) == 0) {
				avail_state[s->source] = (uint8_t)want;
				if (stale) {
					mqtt_stats.published++;
				}
			} else if (stale) {
				mqtt_stats.publish_failed++;
			}
		}
		if (stale) {
			k_mutex_unlock(&lock);
			return;
		}
	}

	if ((s->flags & RADIANT_SAMPLE_PRESENCE) != 0u &&
	    presence_pub[s->source] == (uint8_t)(1u + (s->raw != 0 ? 1u : 0u))) {
		k_mutex_unlock(&lock);
		return;
	}

	{
		char key[8];

		field_key(s, key, sizeof(key));
		(void)snprintf(work_topic, sizeof(work_topic), "radiant/%s/%s/%s",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid, key);
	}

	/*
	 * value_SI = raw * 10^exp (radiant_bridge.h). Emitted as an integer
	 * mantissa and an exponent applied here rather than as a float: this
	 * image has no FP printf, and a hand-rolled fixed-point formatter is
	 * how a bridge starts publishing 6.9999999. Non-negative exponents are
	 * the rare case and are expanded; negative ones become a decimal
	 * point, which is what HA parses.
	 */
	if (s->exp == 0) {
		(void)snprintf(work_payload, sizeof(work_payload), "%lld",
			       (long long)s->raw);
	} else if (s->exp < 0) {
		int      digits = -s->exp;
		int64_t  scale = 1;
		long long whole;
		long long frac;
		int      i;

		for (i = 0; i < digits && i < 18; i++) {
			scale *= 10;
		}
		whole = (long long)(s->raw / scale);
		frac = (long long)(s->raw % scale);
		if (frac < 0) {
			frac = -frac;
		}
		(void)snprintf(work_payload, sizeof(work_payload),
			       "%s%lld.%0*lld",
			       (s->raw < 0 && whole == 0) ? "-" : "", whole,
			       digits, frac);
	} else {
		int64_t v = s->raw;
		int     i;

		for (i = 0; i < s->exp && i < 18; i++) {
			v *= 10;
		}
		(void)snprintf(work_payload, sizeof(work_payload), "%lld",
			       (long long)v);
	}

	if (publish_raw(work_topic, work_payload, false) == 0) {
		mqtt_stats.published++;
		if ((s->flags & RADIANT_SAMPLE_PRESENCE) != 0u) {
			presence_pub[s->source] = (uint8_t)(1u + (s->raw != 0 ? 1u : 0u));
		}
	} else {
		mqtt_stats.publish_failed++;
	}

	k_mutex_unlock(&lock);
}

static void mqtt_publish_sample(const struct radiant_sample *s)
{
	int64_t t0 = k_uptime_get();
	atomic_val_t ms;
	atomic_val_t prev;

	publish_sample(s);

	ms = (atomic_val_t)(k_uptime_get() - t0);
	do {
		prev = atomic_get(&max_pub_ms);
	} while (ms > prev && !atomic_cas(&max_pub_ms, prev, ms));
}

/*
 * Runs on the self-channel thread. Records what is owed and returns: no
 * publish, no socket call, and never `lock` - see "What binding_changed() owes" above for why.
 */
static void mqtt_binding_changed(uint32_t source, const struct radiant_binding *b)
{
	k_spinlock_key_t key;

	if (source >= RADIANT_BINDING_MAX) {
		return;
	}

	key = k_spin_lock(&owed_lock);

	owed_rearm[source] = true;

	/* Released: the sensor's retained status would otherwise say "online"
	 * on the broker for good. */
	if (b == NULL && bound_uuid[source] != 0u) {
		(void)radiant_owed_add(&owed_offline, bound_uuid[source]);
	}

	/* REACHABLE since the binding store: a sensor released when a host took
	 * its channel keeps its record, and pairing it again reuses its uuid
	 * (binding_store.h), so a bind can carry a uuid whose "offline" is still
	 * owed. Cancelled on ANY source, so that "offline" is not sent over the
	 * "online" the next sample publishes. */
	if (b != NULL) {
		(void)radiant_owed_cancel(&owed_offline, b->uuid);
	}

	bound_uuid[source] = (b != NULL) ? b->uuid : 0u;

	k_spin_unlock(&owed_lock, key);
}

RADIANT_SINK_DEFINE(radiant_mqtt_sink, mqtt_want, mqtt_publish_sample,
		    mqtt_binding_changed);

/* ── Keepalive ─────────────────────────────────────────────────────────────── */

/*
 * mqtt_live() must be called often enough to send a PINGREQ inside the
 * keepalive interval, and mqtt_input() is what lets the client see the PINGRESP
 * and any DISCONNECT. Neither can hang off publish(): a bridge whose sensors
 * have all walked away stops publishing entirely, and that is exactly when a
 * broker would otherwise drop the connection for missing pings - so the
 * quietest case would be the one that breaks.
 *
 * Same priority as the pump, below the ANT host thread, for the same reason.
 *
 * 2048, THE PUMP'S SIZE, because this thread runs keepalive_connect() and is
 * now the only thread that does (the pump carried the connect path until it
 * moved here). The 1176-of-1536-unused reading this was sized against was
 * taken with no broker reachable, so it never covered a connect - or, for that
 * matter, a send - on this thread. Matching the stack that carried the connect
 * path since the sink was written is the cheap way not to find that number out
 * by fault.
 */
#define MQTT_KEEPALIVE_STACK 2048

/*
 * Free stack on the two threads this file's network I/O can run on. The
 * keepalive thread carries the owed "offline" publish and EVERY connect, for
 * a sample's request or an owed "offline" alike; it already ran mqtt_live()
 * down the same send path (CONFIG_NET_TC_TX_COUNT=0: the IPv6/TCP/OpenThread
 * transmit runs on the caller's stack), so this is a baseline, not a verdict.
 * The self thread should no longer reach the send path at all. Needs the 0xAA
 * fill (CONFIG_INIT_STACKS) to mean anything.
 */
#if defined(CONFIG_INIT_STACKS) && defined(CONFIG_THREAD_STACK_INFO)
extern const k_tid_t mqtt_keepalive_tid;
#if defined(CONFIG_ANT_DONGLE_SELF_CHANNELS) && CONFIG_ANT_DONGLE_SELF_CHANNELS > 0
extern const k_tid_t self_channels_tid;
#endif

static void log_stack_high_water(void)
{
	size_t unused = 0u;

	if (k_thread_stack_space_get(mqtt_keepalive_tid, &unused) == 0) {
		LOG_INF("mqtt: keepalive stack %u of %u bytes never used",
			(unsigned int)unused, MQTT_KEEPALIVE_STACK);
	}
#if defined(CONFIG_ANT_DONGLE_SELF_CHANNELS) && CONFIG_ANT_DONGLE_SELF_CHANNELS > 0
	if (k_thread_stack_space_get(self_channels_tid, &unused) == 0) {
		LOG_INF("mqtt: self-channel stack %u bytes never used",
			(unsigned int)unused);
	}
#endif
}
#else
static void log_stack_high_water(void)
{
}
#endif

/* A bridge that takes pairing commands from the broker connects unasked. */
#define PAIRING_WANTS_BROKER IS_ENABLED(CONFIG_ANT_DONGLE_MQTT_PAIRING)

static void mqtt_keepalive_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		static uint32_t passes;

		k_sleep(K_MSEC(500));

		k_mutex_lock(&lock, K_FOREVER);
		if (connected) {
			(void)mqtt_live(&client);
			(void)mqtt_input(&client);
		}
		/*
		 * The publish path's drain covers a busy bridge; this one
		 * covers the quiet case, where an evicted sensor was the last
		 * thing publishing.
		 *
		 * THIS IS THE ONLY THREAD THAT CONNECTS, for two reasons. A
		 * sample's request (connect_wanted) is the busy case: the drain
		 * thread must not pay for a TCP timeout. An owed "offline" is
		 * the quiet case: on a bridge with nothing left publishing, no
		 * sample will ever ask, and the released sensor's retained
		 * status would read "online" on the broker for good. And with
		 * CONFIG_ANT_DONGLE_MQTT_PAIRING the bridge always wants the
		 * broker: with nothing paired there is no sample to ask, and
		 * the command that opens the pairing window could never reach
		 * it. Any of these is
		 * reason enough to connect. (`connecting` is only ever true
		 * inside this thread's own call, so it needs no test here.)
		 *
		 * This does not turn the 500 ms tick into a 500 ms retry:
		 * keepalive_connect() refuses with one comparison until the
		 * backoff deadline passes, and every way an attempt can fail
		 * (connect error, no CONNACK, a refused CONNACK, a later
		 * disconnect) arms that backoff. A broker that is down costs
		 * one attempt per backoff interval, 5 s doubling to 5 min.
		 *
		 * The connect blocks only this thread: keepalive_connect()
		 * drops `lock` for the blocking phase, and publish() declines
		 * rather than waiting while it is out. Lock order is `lock`
		 * then owed_lock, never the reverse, and offline_owed() drops
		 * the spinlock before anything here touches a socket.
		 */
		if (!connected && (connect_wanted || PAIRING_WANTS_BROKER ||
				   offline_owed())) {
			(void)keepalive_connect();
		}
		drain_owed();
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
		if (connected) {
			light_service();
		}
#endif
#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
		if (connected) {
			ecomp_service();
		}
#endif
#ifdef CONFIG_ANT_DONGLE_MQTT_PAIRING
		if (connected) {
			pairing_service();
		}
#endif

		/*
		 * Once a minute, on the same console everything else in this
		 * image reports to. Counters that are only ever incremented
		 * are counters nobody reads, and "the bridge published
		 * nothing" needs to be distinguishable from "the bridge
		 * published and every publish failed" without a debugger -
		 * which is the situation on every board but this one.
		 */
		if ((++passes % 120u) == 0u) {
			LOG_INF("mqtt: %s, published=%u failed=%u "
				"connects=%u/%u attempted",
				connected ? "connected" : "disconnected",
				mqtt_stats.published, mqtt_stats.publish_failed,
				mqtt_stats.connect_attempts -
					mqtt_stats.connect_failed,
				mqtt_stats.connect_attempts);
			LOG_INF("mqtt: offline_overflow=%u", owed_offline.overflow);
			LOG_INF("mqtt: bus posted=%u dropped=%u max_pub_ms=%d",
				radiant_bridge_stats_get()->posted,
				radiant_bridge_stats_get()->dropped,
				(int)atomic_clear(&max_pub_ms));
			log_stack_high_water();
		}
		k_mutex_unlock(&lock);
	}
}

K_THREAD_DEFINE(mqtt_keepalive_tid, MQTT_KEEPALIVE_STACK, mqtt_keepalive_fn,
		NULL, NULL, NULL, RADIANT_ANT_HOST_THREAD_PRIORITY + 2, 0, 0);
