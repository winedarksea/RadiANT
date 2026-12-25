/* SPDX-License-Identifier: Apache-2.0 */
/*
 * replay.c - the repair decision of api_tracked_frame(), made from the stack's
 * own modules, as a host library for replay.py. Build (replay.py does it):
 *
 *   gcc -O2 -shared -fPIC -I radiant/include replay.c radiant/src/radiant_crc_repair.c
 *       radiant/src/radiant_frame.c radiant/src/radiant_profile_sanity.c
 *
 * with -DRADIANT_CRC_REPAIR_STILL_FRAMES=.. and so on for other settings.
 */
#include <string.h>

#include <radiant/radiant_crc_repair.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_profile_sanity.h>

static struct radiant_crc_repair_history hist;

enum { DROPPED, CLEAN, REPAIRED, UNPROVEN };

void rp_reset(void)
{
	(void)radiant_crc_repair_init();
	memset(&hist, 0, sizeof(hist));
}

void rp_forget(int ch)
{
	radiant_crc_repair_forget(&hist, (uint8_t)ch);
}

void rp_note(int ch, const uint8_t *payload)
{
	radiant_crc_repair_note(&hist, (uint8_t)ch, payload, 8u);
}

int rp_agrees(int ch, const uint8_t *payload)
{
	return radiant_crc_repair_agrees(&hist, (uint8_t)ch, payload, 8u) ? 1 : 0;
}

int rp_implausible(int type, const uint8_t *payload)
{
	return radiant_profile_sanity_implausible((uint8_t)type, payload, 8u) ? 1 : 0;
}

/* addr: the 4 matched bytes; raw: type, trans type, control, d0..d7, CRC.
 * Changes no history. out: the payload after repair. */
int rp_frame(int ch, const uint8_t *addr, const uint8_t *raw, int tt, uint8_t *out)
{
	struct radiant_frame_wire w;
	struct radiant_frame f;
	uint16_t rx = (uint16_t)((raw[11] << 8) | raw[12]);
	uint16_t c;
	bool bad;

	memset(&w, 0, sizeof(w));
	memcpy(w.addr, addr, 4u);
	w.addr[4] = raw[0];
	w.addr_len = 5u;
	memcpy(w.body, &raw[1], 10u);
	w.body_len = 10u;
	c = radiant_crc16(radiant_crc16(RADIANT_CRC_INIT, w.addr, 5u), w.body, 10u);
	bad = c != rx;
	if (bad) {
		int rc = radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, w.addr, 5u,
					    w.body, 10u, rx);

		if (rc != RADIANT_CRC_REPAIR_BODY && rc != RADIANT_CRC_REPAIR_IN_CRC) {
			return DROPPED;
		}
	}
	if (radiant_frame_decode(RADIANT_FRAME_CFG_TRACKING, &w, RADIANT_FRAME_TRUSTED_CRC,
				 &f) != RADIANT_FRAME_OK ||
	    radiant_frame_msg_type(f.ctrl_byte) != RADIANT_MSG_BROADCAST || w.body[0] != tt) {
		return DROPPED;
	}
	memcpy(out, f.payload, 8u);
	if (!bad) {
		return CLEAN;
	}
	if (radiant_profile_sanity_implausible(raw[0], f.payload, f.payload_len)) {
		return DROPPED;
	}
	return radiant_crc_repair_agrees(&hist, (uint8_t)ch, f.payload, f.payload_len)
		? REPAIRED : UNPROVEN;
}
