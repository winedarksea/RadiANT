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
 *   confirmed it (owner ruling 2026-12-19, below): the refusal says it never
 *   ran. A new session id fails what was outstanding with *restart*
 *   (section 9), a page 35 press included: its fate is unknown (it may have
 *   run, its answer lost to the restart), so it is never sent again, and
 *   the rider presses again (owner ruling 23, 2026-12-19: a lost tap over a
 *   double shift).
 *   The procedure counter is reserved in blocks of 64: the block's end goes
 *   through io.persist before the first counter of the block is used, and a
 *   restart begins at the persisted end (section 6, the advance-before-use
 *   rule of radiant_node_ident).
 * - struct radiant_act_pairer (CONFIG_RADIANT_SEC_X25519): a pairing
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
	 * the new `counter`; ctl->resend_from is the counter it replaces. A
	 * held command asked again under its own counter comes here too, with
	 * `counter` its own. */
	void (*send)(void *user, const uint8_t burst[24], uint32_t counter);
};

struct radiant_act_ctl_proc {
	bool used;
	bool outstanding;    /* sent and not retired by a new session */
	bool is_ri;          /* a page 35 frame: never stale, never resent */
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
	uint32_t counter;
	uint32_t session_id; /* the session it was sent under */
	uint32_t serial;     /* insertion order, for eviction */
	int64_t t0_ms;
	/* the broadcast page 33 showed it ended with no tagged answer of
	 * that: ask again under its own counter (radiant_act_ctl_ask()) */
	bool ask;
	uint8_t asks;        /* asked so far */
	/* The broadcast page 33 named it (its slot and procedure number):
	 * the component took its counter. Untagged, so timing only, never a
	 * result: `running` while that page showed it in progress (accepted,
	 * pending, executing), cleared by one showing it ended; `seen_ms` the
	 * last such page (radiant_act_ctl_seen()). Beside `asks`: no padding. */
	bool seen;
	bool running;
	int64_t ask_ms;      /* the last ask */
	int64_t seen_ms;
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
/* A page 35 frame: `press_id` the full press id (its low two bits go). One
 * never answered when page 48 shows a new id fails with *restart*, as any
 * outstanding command does (section 9), and is not sent again: a frame the
 * radio took may have run before the restart (owner ruling 23,
 * 2026-12-19). A frame the radio never took is the caller's to make again
 * under the new id, as a new input (apps/remote rm_link.c). */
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
 * outstanding under its counter, which is idempotent. Its fate is unknown
 * (the refusal that held it was forged), so it is never resent under a new
 * counter (owner ruling 23): if it never ran and the component has since
 * taken a higher counter, the component drops it, and it ends unanswered,
 * as the caller times it out. So a forged page 48 and a forged refusal
 * cannot make a relative command run twice, and no command that goes out
 * in a known session waits for anything new. */
int radiant_act_ctl_hear(struct radiant_act_ctl *c, int64_t now_ms,
			 const uint8_t *data, size_t len, uint32_t *counter);

/*
 * A lost tagged answer, asked for again (sections 6 and 14.3, owner ruling
 * 65). The component sends a change's tagged page 33 once (a terminal one
 * once more only when its burst failed, ruling 66), and a burst the radio
 * delivered but the controller lost is not sent again, so a command whose
 * *completed* went missing stayed at *executing* until the caller timed it
 * out. The broadcast form of page
 * 33 that follows every change is untagged, so it proves nothing, but it
 * says when to ask: one naming this slot and a sent command's procedure
 * number in a terminal state, while that command has no terminal tagged
 * answer, marks it. radiant_act_ctl_ask() then names one marked command at
 * most every RADIANT_ACT_CTL_ASK_GAP_MS, at most RADIANT_ACT_CTL_ASKS times
 * each, and radiant_act_ctl_ask_burst() builds its burst: the same command
 * under its own counter, which the component answers from its result (a
 * repeat, never run again). Its age is the true one, saturating at 2.52 s,
 * so a component that never took the counter refuses it as too old instead
 * of running it late. A forged broadcast costs at most those asks.
 */
#define RADIANT_ACT_CTL_ASKS        3u
#define RADIANT_ACT_CTL_ASK_GAP_MS  1000

/* The next command to ask for again: 0 and its counter (the ask counted),
 * -ENOENT for none due. */
int radiant_act_ctl_ask(struct radiant_act_ctl *c, int64_t now_ms,
			uint32_t *counter);
/* The burst that asks for `counter` again: 0, -ENOENT for an unknown,
 * retired or terminally answered counter (or a page 35 frame, or a held
 * command). */
int radiant_act_ctl_ask_burst(struct radiant_act_ctl *c, int64_t now_ms,
			      uint32_t counter, uint8_t out[24]);

/* Whether a tagged page (16 bytes) is the component's answer to `counter`
 * in the current session: any page, not only page 33 (a Query's answer is
 * the page it asked for). Sets nothing: radiant_act_ctl_hear() keeps the
 * results. */
bool radiant_act_ctl_tagged(const struct radiant_act_ctl *c, uint32_t counter,
			    const uint8_t data[16]);

/*
 * Whether the broadcast page 33 has named `counter` (outstanding) since it
 * was sent: true, when it last did, and whether that page showed it still
 * in progress. The broadcast is untagged, so this is never a result; it
 * says the component took the counter, so a caller timing the command out
 * for want of a tagged answer can tell "lost on the way" from "running,
 * its answer lost" (both tagged answers of a long move lost, bench
 * 2026-12-21). Only the page naming this counter's own procedure number
 * counts: the previous command's end is not this one's.
 */
bool radiant_act_ctl_seen(const struct radiant_act_ctl *c, uint32_t counter,
			  int64_t *seen_ms, bool *running);

/* The newest result of `counter`: true and its state and reason. */
bool radiant_act_ctl_result(const struct radiant_act_ctl *c, uint32_t counter,
			    uint8_t *state, uint8_t *reason);

#if defined(CONFIG_RADIANT_SEC_X25519)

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

/* The waits of 28.1.6. A candidate is left when no page 60 frame of a window
 * came from it for CANDIDATE_WAIT_MS, or when it has shown no frame 0 for
 * CANDIDATE_MAX_MS although it sends key frames: frame 0 comes every 2 s at
 * 4 Hz, so that is four of them missed in a row, and two such candidates
 * still leave time for a third in the 30 s. */
#define RADIANT_ACT_PAIRER_WINDOW_MS         60000 /* a window, from opening it */
#define RADIANT_ACT_PAIRER_CANDIDATE_WAIT_MS 2500
#define RADIANT_ACT_PAIRER_CANDIDATE_MAX_MS  10000
#define RADIANT_ACT_PAIRER_KEYS_WAIT_MS      20000
#define RADIANT_ACT_PAIRER_RESULT_WAIT_MS    5000
/* The component frees the pending slot 10 s after its result. */
#define RADIANT_ACT_PAIRER_ANSWER_WAIT_MS    9500
#define RADIANT_ACT_PAIRER_READY_MS          30000
#define RADIANT_ACT_PAIRER_FRAME_RETRIES     8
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
	int64_t candidate_ms;       /* MATCHING: this candidate was taken */
	bool have_devnum;
	uint16_t devnum;
	uint16_t exclude[RADIANT_ACT_PAIRER_EXCLUDE];
	uint8_t n_exclude;
	uint8_t key_chunks[36];
	uint8_t key_have;           /* bit i: chunk i */
	int64_t key_ms;             /* the first of them was heard */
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
/* A page from the master it tracks; returns the state. SEARCHING after a
 * hear or a tick means the candidate was left (no window, or not the one
 * wanted): the caller closes its channel and searches again without that
 * device number, on the radio's exclusion list too (28.1.2). */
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

#endif /* CONFIG_RADIANT_SEC_X25519 */

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_CONTROLLER_H_ */
