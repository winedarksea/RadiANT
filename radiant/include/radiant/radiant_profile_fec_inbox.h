/* SPDX-License-Identifier: Apache-2.0 */
#ifndef RADIANT_PROFILE_FEC_INBOX_H_
#define RADIANT_PROFILE_FEC_INBOX_H_

#include <stdbool.h>
#include <stdint.h>

struct radiant_profile_fec_inbox_entry {
	uint8_t body[8];
	uint8_t sequence;
	uint32_t epoch;
};

enum radiant_profile_fec_inbox_result {
	RADIANT_PROFILE_FEC_INBOX_EMPTY,
	RADIANT_PROFILE_FEC_INBOX_PAGE,
	RADIANT_PROFILE_FEC_INBOX_DROPPED,
};

#define RADIANT_PROFILE_FEC_INBOX_FIFO_SLOTS 3u
#define RADIANT_PROFILE_FEC_INBOX_CONTROL_SLOTS 4u

/* Caller serializes push and pop. Four control pages may have replacement
 * slots. The remaining three entries hold FIFO traffic.
 */
struct radiant_profile_fec_inbox {
	struct radiant_profile_fec_inbox_entry entries[RADIANT_PROFILE_FEC_INBOX_CONTROL_SLOTS +
						      RADIANT_PROFILE_FEC_INBOX_FIFO_SLOTS];
	struct radiant_profile_fec_inbox_entry dropped;
	uint8_t capabilities;
	uint8_t count;
	uint8_t fifo_count;
	uint8_t sequence;
	uint8_t drop_after;
	bool replace_setpoints;
	bool have_drop;
};

/* Use the capability bits from FE-C page 54. With replacement disabled, all
 * admitted pages share the three FIFO entries.
 */
void radiant_profile_fec_inbox_init(struct radiant_profile_fec_inbox *inbox, uint8_t capabilities,
				    bool replace_setpoints);

/* Returns 0 if queued, -ENOTSUP if ignored, or -ENOMEM if the FIFO is full.
 * Each supported control advances the sequence. A full FIFO retains the
 * newest dropped control for a FAIL status with its original payload.
 */
int radiant_profile_fec_inbox_push(struct radiant_profile_fec_inbox *inbox, const uint8_t *body,
				   uint32_t epoch);
enum radiant_profile_fec_inbox_result
radiant_profile_fec_inbox_pop(struct radiant_profile_fec_inbox *inbox,
			     struct radiant_profile_fec_inbox_entry *entry);

#endif /* RADIANT_PROFILE_FEC_INBOX_H_ */
