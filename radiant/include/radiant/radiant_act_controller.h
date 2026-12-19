/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_controller.h - the controller side of the Equipment Component
 * Service on RadiANT (docs/radiant-actuator.md sections 6, 10, 14 and 28).
 *
 * Provenance: this project's own specification; the reference is
 * RadiantController in tools/ant_component.py and RadiantPairer in
 * tools/ant_section28.py.
 *
 * - struct radiant_act_ctl: one slot of one component. Numbers and tags its
 *   commands (page 32) and `ri` frames (page 35), retransmits with the age so
 *   far, believes only tagged answers to its own procedures (page 33 in its
 *   tagged form), and resends a command answered *rejected: stale session*
 *   under the id page 48 then shows, once a tagged answer under that id has
 *   confirmed it (owner ruling 2026-12-19, below). A new session id fails
 *   what was outstanding with *restart* (section 9).
 *   The procedure counter is reserved in blocks of 64: the block's end goes
 *   through io.persist before the first counter of the block is used, and a
 *   restart begins at the persisted end (section 6, the advance-before-use
 *   rule of radiant_node_ident).
 * - struct radiant_act_pairer (CONFIG_RADIANT_SEC_PAIRING_X25519): a pairing
 *   window on RadiANT (28.1.2-28.1.6) and the broadcast root set (28.2.4):
 *   the highest G unwrapped for the pairing is kept (io.persist_root) and a
 *   set below it refused.
 *
 * Kernel-free: callers pass the time in milliseconds and send the frames this
 * returns. Command bodies are the Control Point bytes (opcode first, 1-8
 * bytes, section 15.1); encoding them is the caller's.
 */
#ifndef RADIANT_ACT_CONTROLLER_H_
#define RADIANT_ACT_CONTROLLER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_sec.h>
#include <radiant/radiant_act_auth.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Procedures remembered per controller (outstanding or answered). */
#ifndef RADIANT_ACT_CTL_PROCS
#define RADIANT_ACT_CTL_PROCS 16
#endif

#define RADIANT_ACT_CTL_BLOCK 64u    /* counters reserved per flash write */

struct radiant_act_ctl_io {
	void *user;
	/* Persist `end`, the first counter not yet reserved; 0 on success.
	 * A failure refuses the command (-EIO): no counter is used before its
	 * block is stored. NULL: nothing is stored (a test, or RAM-only). */
	int (*persist)(void *user, uint32_t end);
	/* A resend after *rejected: stale session*: the burst to send, under
	 * the new `counter`; ctl->resend_from is the counter it replaces. */
	void (*send)(void *user, const uint8_t burst[24], uint32_t counter);
	/* A *pressed* or *released* (page 35) sent under a session that has
	 * since changed and never answered, sent again under the confirmed new
	 * id (owner ruling 2026-12-19: the first press after a component
	 * restart is delivered): the frame to send, under the new `counter`;
	 * ctl->resend_from is the counter it replaces. NULL: not sent. */
	void (*send_ri)(void *user, const uint8_t frame[8], uint32_t counter);
};

/* A press lost to a component restart is sent again only inside this age
 * (the component's own floor for an input, actuator 14.4). */
#define RADIANT_ACT_CTL_RI_RESEND_MS 1000u

struct radiant_act_ctl_proc {
	bool used;
	bool outstanding;    /* sent and not retired by a new session */
	bool is_ri;
	bool stale;          /* answered rejected: stale session */
	/* stale and sent under a session other than the one page 48 now
	 * shows: waits for a tagged answer under the new id (confirmed) */
	bool held;
	bool has_result;
	uint8_t state;
	uint8_t reason;
	uint8_t max_age_code;
	uint8_t body_len;
	uint8_t body[8];
	/* an ri: what radiant_act_ctl_ri() was given, for its resend */
	uint8_t ri_control;
	uint8_t ri_action;
	uint8_t ri_press;
	uint32_t ri_age_ms;
	uint32_t counter;
	uint32_t session_id; /* the session it was sent under */
	uint32_t serial;     /* insertion order, for eviction */
	int64_t t0_ms;
};

struct radiant_act_ctl {
	uint8_t k_slot[16];
	uint8_t slot;
	uint8_t device_type;
	uint16_t devnum;
	bool have_session;
	uint32_t session_id;
	/* page 48's id is a candidate until a tagged answer under it (only
	 * the component holds K_slot) confirms it */
	bool confirmed;
	/* while io.send runs for a resend: the counter it replaces */
	uint32_t resend_from;
	struct radiant_sec_key k_sess;
	uint32_t counter;        /* the next counter */
	uint32_t reserved_end;   /* counters below this are reserved */
	uint32_t serial;
	struct radiant_act_ctl_proc procs[RADIANT_ACT_CTL_PROCS];
	struct radiant_act_ctl_io io;
};

/* `restored_end`: the end io.persist last stored (0 for a new pairing, which
 * starts at counter 1). The session is unknown until page 48 is heard or
 * radiant_act_ctl_set_session() is called. */
void radiant_act_ctl_init(struct radiant_act_ctl *c, const uint8_t k_slot[16],
			  uint8_t slot, uint8_t device_type, uint16_t devnum,
			  uint32_t restored_end,
			  const struct radiant_act_ctl_io *io);
int radiant_act_ctl_set_session(struct radiant_act_ctl *c,
				uint32_t session_id);
/* Unpaired, or done with: K_slot and K_sess wiped, the whole state zeroed. */
void radiant_act_ctl_destroy(struct radiant_act_ctl *c);

/* A new command: the 24-byte burst and its counter. -EAGAIN with no session,
 * -EINVAL for a body of 0 or more than 8 bytes, -EIO when the counter block
 * could not be persisted. */
int radiant_act_ctl_command(struct radiant_act_ctl *c, int64_t now_ms,
			    const uint8_t *body, size_t len,
			    uint8_t max_age_code, uint8_t out[24],
			    uint32_t *counter);
/* The same command again with its age so far; -ENOENT for an unknown or
 * retired counter, -ETIMEDOUT past 2.52 s. */
int radiant_act_ctl_retransmit(struct radiant_act_ctl *c, int64_t now_ms,
			       uint32_t counter, uint8_t out[24]);
/* A page 35 frame: `press_id` the full press id (its low two bits go). A
 * *pressed* or *released* never answered when page 48 shows a new id is
 * held, as a command refused stale is, and once the id is confirmed goes
 * again through io.send_ri under it with the same press id and its age grown
 * by the wait (or expires past RADIANT_ACT_CTL_RI_RESEND_MS). */
int radiant_act_ctl_ri(struct radiant_act_ctl *c, int64_t now_ms,
		       uint8_t control, uint8_t action, uint8_t press_id,
		       uint32_t age_ms, uint8_t out[8], uint32_t *counter);

/* A message of the component: 8 bytes, or 16 for a tagged page. Returns 1 and
 * the counter whose result a verified tagged page 33 just set, 0 otherwise.
 * Page 48 sets the session (failing the old session's outstanding commands
 * with *restart*). Page 48 and the *rejected: stale session* refusal are both
 * untagged, so the new id is only a candidate (owner ruling 2026-12-19): a
 * command refused stale under another id is held, and resent through
 * io.send (or expired past its maximum age or 2.52 s) only once a tagged
 * page 33 under the new id - normally the answer to Request Control, which
 * a new session needs before any command - confirms it. A held command whose
 * own id turns out to be the confirmed one was never stale: it stays
 * outstanding under its counter, which is idempotent. So a forged page 48
 * and a forged refusal cannot make a relative command run twice, and no
 * command that goes out in a known session waits for anything new. */
int radiant_act_ctl_hear(struct radiant_act_ctl *c, int64_t now_ms,
			 const uint8_t *data, size_t len, uint32_t *counter);

/* The newest result of `counter`: true and its state and reason. */
bool radiant_act_ctl_result(const struct radiant_act_ctl *c, uint32_t counter,
			    uint8_t *state, uint8_t *reason);

#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)

/* 28.1.2-28.1.6, the controller's side of a window. */
enum radiant_act_pair_state {
	RADIANT_ACT_PAIRER_SEARCHING = 0,
	RADIANT_ACT_PAIRER_MATCHING,
	RADIANT_ACT_PAIRER_KEYS,
	RADIANT_ACT_PAIRER_SENDING,
	RADIANT_ACT_PAIRER_RESULT,
	RADIANT_ACT_PAIRER_CONFIRMING,
	RADIANT_ACT_PAIRER_JOINED,
	RADIANT_ACT_PAIRER_FAILED,
	RADIANT_ACT_PAIRER_TABLE_FULL,
};

#define RADIANT_ACT_PAIRER_CANDIDATE_WAIT_MS 2500
#define RADIANT_ACT_PAIRER_KEYS_WAIT_MS      10000
#define RADIANT_ACT_PAIRER_RESULT_WAIT_MS    5000
#define RADIANT_ACT_PAIRER_ANSWER_WAIT_MS    5000
#define RADIANT_ACT_PAIRER_READY_MS          30000
#define RADIANT_ACT_PAIRER_FRAME_RETRIES     4
#define RADIANT_ACT_PAIRER_EXCLUDE           8
#define RADIANT_ACT_ROOT_MISS_MESSAGES       40
#define RADIANT_ACT_ROOT_ASKS                3
#define RADIANT_ACT_MISMATCH_ASK_PERIODS     256

/* The broadcast root a controller holds for one pairing (28.2.4). */
struct radiant_act_root {
	bool have;
	uint32_t generation;    /* the highest G unwrapped */
	uint8_t k_bcast[16];
	uint8_t w;
};

struct radiant_act_pairer_io {
	void *user;
	/* Store the root (the highest G) for this pairing; may be NULL. */
	void (*persist_root)(void *user, const struct radiant_act_root *root);
};

struct radiant_act_pairer {
	enum radiant_act_pair_state state;
	uint8_t window;
	uint8_t kind;               /* 0: any */
	uint8_t scalar[32];
	uint8_t my_set[36];
	int64_t started_ms;
	int64_t since_ms;
	bool have_devnum;
	uint16_t devnum;
	uint16_t exclude[RADIANT_ACT_PAIRER_EXCLUDE];
	uint8_t n_exclude;
	uint8_t key_chunks[36];
	uint8_t key_have;           /* bit i: chunk i */
	uint8_t k_slot[16];
	uint8_t slot;
	uint8_t reply_index;
	uint8_t tries;
	bool x_auth;
	uint8_t root_chunks[30];
	uint8_t root_have;          /* bit i: chunk i */
	struct radiant_act_root root;
	bool asked;
	struct radiant_act_root_bind ask;
	int64_t asked_ms;
	uint8_t asks;
	bool mismatch;
	int64_t mismatch_ms;
	bool have_mismatch_ask;
	int64_t last_mismatch_ask_ms;
	struct radiant_act_pairer_io io;
};

/* `scalar`: a fresh X25519 private key for this window (one per window).
 * `kind` 0 takes any kind. `restored`: the root stored for a pairing being
 * resumed, or NULL (a new pairing starts with none). */
int radiant_act_pairer_init(struct radiant_act_pairer *p, int64_t now_ms,
			    uint8_t window, uint8_t kind,
			    const uint8_t scalar[32],
			    const struct radiant_act_root *restored,
			    const struct radiant_act_pairer_io *io);
/* The search acquired a master: true when it becomes the candidate. */
bool radiant_act_pairer_candidate(struct radiant_act_pairer *p,
				  int64_t now_ms, uint16_t devnum);
/* A page from the master it tracks; returns the state. */
enum radiant_act_pair_state radiant_act_pairer_hear(
	struct radiant_act_pairer *p, int64_t now_ms, uint16_t devnum,
	const uint8_t page[8]);
/* The page 61 frame for the next reply slot: true and `out`. */
bool radiant_act_pairer_next_reply(const struct radiant_act_pairer *p,
				   uint8_t out[8]);
void radiant_act_pairer_acked(struct radiant_act_pairer *p, int64_t now_ms,
			      bool ok);
/* Each Request Control sent on the slot (the root set answers one). */
void radiant_act_pairer_request_sent(struct radiant_act_pairer *p,
				     int64_t now_ms, uint32_t session_id,
				     uint32_t counter);
/* The tagged answer to the first Request Control arrived (28.1.6). */
void radiant_act_pairer_answered(struct radiant_act_pairer *p, bool ok);
/* True when Request Control should be sent again (28.2.4, 28.2.5). */
bool radiant_act_pairer_needs_root(struct radiant_act_pairer *p,
				   int64_t now_ms, uint32_t period_ms);
enum radiant_act_pair_state radiant_act_pairer_tick(
	struct radiant_act_pairer *p, int64_t now_ms);

#endif /* CONFIG_RADIANT_SEC_PAIRING_X25519 */

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_CONTROLLER_H_ */
