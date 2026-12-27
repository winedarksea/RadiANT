/* SPDX-License-Identifier: Apache-2.0 */

/*
 * USB ANT vendor class on the *new* USB device stack (USBD/UDC).
 *
 * Same device on the wire as usb_ant_class.c: VID 0x0FCF / PID 0x1009, one
 * vendor-specific interface, two bulk endpoints at 0x01 (OUT) and 0x81 (IN) -
 * a host cannot tell which file produced the descriptors, which is the point:
 * the legacy build is the one verified against Zwift, and this one must be
 * swappable for it without renegotiating that.
 *
 * Why it exists: every nRF54 part with a USB device controller has a
 * DesignWare DWC2, and Zephyr's only DWC2 driver lives under
 * drivers/usb/udc/ - there is no legacy usb_dc_dwc2.c, so the legacy stack
 * is simply absent on those parts.
 *
 * Differences that matter here:
 *   Transfers.  USBD is asynchronous only (net_buf + completion callback);
 *               usb_ant_send() rebuilds a synchronous shape on top with a
 *               semaphore, since the bridge is written against a blocking
 *               send.
 *   Buffers.    Shared UDC pool (CONFIG_UDC_BUF_COUNT/POOL_SIZE) rather than
 *               static per-class arrays, so pool exhaustion is a new failure
 *               mode.
 *   State.      Configured, deconfigured, suspended and resumed arrive as
 *               class callbacks, rather than one status callback. Not from
 *               the device message callback: USBD runs that one later, on the
 *               system work queue, and a RESET or SUSPEND message handled
 *               after the next .enable left the device deaf. The class
 *               callbacks run on the USBD thread, in bus order.
 *
 * Suspend/resume below follows the legacy file's in one respect: a host does
 * not repeat SET_CONFIGURATION after a bus resume, so nothing re-arms OUT
 * unless resume does it explicitly - that bug cost a replug after every
 * laptop sleep and isn't worth rediscovering here. It differs in another: the
 * legacy stack cancels transfers on suspend, UDC keeps them, so here suspend
 * must not forget the bulk-OUT buffer it already queued.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/usb_ch9.h>
#include <zephyr/drivers/usb/udc.h>
#include <zephyr/logging/log.h>
#if defined(CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST)
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>
#endif

#include "ant_health.h"
#include "ant_rx_boundary.h"
#include "ant_transport.h"

LOG_MODULE_REGISTER(usb_ant, LOG_LEVEL_INF);

#define ANT_EP_MPS_FS 64
/* High speed bulk endpoints must use 512. Only reachable on an HS controller
 * (nRF54LM20A and nRF54H20); the nRF52840 is full speed and never sees this.
 * The largest ANT frame is 42 bytes either way - the packet size is the bus's
 * business, not the protocol's.
 */
#define ANT_EP_MPS_HS 512

/* See the legacy file: this bounds a struct on the caller's stack, and one of
 * those callers runs on sdk-ant's 1 KB work queue.
 */
#define ANT_TX_FRAME_MAX 64
#define ANT_TX_QUEUE_DEPTH 32
#define ANT_TX_STACK_SIZE 2048
#define ANT_TX_PRIORITY 5

/* How long usb_ant_send() waits for a bulk IN to complete before giving up.
 * A host that has stopped polling is indistinguishable from one that is slow,
 * so this must be finite or the bridge thread parks forever.
 */
#define ANT_TX_TIMEOUT K_MSEC(1000)

#define ANT_RX_BUF_BYTES 512
static uint8_t rx_buf_backing[ANT_RX_BUF_BYTES];
struct ring_buf ant_rx_ring_buf;
K_SEM_DEFINE(ant_rx_sem, 0, 32);

struct ant_tx_frame {
	uint16_t len;
	uint8_t data[ANT_TX_FRAME_MAX];
};

K_MSGQ_DEFINE(ant_tx_msgq, sizeof(struct ant_tx_frame), ANT_TX_QUEUE_DEPTH, 4);
/* ant_transport_tx_fence(): the writer thread stores the sequence number of
 * each zero-length marker it reaches in tx_fence_done, then gives the
 * semaphore. Numbered so a marker left behind by a fence that timed out
 * cannot release a later one early. One waiter, the bridge thread. */
static K_SEM_DEFINE(tx_fence_sem, 0, 1);
static atomic_t tx_fence_seq;
static atomic_t tx_fence_done;
K_THREAD_STACK_DEFINE(ant_tx_stack, ANT_TX_STACK_SIZE);
static struct k_thread ant_tx_thread_data;
static bool tx_thread_started;

/* Configured and not suspended. Written on the USBD thread only. */
static volatile bool configured;
/* The cable is out. The class gets no callback for that, only the message. */
static volatile bool vbus_gone;

/* The bulk-OUT buffer the controller holds, or NULL when OUT is not armed.
 * rx_mutex makes "is one queued? then queue one" a single step: the bridge
 * thread and the USBD thread both arm. A pointer, not a flag, because a buffer
 * taken back by an endpoint disable completes late, possibly after .enable
 * queued the next one, and must not be taken for that one.
 */
static K_MUTEX_DEFINE(rx_mutex);
static struct net_buf *rx_queued;

/* ant_transport_rx_boundary()'s state - see ant_transport.h,
 * ant_rx_boundary.h and the same block in usb_ant_class.c. Here ant_request()
 * (the put and the gap check) and ant_class_enable() (the session bump) both
 * run on the cooperative USBD thread, which gives the snapshot the same
 * exactness and the boundary FIFO a single producer. rx_put_total is read
 * nowhere else.
 */
static uint32_t rx_put_total;
static struct ant_rx_boundary rx_bnd;

static K_MUTEX_DEFINE(tx_mutex);
static K_SEM_DEFINE(tx_done_sem, 0, 1);
static volatile int tx_result;
/* The IN buffer the current writer is waiting on, or NULL. Only its
 * completion may end that wait: a buffer dequeued on a timeout, or left
 * behind by a suspend, completes late and must not satisfy the NEXT writer
 * (cf. tx_gen in usb_ant_class.c).
 */
static struct net_buf *volatile tx_inflight;

/* ── Descriptors ───────────────────────────────────────────────────────────── */

struct ant_desc {
	struct usb_if_descriptor if0;
	struct usb_ep_descriptor if0_out_ep;
	struct usb_ep_descriptor if0_in_ep;
	struct usb_ep_descriptor if0_hs_out_ep;
	struct usb_ep_descriptor if0_hs_in_ep;
	struct usb_desc_header nil_desc;
};

static struct ant_desc ant_desc = {
	.if0 = {
		.bLength = sizeof(struct usb_if_descriptor),
		.bDescriptorType = USB_DESC_INTERFACE,
		.bInterfaceNumber = 0,
		.bAlternateSetting = 0,
		.bNumEndpoints = 2,
		.bInterfaceClass = USB_BCC_VENDOR,
		.bInterfaceSubClass = 0,
		.bInterfaceProtocol = 0,
		.iInterface = 0,
	},
	/* Unlike the legacy stack there is no AUTO_EP_* indirection: USBD reads
	 * the address written here and assigns it if the controller can, so the
	 * literal 0x01/0x81 a retail stick uses can just be stated.
	 */
	.if0_out_ep = {
		.bLength = sizeof(struct usb_ep_descriptor),
		.bDescriptorType = USB_DESC_ENDPOINT,
		.bEndpointAddress = 0x01,
		.bmAttributes = USB_EP_TYPE_BULK,
		.wMaxPacketSize = sys_cpu_to_le16(ANT_EP_MPS_FS),
		.bInterval = 0x00,
	},
	.if0_in_ep = {
		.bLength = sizeof(struct usb_ep_descriptor),
		.bDescriptorType = USB_DESC_ENDPOINT,
		.bEndpointAddress = 0x81,
		.bmAttributes = USB_EP_TYPE_BULK,
		.wMaxPacketSize = sys_cpu_to_le16(ANT_EP_MPS_FS),
		.bInterval = 0x00,
	},
	.if0_hs_out_ep = {
		.bLength = sizeof(struct usb_ep_descriptor),
		.bDescriptorType = USB_DESC_ENDPOINT,
		.bEndpointAddress = 0x01,
		.bmAttributes = USB_EP_TYPE_BULK,
		.wMaxPacketSize = sys_cpu_to_le16(ANT_EP_MPS_HS),
		.bInterval = 0x00,
	},
	.if0_hs_in_ep = {
		.bLength = sizeof(struct usb_ep_descriptor),
		.bDescriptorType = USB_DESC_ENDPOINT,
		.bEndpointAddress = 0x81,
		.bmAttributes = USB_EP_TYPE_BULK,
		.wMaxPacketSize = sys_cpu_to_le16(ANT_EP_MPS_HS),
		.bInterval = 0x00,
	},
	.nil_desc = {
		.bLength = 0,
		.bDescriptorType = 0,
	},
};

/* These arrays, not the struct above, are the order the descriptors are
 * reported in, and bulk-IN must come first. Host libraries index the endpoint
 * array positionally rather than reading bEndpointAddress - node ant-plus does
 * `inEp = iface.endpoints[0]; outEp = iface.endpoints[1]`, and Android's
 * UsbInterface.getEndpoint(0) idiom matches. An OUT-first device makes such a
 * host write commands into the IN pipe and poll the OUT pipe: it claims the
 * interface and then reads nothing forever. Keep this matching the legacy
 * transport's declaration order in usb_ant_class.c.
 */
static const struct usb_desc_header *ant_fs_desc[] = {
	(struct usb_desc_header *)&ant_desc.if0,
	(struct usb_desc_header *)&ant_desc.if0_in_ep,
	(struct usb_desc_header *)&ant_desc.if0_out_ep,
	(struct usb_desc_header *)&ant_desc.nil_desc,
};

static const struct usb_desc_header *ant_hs_desc[] = {
	(struct usb_desc_header *)&ant_desc.if0,
	(struct usb_desc_header *)&ant_desc.if0_hs_in_ep,
	(struct usb_desc_header *)&ant_desc.if0_hs_out_ep,
	(struct usb_desc_header *)&ant_desc.nil_desc,
};

/* ── Endpoint address lookup ───────────────────────────────────────────────── */

static struct usbd_class_data *ant_c_data;

static uint8_t ant_ep_out(struct usbd_class_data *const c_data)
{
	struct usbd_context *uds_ctx = usbd_class_get_ctx(c_data);

	if (USBD_SUPPORTS_HIGH_SPEED &&
	    usbd_bus_speed(uds_ctx) == USBD_SPEED_HS) {
		return ant_desc.if0_hs_out_ep.bEndpointAddress;
	}

	return ant_desc.if0_out_ep.bEndpointAddress;
}

static uint8_t ant_ep_in(struct usbd_class_data *const c_data)
{
	struct usbd_context *uds_ctx = usbd_class_get_ctx(c_data);

	if (USBD_SUPPORTS_HIGH_SPEED &&
	    usbd_bus_speed(uds_ctx) == USBD_SPEED_HS) {
		return ant_desc.if0_hs_in_ep.bEndpointAddress;
	}

	return ant_desc.if0_in_ep.bEndpointAddress;
}

static size_t ant_ep_mps(struct usbd_class_data *const c_data)
{
	struct usbd_context *uds_ctx = usbd_class_get_ctx(c_data);

	if (USBD_SUPPORTS_HIGH_SPEED &&
	    usbd_bus_speed(uds_ctx) == USBD_SPEED_HS) {
		return ANT_EP_MPS_HS;
	}

	return ANT_EP_MPS_FS;
}

/* ── Bulk-OUT receive path ─────────────────────────────────────────────────── */

static void arm_rx_locked(void)
{
	struct net_buf *buf;
	int ret;

	if (!configured || rx_queued != NULL || ant_c_data == NULL) {
		return;
	}

	/* Refuse to take data we have nowhere to put. The endpoint then NAKs,
	 * the host retries, and the bridge calls usb_ant_resume_rx() once it
	 * has drained. Dropping instead would corrupt the frame stream.
	 */
	if (ring_buf_space_get(&ant_rx_ring_buf) < ant_ep_mps(ant_c_data)) {
		ant_health_note(ANT_HEALTH_RX_BACKPRESSURE);
		return;
	}

	buf = usbd_ep_buf_alloc(ant_c_data, ant_ep_out(ant_c_data),
				ant_ep_mps(ant_c_data));
	if (buf == NULL) {
		LOG_WRN("No UDC buffer for RX");
		ant_health_note(ANT_HEALTH_RX_BACKPRESSURE);
		return;
	}

	/* Host silence is measured from here (and from each chunk), so time
	 * spent NAKing the host under backpressure, above, never counts as an
	 * idle gap. Before the enqueue: the completion it enables reads this. */
	ant_rx_boundary_ready(&rx_bnd, k_uptime_get_32());

	ret = usbd_ep_enqueue(ant_c_data, buf);
	if (ret) {
		LOG_WRN("Failed to arm USB RX: %d", ret);
		net_buf_unref(buf);
		return;
	}

	rx_queued = buf;
}

/* Queue a bulk-OUT buffer unless one is queued already or the ring is full. */
static void arm_rx(void)
{
	k_mutex_lock(&rx_mutex, K_FOREVER);
	arm_rx_locked();
	k_mutex_unlock(&rx_mutex);
}

/* Whether @p buf was the queued bulk-OUT buffer; it no longer is. */
static bool rx_take_back(const struct net_buf *buf)
{
	bool ours;

	k_mutex_lock(&rx_mutex, K_FOREVER);
	ours = (buf == rx_queued);
	if (ours) {
		rx_queued = NULL;
	}
	k_mutex_unlock(&rx_mutex);

	return ours;
}

/* .enable and .disable: the endpoint disable before them took any queued
 * buffer back.
 */
static void rx_new_session(bool up)
{
	k_mutex_lock(&rx_mutex, K_FOREVER);
	rx_queued = NULL;
	configured = up;
	k_mutex_unlock(&rx_mutex);
}

/* ── Class callbacks ───────────────────────────────────────────────────────── */

static int ant_request(struct usbd_class_data *const c_data,
		       struct net_buf *const buf, const int err)
{
	struct udc_buf_info *bi = (struct udc_buf_info *)net_buf_user_data(buf);

	if (bi->ep == ant_ep_out(c_data)) {
		if (!rx_take_back(buf)) {
			/* From before the last .enable or .disable. */
			net_buf_unref(buf);
			return 0;
		}

		if (err == 0 && buf->len > 0) {
			if (ring_buf_space_get(&ant_rx_ring_buf) < buf->len) {
				ant_health_note(ANT_HEALTH_RX_BACKPRESSURE);
				LOG_WRN("RX buffer full, delaying re-arm");
			} else {
				/* Stamped at receipt, before the put: a host
				 * idle past the gap starts a fresh frame. */
				(void)ant_rx_boundary_chunk(
					&rx_bnd, k_uptime_get_32(),
					rx_put_total,
					CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS,
					true);
				rx_put_total += ring_buf_put(&ant_rx_ring_buf,
							     buf->data,
							     buf->len);
				k_sem_give(&ant_rx_sem);
			}
		}

		net_buf_unref(buf);

		arm_rx();

		return 0;
	}

	if (bi->ep == ant_ep_in(c_data)) {
		/* Only the writer's own buffer may end its wait; a dequeued or
		 * suspended one completing late is ignored. Compared before the
		 * unref, so the pool cannot have handed this pointer to the next
		 * writer yet. Safe unlocked: this runs on the cooperative USBD
		 * thread.
		 */
		if (buf == tx_inflight) {
			tx_inflight = NULL;
			tx_result = err;
			k_sem_give(&tx_done_sem);
		}
		net_buf_unref(buf);
		return 0;
	}

	net_buf_unref(buf);

	return 0;
}

static void ant_class_enable(struct usbd_class_data *const c_data)
{
	ant_c_data = c_data;
	vbus_gone = false;
	/* A new host session - see the same lines in usb_ant_class.c. The
	 * session entry goes in before arm_rx(), for the same reasons.
	 *
	 * Fewer bumps than the legacy stack, and that is USBD's doing, not
	 * this file's: .enable is only called for a SET_CONFIGURATION that
	 * changes to a non-zero configuration. usbd_ch9.c returns early on a
	 * repeat of the current value, so a host that re-selects the
	 * configuration it already has gets no bump here (the legacy stack
	 * does give one). A bus reset is unaffected - USBD drops to
	 * configuration 0 on reset, so the next SET_CONFIGURATION is a change.
	 * Not in ant_class_resumed() below, which is the old session continuing.
	 */
	ant_rx_boundary_publish(&rx_bnd, rx_put_total, ANT_RX_BOUNDARY_SESSION);
	rx_new_session(true);
	arm_rx();
	LOG_INF("USB configured");
}

static void ant_class_disable(struct usbd_class_data *const c_data)
{
	ARG_UNUSED(c_data);

	/* A bus reset ends up here too: USBD drops to configuration 0. */
	rx_new_session(false);
	k_msgq_purge(&ant_tx_msgq);
	LOG_INF("USB deconfigured");
}

/* USBD calls these two only while the device is configured. */
static void ant_class_suspended(struct usbd_class_data *const c_data)
{
	ARG_UNUSED(c_data);

	/* rx_queued stays. Suspend does not take the queued bulk-OUT buffer
	 * back: udc_nrf.c only drops the controller into low power and posts
	 * UDC_EVT_SUSPEND. Forgetting it here once made every resume queue a
	 * second buffer behind the first, and after about 30 cycles the
	 * 32-buffer UDC pool was gone and every reply failed until a bus reset.
	 */
	configured = false;
	k_msgq_purge(&ant_tx_msgq);
	/* Release anyone blocked in usb_ant_send(): the completion that would
	 * have woken them is not coming while suspended.
	 */
	tx_inflight = NULL;
	tx_result = -ESHUTDOWN;
	k_sem_give(&tx_done_sem);
}

static void ant_class_resumed(struct usbd_class_data *const c_data)
{
	ARG_UNUSED(c_data);

	/* SET_CONFIGURATION is not repeated after a bus resume, so .enable
	 * will not fire again and nothing else would re-arm EP_OUT. Without
	 * this the dongle enumerates, binds, and then answers nothing until it
	 * is physically replugged - triggered by any host sleep/wake. Queues a
	 * buffer only if OUT was not armed at suspend, or completed since.
	 */
	configured = true;
	arm_rx();
	LOG_INF("USB resumed");
}

static void ant_update(struct usbd_class_data *const c_data,
		       uint8_t iface, uint8_t alternate)
{
	ARG_UNUSED(c_data);
	LOG_DBG("iface %u alternate %u", iface, alternate);
}

static void *ant_get_desc(struct usbd_class_data *const c_data,
			  const enum usbd_speed speed)
{
	ARG_UNUSED(c_data);

	if (USBD_SUPPORTS_HIGH_SPEED && speed == USBD_SPEED_HS) {
		return ant_hs_desc;
	}

	return ant_fs_desc;
}

static int ant_class_init(struct usbd_class_data *const c_data)
{
	ant_c_data = c_data;

	return 0;
}

static struct usbd_class_api ant_api = {
	.update = ant_update,
	.request = ant_request,
	.get_desc = ant_get_desc,
	.enable = ant_class_enable,
	.disable = ant_class_disable,
	.suspended = ant_class_suspended,
	.resumed = ant_class_resumed,
	.init = ant_class_init,
};

USBD_DEFINE_CLASS(ant_usb, &ant_api, NULL, NULL);

/* ── Device context ────────────────────────────────────────────────────────── */

/* CONFIG_USB_DEVICE_* only exist when the legacy stack is enabled - they live
 * inside `if USB_DEVICE_STACK` in subsys/usb/device/Kconfig. The identity is
 * therefore held in application symbols, which the legacy build feeds into the
 * stack's own and this one reads directly. One source, two consumers.
 */
USBD_DEVICE_DEFINE(ant_usbd, DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)),
		   CONFIG_ANT_DONGLE_USB_VID, CONFIG_ANT_DONGLE_USB_PID);

USBD_DESC_LANG_DEFINE(ant_lang);
USBD_DESC_MANUFACTURER_DEFINE(ant_mfr, CONFIG_ANT_DONGLE_USB_MANUFACTURER);
USBD_DESC_PRODUCT_DEFINE(ant_product, CONFIG_ANT_DONGLE_USB_PRODUCT);
USBD_DESC_SERIAL_NUMBER_DEFINE(ant_sn);

/* Bus powered, no remote wakeup, 100 mA - the profile of the stick this
 * impersonates. bMaxPower is in 2 mA units.
 */
USBD_CONFIGURATION_DEFINE(ant_fs_config, 0, 50, NULL);
USBD_CONFIGURATION_DEFINE(ant_hs_config, 0, 50, NULL);

#if defined(CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST)

/* The same request as usb_ant_class.c's - see the Kconfig help. USBD picks
 * this node by bRequest alone, and not only for vendor/device requests: a
 * CLASS or VENDOR request to an interface or endpoint that no class claims
 * also falls through to it (nonstd_request() in usbd_ch9.c). So every field is
 * matched here, type and recipient included, exactly as the legacy handler
 * does; a mismatch is refused, which USBD answers with a STALL, as a retail
 * stick would.
 */
#define ANT_UF2_REBOOT_REQUEST  0x57
#define ANT_UF2_REBOOT_WVALUE   0x5546 /* "UF" */
/* DFU_MAGIC_UF2_RESET in the Adafruit nRF52 bootloader. */
#define ANT_UF2_GPREGRET_MAGIC  0x57

static void uf2_reboot_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	NRF_POWER->GPREGRET = ANT_UF2_GPREGRET_MAGIC;
	sys_reboot(SYS_REBOOT_COLD);
}

/* Deferred so that the status stage completes before the device drops off
 * the bus.
 */
static K_WORK_DELAYABLE_DEFINE(uf2_reboot_work, uf2_reboot_work_fn);

static int ant_uf2_reboot_to_dev(const struct usbd_context *const ctx,
				 const struct usb_setup_packet *const setup,
				 const struct net_buf *const buf)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(buf);

	if (setup->RequestType.type != USB_REQTYPE_TYPE_VENDOR ||
	    setup->RequestType.recipient != USB_REQTYPE_RECIPIENT_DEVICE ||
	    setup->wValue != ANT_UF2_REBOOT_WVALUE || setup->wIndex != 0U ||
	    setup->wLength != 0U) {
		return -ENOTSUP;
	}

	LOG_WRN("rebooting into the UF2 bootloader on host request");
	k_work_schedule(&uf2_reboot_work, K_MSEC(100));
	return 0;
}

USBD_VREQUEST_DEFINE(ant_uf2_vreq, ANT_UF2_REBOOT_REQUEST, NULL,
		     ant_uf2_reboot_to_dev);

#endif /* CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST */

/* Runs late, on the system work queue: act only on what the class callbacks
 * above do not report, and only in a way that is right however late it is.
 */
static void ant_msg_cb(struct usbd_context *const ctx,
		       const struct usbd_msg *const msg)
{
	ARG_UNUSED(ctx);

	switch (msg->type) {
	case USBD_MSG_VBUS_REMOVED:
		/* Stops the writer, which would otherwise wait out its timeout
		 * for every frame on a board that runs on without the cable.
		 * Reception needs nothing: the bus reset of the reattach takes
		 * the queued buffer back. If this runs only after the reattach,
		 * its VBUS_READY is queued right behind it and undoes it.
		 */
		vbus_gone = true;
		k_msgq_purge(&ant_tx_msgq);
		break;
	case USBD_MSG_VBUS_READY:
		vbus_gone = false;
		break;
	default:
		LOG_DBG("USBD message: %s", usbd_msg_type_string(msg->type));
		break;
	}
}

/* ── Transmit ──────────────────────────────────────────────────────────────── */

static bool tx_up(void)
{
	return configured && !vbus_gone;
}

static int usb_ant_write(const uint8_t *buf, size_t len)
{
	struct net_buf *nbuf;
	int ret;

	if (!tx_up() || ant_c_data == NULL) {
		return -ENODEV;
	}

	k_mutex_lock(&tx_mutex, K_FOREVER);

	nbuf = usbd_ep_buf_alloc(ant_c_data, ant_ep_in(ant_c_data), len);
	if (nbuf == NULL) {
		k_mutex_unlock(&tx_mutex);
		return -ENOMEM;
	}

	net_buf_add_mem(nbuf, buf, len);

	/* Drop any completion left over from a previous timeout or a suspend,
	 * so the wait below cannot be satisfied by a stale give.
	 */
	k_sem_reset(&tx_done_sem);
	tx_result = 0;
	tx_inflight = nbuf;

	ret = usbd_ep_enqueue(ant_c_data, nbuf);
	if (ret) {
		tx_inflight = NULL;
		net_buf_unref(nbuf);
		k_mutex_unlock(&tx_mutex);
		return ret;
	}

	if (k_sem_take(&tx_done_sem, ANT_TX_TIMEOUT) != 0) {
		/* The buffer is still owned by the controller. Dequeuing gives
		 * it back with -ECONNABORTED rather than leaking it out of the
		 * UDC pool, which is shared and small.
		 */
		LOG_WRN("USB TX timeout");
		ant_health_note(ANT_HEALTH_TX_TIMEOUT);
		tx_inflight = NULL;
		(void)usbd_ep_dequeue(usbd_class_get_ctx(ant_c_data),
				      ant_ep_in(ant_c_data));
		k_mutex_unlock(&tx_mutex);
		return -ETIMEDOUT;
	}

	ret = tx_result;
	k_mutex_unlock(&tx_mutex);

	return ret;
}

static void ant_tx_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	struct ant_tx_frame frame;

	while (1) {
		k_msgq_get(&ant_tx_msgq, &frame, K_FOREVER);

		/* ant_transport_tx_fence()'s marker: every frame queued
		 * before it has been written or skipped. Checked ahead of
		 * the transport-down skip, which must release the waiter
		 * too. Nothing is written for it. */
		if (frame.len == 0u) {
			atomic_val_t seq;

			memcpy(&seq, frame.data, sizeof(seq));
			atomic_set(&tx_fence_done, seq);
			k_sem_give(&tx_fence_sem);
			continue;
		}

		if (!tx_up()) {
			continue;
		}

		int ret = usb_ant_write(frame.data, frame.len);

		if (ret) {
			LOG_WRN("USB TX failed: %d", ret);
		}
	}
}

/* ── Public API ────────────────────────────────────────────────────────────── */

void usb_ant_class_init(void)
{
	ring_buf_init(&ant_rx_ring_buf, ANT_RX_BUF_BYTES, rx_buf_backing);

	if (!tx_thread_started) {
		k_thread_create(&ant_tx_thread_data, ant_tx_stack,
				K_THREAD_STACK_SIZEOF(ant_tx_stack),
				ant_tx_thread_fn, NULL, NULL, NULL,
				ANT_TX_PRIORITY, 0, K_NO_WAIT);
		k_thread_name_set(&ant_tx_thread_data, "ant_usb_tx");
		tx_thread_started = true;
	}
}

int ant_transport_enable(void)
{
	int err;

	err = usbd_add_descriptor(&ant_usbd, &ant_lang);
	if (err) {
		LOG_ERR("Failed to add language descriptor: %d", err);
		return err;
	}

	err = usbd_add_descriptor(&ant_usbd, &ant_mfr);
	if (err) {
		LOG_ERR("Failed to add manufacturer descriptor: %d", err);
		return err;
	}

	err = usbd_add_descriptor(&ant_usbd, &ant_product);
	if (err) {
		LOG_ERR("Failed to add product descriptor: %d", err);
		return err;
	}

	/* Same substitution the legacy stack did: the literal in Kconfig is a
	 * placeholder whose length is the setting, and HWINFO's device ID is
	 * what a host actually reads back.
	 */
	err = usbd_add_descriptor(&ant_usbd, &ant_sn);
	if (err) {
		LOG_ERR("Failed to add serial number descriptor: %d", err);
		return err;
	}

	if (USBD_SUPPORTS_HIGH_SPEED &&
	    usbd_caps_speed(&ant_usbd) == USBD_SPEED_HS) {
		err = usbd_add_configuration(&ant_usbd, USBD_SPEED_HS,
					     &ant_hs_config);
		if (err) {
			LOG_ERR("Failed to add HS configuration: %d", err);
			return err;
		}

		err = usbd_register_class(&ant_usbd, "ant_usb",
					  USBD_SPEED_HS, 1);
		if (err) {
			LOG_ERR("Failed to register HS class: %d", err);
			return err;
		}

		/* A retail stick reports class at the interface, not the
		 * device. USBD_DEVICE_DEFINE defaults to the IAD triple
		 * (0xEF/0x02/0x01), which this device must not claim - it has
		 * one interface and no association.
		 */
		usbd_device_set_code_triple(&ant_usbd, USBD_SPEED_HS, 0, 0, 0);
	}

	err = usbd_add_configuration(&ant_usbd, USBD_SPEED_FS, &ant_fs_config);
	if (err) {
		LOG_ERR("Failed to add FS configuration: %d", err);
		return err;
	}

	err = usbd_register_class(&ant_usbd, "ant_usb", USBD_SPEED_FS, 1);
	if (err) {
		LOG_ERR("Failed to register FS class: %d", err);
		return err;
	}

	usbd_device_set_code_triple(&ant_usbd, USBD_SPEED_FS, 0, 0, 0);

#if CONFIG_ANT_DONGLE_BCD_DEVICE != 0
	/* Windows caches its driver verdict against VID+PID+bcdDevice, so
	 * pinning this keeps the hardware ID stable across SDK bumps.
	 */
	err = usbd_device_set_bcd_device(&ant_usbd, CONFIG_ANT_DONGLE_BCD_DEVICE);
	if (err) {
		LOG_ERR("Failed to set bcdDevice: %d", err);
		return err;
	}
#endif

#if defined(CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST)
	err = usbd_device_register_vreq(&ant_usbd, &ant_uf2_vreq);
	if (err) {
		LOG_ERR("Failed to register UF2 reboot request: %d", err);
		return err;
	}
#endif

	err = usbd_msg_register_cb(&ant_usbd, ant_msg_cb);
	if (err) {
		LOG_ERR("Failed to register message callback: %d", err);
		return err;
	}

	err = usbd_init(&ant_usbd);
	if (err) {
		LOG_ERR("usbd_init failed: %d", err);
		return err;
	}

	err = usbd_enable(&ant_usbd);
	if (err) {
		LOG_ERR("usbd_enable failed: %d", err);
		return err;
	}

	return 0;
}

int usb_ant_send(const uint8_t *buf, size_t len)
{
	if (len > ANT_TX_FRAME_MAX) {
		return -EMSGSIZE;
	}

	return usb_ant_write(buf, len);
}

int usb_ant_send_async(const uint8_t *buf, size_t len)
{
	struct ant_tx_frame frame;

	if (!tx_up()) {
		return -ENODEV;
	}

	if (len == 0u) {
		/* Zero length is ant_transport_tx_fence()'s marker. */
		return -EINVAL;
	}
	if (len > sizeof(frame.data)) {
		return -EMSGSIZE;
	}

	frame.len = (uint16_t)len;
	memcpy(frame.data, buf, len);

	int rc = k_msgq_put(&ant_tx_msgq, &frame, K_NO_WAIT);

	if (rc != 0) {
		/* Mirrors the legacy stack's usb_ant_send_async(): the whole
		 * reason 0xF6 exists is silent, dongle-side loss with no
		 * RX_FAIL anywhere to account for it. */
		ant_health_note(ANT_HEALTH_TX_DROP);
	} else {
		ant_health_depth(ANT_HEALTH_DEPTH_TX,
				 k_msgq_num_used_get(&ant_tx_msgq));
	}

	return rc;
}

int ant_transport_tx_fence(k_timeout_t timeout)
{
	/* Zero-length marker; see ant_transport.h. */
	struct ant_tx_frame marker = { .len = 0u };
	k_timepoint_t end = sys_timepoint_calc(timeout);
	atomic_val_t seq;

	if (!tx_up()) {
		/* The writer skips everything while down. */
		return 0;
	}

	seq = atomic_inc(&tx_fence_seq) + 1;
	memcpy(marker.data, &seq, sizeof(seq));

	/* With a timeout, not K_NO_WAIT: after a burst of events the
	 * queue may be full, and the marker must go behind them. */
	if (k_msgq_put(&ant_tx_msgq, &marker,
			sys_timepoint_timeout(end)) != 0) {
		return -EAGAIN;
	}

	/* A purge (suspend, disconnect, deconfigure) can discard the
	 * marker and strand this wait; the timeout ends it, and the
	 * purge discarded the frames being waited for as well. */
	while (atomic_get(&tx_fence_done) != seq) {
		if (k_sem_take(&tx_fence_sem,
			       sys_timepoint_timeout(end)) != 0) {
			return -EAGAIN;
		}
	}

	return 0;
}

void usb_ant_resume_rx(void)
{
	arm_rx();
}

struct ant_rx_boundary *ant_transport_rx_boundary(void)
{
	return &rx_bnd;
}
