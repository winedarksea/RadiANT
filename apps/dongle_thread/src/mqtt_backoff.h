/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mqtt_backoff.h - the MQTT sink's reconnect backoff, as pure arithmetic.
 *
 * mqtt_sink.c owns the lock, the clock and the client; this header owns the
 * policy, so apps/dongle_thread/tests/mqtt_backoff runs it on native_sim. No
 * Zephyr include, no state of its own: the caller passes the time in
 * (k_uptime_get(), milliseconds) and keeps one struct mqtt_backoff.
 *
 * THE POLICY. Every failed attempt and every disconnect arms a deadline of the
 * current interval and doubles the interval, 5 s up to 5 min. An attempt
 * before the deadline is refused with one comparison.
 *
 * WHEN THE INTERVAL RESETS. Not at CONNACK. A broker that accepts and then
 * drops us at once - two units sharing a client id, a broker that refuses our
 * first publish - would otherwise be reconnected every 5 s for good, because
 * each CONNACK reset what the disconnect had doubled. A session has to EARN
 * the reset: MQTT_BACKOFF_CLEAR_PUBLISHES successful publishes, or
 * MQTT_BACKOFF_CLEAR_CONNECTED_MS connected. A disconnect before either keeps
 * doubling.
 *
 * The test is made at the disconnect, not on a timer: the interval only
 * matters when the next deadline is set, so mqtt_backoff_arm() asks whether
 * the session that just ended earned the reset, and starts the new deadline
 * from the minimum if it did. That is the same outcome as clearing at the
 * third publish or at 60 s, with nothing to tick.
 *
 * Caller serialises every call (mqtt_sink.c: `lock`, or keepalive_connect()'s
 * blocking phase, where no other thread touches the sink).
 */

#ifndef MQTT_BACKOFF_H_
#define MQTT_BACKOFF_H_

#include <stdbool.h>
#include <stdint.h>

#define MQTT_BACKOFF_MIN_MS 5000u
#define MQTT_BACKOFF_MAX_MS 300000u
/* A session that has published this many times, or stayed connected this
 * long, is healthy: its disconnect starts again from MQTT_BACKOFF_MIN_MS. */
#define MQTT_BACKOFF_CLEAR_PUBLISHES 3u
#define MQTT_BACKOFF_CLEAR_CONNECTED_MS 60000

struct mqtt_backoff {
	/* No attempt before this uptime. 0: no deadline. */
	int64_t next_attempt_ms;
	/* The interval the NEXT arm will use. */
	uint32_t interval_ms;
	/* A session is open: CONNACK accepted and no disconnect since. */
	bool in_session;
	int64_t session_start_ms;
	/* Successful publishes in the open session, saturating. */
	uint32_t session_publishes;
};

static inline void mqtt_backoff_init(struct mqtt_backoff *b)
{
	b->next_attempt_ms = 0;
	b->interval_ms = MQTT_BACKOFF_MIN_MS;
	b->in_session = false;
	b->session_start_ms = 0;
	b->session_publishes = 0u;
}

/* May a connect be attempted at `now`? */
static inline bool mqtt_backoff_may_attempt(const struct mqtt_backoff *b, int64_t now)
{
	return b->next_attempt_ms == 0 || now >= b->next_attempt_ms;
}

/* CONNACK accepted at `now`. Deliberately does NOT reset the interval. */
static inline void mqtt_backoff_session_start(struct mqtt_backoff *b, int64_t now)
{
	b->in_session = true;
	b->session_start_ms = now;
	b->session_publishes = 0u;
}

/* A publish on the open session succeeded. Outside a session it counts for
 * nothing. */
static inline void mqtt_backoff_published(struct mqtt_backoff *b)
{
	if (b->in_session && b->session_publishes < UINT32_MAX) {
		b->session_publishes++;
	}
}

/* Has the open session earned the reset at `now`? False with no session. */
static inline bool mqtt_backoff_session_proven(const struct mqtt_backoff *b, int64_t now)
{
	return b->in_session && (b->session_publishes >= MQTT_BACKOFF_CLEAR_PUBLISHES ||
				 now - b->session_start_ms >= MQTT_BACKOFF_CLEAR_CONNECTED_MS);
}

/*
 * An attempt failed, or the session ended, at `now`: close the session and set
 * the next deadline. Once per attempt: a deadline still in the future means
 * this attempt has already armed it (the CONNACK timeout's mqtt_abort() raises
 * MQTT_EVT_DISCONNECT, whose handler arms too, and arming twice quadrupled the
 * interval), so a second call only closes the session.
 */
static inline void mqtt_backoff_arm(struct mqtt_backoff *b, int64_t now)
{
	const bool proven = mqtt_backoff_session_proven(b, now);

	b->in_session = false;
	b->session_publishes = 0u;

	if (b->next_attempt_ms > now) {
		return;
	}
	if (proven) {
		b->interval_ms = MQTT_BACKOFF_MIN_MS;
	}
	b->next_attempt_ms = now + (int64_t)b->interval_ms;
	if (b->interval_ms < MQTT_BACKOFF_MAX_MS) {
		b->interval_ms *= 2u;
		if (b->interval_ms > MQTT_BACKOFF_MAX_MS) {
			b->interval_ms = MQTT_BACKOFF_MAX_MS;
		}
	}
}

/* An attempt that cannot start working (an unparseable broker address): the
 * next arm uses the cap. */
static inline void mqtt_backoff_set_max(struct mqtt_backoff *b)
{
	b->interval_ms = MQTT_BACKOFF_MAX_MS;
}

/* Milliseconds until the next attempt is allowed at `now`, 0 if it already is.
 * For the log lines. */
static inline uint32_t mqtt_backoff_wait_ms(const struct mqtt_backoff *b, int64_t now)
{
	if (b->next_attempt_ms == 0 || now >= b->next_attempt_ms) {
		return 0u;
	}
	return (uint32_t)(b->next_attempt_ms - now);
}

#endif /* MQTT_BACKOFF_H_ */
