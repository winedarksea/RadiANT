/* SPDX-License-Identifier: Apache-2.0 */

/*
 * USB ANT vendor class — bulk-only interface enumerating as VID 0x0FCF / PID 0x1009
 * (ANT USB-m Stick).  Zwift and openant find the dongle by scanning for these IDs.
 *
 * Architecture:
 *   EP_OUT (0x01)  host → device: Zephyr USB stack calls ep_out_cb, data goes into
 *                  ant_rx_ring_buf and ant_rx_sem is signalled for the bridge thread.
 *   EP_IN  (0x81)  device → host: usb_ant_send() does a synchronous transfer
 *                  with a bounded wait - see usb_ant_write().
 */

#include <zephyr/kernel.h>
#if defined(CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST)
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h>
#endif
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/usb/bos.h>
#include <zephyr/usb/msos_desc.h>
#include <usb_descriptor.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/logging/log.h>

#include "ant_health.h"
#include "ant_rx_boundary.h"
#include "ant_transport.h"

LOG_MODULE_REGISTER(usb_ant, LOG_LEVEL_INF);

/* Endpoint addresses */
#define ANT_EP_OUT_IDX  0
#define ANT_EP_IN_IDX   1
#define ANT_EP_MPS  64
/* Largest ANT serial frame is 42 bytes (sync+size+id+38 body max+checksum);
 * 64 keeps it to one bulk packet with room to spare. Not just a buffer bound
 * either: usb_ant_send_async() puts a whole struct ant_tx_frame on the
 * stack, and its caller runs on sdk-ant's 1 KB work queue stack, which is
 * not ours to spend - a larger value here was ~262 bytes of someone else's
 * stack, with CONFIG_HW_STACK_PROTECTION off to catch it.
 */
#define ANT_TX_FRAME_MAX 64

/*
 * DO NOT DEEPEN THIS, and the reasoning belongs here rather than in a commit
 * message nobody will find.
 *
 * At the measured 3103 msg/s a 64-byte frame arrives every ~322 us, so 32
 * frames is about 10 ms of buffer. If the host stops reading for longer than
 * that, a deeper queue does not save the data - it converts a DROP into
 * LATENCY, and holds a stale event that the host will eventually receive out
 * of any useful time relation to the air it describes. For a protocol whose
 * whole value is a 0.345 ms p50 that is the wrong trade, and a host that has
 * stalled for 10 ms has a problem a bigger buffer does not fix.
 *
 * The right response to a non-zero drop count is to find out why the host
 * stopped reading. MESG_RADIANT_HEALTH (0xF6) is how that count leaves the
 * board; see ant_health.h.
 */
#define ANT_TX_QUEUE_DEPTH 32
#define ANT_TX_STACK_SIZE 2048
#define ANT_TX_PRIORITY 5

/* Ring buffer backing store for bulk-OUT data */
#define ANT_RX_BUF_BYTES 512
static uint8_t rx_buf_backing[ANT_RX_BUF_BYTES];
struct ring_buf ant_rx_ring_buf;       /* extern in ant_serial_bridge.c */
K_SEM_DEFINE(ant_rx_sem, 0, 32);      /* extern in ant_serial_bridge.c */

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

static volatile bool configured;
static volatile bool was_configured;
static volatile bool rx_armed;
static volatile bool rx_backpressured;
static uint8_t ep_out_buf[ANT_EP_MPS];
static K_MUTEX_DEFINE(tx_mutex);
static struct usb_ep_cfg_data ant_ep_data[];
static bool tx_thread_started;

/* ant_transport_rx_boundary()'s state - see ant_transport.h and
 * ant_rx_boundary.h.
 *
 * rx_put_total counts every byte ep_out_cb() has put into ant_rx_ring_buf
 * since boot; a boundary is its value when a session began or when a chunk
 * arrived after an idle gap. ep_out_cb() and ant_status_cb() both run on the
 * nRF driver's usbd_workq (bulk-OUT completions are delivered inline from its
 * endpoint events, and SET_CONFIGURATION is handled from the same queue's EP0
 * events), so every snapshot is exact: no put can land between reading the
 * total and publishing it, and that one queue is the boundary FIFO's single
 * producer. rx_put_total is read nowhere else, so it needs no atomic; rx_bnd
 * is consumed by the bridge thread, and its ready stamp is also written from
 * the bridge thread's usb_ant_resume_rx() re-arm.
 */
static uint32_t rx_put_total;
static struct ant_rx_boundary rx_bnd;

#if defined(CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS)

/* Windows uses these descriptors to auto-bind WinUSB for the ANT interface.
 * A retail ANT+ stick has none of this - see the Kconfig help for why that
 * matters, and why this is off by default.
 */
#define ANT_MSOSV2_VENDOR_CODE 0x20
#define ANT_MSOSV1_VENDOR_CODE 0x03
#define ANT_MSOS_COMPAT_ID_WINUSB \
	'W', 'I', 'N', 'U', 'S', 'B', 0x00, 0x00

/* Random stable GUID {8FCE9F2D-A2E1-4A20-A8CC-3C7C9DA6A51A} */
#define ANT_DEVICE_INTERFACE_GUID \
	'{', 0x00, '8', 0x00, 'F', 0x00, 'C', 0x00, 'E', 0x00, '9', 0x00, \
	'F', 0x00, '2', 0x00, 'D', 0x00, '-', 0x00, 'A', 0x00, '2', 0x00, \
	'E', 0x00, '1', 0x00, '-', 0x00, '4', 0x00, 'A', 0x00, '2', 0x00, \
	'0', 0x00, '-', 0x00, 'A', 0x00, '8', 0x00, 'C', 0x00, 'C', 0x00, \
	'-', 0x00, '3', 0x00, 'C', 0x00, '7', 0x00, 'C', 0x00, '9', 0x00, \
	'D', 0x00, 'A', 0x00, '6', 0x00, 'A', 0x00, '5', 0x00, '1', 0x00, \
	'A', 0x00, '}', 0x00, 0x00, 0x00, 0x00, 0x00

#define ANT_MSOS_STRING_LENGTH 18

static struct ant_msosv2_descriptor {
	struct msosv2_descriptor_set_header header;
	struct msosv2_compatible_id compatible_id;
	struct msosv2_guids_property interface_guids;
} __packed ant_msosv2_descriptor = {
	.header = {
		.wLength = sizeof(struct msosv2_descriptor_set_header),
		.wDescriptorType = MS_OS_20_SET_HEADER_DESCRIPTOR,
		.dwWindowsVersion = 0x06030000,
		.wTotalLength = sizeof(struct ant_msosv2_descriptor),
	},
	.compatible_id = {
		.wLength = sizeof(struct msosv2_compatible_id),
		.wDescriptorType = MS_OS_20_FEATURE_COMPATIBLE_ID,
		.CompatibleID = { ANT_MSOS_COMPAT_ID_WINUSB },
	},
	.interface_guids = {
		.wLength = sizeof(struct msosv2_guids_property),
		.wDescriptorType = MS_OS_20_FEATURE_REG_PROPERTY,
		.wPropertyDataType = MS_OS_20_PROPERTY_DATA_REG_MULTI_SZ,
		.wPropertyNameLength = 42,
		.PropertyName = { DEVICE_INTERFACE_GUIDS_PROPERTY_NAME },
		.wPropertyDataLength = 80,
		.bPropertyData = { ANT_DEVICE_INTERFACE_GUID },
	},
};

static struct ant_msos1_string_desc {
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bString[ANT_MSOS_STRING_LENGTH];
} __packed ant_msos1_string_descriptor = {
	.bLength = ANT_MSOS_STRING_LENGTH,
	.bDescriptorType = USB_DESC_STRING,
	.bString = {
		'M', 0x00, 'S', 0x00, 'F', 0x00, 'T', 0x00,
		'1', 0x00, '0', 0x00, '0', 0x00,
		ANT_MSOSV1_VENDOR_CODE,
		0x00,
	},
};

static uint8_t ant_msos1_compatid_descriptor[] = {
	0x28, 0x00, 0x00, 0x00,
	0x00, 0x01,
	0x04, 0x00,
	0x01,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00,
	0x01,
	'W', 'I', 'N', 'U', 'S', 'B', 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

USB_DEVICE_BOS_DESC_DEFINE_CAP struct usb_bos_ant_msosv2_desc {
	struct usb_bos_platform_descriptor platform;
	struct usb_bos_capability_msos cap;
} __packed bos_cap_ant_msosv2 = {
	.platform = {
		.bLength = sizeof(struct usb_bos_platform_descriptor) +
			   sizeof(struct usb_bos_capability_msos),
		.bDescriptorType = USB_DESC_DEVICE_CAPABILITY,
		.bDevCapabilityType = USB_BOS_CAPABILITY_PLATFORM,
		.bReserved = 0,
		.PlatformCapabilityUUID = {
			0xDF, 0x60, 0xDD, 0xD8,
			0x89, 0x45,
			0xC7, 0x4C,
			0x9C, 0xD2,
			0x65, 0x9D, 0x9E, 0x64, 0x8A, 0x9F,
		},
	},
	.cap = {
		.dwWindowsVersion = sys_cpu_to_le32(0x06030000),
		.wMSOSDescriptorSetTotalLength =
			sys_cpu_to_le16(sizeof(ant_msosv2_descriptor)),
		.bMS_VendorCode = ANT_MSOSV2_VENDOR_CODE,
		.bAltEnumCode = 0x00,
	},
};

#endif /* CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS */

/* ── USB descriptor ────────────────────────────────────────────────────────── */

/* Bulk-IN is declared BEFORE bulk-OUT, and the order is load-bearing rather
 * than stylistic: host libraries index the endpoint array positionally instead
 * of reading bEndpointAddress. node ant-plus - the library most third-party
 * hosts are built on - does `inEp = iface.endpoints[0]; outEp =
 * iface.endpoints[1]`, and Android's UsbInterface.getEndpoint(0) idiom is the
 * same shape. Such a host on an OUT-first device writes commands into the IN
 * pipe and polls the OUT pipe, so it enumerates, claims the interface, and then
 * reads nothing forever. Every tool in tools/ addresses 0x01/0x81 explicitly
 * and openant matches on direction, which is exactly why this stayed invisible
 * on Windows.
 */
struct usb_ant_descriptor {
	struct usb_if_descriptor if0;
	struct usb_ep_descriptor ep_in;
	struct usb_ep_descriptor ep_out;
} __packed;

USBD_CLASS_DESCR_DEFINE(primary, 0) struct usb_ant_descriptor ant_desc = {
	.if0 = {
		.bLength          = sizeof(struct usb_if_descriptor),
		.bDescriptorType  = USB_DESC_INTERFACE,
		.bInterfaceNumber = 0,           /* updated by ant_iface_config */
		.bAlternateSetting = 0,
		.bNumEndpoints    = 2,
		.bInterfaceClass  = USB_BCC_VENDOR,   /* 0xFF */
		.bInterfaceSubClass = 0x00,
		.bInterfaceProtocol = 0x00,
		.iInterface       = 0,
	},
	/* AUTO_EP_*, not the literal 0x01/0x81 the ANTUSB-2 uses: the stack
	 * pairs each endpoint descriptor with its usb_ep_cfg_data entry by
	 * matching addresses, then rewrites both - a descriptor already
	 * carrying the final address matches nothing and usb_enable() fails
	 * silently. Allocation still lands on 0x01/0x81 in practice.
	 *
	 * That pairing is by VALUE, not by position (usb_validate_ep_cfg_data()
	 * in zephyr/subsys/usb/device/usb_descriptor.c compares
	 * bEndpointAddress against ep_addr across the whole array), and the two
	 * directions draw from separate address pools. So declaring IN first
	 * changes the order the descriptors are reported in and nothing else -
	 * ant_ep_data[] below keeps its OUT, IN order and its index defines.
	 */
	.ep_in = {
		.bLength          = sizeof(struct usb_ep_descriptor),
		.bDescriptorType  = USB_DESC_ENDPOINT,
		.bEndpointAddress = AUTO_EP_IN,
		.bmAttributes     = USB_DC_EP_BULK,
		.wMaxPacketSize   = sys_cpu_to_le16(ANT_EP_MPS),
		.bInterval        = 0,
	},
	.ep_out = {
		.bLength          = sizeof(struct usb_ep_descriptor),
		.bDescriptorType  = USB_DESC_ENDPOINT,
		.bEndpointAddress = AUTO_EP_OUT,
		.bmAttributes     = USB_DC_EP_BULK,
		.wMaxPacketSize   = sys_cpu_to_le16(ANT_EP_MPS),
		.bInterval        = 0,
	},
};

/* ── Bulk-OUT receive path ─────────────────────────────────────────────────── */

static void ep_out_cb(uint8_t ep, int tsize, void *priv);

#if defined(CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST)

/* Reboot into the UF2 bootloader on request - see the Kconfig help. Every
 * field is matched so that nothing a host sends by accident can trip it. */
#define ANT_UF2_REBOOT_REQUEST  0x57
#define ANT_UF2_REBOOT_WVALUE   0x5546 /* "UF" */
/* DFU_MAGIC_UF2_RESET in the Adafruit nRF52 bootloader. */
#define ANT_UF2_GPREGRET_MAGIC  0x57

static void uf2_reboot_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Written directly rather than through nrf_power_gpregret_set(), whose
	 * signature differs between nrfx releases, and not through
	 * sys_reboot()'s type argument, which Zephyr's nRF reboot path
	 * ignores. The bootloader reads GPREGRET at reset and clears it. */
	NRF_POWER->GPREGRET = ANT_UF2_GPREGRET_MAGIC;
	sys_reboot(SYS_REBOOT_COLD);
}

/* Deferred so that the status stage of the control transfer completes and
 * the host sees the request succeed before the device drops off the bus. */
static K_WORK_DELAYABLE_DEFINE(uf2_reboot_work, uf2_reboot_work_fn);

static bool ant_uf2_reboot_req(const struct usb_setup_packet *setup)
{
	if (!usb_reqtype_is_to_device(setup) ||
	    setup->RequestType.recipient != USB_REQTYPE_RECIPIENT_DEVICE ||
	    setup->bRequest != ANT_UF2_REBOOT_REQUEST ||
	    setup->wValue != ANT_UF2_REBOOT_WVALUE ||
	    setup->wIndex != 0U ||
	    setup->wLength != 0U) {
		return false;
	}

	LOG_WRN("rebooting into the UF2 bootloader on host request");
	k_work_schedule(&uf2_reboot_work, K_MSEC(100));
	return true;
}

#endif /* CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST */

#if defined(CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS)

static int ant_custom_handle_req(struct usb_setup_packet *setup,
				       int32_t *len,
				       uint8_t **data)
{
	if (usb_reqtype_is_to_device(setup)) {
		return -ENOTSUP;
	}

	if (USB_GET_DESCRIPTOR_TYPE(setup->wValue) == USB_DESC_STRING &&
	    USB_GET_DESCRIPTOR_INDEX(setup->wValue) == 0xEE) {
		*data = (uint8_t *)&ant_msos1_string_descriptor;
		*len = sizeof(ant_msos1_string_descriptor);
		return 0;
	}

	return -EINVAL;
}

#define ANT_CUSTOM_HANDLER ant_custom_handle_req

#else

/* No 0xEE string descriptor: a retail stick does not answer it, and
 * answering it is what makes Windows bind WinUSB.
 */
#define ANT_CUSTOM_HANDLER NULL

#endif /* CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS */

#if defined(CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS) || \
	defined(CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST)

static int ant_vendor_handle_req(struct usb_setup_packet *setup,
				      int32_t *len,
				      uint8_t **data)
{
#if defined(CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST)
	if (ant_uf2_reboot_req(setup)) {
		*len = 0;
		return 0;
	}
#endif

	if (usb_reqtype_is_to_device(setup)) {
		return -ENOTSUP;
	}

#if defined(CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS)
	if (setup->bRequest == ANT_MSOSV2_VENDOR_CODE &&
	    setup->wIndex == MS_OS_20_DESCRIPTOR_INDEX) {
		*data = (uint8_t *)&ant_msosv2_descriptor;
		*len = sizeof(ant_msosv2_descriptor);
		return 0;
	}

	if (setup->bRequest == ANT_MSOSV1_VENDOR_CODE &&
	    setup->wIndex == 0x04) {
		*data = ant_msos1_compatid_descriptor;
		*len = sizeof(ant_msos1_compatid_descriptor);
		return 0;
	}
#else
	ARG_UNUSED(len);
	ARG_UNUSED(data);
#endif

	return -ENOTSUP;
}

#define ANT_VENDOR_HANDLER ant_vendor_handle_req

#else

/* No vendor requests: a retail stick answers none. */
#define ANT_VENDOR_HANDLER NULL

#endif

/* How long a bulk-IN transfer may take before we stop waiting for it. A host
 * that has stopped polling IN while still configured is indistinguishable
 * from one that is merely slow, so this has to be finite: the wait happens
 * under tx_mutex, and the thread that holds it is the bridge thread answering
 * host commands, with the TX thread queued behind it.
 */
#define ANT_TX_TIMEOUT K_MSEC(1000)

/* How long we then wait for the cancellation to actually complete. The cancel
 * does not finish inline - usb_cancel_transfer() only marks the transfer
 * -ECANCELED and submits its work to USB_WORK_Q - so the completion callback
 * fires some time after we return from it. See the drain in usb_ant_write().
 */
#define ANT_TX_CANCEL_DRAIN K_MSEC(100)

/*
 * WHY THESE ARE FILE-STATIC, which is the whole substance of this change.
 *
 * Zephyr's usb_transfer_sync() keeps its equivalents of these two - a
 * semaphore and an int for the result - in a struct usb_transfer_sync_priv on
 * the CALLEE'S STACK, and hands the transfer machinery a pointer to it
 * (subsys/usb/device/usb_transfer.c). That is precisely why its wait cannot be
 * given a timeout: if it returned on a timeout, that stack frame would vanish
 * while the USB stack still held a pointer into it, and the completion
 * callback would later write through it. So it waits K_FOREVER, and a host
 * that stops polling IN while still configured parks the caller - and, because
 * the wait is under tx_mutex, every other writer - permanently.
 *
 * Hoisting the pair to file scope removes that constraint: the callback's
 * target outlives any caller, so the wait CAN be bounded and abandoned. The
 * price is that the pair is now shared, which is why every access below is
 * inside tx_mutex, and why the timeout path drains the cancellation before it
 * releases the mutex.
 *
 * There is no honest ztest for any of this. The failure it fixes needs a real
 * USB host that stays configured and stops polling IN - not something a
 * native_sim or on-target unit test can produce, and a fake that just refuses
 * to give the semaphore would only be testing k_sem_take(). The verification
 * is tools/bench_usb_stall.py against a real host, plus the tx_timeout counter
 * in the 0xF6 reply.
 */
static K_SEM_DEFINE(tx_done_sem, 0, 1);
static volatile int tx_done_size;

/* Which transfer tx_done_cb() is allowed to complete, handed to usb_transfer()
 * as its priv. A cancelled transfer's callback can outlive the 100 ms drain:
 * usb_cancel_transfer() leaves the old slot pending on USB_WORK_Q, the next
 * usb_transfer() starts on a fresh slot, and the old callback then fires into
 * the new writer's wait - reporting its transfer done while the host has not
 * read it, and letting its caller reuse `buf` underneath it. A stale tag is
 * simply ignored.
 */
static volatile uintptr_t tx_gen;

static void tx_done_cb(uint8_t ep, int size, void *priv)
{
	ARG_UNUSED(ep);

	if ((uintptr_t)priv != tx_gen) {
		return;
	}

	tx_done_size = size;
	k_sem_give(&tx_done_sem);
}

static int usb_ant_write(const uint8_t *buf, size_t len)
{
	if (!configured) {
		return -ENODEV;
	}

	k_mutex_lock(&tx_mutex, K_FOREVER);

	/* Drop any completion left over from a previous timeout's cancellation
	 * or from a suspend, so the wait below cannot be satisfied by a stale
	 * give. The result is pre-set to the value the suspend/disconnect arms
	 * publish, so that a give from those paths is never read as a size.
	 * tx_gen first: a late callback landing between the reset and the bump
	 * would otherwise still match, and give into this writer's wait.
	 */
	tx_gen++;
	k_sem_reset(&tx_done_sem);
	tx_done_size = -ESHUTDOWN;

	int ret = usb_transfer(ant_ep_data[ANT_EP_IN_IDX].ep_addr,
			       (uint8_t *)buf, len,
			       USB_TRANS_WRITE, tx_done_cb, (void *)tx_gen);
	if (ret) {
		k_mutex_unlock(&tx_mutex);
		return ret;
	}

	if (k_sem_take(&tx_done_sem, ANT_TX_TIMEOUT) != 0) {
		LOG_WRN("USB TX timeout");
		ant_health_note(ANT_HEALTH_TX_TIMEOUT);

		/* Per-endpoint, NOT usb_cancel_transfers(): the plural form
		 * walks every transfer slot and would kill the armed bulk-OUT
		 * as well, leaving the host unable to send us anything and
		 * arm_rx() with no completion to re-arm from.
		 */
		usb_cancel_transfer(ant_ep_data[ANT_EP_IN_IDX].ep_addr);

		/* Drain the cancellation, still holding tx_mutex.
		 *
		 * The cancel completes later on USB_WORK_Q, so its callback's
		 * k_sem_give() is still to come. Two things need it consumed
		 * here. First, `buf` belongs to our caller - a frame on the TX
		 * thread's stack, or the bridge's - and it is not safe to
		 * return until the transfer is provably finished with it.
		 * Second, an un-consumed give left behind for the NEXT writer
		 * would satisfy its wait instantly with a stale tx_done_size,
		 * i.e. report a transfer that never happened as done. Doing it
		 * under the mutex is what makes both true: no other writer can
		 * be between its reset and its own wait while we are here.
		 *
		 * If the callback already fired in the window between our
		 * timeout expiring and the cancel, usb_cancel_transfer() finds
		 * the transfer no longer -EBUSY and does nothing at all - and
		 * this take consumes that one give and returns immediately.
		 * That is the intended outcome, not a special case.
		 */
		if (k_sem_take(&tx_done_sem, ANT_TX_CANCEL_DRAIN) != 0) {
			/* USB_WORK_Q starved for 100 ms on top of a host that
			 * stopped polling for a second. The callback is still
			 * coming; the next writer's tx_gen bump is what makes
			 * it harmless (k_sem_reset() alone is not - it runs
			 * BEFORE the late give).
			 */
			LOG_WRN("USB TX cancel did not complete");
		}

		k_mutex_unlock(&tx_mutex);
		return -ETIMEDOUT;
	}

	ret = tx_done_size;
	k_mutex_unlock(&tx_mutex);

	if (ret < 0) {
		return ret;	/* -ESHUTDOWN from suspend/disconnect */
	}
	/* usb_transfer() reports a FAILED write as a completion of size 0,
	 * not an error - e.g. usb_write() -EAGAIN because the controller still
	 * holds a frame the host never read after an earlier timeout. Returning
	 * that as a size made every frame of a host stall vanish uncounted
	 * (bench_usb_stall.py: tx_drops +0), and returning a SUCCESSFUL size
	 * made ant_tx_thread_fn() log "USB TX failed" for every frame sent.
	 * 0 on success, like the next-stack and UART transports.
	 */
	if (ret != (int)len) {
		ant_health_note(ANT_HEALTH_TX_DROP);
		return -EIO;
	}
	return 0;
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

		if (!configured) {
			continue;
		}

		int ret = usb_ant_write(frame.data, frame.len);
		if (ret) {
			LOG_WRN("USB TX failed: %d", ret);
		}
	}
}

static void arm_rx(void)
{
	if (!configured || rx_armed) {
		return;
	}

	if (ring_buf_space_get(&ant_rx_ring_buf) < sizeof(ep_out_buf)) {
		rx_backpressured = true;
		ant_health_note(ANT_HEALTH_RX_BACKPRESSURE);
		return;
	}

	/* Host silence is measured from here (and from each chunk), so time
	 * spent NAKing the host under backpressure, above, never counts as an
	 * idle gap. Before the arm: the completion it enables reads this. */
	ant_rx_boundary_ready(&rx_bnd, k_uptime_get_32());

	int ret = usb_transfer(ant_ep_data[ANT_EP_OUT_IDX].ep_addr,
			       ep_out_buf, sizeof(ep_out_buf),
			       USB_TRANS_READ, ep_out_cb, NULL);
	if (ret == 0) {
		rx_armed = true;
		rx_backpressured = false;
	} else {
		LOG_WRN("Failed to arm USB RX: %d", ret);
	}
}

static void ep_out_cb(uint8_t ep, int tsize, void *priv)
{
	ARG_UNUSED(ep);
	ARG_UNUSED(priv);
	rx_armed = false;

	if (tsize > 0) {
		if (ring_buf_space_get(&ant_rx_ring_buf) < (uint32_t)tsize) {
			rx_backpressured = true;
			ant_health_note(ANT_HEALTH_RX_BACKPRESSURE);
			LOG_WRN("RX buffer full, delaying re-arm");
		} else {
			/* Stamped at receipt, before the put: a host idle
			 * past the gap starts a fresh frame here. */
			(void)ant_rx_boundary_chunk(
				&rx_bnd, k_uptime_get_32(), rx_put_total,
				CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS, true);
			rx_put_total += ring_buf_put(&ant_rx_ring_buf,
						     ep_out_buf, (uint32_t)tsize);
			k_sem_give(&ant_rx_sem);
		}
	}

	if (configured) {
		arm_rx();
	}
}

/* ── USB device status callback ────────────────────────────────────────────── */

static void ant_status_cb(struct usb_cfg_data *cfg,
			  enum usb_dc_status_code status,
			  const uint8_t *param)
{
	ARG_UNUSED(cfg);
	ARG_UNUSED(param);

	switch (status) {
	case USB_DC_CONFIGURED:
		configured = true;
		was_configured = true;
		rx_armed = false;
		rx_backpressured = false;
		/* A new host session: the bridge drops whatever half-frame its
		 * parser was holding from the old one, at exactly the stream
		 * position published here (a session entry in the boundary
		 * FIFO, which the bridge always honours). BEFORE arm_rx(),
		 * which is what lets the new session's first byte into the
		 * ring - so every new-session byte sits at or past the
		 * boundary, and was put after the entry was visible.
		 *
		 * Also fires for SET_CONFIGURATION(0) and for a repeat of the
		 * current configuration, both of which usb_device.c reports
		 * through this same code. A parser reset on a host that is
		 * deconfiguring us, or re-selecting the configuration it
		 * already has, is harmless, so neither is filtered.
		 */
		ant_rx_boundary_publish(&rx_bnd, rx_put_total,
				ANT_RX_BOUNDARY_SESSION);
		arm_rx();
		LOG_INF("USB configured");
		break;
	case USB_DC_RESUME:
		/* A host does not repeat SET_CONFIGURATION after a bus resume -
		 * the device stays configured across a suspend from its point of
		 * view, so USB_DC_CONFIGURED never comes again. Without this the
		 * suspend below is one-way: usb_ant_write() answers every command
		 * with -ENODEV and arm_rx() never re-arms EP_OUT, so the dongle
		 * enumerates, binds its driver and then replies to nothing until
		 * it is physically replugged. The trigger is a laptop sleep/wake.
		 */
		if (was_configured) {
			configured = true;
			rx_armed = false;
			rx_backpressured = false;
			arm_rx();
			LOG_INF("USB resumed");
		}
		break;
	case USB_DC_DISCONNECTED:
		was_configured = false;
		/* usb_device.c cancels in-flight transfers itself on DISCONNECTED
		 * and RESET, but not on SUSPEND - hence the explicit call there.
		 */
		configured = false;
		rx_armed = false;
		rx_backpressured = false;
		k_msgq_purge(&ant_tx_msgq);
		/* Release anyone blocked in usb_ant_write(): the completion that
		 * would have woken them is not coming from an unplugged host.
		 * Without this they wait out the full ANT_TX_TIMEOUT for an
		 * answer that is already known to be impossible.
		 */
		tx_done_size = -ESHUTDOWN;
		k_sem_give(&tx_done_sem);
		break;
	case USB_DC_SUSPEND:
		configured = false;
		rx_armed = false;
		rx_backpressured = false;
		k_msgq_purge(&ant_tx_msgq);
		/* usb_ant_write() holds tx_mutex across its wait for the bulk-IN
		 * completion. That wait is now bounded (ANT_TX_TIMEOUT), but a
		 * suspend can last for the whole duration of a laptop's sleep,
		 * and there is no reason to spend a second of it - or to charge
		 * a tx_timeout against a host that told us it was going away.
		 *
		 * This plural call is the pre-existing one and stays: on suspend
		 * the bulk-OUT is going down anyway (arm_rx() re-arms it from
		 * USB_DC_RESUME), which is exactly not true of the timeout path
		 * in usb_ant_write(), which must use the singular form.
		 */
		usb_cancel_transfers();
		tx_done_size = -ESHUTDOWN;
		k_sem_give(&tx_done_sem);
		break;
	default:
		break;
	}
}

/* ── Interface config callback (assigns interface number) ─────────────────── */

static void ant_iface_config(struct usb_desc_header *head, uint8_t bInterfaceNumber)
{
	ARG_UNUSED(head);
	ant_desc.if0.bInterfaceNumber = bInterfaceNumber;
#if defined(CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS)
	/* The MS OS 1.0 compatible ID section names the interface it applies to. */
	ant_msos1_compatid_descriptor[16] = bInterfaceNumber;
#endif
}

/* ── Endpoint table ────────────────────────────────────────────────────────── */

static struct usb_ep_cfg_data ant_ep_data[] = {
	{ .ep_cb = usb_transfer_ep_callback, .ep_addr = AUTO_EP_OUT },
	{ .ep_cb = usb_transfer_ep_callback, .ep_addr = AUTO_EP_IN  },
};

/* ── Config data registration ──────────────────────────────────────────────── */

USBD_DEFINE_CFG_DATA(ant_usb_cfg) = {
	.usb_device_description = NULL,
	.interface_descriptor   = &ant_desc.if0,
	.interface_config       = ant_iface_config,
	.cb_usb_status          = ant_status_cb,
	.interface = {
		.class_handler  = NULL,
		.vendor_handler = ANT_VENDOR_HANDLER,
		.custom_handler = ANT_CUSTOM_HANDLER,
	},
	.num_endpoints = ARRAY_SIZE(ant_ep_data),
	.endpoint      = ant_ep_data,
};

/* ── Public API ────────────────────────────────────────────────────────────── */

void usb_ant_class_init(void)
{
	ring_buf_init(&ant_rx_ring_buf, ANT_RX_BUF_BYTES, rx_buf_backing);
	rx_armed = false;
	rx_backpressured = false;
#if defined(CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS)
	usb_bos_register_cap((void *)&bos_cap_ant_msosv2);
#endif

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
#if CONFIG_ANT_DONGLE_BCD_DEVICE != 0
	/* Bring-up knob: usb_get_device_descriptor() is legacy-stack API, kept
	 * here (not main()) so main() stays stack-agnostic. Zephyr pins
	 * bcdDevice identically across rebuilds, and Windows keys its cached
	 * MS OS descriptor verdict on VID+PID+bcdDevice - bumping it gives
	 * Windows a device with no cached verdict. Must run before
	 * usb_enable(), which publishes the descriptor.
	 */
	struct usb_device_descriptor *dev_desc =
		(struct usb_device_descriptor *)usb_get_device_descriptor();

	dev_desc->bcdDevice = sys_cpu_to_le16(CONFIG_ANT_DONGLE_BCD_DEVICE);
	LOG_INF("bcdDevice overridden to 0x%04X",
		(unsigned int)CONFIG_ANT_DONGLE_BCD_DEVICE);
#endif

	return usb_enable(NULL);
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
	int rc;

	if (!configured) {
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

	rc = k_msgq_put(&ant_tx_msgq, &frame, K_NO_WAIT);
	if (rc != 0) {
		/* The whole reason 0xF6 exists. This is silent, dongle-side
		 * packet loss with no RX_FAIL anywhere to account for it, and
		 * on a Feather the caller's LOG_WRN goes nowhere at all. */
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

	if (!configured) {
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
	if (configured && rx_backpressured) {
		arm_rx();
	}
}

struct ant_rx_boundary *ant_transport_rx_boundary(void)
{
	return &rx_bnd;
}
