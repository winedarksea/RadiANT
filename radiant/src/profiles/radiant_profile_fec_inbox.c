/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_profile_fec_inbox.h>
#include <radiant/radiant_profile_fec_tx.h>

void radiant_profile_fec_inbox_init(struct radiant_profile_fec_inbox *inbox, uint8_t capabilities,
				    bool replace_setpoints)
{
	*inbox = (struct radiant_profile_fec_inbox){
		.capabilities = capabilities,
		.sequence = RADIANT_PROFILE_FEC_CMD_NO_SEQ,
		.replace_setpoints = replace_setpoints,
	};
}

static uint8_t control_capability(uint8_t page)
{
	switch (page) {
	case RADIANT_PROFILE_FEC_PAGE_BASIC_RESISTANCE:
		return RADIANT_PROFILE_FEC_CAP_BASIC_RESISTANCE;
	case RADIANT_PROFILE_FEC_PAGE_TARGET_POWER:
		return RADIANT_PROFILE_FEC_CAP_TARGET_POWER;
	case RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE:
	case RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE:
		return RADIANT_PROFILE_FEC_CAP_SIMULATION;
	default:
		return 0u;
	}
}

static void remove_entry(struct radiant_profile_fec_inbox *inbox, uint8_t index)
{
	inbox->count--;
	memmove(&inbox->entries[index], &inbox->entries[index + 1u],
		(inbox->count - index) * sizeof(inbox->entries[0]));
}

int radiant_profile_fec_inbox_push(struct radiant_profile_fec_inbox *inbox, const uint8_t *body,
				   uint32_t epoch)
{
	bool control = (control_capability(body[0]) & inbox->capabilities) != 0u;
	struct radiant_profile_fec_inbox_entry entry = {
		.sequence = RADIANT_PROFILE_FEC_CMD_NO_SEQ,
		.epoch = epoch,
	};

	if (control) {
		/* FE-C 8.12.3.2 counts every supported command. */
		inbox->sequence = (inbox->sequence >= 254u) ? 0u : (uint8_t)(inbox->sequence + 1u);
		entry.sequence = inbox->sequence;
	} else if (body[0] != RADIANT_PROFILE_FEC_PAGE_USER_CONFIG &&
		   body[0] != RADIANT_PROFILE_FEC_PAGE_REQUEST) {
		return -ENOTSUP;
	}

	memcpy(entry.body, body, sizeof(entry.body));
	if (control && inbox->replace_setpoints) {
		for (uint8_t i = 0u; i < inbox->count; i++) {
			if (inbox->entries[i].body[0] == body[0]) {
				remove_entry(inbox, i);
				break;
			}
		}
	} else {
		if (inbox->fifo_count == RADIANT_PROFILE_FEC_INBOX_FIFO_SLOTS) {
			if (control) {
				inbox->dropped = entry;
				inbox->drop_after = inbox->count;
				inbox->have_drop = true;
			}
			return -ENOMEM;
		}
		inbox->fifo_count++;
	}

	inbox->entries[inbox->count++] = entry;
	return 0;
}

enum radiant_profile_fec_inbox_result
radiant_profile_fec_inbox_pop(struct radiant_profile_fec_inbox *inbox,
			     struct radiant_profile_fec_inbox_entry *entry)
{
	/* A newer enqueue can fit before the worker reaches the drop. Publish the
	 * drop at its receive position so it cannot overwrite that newer status.
	 */
	if (inbox->have_drop && inbox->drop_after == 0u) {
		*entry = inbox->dropped;
		inbox->have_drop = false;
		return RADIANT_PROFILE_FEC_INBOX_DROPPED;
	}
	if (inbox->count == 0u) {
		return RADIANT_PROFILE_FEC_INBOX_EMPTY;
	}

	*entry = inbox->entries[0];
	remove_entry(inbox, 0u);
	if (!inbox->replace_setpoints || entry->sequence == RADIANT_PROFILE_FEC_CMD_NO_SEQ) {
		inbox->fifo_count--;
	}
	if (inbox->have_drop) {
		inbox->drop_after--;
	}
	return RADIANT_PROFILE_FEC_INBOX_PAGE;
}
