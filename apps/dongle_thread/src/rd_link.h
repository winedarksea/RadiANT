/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rd_link.h - an HR-RD strap's running dynamics, received on a channel linked
 * to its heart-rate binding (CONFIG_ANT_DONGLE_RD_LINK). See src/rd_link.c.
 *
 * Two contexts, the same split as the self channels: the RX tap (radiant's
 * event thread) only copies what it heard - rd_link_on_hr_page() and
 * rd_link_on_event() - and src/self_channels.c's polling thread calls
 * rd_link_poll(), the only place a radiant_ant_* call is made.
 */

#ifndef RD_LINK_H_
#define RD_LINK_H_

#include <stdint.h>

#include <radiant/radiant_ant.h>

/* A page from a bound heart-rate source, toggle already masked into `page`;
 * body = the 8 payload bytes. Event thread. */
void rd_link_on_hr_page(uint32_t source, uint8_t page, const uint8_t *body);

/* A binding index was (re)bound: forget the page 4 byte [1] the previous
 * sensor on it reported, so a new strap is judged on its own pages. */
void rd_link_source_bound(uint32_t source);

/* A response/event message (RESPONSE_EVENT). Event thread. */
void rd_link_on_event(const struct radiant_ant_msg *msg);

/* Once per self-channel poll, on that thread. `reset_gen` is the host
 * SYSTEM_RESET generation the poll just read. */
void rd_link_poll(uint32_t now_ms, uint32_t reset_gen);

#endif /* RD_LINK_H_ */
