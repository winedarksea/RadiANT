/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Transport contract between the ANT serial bridge and whatever carries its
 * bytes to a host.
 *
 * The bridge does not care what the wire is. It needs a byte sink, a byte
 * source, and a way to say "I have drained my input, you may take more".
 * Three backends implement this, selected by CONFIG_ANT_DONGLE_TRANSPORT_*:
 *
 *   usb_ant_class.c        legacy USB device stack. The proven one - this is
 *                          what enumerates as 0FCF:1009 and what Zwift has
 *                          been verified against. Default wherever it builds.
 *   usb_ant_class_next.c   the new USB device stack (USBD/UDC). Same wire
 *                          appearance, different plumbing. Mandatory on any
 *                          nRF54 part: their USB controller is a DesignWare
 *                          DWC2, whose only Zephyr driver lives under
 *                          drivers/usb/udc/, so there is no legacy path to
 *                          fall back to.
 *   ant_uart_transport.c   raw UART. For parts with no USB device peripheral
 *                          at all - the nRF54L15 among them. ANT's serial
 *                          protocol is a UART protocol to begin with; a USB
 *                          stick is a UART bridge in a plastic shell, so this
 *                          is the same protocol minus the shell.
 *
 * The names below are the ones usb_ant_class.c already exported, kept exactly
 * as they were so that file did not have to be touched to gain a sibling -
 * all but ant_transport_rx_boundary() and ant_transport_tx_fence(), added
 * later, which every one of the three defines.
 */

#ifndef ANT_TRANSPORT_H_
#define ANT_TRANSPORT_H_

#include <stddef.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/ring_buffer.h>

/* Host -> device bytes land here; the bridge thread drains them. */
extern struct ring_buf ant_rx_ring_buf;
extern struct k_sem ant_rx_sem;

/** Set up buffers, threads and descriptors. Does not touch the bus. */
void usb_ant_class_init(void);

/**
 * Bring the transport up: enumerate, or open the UART.
 *
 * Split from usb_ant_class_init() because ANT/MPSL must own clock startup
 * first - see the ordering in main(). Returns 0 or a negative errno.
 */
int ant_transport_enable(void);

/** Send one ANT serial frame, blocking until it is on the wire. */
int usb_ant_send(const uint8_t *buf, size_t len);

/**
 * Queue one ANT serial frame for a writer thread.
 *
 * For callers that must not block - specifically ant_evt_handler(), which runs
 * on sdk-ant's work queue and whose stack is not ours to spend.
 *
 * A zero-length frame is refused with -EINVAL: that length is reserved for
 * ant_transport_tx_fence()'s marker.
 */
int usb_ant_send_async(const uint8_t *buf, size_t len);

/**
 * Wait until every frame usb_ant_send_async() queued before this call has
 * been written or dropped.
 *
 * Exists for SYSTEM_RESET. The STARTUP goes out through usb_ant_send(), a
 * direct write, while events go through the queue and a separate writer
 * thread, so without this a pre-reset event still queued would reach the host
 * after the STARTUP. Once this returns 0 the writer has finished its last
 * pre-fence frame under the same transmit mutex usb_ant_send() takes, so a
 * usb_ant_send() that follows is ordered after all of them: the queue is FIFO
 * with one consumer.
 *
 * Works by queueing a numbered zero-length marker behind those frames. The
 * writer thread records the number when it reaches the marker, writes
 * nothing, and wakes the caller. Returns 0 at once when the transport is
 * down, since nothing queued is written then.
 *
 * ONE caller only, the bridge thread: the wake-up semaphore holds one waiter.
 *
 * Returns 0, or -EAGAIN if the marker could not be queued or reached within
 * @p timeout. That includes a purge (USB suspend, disconnect, deconfigure)
 * discarding the marker. The purge also discards every frame the caller was
 * waiting for, so the caller may go on either way.
 */
int ant_transport_tx_fence(k_timeout_t timeout);

/**
 * Re-arm reception after the bridge has made room in ant_rx_ring_buf.
 *
 * A transport that stopped reading because the ring buffer was full has no
 * other way to learn that it has drained.
 */
void usb_ant_resume_rx(void);

/**
 * The transport's parser-boundary FIFO: where in the byte stream the host's
 * frames were cut. The bridge consumes it (rx_cursor_step()) and resets its
 * parser at exactly those bytes.
 *
 * A boundary is any point where the host's previous frame, if unfinished,
 * can no longer be finished, and the next byte starts a fresh one. Two
 * kinds are published (apps/common/ant_rx_boundary.h holds the shared state,
 * the FIFO and the rules):
 *
 *   session  A USB host that resets the bus mid-frame - a port reset, a
 *            re-plug the device survives on its own power, a driver reload -
 *            starts its new session with a fresh frame. USB transports only.
 *   gap      No host byte for more than CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS
 *            (0 disables). A host program that dies mid-frame and the next
 *            one that opens the port share one USB session (Windows does
 *            not reset the device on reopen) or one UART line, so only the
 *            silence between them marks the cut. Every transport. The
 *            silence is stamped when each chunk's receive callback or ISR
 *            runs and at each re-arm of reception, never when the bridge
 *            gets the bytes, so a busy bridge or a backpressured transport
 *            cannot fake one. A stalled CPU can (a late callback looks like a
 *            gap), which is why the bridge acts on a gap boundary only at a
 *            SYNC (at the boundary or within a few bytes after it).
 *
 * Without the reset the bridge's parser, still half way through the old
 * frame, would eat the new frame's first bytes - typically the next tool's
 * RESET_SYSTEM - as the tail of the old one. The FIFO is how the bridge
 * learns of a boundary without the transport reaching into the parser or the
 * ring buffer from its own callback context.
 *
 * Each entry's index is a position in the stream: the number of bytes the
 * transport had put into ant_rx_ring_buf, in total since boot, when the
 * boundary happened - so the byte the bridge gets with that index (counting
 * its own gets from 0 at boot, the same way) is the first of the fresh
 * frame. Both counts are uint32_t and wrap; compare them by difference,
 * never by magnitude. Entries are published in stream order, each before the
 * byte it marks is put, and consumed in that order; a full FIFO
 * overwrites its newest entry (a gap never overwrites a session), so the
 * earliest entries and the latest survive.
 *
 * Returns a pointer to the transport's static state, valid for the life of
 * the image. The bridge thread is its only consumer.
 *
 * When a session boundary is published, per stack - not "every
 * SET_CONFIGURATION", which is true of neither in full:
 *
 *   usb_ant_class.c       every SET_CONFIGURATION, including a repeat of the
 *                         current value and SET_CONFIGURATION(0): Zephyr's
 *                         legacy usb_device.c reports all of them as
 *                         USB_DC_CONFIGURED.
 *   usb_ant_class_next.c  a SET_CONFIGURATION that CHANGES the configuration
 *                         to a non-zero value, i.e. each class .enable. A
 *                         repeat of the current value returns early in
 *                         usbd_ch9.c without reaching .enable, so it does not
 *                         bump. A bus reset still does: USBD drops back to
 *                         configuration 0 on reset, so the host's next
 *                         SET_CONFIGURATION is a change.
 *   ant_uart_transport.c  never: a UART has no bus reset. Gap boundaries
 *                         only.
 *
 * Never on resume, on either USB stack: that is the same session continuing.
 */
struct ant_rx_boundary;
struct ant_rx_boundary *ant_transport_rx_boundary(void);

#endif /* ANT_TRANSPORT_H_ */
