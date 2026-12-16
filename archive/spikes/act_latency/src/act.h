/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: clean-room. Phase 0B transport spike, written from
 * docs/radiant-actuator.md and the plan's Phase 0B table, against
 * radiant/include/radiant/radiant_ant.h. Nothing here derives from sdk-ant.
 */
#ifndef ACT_H_
#define ACT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#define ACT_CH        0u
#define ACT_NET       0u
#define ACT_DEV_TYPE  0x74u
#define ACT_DEV_NUM   30001u
#define ACT_TX_TYPE   5u
#define ACT_FREQ      57u

/* Command opcodes on the air (spike only). */
#define ACT_OP_ACK    0xA0u  /* one acked packet, 40-bit tag; shifting: harder */
#define ACT_OP_ACK_E  0xA4u  /* the same, shifting: easier */
#define ACT_OP_FWD    0xA8u  /* primary to member, forwarded shift (+dir in bit 0) */
#define ACT_OP_BURST2 0xA1u  /* 2-packet burst, 64-bit tag */
#define ACT_OP_BURST3 0xA2u  /* 3-packet burst, 64-bit tag */
#define ACT_OP_BLE    0xB0u  /* B1 notification, link-encrypted, no tag */
#define ACT_OP_ADV    0xB3u  /* B3 advertising burst, 64-bit tag */
#define ACT_OP_REPORT 0xC0u  /* R1 report (component to observer) */

enum act_link {
	LINK_ACK = 0,
	LINK_BURST2,
	LINK_BURST3,
	LINK_COLD,      /* remote closed until a press, then search + ack */
	LINK_B1,        /* BLE connection, remote = peripheral */
	LINK_B3,        /* BLE advertising burst, component scans */
	LINK_RI,        /* receiver-initiated: open on press, queue ack before sync, close */
	LINK_BW,        /* BLE connection, bonded; the remote writes the Control Point */
	LINK_COUNT
};

extern const char *const act_link_names[LINK_COUNT];

/* Device number of this node's channel 0 (component: its master; remote: the
 * master it talks to). Shell `act devnum`. Default ACT_DEV_NUM. */
extern uint16_t act_dev_num;
/* RF channel of channel 0 (and of the forwarding channel). Shell `act freq`. */
extern uint8_t act_freq;

/* Shifting figures: the direction a press means, known to both ends from the
 * remote's press counter alone (a pseudo-random sequence), so the component
 * can tell a command meant for another press. +1 harder, -1 easier. */
static inline int act_dir_of(uint32_t ctr)
{
	return (((uint16_t)ctr * 40503u) & 0x8000u) ? 1 : -1;
}
int act_link_parse(const char *s);

/* Microseconds since boot, from the 32768 Hz cycle counter (30.5 us steps). */
static inline uint64_t act_now_us(void)
{
	return k_ticks_to_us_floor64((uint64_t)k_uptime_ticks());
}

/* Tag over `msg` (header + body) under the spike key: first `n` bytes of
 * AES-CMAC. Returns 0 or -EIO. */
int act_tag(const uint8_t *msg, size_t len, uint8_t *out, size_t n);
int act_tag_check(const uint8_t *msg, size_t len, const uint8_t *tag, size_t n);

/* Latency statistics (component). */
void stats_reset(void);
void stats_add(uint32_t lat_us);
void stats_lost(void);
void stats_note(const char *what);   /* counted extras: "dup", "late", "badtag" */
void stats_print(const struct shell *sh);
void stats_dump(const struct shell *sh);
void pwr_print(const struct shell *sh, bool reset);

/* The press line, gpio0 pin CONFIG_ACT_PRESS_PIN. */
int line_init(bool output);
void line_set(int v);
int line_get(void);
int line_irq(bool on, void (*cb)(void));

#if defined(CONFIG_ACT_BLE)
/* Component side */
int ble_comp_start(enum act_link link);
void ble_comp_stop(void);
/* Component, the forward hop of a primary: it is the peripheral and GATT client
 * of its member, as a lever is of a gear changer. */
int ble_fwd_start(void);
void ble_fwd_drop(void);
int ble_fwd_send(uint32_t ctr);      /* answered by fwd_ble_done() */
void fwd_ble_done(int rc);
/* Remote side */
int ble_remote_start(enum act_link link);
void ble_remote_stop(void);
int ble_remote_send(uint32_t ctr);
void ble_status(const struct shell *sh);
int ble_comp_report(uint8_t rep);
/* Component, bw: a command was executed (leaves the BLE standby). */
void ble_comp_input(void);
/* Component, bw: the link runs at its standby rate. */
bool ble_comp_slow(void);
/* Remote, bw: the write was answered (rc 0) or failed. */
void remote_bw_done(int rc);
#endif

/* Component: a command arrived and was authenticated, `ctr` is the remote's
 * press counter. Defined by component.c, called from the radio paths. */
void comp_execute(uint32_t ctr, uint8_t via);
/* The same with a shift direction (+1/-1; 0 = none, the plain latency arms). */
void comp_execute_dir(uint32_t ctr, uint8_t via, int dir);

/* Remote: a report counter arrived (R1). */
void remote_report_seen(uint8_t rep);

#endif
