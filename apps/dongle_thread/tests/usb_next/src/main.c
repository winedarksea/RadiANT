/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <zephyr/drivers/usb/udc.h>
#include <zephyr/drivers/usb/uhc.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/usbh.h>
#include <zephyr/ztest.h>

#include "ant_transport.h"
#include "usbd_config.h"
#include "usbh_ch9.h"
#include "usbh_device.h"

#define EP_OUT 0x01
#define EP_IN  0x81
#define MPS    64u
#define RING   512u

static const struct device *const udc = DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0));

USBH_CONTROLLER_DEFINE(uhs_ctx, DEVICE_DT_GET(DT_NODELABEL(zephyr_uhc0)));

/* ── The class's two calls that go through the test ───────────────────────── */

/* Run once, before or after the next bulk-OUT buffer is queued. */
static void (*before_enqueue)(void);
static void (*after_enqueue)(void);

int test_ep_enqueue(const struct usbd_class_data *const c_data,
		    struct net_buf *const buf)
{
	void (*hook)(void);
	int ret;

	if (udc_get_buf_info(buf)->ep != EP_OUT) {
		return usbd_ep_enqueue(c_data, buf);
	}

	hook = before_enqueue;
	before_enqueue = NULL;
	if (hook != NULL) {
		hook();
	}

	ret = usbd_ep_enqueue(c_data, buf);

	hook = after_enqueue;
	after_enqueue = NULL;
	if (hook != NULL) {
		hook();
	}

	return ret;
}

static struct usbd_context *usbd;
static usbd_msg_cb_t class_msg_cb;
static bool hold_msgs;
static struct usbd_msg held[16];
static uint32_t held_n;

static void msg_cb(struct usbd_context *const ctx, const struct usbd_msg *const msg)
{
	if (!hold_msgs) {
		class_msg_cb(ctx, msg);
	} else if (held_n < ARRAY_SIZE(held)) {
		held[held_n++] = *msg;
	}
}

/* A vendor request that sets the active configuration again. Zephyr after 4.5
 * does that on a repeated SET_CONFIGURATION; this one ignores the repeat. */
#define VREQ_CONFIGURE_AGAIN 0x43

static int configure_again(const struct usbd_context *const ctx,
			   const struct usb_setup_packet *const setup,
			   const struct net_buf *const buf)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(setup);
	ARG_UNUSED(buf);
	return usbd_config_set(usbd, 1u);
}

USBD_VREQUEST_DEFINE(vreq_configure_again, VREQ_CONFIGURE_AGAIN, NULL, configure_again);

int test_msg_register_cb(struct usbd_context *const ctx, const usbd_msg_cb_t cb)
{
	usbd = ctx;
	class_msg_cb = cb;
	zassert_ok(usbd_device_register_vreq(ctx, &vreq_configure_again));
	return usbd_msg_register_cb(ctx, msg_cb);
}

/* Deliver what was held, as a system work queue that was stalled would. */
static void release_msgs(void)
{
	hold_msgs = false;
	for (uint32_t i = 0u; i < held_n; i++) {
		class_msg_cb(usbd, &held[i]);
	}
	held_n = 0u;
}

static bool was_held(enum usbd_msg_type type)
{
	for (uint32_t i = 0u; i < held_n; i++) {
		if (held[i].type == type) {
			return true;
		}
	}
	return false;
}

/* ── The host ─────────────────────────────────────────────────────────────── */

static struct usb_device *udev;
static K_SEM_DEFINE(xfer_sem, 0, 1);
static int xfer_err;
static uint32_t xfer_len;
static uint8_t xfer_data[MPS];

static int xfer_done(struct usb_device *const dev, struct uhc_transfer *const xfer)
{
	xfer_err = xfer->err;
	xfer_len = 0u;
	if (USB_EP_DIR_IS_IN(xfer->ep)) {
		xfer_len = MIN(xfer->buf->len, sizeof(xfer_data));
		memcpy(xfer_data, xfer->buf->data, xfer_len);
	}
	usbh_xfer_buf_free(dev, xfer->buf);
	usbh_xfer_free(dev, xfer);
	k_sem_give(&xfer_sem);
	return 0;
}

static struct uhc_transfer *xfer_start(uint8_t ep, const uint8_t *data, uint32_t len)
{
	struct uhc_transfer *xfer = usbh_xfer_alloc(udev, ep, xfer_done, NULL);
	struct net_buf *buf = usbh_xfer_buf_alloc(udev, MPS);

	zassert_not_null(xfer);
	zassert_not_null(buf);
	if (data != NULL) {
		net_buf_add_mem(buf, data, len);
	}
	zassert_ok(usbh_xfer_buf_add(udev, xfer, buf));
	k_sem_reset(&xfer_sem);
	zassert_ok(usbh_xfer_enqueue(udev, xfer));
	return xfer;
}

/* 0, or -ECONNRESET when the device refused (NAKed) the packet for 50 ms. */
static int xfer_wait(struct uhc_transfer *xfer)
{
	if (k_sem_take(&xfer_sem, K_MSEC(50)) != 0) {
		(void)usbh_xfer_dequeue(udev, xfer);
		zassert_ok(k_sem_take(&xfer_sem, K_MSEC(200)), "the transfer never ended");
	}
	return xfer_err;
}

static int host_send(uint8_t fill, uint32_t len)
{
	uint8_t data[MPS];

	memset(data, fill, len);
	return xfer_wait(xfer_start(EP_OUT, data, len));
}

static void host_reconfigure(void)
{
	uint8_t addr = udev->addr;

	zassert_ok(uhc_bus_reset(uhs_ctx.dev));
	zassert_ok(k_mutex_lock(&udev->mutex, K_MSEC(200)));
	udev->addr = 0u;
	zassert_ok(usbh_req_set_address(udev, addr));
	udev->addr = addr;
	zassert_ok(usbh_req_set_cfg(udev, 1u));
	k_mutex_unlock(&udev->mutex);
	k_sleep(K_MSEC(5));
}

static void host_suspend(void)
{
	zassert_ok(uhc_bus_suspend(uhs_ctx.dev));
	k_sleep(K_MSEC(5));
}

static void host_resume(void)
{
	zassert_ok(uhc_bus_resume(uhs_ctx.dev));
	k_sleep(K_MSEC(5));
}

static void host_suspend_resume(void)
{
	host_suspend();
	host_resume();
}

/* ── The device ───────────────────────────────────────────────────────────── */

/* Bulk-OUT buffers the device controller holds. */
static uint32_t rx_queued_n(void)
{
	const struct udc_data *data = udc->data;
	struct k_fifo *fifo = &data->ep_lut[USB_EP_GET_IDX(EP_OUT)]->fifo;
	struct net_buf *buf;
	sys_slist_t list;
	uint32_t n = 0u;

	k_sched_lock();
	list.head = k_fifo_peek_head(fifo);
	list.tail = k_fifo_peek_tail(fifo);
	if (list.head != NULL) {
		SYS_SLIST_FOR_EACH_CONTAINER(&list, buf, node) {
			n++;
		}
	}
	k_sched_unlock();
	return n;
}

/* The bridge thread's part. */
static uint32_t bridge_drain(uint32_t max)
{
	uint8_t b;
	uint32_t n = 0u;

	while (n < max && ring_buf_get(&ant_rx_ring_buf, &b, 1u) == 1u) {
		n++;
	}
	return n;
}

/* The device takes a command and its reply arrives. */
static void assert_talks(void)
{
	static const uint8_t reply[] = { 0xA4, 0x01, 0x6F, 0x20, 0xEA };
	struct uhc_transfer *in;

	(void)bridge_drain(RING);
	usb_ant_resume_rx();
	zassert_equal(rx_queued_n(), 1u, "%u receive buffers queued", rx_queued_n());

	zassert_ok(host_send(0x5A, 5u), "the device is deaf");
	k_sleep(K_MSEC(2));
	zassert_equal(bridge_drain(RING), 5u);
	usb_ant_resume_rx();
	zassert_equal(rx_queued_n(), 1u, "%u receive buffers queued", rx_queued_n());

	in = xfer_start(EP_IN, NULL, 0u);
	zassert_ok(usb_ant_send_async(reply, sizeof(reply)), "the device is mute");
	zassert_ok(xfer_wait(in), "no reply");
	zassert_equal(xfer_len, sizeof(reply));
	zassert_mem_equal(xfer_data, reply, sizeof(reply));
}

/* Fill the ring, so that the device queues no further buffer. */
static void fill_ring(void)
{
	for (uint32_t i = 0u; i < RING / MPS; i++) {
		zassert_ok(host_send(0x11, MPS));
	}
	k_sleep(K_MSEC(2));
	zassert_equal(rx_queued_n(), 0u);
	zassert_not_ok(host_send(0x11, MPS), "a packet taken with a full ring");
}

/* ── Cases ────────────────────────────────────────────────────────────────── */

ZTEST(usb_next, test_a_command_and_its_reply)
{
	for (uint32_t i = 0u; i < 40u; i++) {
		assert_talks();
	}
}

ZTEST(usb_next, test_a_full_ring_holds_the_host_off)
{
	fill_ring();
	zassert_equal(bridge_drain(RING), RING);
	assert_talks();
}

ZTEST(usb_next, test_suspend_and_resume_add_no_buffer)
{
	for (uint32_t i = 0u; i < 40u; i++) {
		host_suspend_resume();
		zassert_equal(rx_queued_n(), 1u);
	}
	assert_talks();
}

ZTEST(usb_next, test_resume_arms_what_was_unarmed_at_suspend)
{
	fill_ring();
	host_suspend();
	(void)bridge_drain(RING);
	usb_ant_resume_rx();
	host_resume();
	zassert_equal(rx_queued_n(), 1u);
	assert_talks();
}

ZTEST(usb_next, test_a_message_handled_after_the_reconfiguration)
{
	hold_msgs = true;
	host_suspend_resume();
	host_suspend();
	host_reconfigure();
	zassert_true(was_held(USBD_MSG_RESET));
	zassert_true(was_held(USBD_MSG_SUSPEND));
	release_msgs();
	assert_talks();
}

ZTEST(usb_next, test_an_unplug_handled_after_the_replug)
{
	hold_msgs = true;
	zassert_ok(uhc_disable(uhs_ctx.dev));
	zassert_ok(uhc_enable(uhs_ctx.dev));
	host_reconfigure();
	zassert_true(was_held(USBD_MSG_VBUS_REMOVED));
	zassert_true(was_held(USBD_MSG_VBUS_READY));
	release_msgs();
	assert_talks();
}

ZTEST(usb_next, test_an_unplugged_device_sends_nothing)
{
	static const uint8_t f[] = { 1, 2, 3 };

	zassert_ok(uhc_disable(uhs_ctx.dev));
	k_sleep(K_MSEC(5));
	zassert_equal(usb_ant_send(f, sizeof(f)), -ENODEV);
	zassert_ok(uhc_enable(uhs_ctx.dev));
	host_reconfigure();
	assert_talks();
}

/* The bridge has seen that no buffer is queued and is about to queue one, when
 * the bus suspends and resumes and the resume wants to queue one too. */
ZTEST(usb_next, test_a_resume_inside_the_bridges_arming)
{
	fill_ring();
	(void)bridge_drain(RING);
	before_enqueue = host_suspend_resume;
	usb_ant_resume_rx();
	k_sleep(K_MSEC(5));
	zassert_is_null(before_enqueue);
	zassert_equal(rx_queued_n(), 1u, "%u receive buffers queued", rx_queued_n());
	assert_talks();
}

static void let_the_packet_in(void)
{
	k_sleep(K_MSEC(5));
}

/* The buffer the bridge queues is filled before the call that queued it is
 * back, and fills the ring again. */
ZTEST(usb_next, test_a_packet_inside_the_bridges_arming)
{
	uint8_t data[MPS] = { 0 };
	struct uhc_transfer *xfer;

	fill_ring();
	zassert_equal(bridge_drain(MPS), MPS);
	xfer = xfer_start(EP_OUT, data, sizeof(data));
	after_enqueue = let_the_packet_in;
	usb_ant_resume_rx();
	zassert_is_null(after_enqueue);
	zassert_ok(xfer_wait(xfer));
	k_sleep(K_MSEC(2));
	zassert_equal(bridge_drain(RING), RING);
	assert_talks();
}

/* The old buffer comes back only after .enable has queued the new one. */
ZTEST(usb_next, test_the_same_configuration_set_again)
{
	for (uint32_t i = 0u; i < 40u; i++) {
		zassert_ok(k_mutex_lock(&udev->mutex, K_MSEC(200)));
		zassert_ok(usbh_req_setup(udev, USB_REQTYPE_TYPE_VENDOR << 5,
					  VREQ_CONFIGURE_AGAIN, 0u, 0u, 0u, NULL));
		k_mutex_unlock(&udev->mutex);
		k_sleep(K_MSEC(2));
		zassert_equal(rx_queued_n(), 1u, "%u receive buffers queued",
			      rx_queued_n());
	}
	assert_talks();
}

/* ── Fixture ──────────────────────────────────────────────────────────────── */

static void *setup(void)
{
	zassert_ok(usbh_init(&uhs_ctx));
	zassert_ok(usbh_enable(&uhs_ctx));
	zassert_ok(uhc_bus_reset(uhs_ctx.dev));
	zassert_ok(uhc_bus_resume(uhs_ctx.dev));
	zassert_ok(uhc_sof_enable(uhs_ctx.dev));

	usb_ant_class_init();
	zassert_ok(ant_transport_enable());
	k_sleep(K_MSEC(300));

	udev = usbh_device_get_any(&uhs_ctx);
	zassert_not_null(udev, "the device did not enumerate");
	zassert_equal(udev->state, USB_STATE_CONFIGURED);
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	before_enqueue = NULL;
	after_enqueue = NULL;
	hold_msgs = false;
	held_n = 0u;
	(void)bridge_drain(RING);
	host_reconfigure();
}

ZTEST_SUITE(usb_next, NULL, setup, before, NULL, NULL);
