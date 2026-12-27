/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "ant_transport.h"

#define FRAME_LEN 60u

static const struct device *const uart = DEVICE_DT_GET(DT_ALIAS(ant_uart));

static uint8_t  wire[2048];
static uint32_t wire_n;

/* Everything the transport has sent and still sends, until the line is quiet.
 * The emulated UART calls the handler when the transmit interrupt is enabled
 * but not when a read makes room, as a real one would: enabled again here. An
 * empty transport turns it off itself. */
static void read_wire(void)
{
	uint32_t n;

	do {
		uart_irq_tx_enable(uart);
		k_sleep(K_MSEC(1)); /* the handler runs in a thread here */
		n = uart_emul_get_tx_data(uart, &wire[wire_n], sizeof(wire) - wire_n);
		wire_n += n;
	} while (n != 0u);
}

static void make_frame(uint8_t *out, uint8_t seq)
{
	for (uint32_t i = 0u; i < FRAME_LEN; i++) {
		out[i] = (uint8_t)(seq + i);
	}
}

/* The wire holds frames `first`, first + 1, ... whole and nothing else. */
static void assert_whole_frames(uint8_t first, uint32_t count)
{
	uint8_t want[FRAME_LEN];

	zassert_equal(wire_n, count * FRAME_LEN, "%u bytes for %u frames of %u",
		      wire_n, count, FRAME_LEN);
	for (uint32_t i = 0u; i < count; i++) {
		make_frame(want, (uint8_t)(first + i));
		zassert_mem_equal(&wire[i * FRAME_LEN], want, FRAME_LEN, "frame %u", i);
	}
}

/* Sends until a frame is refused; returns how many were taken. */
static uint32_t fill(void)
{
	uint8_t  f[FRAME_LEN];
	uint32_t taken = 0u;

	for (;;) {
		int64_t t0 = k_uptime_get();
		int     rc;

		make_frame(f, (uint8_t)taken);
		rc = usb_ant_send(f, sizeof(f));
		if (rc != 0) {
			zassert_equal(rc, -ETIMEDOUT);
			zassert_true(k_uptime_get() - t0 <= 1100, "the wait is bounded");
			return taken;
		}
		taken++;
		zassert_true(taken < 20u, "the stalled UART took everything");
	}
}

ZTEST(uart_tx, test_a_stalled_frame_is_dropped_whole)
{
	uint8_t  f[FRAME_LEN];
	uint32_t taken = fill();

	zassert_true(taken > 1u);
	read_wire();
	assert_whole_frames(0u, taken);

	/* The line works again: the next frame starts right after a whole one. */
	wire_n = 0u;
	make_frame(f, 100u);
	zassert_ok(usb_ant_send(f, sizeof(f)));
	read_wire();
	assert_whole_frames(100u, 1u);
}

static void drain_later(struct k_work *work)
{
	ARG_UNUSED(work);
	read_wire();
}

static K_WORK_DELAYABLE_DEFINE(drain_work, drain_later);

ZTEST(uart_tx, test_a_frame_waits_for_room)
{
	struct k_work_sync sync;
	uint8_t  f[FRAME_LEN];
	uint32_t taken = fill();

	make_frame(f, (uint8_t)taken);
	(void)k_work_schedule(&drain_work, K_MSEC(500));
	zassert_ok(usb_ant_send(f, sizeof(f)));
	(void)k_work_flush_delayable(&drain_work, &sync);
	read_wire();
	assert_whole_frames(0u, taken + 1u);
}

static void *setup(void)
{
	usb_ant_class_init();
	zassert_ok(ant_transport_enable());
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	read_wire();
	wire_n = 0u;
}

ZTEST_SUITE(uart_tx, NULL, setup, before, NULL, NULL);
