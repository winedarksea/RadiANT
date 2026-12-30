/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Radio contract between the ANT serial bridge and whatever implements the
 * ANT link layer underneath it. Three backends, selected by
 * CONFIG_ANT_DONGLE_RADIO_*:
 *
 *   ant_radio_sdk_ant.c   thin forwarders onto Nordic's prebuilt libant.a,
 *                         plus a BUILD_ASSERT block checking every constant
 *                         and signature here against sdk-ant. Proven backend
 *                         (Zwift-verified) and the only one where the
 *                         asserts can run.
 *   ant_radio_stub.c      accepts config and discards it; getters return
 *                         synthetic data. Nothing transmits. Builds with no
 *                         sdk-ant present, proving this seam holds standalone.
 *   radiant/         the clean-room rebuild; this file is its spec.
 *
 * Everything here is prefixed radiant_ant_ because sdk-ant's error macros are
 * computed expressions, not literals - an unprefixed macro of the same name
 * would be a hard redefinition error, so radiant_wire.h and ant_parameters.h
 * could never share a translation unit and ant_radio_sdk_ant.c could not
 * assert one against the other.
 *
 * Two deliberate departures from sdk-ant's model, documented in place below:
 *   - The event path is inverted: the backend calls radiant_ant_on_message() (a flat
 *     struct we define) instead of sdk-ant's callback over a nested union.
 *   - radiant_ant_channel_open() is a convenience over
 *     radiant_ant_channel_open_with_offset(), the real entry point (why, below).
 *
 * 50 backend functions below; 49 are called directly by ant_serial_bridge.c
 * or main(), the 50th (radiant_ant_channel_open_with_offset()) via its wrapper.
 * Call sites for all of them are in docs/sdk-ant-contract.md.
 */

#ifndef RADIANT_RADIANT_ANT_H_
#define RADIANT_RADIANT_ANT_H_

#include <stddef.h>
#include <stdint.h>

/*
 * RADIANT_WIRE_* names below are the ANT serial protocol's own response and event
 * codes, generated into radiant/include/radiant/radiant_wire.h from protocol/ant_wire.yaml. Pulled in
 * here so a caller acting on a return value has the codes in scope.
 */
#include <radiant/radiant_wire.h>

/* ── Error convention ──────────────────────────────────────────────────────── */

/*
 * Every function returns a response code that *is* the byte the serial
 * protocol puts on the wire: 0 is RADIANT_WIRE_RESPONSE_NO_ERROR, else an RADIANT_WIRE_*
 * channel response code, forwarded to the host unchanged.
 *
 * sdk-ant's ant_err_t instead carries a wide NRF error offset; narrowing that
 * to a wire byte happens once in ant_radio_sdk_ant.c rather than at three
 * bridge call sites. A clean-room backend must return wire codes directly and
 * invent no error space of its own - an unrecognised code makes a host
 * library hang waiting for a reply it can parse.
 *
 * Per-function return lists are the permitted set, not a promise of which
 * case produces which code - that is pinned against sdk-ant byte-for-byte by
 * tools/ant_conformance.py.
 */
typedef uint8_t radiant_ant_err_t;

/* ── Inbound events: the message the backend hands up ──────────────────────── */

/*
 * One ANT message travelling from the radio to the host. Deliberately
 * wire-shaped rather than semantically decomposed - the bridge's whole job is
 * wrapping it in [0xA4][len][id][data...][xor], and an extra field would just
 * be one more thing that could disagree with the bytes. No unions: `id`
 * alone distinguishes broadcast/acknowledged/burst/response/startup. The one
 * field that never goes on the wire, `blocks_released`, is buffer ownership,
 * which the bytes cannot carry.
 */
struct radiant_ant_msg {
	/* ANT message ID - RADIANT_WIRE_MESG_BROADCAST_DATA_ID, _RESPONSE_EVENT_ID,
	 * _STARTUP_MESG_ID etc. Goes on the wire unchanged.
	 */
	uint8_t id;

	/*
	 * Valid bytes at `data`, becoming the frame's LEN byte - so it counts
	 * the channel byte plus payload. Must be <= RADIANT_WIRE_MAX_SIZE_VALUE (38,
	 * not the 20 derived elsewhere from inbound-only messages: an
	 * advanced-burst message reaches 25). Exceeding it drops the message
	 * with a warning rather than overrunning the frame buffer.
	 */
	uint8_t len;

	/*
	 * The message body, exactly as it goes on the wire. data[0] is the
	 * channel number for channel-scoped messages, else the first payload
	 * byte.
	 *
	 * LIFETIME: valid only for the duration of the radiant_ant_on_message() call;
	 * the bridge copies what it needs before returning, so a backend must
	 * not hand up a DMA pointer the radio could rewrite mid-call.
	 *
	 * Never NULL - a bodyless message has len == 0 and data still valid.
	 */
	const uint8_t *data;

	/*
	 * Never on the wire. On EVENT_TRANSFER_TX_COMPLETED and _TX_FAILED from
	 * the RadiANT core: how many radiant_ant_burst_tx() blocks this terminal
	 * hands back, 0, 1 or 2 - the block in flight, unless NEXT_DATA_BLOCK
	 * already returned it, and the block staged behind it. 0 on every other
	 * message and on the terminal of acknowledged data. The terminal can
	 * reach the bridge after a new burst on the same channel has been
	 * accepted, so "every block the channel holds" frees the new burst's
	 * block too; this count does not (see the burst contract below). The
	 * sdk-ant and stub backends leave it 0 and the bridge does not read it
	 * for them. Last, after data, so a positional {id, len, data}
	 * initialiser still compiles.
	 */
	uint8_t blocks_released;
};

/*
 * Called by the backend for every message the host should see.
 *
 * IMPLEMENTED BY THE BRIDGE, NOT BY THE BACKEND - no registration call, the
 * symbol is resolved at link time, exactly one translation unit defines it
 * (apps/common/ant_serial_bridge.c, or a test double in radiant/tests/).
 *
 * Contract on the caller:
 *   1. Not before radiant_ant_init() has returned 0.
 *   2. `msg` and `msg->data` non-NULL and readable until the call returns.
 *   3. Never called re-entrantly - the backend serialises its own event
 *      delivery; the bridge relies on this and does not lock around the
 *      burst semaphore.
 *   4. May run on the backend's own thread/work queue/callback context, but
 *      must not block.
 *   5. Three RADIANT_WIRE_EVENT_* codes carry buffer-ownership meaning as well as
 *      status - see the burst contract below.
 *   6. An event caused by an radiant_ant_* call must not reach the host before that
 *      call's own response - see RADIANT_ANT_HOST_THREAD_PRIORITY.
 */
void radiant_ant_on_message(const struct radiant_ant_msg *msg);

/*
 * Zephyr thread priority the bridge makes radiant_ant_* calls on; a backend's own
 * event-delivery thread must sit below it (numerically higher).
 *
 * Why: the bridge sends a command's RESPONSE_EVENT reply after the radiant_ant_*
 * call returns. A backend thread able to preempt this one would put an event
 * the command caused onto the wire before the reply to the command itself -
 * and a host library, which reads until it finds its own response and
 * discards what it passes, never sees that event at all. Measured on the
 * bench: with the event thread one priority above this one, closing a
 * channel delivered EVENT_CHANNEL_CLOSED before the close response, the host
 * missed it, and the following unassign was refused CHANNEL_IN_WRONG_STATE.
 *
 * A backend delivering events from an ISR or work queue instead of a thread
 * has the same obligation, met its own way.
 */
#define RADIANT_ANT_HOST_THREAD_PRIORITY 5

/* ── Burst buffer ownership: the contract that costs a second per packet ───── */

/*
 * radiant_ant_burst_tx() is the only function here that takes ownership of a
 * caller's buffer. Getting the handback wrong does not fail loudly - it just
 * makes the dongle slow.
 *
 * The bridge holds static 24-byte blocks behind a counting semaphore (one
 * block, or two on the RadiANT core, which stages the next block behind the
 * one in flight): each incoming burst packet takes the semaphore, is copied
 * into a free block, and the block is handed to radiant_ant_burst_tx(). The
 * semaphore is given back only on RADIANT_WIRE_EVENT_TRANSFER_NEXT_DATA_BLOCK
 * (one block), _TX_COMPLETED or _TX_FAILED (the RadiANT core says how many in
 * radiant_ant_msg.blocks_released), or synchronously if radiant_ant_burst_tx()
 * itself returns an error.
 *
 * Contract a backend must satisfy:
 *   B1. Return 0 -> backend owns `data` until it raises one of the three
 *       events above; not valid to assume afterwards.
 *   B2. Return non-zero -> backend owns nothing, must not touch `data` or
 *       raise any of the three events for it.
 *   B3. NEXT_DATA_BLOCK exactly once per accepted block that is not the
 *       transfer's last.
 *   B4. The last block (RADIANT_ANT_BURST_SEGMENT_END) is released by
 *       TX_COMPLETED/TX_FAILED instead, exactly once - never also
 *       NEXT_DATA_BLOCK. On the RadiANT core a terminal also returns any
 *       earlier block NEXT_DATA_BLOCK has not (a failure mid-transfer, the
 *       staged block), and blocks_released counts exactly what it returns:
 *       the backend may accept the next transfer's blocks before the bridge
 *       sees the terminal, and those are not the terminal's to free. If its
 *       event queue refuses a NEXT_DATA_BLOCK or a terminal, the core
 *       returns those blocks at its next drain as one NEXT_DATA_BLOCK each
 *       instead: the host has lost the terminal (QUE_OVERFLOW says so), but
 *       the bridge gets its buffers back.
 *   B5. Never raise NEXT_DATA_BLOCK for a block that was never accepted -
 *       it frees a semaphore the bridge still holds for a different block,
 *       letting the next host packet overwrite an in-flight buffer.
 *
 * Missing B3: the bridge's k_sem_take() waits its full 1000 ms then answers
 * RADIANT_WIRE_TRANSFER_IN_PROGRESS - a burst stalls a second per packet with a
 * plausible-looking error instead of failing outright, which is why this is
 * unit-tested (release-event count == accepted-block count) rather than
 * caught by inspection; radiant/tests owns it, on Linux CI since
 * native_sim does not build on Windows.
 *
 * NEXT_DATA_BLOCK is internal flow control and never reaches the host - a
 * real ANT stick frames bursts itself and never puts it on the wire.
 */

/*
 * Segment flags for radiant_ant_burst_tx(). A block first and last of its transfer
 * carries both bits.
 *
 * API values, not wire values - the bridge derives them from the burst
 * sequence number, so these are ours to choose. Chosen to match sdk-ant's
 * BURST_SEGMENT_CONTINUE/_START/_END (BUILD_ASSERTed in
 * ant_radio_sdk_ant.c), which is what lets that shim forward the byte
 * untouched: if END ever diverged, every burst's last block would be
 * mislabelled a middle block, so TX_COMPLETED never arrives and the burst
 * semaphore times out at 1000 ms per transfer.
 */
#define RADIANT_ANT_BURST_SEGMENT_CONTINUE  0x00  /* a middle block */
#define RADIANT_ANT_BURST_SEGMENT_START     0x01  /* first block of the transfer */
#define RADIANT_ANT_BURST_SEGMENT_END       0x02  /* last block of the transfer */

/* The largest block radiant_ant_burst_tx() will ever be handed is
 * RADIANT_WIRE_ADV_BURST_BLOCK_MAX, from radiant/include/radiant/radiant_wire.h.
 * Advanced burst takes host blocks of 8, 16 or 24 bytes; plain burst takes 8.
 * On the core and stub backends packets on air are always 8 bytes (radiant_burst.c
 * fragments larger blocks); the sdk-ant backend passes the SoftDevice's reply through.
 * A backend must accept those three block sizes and reject everything else
 * with RADIANT_WIRE_INVALID_MESSAGE.
 *
 * Deliberately not redefined here under an RADIANT_ANT_ name. Two constants for one
 * buffer length is how a reply gets framed a byte short, and this one is
 * already generated from protocol/ant_wire.yaml.
 */

/* ── Initialisation and stack lifecycle ────────────────────────────────────── */

/**
 * Bring the radio stack up.
 *
 * Called once from main(), before the transport is enabled, because ANT (and
 * MPSL under it) must own high-frequency clock startup before USB asks for the
 * HFXO. Getting that order wrong does not fail cleanly - USB either hangs or
 * fails to enumerate.
 *
 * A backend allocates its channels, arms its clocks and does nothing on air.
 * No channel exists yet, so nothing can be transmitted or received until the
 * host has assigned and opened one.
 *
 * radiant_ant_on_message() must not be called before this returns 0.
 *
 * Returns 0, or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED if the build's channel or
 * network sizing cannot be satisfied. A backend that cannot start has no
 * useful wire code to report - main() logs the value and refuses to continue.
 */
radiant_ant_err_t radiant_ant_init(void);

#if defined(CONFIG_RADIANT_PORT_BAREMETAL)
/**
 * Bare-metal builds only (radiant/port/README.md): the event thread's work,
 * run from the main loop. Delivers every queued message to
 * radiant_ant_on_message() and runs the housekeeping the stack's timers
 * need. Call it whenever the loop comes round; it returns at once when
 * nothing is due.
 *
 * Returns the radio-clock instant (radiant_radio_now()) by which it must be
 * called again, 0 to call again at once, or RADIANT_TIME_NEVER before
 * radiant_ant_init(). A radio interrupt that queues a message makes it due
 * at once, so a loop that sleeps must wake on interrupts.
 */
uint64_t radiant_ant_poll(void);
#endif

/**
 * Reset the protocol stack to its power-on defaults.
 *
 * This resets the *stack*, not the MCU. Every host library (openant, Zwift,
 * Golden Cheetah) opens the device, sends a reset, and then keeps using the
 * same USB handle - so rebooting here drops the device off the bus and the
 * host's next transfer fails on a stale pipe, which is exactly what a session
 * start looks like.
 *
 * Every channel is closed and unassigned, every network key is forgotten, and
 * library configuration returns to zero. Channel-closed events raised as a
 * side effect are still delivered through radiant_ant_on_message(); the bridge
 * discards them until the startup message, because a real stick emits
 * nothing between the reset command and the startup message.
 *
 * Synchronous: when it returns, the stack is usable again, and on RadiANT no
 * message from before the reset is still on its way to radiant_ant_on_message().
 *
 * Returns 0. There is no failure case a host could act on.
 */
radiant_ant_err_t radiant_ant_stack_reset(void);

/* ── Channel lifecycle ─────────────────────────────────────────────────────── */

/**
 * Create a channel: bind a channel number to a type and a network.
 *
 * @param channel     0 .. (channel count - 1).
 * @param type        RADIANT_WIRE_CHANNEL_TYPE_* - slave/master, bidirectional,
 *                    shared, receive-only, transmit-only.
 * @param network     Network number, indexing the keys set by
 *                    radiant_ant_network_address_set().
 * @param ext_assign  Extended assignment flags (background scanning,
 *                    frequency agility, fast-start search, asynchronous
 *                    transmission). Zero when the host sent the three-byte
 *                    form of the message, which most do.
 *
 * The channel must be unassigned. Assignment does not put anything on air -
 * radiant_ant_channel_open_with_offset() does that.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel number out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (already assigned) or
 * RADIANT_WIRE_INVALID_NETWORK_NUMBER.
 */
radiant_ant_err_t radiant_ant_channel_assign(uint8_t channel, uint8_t type, uint8_t network,
			       uint8_t ext_assign);

/**
 * Destroy a channel and release everything it held.
 *
 * The channel must be closed first. Unassigning an open channel is a host bug
 * and is reported rather than silently closing it, because the host would
 * otherwise miss the channel-closed event it is waiting for.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (still open, or never assigned).
 */
radiant_ant_err_t radiant_ant_channel_unassign(uint8_t channel);

/**
 * Change the extended assignment flags of an assigned, closed channel.
 *
 * This is the same byte radiant_ant_channel_assign() takes, for example
 * RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH, which turns a slave into a background scan.
 * Nothing else on the channel is reset: its ID, RF, period, search settings,
 * ID list and security context (keys, policy, epoch) all stay as configured.
 * Unassigning and assigning again would destroy them.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range, or a backend that has
 * no in-place change; such a caller falls back to unassign and assign) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned, or open or closing).
 */
radiant_ant_err_t radiant_ant_channel_ext_assign_set(uint8_t channel, uint8_t ext_assign);

/**
 * Put an assigned channel on air, optionally delaying the first slot.
 *
 * This is the real entry point; radiant_ant_channel_open() below forwards to it with
 * an offset of zero. The split exists because sdk-ant exposes the plain form
 * as a macro rather than a function, so a backend that implements only
 * radiant_ant_channel_open() would leave the shim with nothing to forward to.
 *
 * @param channel  An assigned channel.
 * @param offset   Delay before the channel's first slot, in the same 32768 Hz
 *                 counts radiant_ant_channel_period_set() uses, on top of the one
 *                 period a master waits anyway. It is a one-shot offset applied to
 *                 the first slot only, after which the channel period governs.
 *                 Any value but zero is kept exactly, also where it puts the slot
 *                 on another channel's. Zero asks for no phase: alone, a master
 *                 starts one period after the call. Beside other open masters of
 *                 this device whose periods share a grid with its own, it starts
 *                 up to one period later still, in the middle of the widest gap
 *                 they leave, so that no two of them share air for good.
 *
 *                 The unit is worth stating because a uint16_t of microseconds
 *                 would top out at 65 ms - less than a single 4 Hz period - so
 *                 it could not phase a channel across its own period and
 *                 therefore cannot be what this field is. In 32768 Hz counts
 *                 the range is 2 s, which covers every period ANT allows.
 *
 * A slave enters search; a master starts transmitting. Either way the outcome
 * arrives later as an event, not as a return value: the search result is an
 * RADIANT_WIRE_EVENT_RX_SEARCH_TIMEOUT or the first data message.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned, or already open) or
 * RADIANT_WIRE_CHANNEL_ID_NOT_SET (assigned but radiant_ant_channel_id_set() was never
 * called).
 */
radiant_ant_err_t radiant_ant_channel_open_with_offset(uint8_t channel, uint16_t offset);

/**
 * Open a channel with no start offset: the core picks a master's phase, as above.
 *
 * A convenience for the overwhelmingly common case, and the only form the
 * serial protocol's MESG_OPEN_CHANNEL carries. Deliberately a static inline
 * rather than a macro: it type-checks its argument and cannot double-evaluate
 * it. A backend implements radiant_ant_channel_open_with_offset() and gets this for
 * free.
 */
static inline radiant_ant_err_t radiant_ant_channel_open(uint8_t channel)
{
	return radiant_ant_channel_open_with_offset(channel, 0);
}

/**
 * Take a channel off air, keeping its assignment and configuration.
 *
 * Asynchronous in the sense that matters: the channel is not closed when this
 * returns, it is closing. The host learns it is done from
 * RADIANT_WIRE_EVENT_CHANNEL_CLOSED, and a backend must raise that event exactly once
 * per successful close - a host library that reopens on the event will hang
 * without it.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (not open).
 */
radiant_ant_err_t radiant_ant_channel_close(uint8_t channel);

/* ── Channel configuration ─────────────────────────────────────────────────── */

/**
 * Set the channel ID - what a master transmits as, or what a slave searches for.
 *
 * @param channel       An assigned channel.
 * @param device_number 0 is the wildcard on a slave: match any device number.
 * @param device_type   Low 7 bits are the device type (0x78 heart rate, 0x0B
 *                      power, 0x11 fitness equipment); the MSB is the pairing
 *                      bit. 0 is the wildcard on a slave.
 * @param trans_type    Transmission type. 0 is the wildcard on a slave.
 *
 * Must be called before the channel is opened; sdk-ant and every retail stick
 * reject it on an open channel rather than retuning underneath the host.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned or open, or, with the
 * security host messages, a keyed master given a device number other than
 * the one its key is bound to - see 0xF2 below).
 */
radiant_ant_err_t radiant_ant_channel_id_set(uint8_t channel, uint16_t device_number,
			       uint8_t device_type, uint8_t trans_type);

/**
 * Set the channel period in 32768 Hz counts.
 *
 * 8192 is the 4 Hz that most ANT+ profiles use. The units are the radio's own
 * timebase, not milliseconds, and the value is what makes a slave's receive
 * window land where the master's slot is - a backend that rounds it to a
 * millisecond tick will drift out of the window within a minute.
 *
 * Must be called before the channel is opened.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned or open, or, with the
 * security host messages, a change of period on a channel with an epoch - see
 * 0xF3 below) or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (period outside what
 * the backend can schedule).
 */
radiant_ant_err_t radiant_ant_channel_period_set(uint8_t channel, uint16_t period);

#if defined(CONFIG_RADIANT_MASTER_STANDBY)
/**
 * Make a master transmit in one of every `every` slots (RadiANT extension).
 *
 * Legal on an open channel, unlike a period change. The kept slots stay on the
 * channel's grid, so a slave whose period is `every` times this master's keeps
 * it when it goes back to every slot. Thinning keeps one phase in `every`: a
 * slave that had locked on to another one loses the master and searches once.
 *
 * A lower value takes effect at the next slot that can still be armed, not at
 * the thinned slot already due; a higher one after the slot already due. 1 is
 * every slot, the state after an assign. Like the period, the value outlives a
 * close and reopen, until the channel is assigned again or unassigned.
 *
 * Call it from a thread. A message received in a slot is still acknowledged
 * when this is called before the acknowledgement has gone out.
 *
 * A channel secured by the link layer expects every slot, so it takes only 1.
 * Securing a thinned master does not end its thinning: set 1 first. Set
 * afterwards, the change can wait for the thinned slot already due.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (not an assigned master, or a secured
 * channel and a value other than 1) or
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (0).
 */
radiant_ant_err_t radiant_ant_master_slot_every_set(uint8_t channel, uint8_t every);
#endif

/**
 * Hold air in a slave channel's tracked windows for a burst of `packets`
 * packets (1 to 8; 0, the state after an assign, holds none). A RadiANT
 * extension with no ANT message.
 *
 * Only a backend that books its air ahead (the MPSL gate,
 * CONFIG_RADIANT_SCHED_BOOKING) uses it: each tracked window then asks for
 * that burst's air past its reply, so a burst this side sends in the reply
 * slot, or one the master sends, keeps the radio for its later packets. Without
 * it such a burst needs its grant extended as it goes, and an MPSL timeslot
 * beside an 802.15.4 receiver (an MQTT bridge on Thread) is refused every
 * extension: a burst fails at its second packet. A window with nothing after
 * it gives the air back. Elsewhere this only records the value.
 *
 * For a channel that carries bursts every few seconds or less, as an Equipment
 * Component's controller does (its commands and tagged answers); not for one
 * that bursts once in a while, whose every window would ask for air it does
 * not use.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (more than 8).
 */
radiant_ant_err_t radiant_ant_channel_burst_air_set(uint8_t channel, uint8_t packets);

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
/**
 * The fast-beacon timing offset on one channel (CONFIG_RADIANT_FAST_SLOT_OFFSET,
 * radiant_fast_offset.h). Off unless an app turns it on.
 *
 * On a master: each slot of the every-slot grid goes out 0 to 1 ms late, by a
 * 30-slot pattern from the channel's device number; slot 0 of the pattern,
 * and every slot while the master is thinned, goes out on time. On a slave of
 * such a master: frames are expected where the pattern puts them, once the
 * slave has found its place in it.
 *
 * Set after assign (assign clears it), before or after open.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (not assigned).
 */
radiant_ant_err_t radiant_ant_fast_offset_set(uint8_t channel, bool on);
#endif

/**
 * Set the channel's RF frequency as an offset from 2400 MHz.
 *
 * 0 .. 124, so 2400 .. 2524 MHz. 57 is the ANT+ frequency and is what every
 * profile uses; 66 is the ANT+ pairing/ANT-FS frequency. The value is an index,
 * never a frequency in Hz - that is a deliberate portability choice, because a
 * backend on another part translates an index far more cheaply than it parses
 * a frequency.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned or open) or
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (offset > 124).
 */
radiant_ant_err_t radiant_ant_channel_radio_freq_set(uint8_t channel, uint8_t freq);

/**
 * Set transmit power for one channel.
 *
 * @param channel    An assigned channel. This is the constraint that shapes
 *                   the bridge: the host sets power before assigning anything,
 *                   so the bridge holds the requested level and reapplies it
 *                   after each successful assign. A backend does not need to
 *                   replicate that - it may reject an unassigned channel.
 * @param level      RADIANT_WIRE_RADIO_TX_POWER_LVL_0 .. _4 (-20, -12, -4, 0, +4 dBm),
 *                   or RADIANT_WIRE_RADIO_TX_POWER_LVL_5 (+8 dBm) where the part has
 *                   it - nRF52820, nRF52833 and nRF52840 only. Bit 7
 *                   (RADIANT_WIRE_RADIO_TX_POWER_LVL_CUSTOM) means `custom` names a
 *                   raw register value instead.
 * @param custom     Raw part-specific power value; ignored unless bit 7 of
 *                   `level` is set.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned) or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED
 * (level the part cannot produce).
 */
radiant_ant_err_t radiant_ant_channel_radio_tx_power_set(uint8_t channel, uint8_t level,
					   uint8_t custom);

/**
 * Set the high-priority search timeout, in 2.5 second increments.
 *
 * 0 disables high-priority search entirely; 255 means "search forever". The
 * ANT default is 10 (25 s). On ANT, high-priority search may interrupt other
 * open channels, which is what the low-priority variant below exists to
 * avoid. RadiANT schedules both modes the same way: the two timeouts only add
 * up to one search budget (see radiant_channel.c).
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned).
 */
radiant_ant_err_t radiant_ant_channel_search_timeout_set(uint8_t channel, uint8_t timeout);

/**
 * Set the low-priority search timeout, in 2.5 second increments.
 *
 * Low-priority search yields to any other channel that wants the radio, so it
 * can run indefinitely without starving a live session. 0 disables it; 255 is
 * infinite. Runs first; when it expires the search switches to high priority
 * for the high-priority timeout (Rev 5.1 section 9.5.2.15).
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned).
 */
radiant_ant_err_t radiant_ant_channel_low_priority_rx_search_timeout_set(uint8_t channel,
							   uint8_t timeout);

/**
 * Select the CRC mode for a channel.
 *
 * @param channel  An assigned channel.
 * @param mode     The on-air CRC width. radiant/include/radiant/radiant_wire.h names no constants for
 *                 the values - only RADIANT_WIRE_MESG_CHANNEL_CRC_MODE_SIZE for the
 *                 message - because nothing in this project sends anything but
 *                 the default. A backend must therefore treat the byte as
 *                 opaque and validate it against its own supported set.
 *
 * Changing this breaks interoperability with anything using the default, so it
 * exists for proprietary links rather than for ANT+ traffic. A backend that
 * supports only the default CRC must reject every other value rather than
 * accepting and ignoring it: a host that believes it configured a shorter CRC
 * and did not will see the link work and its own framing fail.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned or open) or
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (mode not supported).
 */
radiant_ant_err_t radiant_ant_channel_radio_crc_mode_set(uint8_t channel, uint8_t mode);

/**
 * Program the three-frequency table a channel hops through under frequency
 * agility.
 *
 * Only meaningful on a channel assigned with the frequency-agility extended
 * flag. Each parameter is a 2400 MHz offset, same units as
 * radiant_ant_channel_radio_freq_set(). ANT+ profiles forbid frequency agility, so
 * nothing in a standard session reaches this.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned or open) or
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (any offset > 124).
 */
radiant_ant_err_t radiant_ant_auto_freq_hop_table_set(uint8_t channel, uint8_t freq0,
					uint8_t freq1, uint8_t freq2);

/**
 * Enable or disable enhanced channel spacing, device-wide.
 *
 * @param enable  Non-zero to enable.
 *
 * A device-wide radio property, not a per-channel one, which is why it takes
 * no channel number. A backend that does not implement it should still accept
 * enable == 0 (the default state) and may reject a non-zero value with
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED.
 */
radiant_ant_err_t radiant_ant_enhanced_channel_spacing_enable(uint8_t enable);

/* ── Data transfer ─────────────────────────────────────────────────────────── */

/**
 * Queue an 8-byte broadcast payload for the channel's next slot.
 *
 * @param channel  An open channel.
 * @param size     Payload length. 8 for standard broadcast.
 * @param data     Payload. Copied before this returns - unlike radiant_ant_burst_tx(),
 *                 there is no ownership transfer and the caller may reuse the
 *                 buffer immediately.
 *
 * Broadcast is unacknowledged by design: the outcome is RADIANT_WIRE_EVENT_TX when the
 * slot fires, and there is no failure event because there is nothing to fail.
 * One payload per slot - queueing a second before the slot fires replaces the
 * first rather than sending both.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range, or bad size),
 * RADIANT_WIRE_CHANNEL_NOT_OPENED, RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (a receive-only
 * channel) or RADIANT_WIRE_TRANSFER_IN_PROGRESS (a transfer this host started -
 * burst or acknowledged - still owns the channel; acknowledging a peer's
 * packet does not count).
 */
radiant_ant_err_t radiant_ant_broadcast_message_tx(uint8_t channel, uint8_t size,
				     const uint8_t *data);

#if defined(CONFIG_RADIANT_ANT_TX_SENT_HOOK)
/**
 * A master channel's own broadcast slot went on the air: `payload` is the 8
 * bytes it carried. radiant_ant_broadcast_message_tx() only queues, and a page
 * written after the slot was booked goes in a later one (but see
 * CONFIG_RADIANT_MASTER_LATE_WRITE), so this is what says what was sent. A slot that did not run calls nothing. On a secured channel
 * the bytes are the ciphertext.
 *
 * Not called for the packets of an acknowledged or burst transfer, in either
 * direction, nor for anything that completes while one is under way on the
 * channel, so a count taken during a transfer can be short.
 *
 * Without CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT, the broadcasts after
 * a transfer of this master repeat its last packet until the host writes again.
 * Those are broadcast slots and are reported, with that packet's bytes.
 *
 * The application defines it (the default does nothing). Called from the radio
 * callback: copy and return.
 */
void radiant_ant_on_broadcast_sent(uint8_t channel, const uint8_t *payload);
#endif

/**
 * Queue an 8-byte acknowledged payload.
 *
 * Same shape as broadcast, different guarantee: the receiver replies and the
 * outcome arrives as RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED or
 * RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED. A backend must raise exactly one of those two
 * per accepted message - this is how Zwift learns a trainer took a resistance
 * change, so a missing event is a stuck ERG session, not a cosmetic gap.
 *
 * @param data  Copied before this returns.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range, or bad size),
 * RADIANT_WIRE_CHANNEL_NOT_OPENED, RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (a one-way channel,
 * or a master keyed for RadiANT security - see docs/radiant-security.md
 * section 3.2, "Non-broadcast traffic") or RADIANT_WIRE_TRANSFER_IN_PROGRESS (a
 * previous acknowledged message or burst has not finished) or
 * RADIANT_WIRE_TRANSFER_IN_ERROR (no slot in reach, as radiant_ant_burst_tx()
 * below; an unsecured slave holds the message instead). Inbound acked
 * data on a secured channel is not authenticated (same section).
 */
radiant_ant_err_t radiant_ant_acknowledge_message_tx(uint8_t channel, uint8_t size,
				       const uint8_t *data);

/**
 * Hand one block of a burst transfer to the radio.
 *
 * @param channel  An open channel.
 * @param size     8, 16 or 24. Advanced burst is what makes 16 and 24 legal,
 *                 and it must have been enabled by radiant_ant_adv_burst_config_set()
 *                 first.
 * @param data     The block. OWNERSHIP TRANSFERS on a zero return - read the
 *                 buffer-ownership contract above in full before implementing
 *                 this. The buffer is mutable because a backend may need to
 *                 transform it in place; it must not be read after the
 *                 releasing event.
 * @param segment  RADIANT_ANT_BURST_SEGMENT_* flags marking the first and last block.
 *
 * Deliberately named for what it does rather than mirroring sdk-ant's
 * ant_burst_handler_request(); the mapping is recorded in
 * docs/sdk-ant-contract.md.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range, or a size that is not
 * 8/16/24), RADIANT_WIRE_CHANNEL_NOT_OPENED, RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (a one-way
 * channel, or a master keyed for RadiANT security; inbound bursts on a
 * secured channel are not authenticated - docs/radiant-security.md section
 * 3.2, "Non-broadcast traffic"), RADIANT_WIRE_TRANSFER_IN_PROGRESS (a different
 * transfer owns the channel, or this transfer has not consumed the previous
 * block), RADIANT_WIRE_TRANSFER_SEQUENCE_NUMBER_ERROR (a segment flag that does not
 * follow from the previous block) or RADIANT_WIRE_TRANSFER_IN_ERROR (the radio
 * would not take it, or a slave has searched for so long that its old slots
 * are out of reach: offer the first block again, it is taken once the channel
 * tracks).
 *
 * On any non-zero return the backend owns nothing and must raise no event for
 * this block.
 */
radiant_ant_err_t radiant_ant_burst_tx(uint8_t channel, uint16_t size, uint8_t *data,
			 uint8_t segment);

/**
 * Read whether a channel has a message queued but not yet transmitted.
 *
 * @param channel  An assigned channel.
 * @param pending  Out: non-zero if something is queued.
 *
 * Named _get, unlike sdk-ant's bare ant_pending_transmit(), because it sits
 * next to radiant_ant_pending_transmit_clear() and a verb-less name next to a verb is
 * how a getter gets called for its side effects. Along with radiant_ant_burst_tx()
 * this is one of only two names here that is not a straight ant_ -> radiant_ant_
 * prefix swap - docs/sdk-ant-contract.md records the mapping - and every
 * other name is mechanical, so an omitted one shows up as a link error
 * rather than a silent behaviour change.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_pending_transmit_get(uint8_t channel, uint8_t *pending);

/**
 * Discard a channel's queued-but-unsent message.
 *
 * @param channel  An assigned channel.
 * @param success  Out: non-zero if something was actually discarded.
 *
 * Note that the outcome is reported through `success`, not through the return
 * value: "there was nothing to clear" is not an error, and a host that asked
 * still gets a RESPONSE_NO_ERROR with a zero in the payload.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_pending_transmit_clear(uint8_t channel, uint8_t *success);

/* ── Search behaviour ──────────────────────────────────────────────────────── */

/**
 * Set the search waveform - how wide a slave's receive window opens.
 *
 * @param channel   An assigned channel.
 * @param waveform  Window width in the radio's own units. 316 is the ANT
 *                  default; a smaller value narrows the window, finds sensors
 *                  more slowly and costs less power.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned).
 */
radiant_ant_err_t radiant_ant_search_waveform_set(uint8_t channel, uint16_t waveform);

/**
 * Set the proximity search threshold - refuse to acquire a sensor that is too
 * far away. This is what a head unit uses to pair with the strap on your chest
 * rather than the one on the next bike.
 *
 * ONE-SHOT, as in ANT (Message Protocol Rev 5.1, section 6.4): a successful
 * acquisition clears it, a search timeout keeps it, and tracking never filters
 * on it. Set it again before each search that needs it. It may be set at any
 * time after assignment: on a channel already searching it applies to the
 * next frame offered; on one that is tracking it waits for the next search,
 * which is how to keep a floor across RX_FAIL_GO_TO_SEARCH.
 *
 * @param channel    An assigned channel.
 * @param threshold  0 disables proximity search. 1..10 are bins, 1 the
 *                   closest (strongest signal): on the radiant backend bin n
 *                   accepts a frame at or above -44 - 4 (n - 1) dBm, Nordic's
 *                   approximate nRF51 figures. 0x80 selects the custom
 *                   threshold below (Nordic's C API, and the optional third
 *                   byte of the serial message).
 * @param custom     Read only with threshold 0x80: the minimum RSSI as a
 *                   positive magnitude, 1..127, so 60 is -60 dBm [inferred:
 *                   no encoding is published].
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned) or
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (threshold 11..0x7F or 0x81..0xFF,
 * 0x80 with custom 0 or above 127, or any non-zero threshold on a radio that
 * reports no RSSI, which could not enforce it).
 */
radiant_ant_err_t radiant_ant_prox_search_set(uint8_t channel, uint8_t threshold,
				uint8_t custom);

/**
 * Set whether a channel searches at high or low priority.
 *
 * @param channel   An assigned channel.
 * @param priority  0 low, 1 high.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned).
 */
radiant_ant_err_t radiant_ant_search_channel_priority_set(uint8_t channel, uint8_t priority);

/**
 * Read back the search priority set above.
 *
 * @param priority  Out: 0 or 1.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_search_channel_priority_get(uint8_t channel, uint8_t *priority);

/**
 * Set how many channel periods a shared search cycle spends on this channel.
 *
 * @param channel  An assigned channel.
 * @param cycles   Number of periods, 0 for the backend default.
 *
 * This is the knob that makes several channels searching at once tolerable:
 * without it, eight simultaneous searches serialise. A backend free to merge
 * receive windows (all ANT+ traffic sits on one frequency, so one window with
 * several filters catches any of them) may treat this as advisory - but it
 * must still accept and read back the value, because tools/ant_features.py
 * round-trips it.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range) or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned).
 */
radiant_ant_err_t radiant_ant_active_search_sharing_cycles_set(uint8_t channel,
						 uint8_t cycles);

/**
 * Read back the search-sharing cycle count.
 *
 * @param cycles  Out.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_active_search_sharing_cycles_get(uint8_t channel,
						 uint8_t *cycles);

/**
 * Add one device ID to a channel's inclusion/exclusion list.
 *
 * @param channel    An assigned, closed channel.
 * @param device_id  4 bytes, in wire order:
 *                   [devnum_lsb, devnum_msb, device_type, trans_type].
 *                   Copied before this returns.
 * @param index      Slot in the list.
 *
 * The list is only consulted once radiant_ant_id_list_config() has given it a size.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned) or RADIANT_WIRE_INVALID_LIST_ID (index
 * beyond what the backend supports). An open channel is fine: a retail ANT
 * USB-m accepts the list while searching, and Android rewrites it then.
 */
radiant_ant_err_t radiant_ant_id_list_add(uint8_t channel, const uint8_t *device_id,
			    uint8_t index);

/**
 * Activate a channel's device ID list.
 *
 * @param channel   An assigned channel, open or closed.
 * @param size      Number of entries to honour; 0 turns the list off.
 * @param inc_exc   0 for an inclusion list (acquire only these), 1 for an
 *                  exclusion list (acquire anything but these).
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (unassigned) or RADIANT_WIRE_INVALID_LIST_ID (size
 * beyond what the backend supports).
 */
radiant_ant_err_t radiant_ant_id_list_config(uint8_t channel, uint8_t size,
			       uint8_t inc_exc);

/* ── Networks and keys ─────────────────────────────────────────────────────── */

/**
 * Install a network key.
 *
 * @param network  Network number, 0 .. (network count - 1). 0 is where every
 *                 host puts the ANT+ key.
 * @param key      8 bytes. Copied before this returns.
 *
 * Any 8-byte key is accepted (ADR 0029):
 *   - the published keys map to their real addresses, so Garmin ANT devices
 *     on them are heard: ANT+ (B9A521FBBD72C345) -> A6 C5, the public network
 *     key (E8E4213B557A67C1) -> 5B 25, ANT-FS (A8A423B9F55E63C1) -> 3B A3;
 *   - the all-zero key, which ANT does not accept, leaves the network on the
 *     public network (5B 25), as a Garmin USB-m does;
 *   - any other key maps to a RadiANT-native address (radiant_net_addr_native()),
 *     which only RadiANT devices on the same key hear. Garmin ANT devices on
 *     that key are not heard, and never will be.
 * Garmin's key -> address function is not public and is not recovered from
 * samples (that would be reverse-engineering); the public and ANT-FS
 * addresses are single measurements of published keys (docs/ant-radio-link.md,
 * "Known keys").
 * A network with no key installed is on the public network.
 *
 * A re-key with a different key takes effect. The search sweep re-initialises
 * only when the address it hears changes.
 *
 * sdk-ant computes the address for every key (libant.a), so A/B comparisons
 * against it must use a known key (ANT+, public or ANT-FS).
 *
 * Returns 0 (NO_ERROR) for any well-formed key, RADIANT_WIRE_INVALID_NETWORK_NUMBER
 * for network >= 8, or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED only for a NULL key.
 */
radiant_ant_err_t radiant_ant_network_address_set(uint8_t network, const uint8_t *key);

/* ── Library configuration ─────────────────────────────────────────────────── */

/**
 * Turn on library configuration bits.
 *
 * @param config  RADIANT_WIRE_LIB_CONFIG_* bits, OR'd. The three that matter are
 *                RADIANT_WIRE_LIB_CONFIG_MESG_OUT_INC_DEVICE_ID,
 *                RADIANT_WIRE_LIB_CONFIG_MESG_OUT_INC_RSSI and
 *                RADIANT_WIRE_LIB_CONFIG_MESG_OUT_INC_TIME_STAMP on every received
 *                message; the tools request all three at once
 *                (RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS, 0xE0) rather than the
 *                device-ID-only 0x80.
 *
 * The RX timestamp must come from the backend's own capture of packet
 * arrival, not a host-side clock reading (0.009 ms vs ~2.6 ms of USB jitter).
 * A backend filling it from a software timer passes every functional test
 * while quietly destroying the one measurement this field exists for.
 *
 * Bits are additive: setting one leaves the others alone.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (a bit the backend does not
 * implement).
 */
radiant_ant_err_t radiant_ant_lib_config_set(uint8_t config);

/**
 * Turn off library configuration bits.
 *
 * @param config  Bits to clear. RADIANT_WIRE_LIB_CONFIG_MASK_ALL clears everything,
 *                which is how the bridge implements the host's "set config to
 *                zero" - there is no separate clear message on the wire.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED.
 */
radiant_ant_err_t radiant_ant_lib_config_clear(uint8_t config);

/**
 * Read the current library configuration bits.
 *
 * @param config  Out: one byte of RADIANT_WIRE_LIB_CONFIG_* flags.
 *
 * Returns 0.
 */
radiant_ant_err_t radiant_ant_lib_config_get(uint8_t *config);

/**
 * Set the event filter - which channel events are suppressed before they reach
 * the host.
 *
 * @param filter  16-bit mask: bit N suppresses channel event code N+1 (codes
 *                1..16; ANT Message Protocol and Usage Rev 5.1, 9.5.2.28 and
 *                9.5.6.1), so 0x0002 is EVENT_RX_FAIL and 0x0004 EVENT_TX.
 *                radiant/include/radiant/radiant_wire.h names no constants for the individual bits -
 *                only RADIANT_WIRE_MESG_EVENT_FILTER_CONFIG_ID and its reply size -
 *                because the bridge passes the mask through whole.
 *
 * Exists to keep a busy multi-channel session from drowning the host in
 * RADIANT_WIRE_EVENT_RX_FAIL. The radiant backend applies it at delivery, after every
 * internal counter has seen the event, so loss accounting still counts the
 * RX_FAIL a host filtered out. 0, the default, passes everything. A backend
 * that does not filter must still store and return the value, because
 * tools/ant_features.py round-trips it.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED.
 */
radiant_ant_err_t radiant_ant_event_filtering_set(uint16_t filter);

/**
 * Read the event filter mask.
 *
 * @param filter  Out.
 *
 * Returns 0.
 */
radiant_ant_err_t radiant_ant_event_filtering_get(uint16_t *filter);

/**
 * Configure advanced burst.
 *
 * @param config  The configuration block, without the leading filler byte the
 *                serial message carries:
 *                [enable, rf payload size, required modes, 0, 0,
 *                 optional modes, 0, 0] and optionally
 *                [stall count lsb, stall count msb, retry extension].
 *                Copied before this returns.
 * @param size    8 for the required part, up to 11 with the optional tail.
 *                Anything outside 8..11 is rejected - accepting a short block
 *                would let a bridge bug that passes the wrong slice of the
 *                message look correct here.
 *
 * Until this enables advanced burst, radiant_ant_burst_tx() must reject sizes above 8:
 * a dongle that takes 24-byte blocks and can never send one is worse than one
 * that refuses them.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (size out of range, or a mode
 * the backend does not implement).
 */
radiant_ant_err_t radiant_ant_adv_burst_config_set(const uint8_t *config, uint8_t size);

/**
 * Read advanced burst capabilities or current configuration.
 *
 * @param request_type  0 asks what the backend can do; non-zero asks what is
 *                      currently configured.
 * @param config        Out. For request_type 0 the backend writes the
 *                      capabilities block - supported RF payload sizes
 *                      (RADIANT_WIRE_ADV_BURST_MODES_SIZE_*), then supported optional
 *                      modes (RADIANT_WIRE_ADV_BURST_MODES_FREQ_HOP). For non-zero it
 *                      writes RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CONFIG_SIZE (10)
 *                      bytes: the block passed to the setter, minus its
 *                      leading enable byte.
 *
 * Neither form includes the leading byte the serial reply carries - the bridge
 * supplies that. Writing the wrong one of the two lengths here is invisible
 * until a host reads a field shifted by one, so a backend must size its write
 * off `request_type` and nothing else.
 *
 * Returns 0.
 */
radiant_ant_err_t radiant_ant_adv_burst_config_get(uint8_t request_type, uint8_t *config);

#if defined(CONFIG_RADIANT_DIAG_COUNTERS)
/*
 * One page of MESG_RADIANT_DIAG (0xF7, ADR 0023) into `out`, which must hold
 * RADIANT_DIAG_BODY_LEN (36) bytes: [0] page, [1] version, [2] flags,
 * [3] backend id, then eight u32 LE counters. Device-wide, not per channel.
 * Returns RADIANT_WIRE_INVALID_PARAMETER_PROVIDED for a page this build does not have.
 */
radiant_ant_err_t radiant_ant_diag_page(uint8_t page, uint8_t *out);
#endif

/**
 * Define a selective-data-update mask.
 *
 * @param mask_index  Which mask, 0 .. (mask count - 1). A mask number, not a
 *                    channel - masks are defined here and attached to channels
 *                    by radiant_ant_sdu_mask_config().
 * @param mask        8 bytes, one bit per payload bit. Copied before this
 *                    returns.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (mask_index out of range).
 */
radiant_ant_err_t radiant_ant_sdu_mask_set(uint8_t mask_index, const uint8_t *mask);

/**
 * Read back a selective-data-update mask.
 *
 * @param mask  Out: 8 bytes.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (mask_index out of range).
 */
radiant_ant_err_t radiant_ant_sdu_mask_get(uint8_t mask_index, uint8_t *mask);

/**
 * Bind a selective-data-update mask to a channel.
 *
 * @param channel      An assigned channel.
 * @param mask_config  A mask index, optionally OR'd with the acknowledged-data
 *                     bit that applies the mask to acknowledged data as well.
 *                     RADIANT_WIRE_INVALID_SDU_MASK (0xFF) turns selective updates
 *                     back off for the channel. A backend must mask that bit
 *                     off before range-checking the index, which is what
 *                     apps/common/ant_radio_stub.c:586-587 does.
 *
 * Note the two different error codes: an out-of-range channel is
 * RADIANT_WIRE_INVALID_MESSAGE and an out-of-range mask is
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED. The distinction is observable from the host
 * and tools/ant_conformance.py diffs it.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED.
 */
radiant_ant_err_t radiant_ant_sdu_mask_config(uint8_t channel, uint8_t mask_config);

/* ── Status and queries ────────────────────────────────────────────────────── */

/**
 * Report what the radio can do.
 *
 * @param capabilities  Out: RADIANT_WIRE_MESG_CAPABILITIES_SIZE bytes (9), in wire
 *                      order - max channels, max networks, standard options,
 *                      advanced options, advanced options 2, max SensRcore
 *                      channels, advanced options 3, 4 and 5.
 *
 * The bits describe what the radio layer can do, not what the bridge chose to
 * expose. Reporting an ANTUSB-m's capabilities and then declining a message is
 * closer to the device being impersonated than trimming the bits to match; the
 * reasoning is in README.md and must not be quietly reversed by a rebuild.
 *
 * Returns 0.
 */
radiant_ant_err_t radiant_ant_capabilities_get(uint8_t *capabilities);

/**
 * Report the stack version string.
 *
 * @param version  Out: RADIANT_WIRE_MESG_VERSION_SIZE bytes, NUL-padded.
 *
 * A backend should make its string identifiable - the stub reports
 * "STUB0.01B00" precisely so a stub image can be recognised from the host side
 * without a debugger. A clean-room backend should do the same rather than
 * claiming to be an AVN build it is not.
 *
 * Returns 0.
 */
radiant_ant_err_t radiant_ant_version_get(uint8_t *version);

/**
 * Read the device serial number, the value MESG_REQUEST for 0x61 (and 0xC6)
 * reports.
 *
 * @param serial  Out: the serial as a host-order integer. The bridge sends it
 *                little-endian.
 *
 * A backend that reports one must report the same value every time, and
 * should derive it from something the host can cross-check. The radiant
 * backend uses the last four bytes of the hwinfo device ID, which on nRF are
 * the last eight hex digits of the USB iSerial string. A backend with no
 * serial returns RADIANT_WIRE_INVALID_MESSAGE. The bridge then refuses the request in
 * the same way, and radiant_ant_capabilities_get() must not set
 * RADIANT_WIRE_CAPABILITIES_SERIAL_NUMBER_ENABLED.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE.
 */
radiant_ant_err_t radiant_ant_serial_number_get(uint32_t *serial);

/**
 * Read a channel's state.
 *
 * @param channel  Any channel number.
 * @param status   Out: RADIANT_WIRE_STATUS_UNASSIGNED_CHANNEL, _ASSIGNED_CHANNEL,
 *                 _SEARCHING_CHANNEL or _TRACKING_CHANNEL in the low two bits,
 *                 with the channel type in the upper bits.
 *
 * Legal on an unassigned channel - that is the answer, not an error.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_channel_status_get(uint8_t channel, uint8_t *status);

/**
 * Read a channel's ID.
 *
 * On a tracking slave this returns the ID of the device actually acquired,
 * with the wildcards resolved - which is how a host learns which sensor it
 * found. On a master it returns what was configured.
 *
 * @param device_number  Out.
 * @param device_type    Out.
 * @param trans_type     Out.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_channel_id_get(uint8_t channel, uint16_t *device_number,
			       uint8_t *device_type, uint8_t *trans_type);

/**
 * Read a channel's period in 32768 Hz counts.
 *
 * @param period  Out.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_channel_period_get(uint8_t channel, uint16_t *period);

/**
 * Read a channel's RF frequency offset from 2400 MHz.
 *
 * @param freq  Out: 0 .. 124.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_channel_radio_freq_get(uint8_t channel, uint8_t *freq);

/**
 * Read a channel's CRC mode.
 *
 * @param mode  Out: the same opaque width byte radiant_ant_channel_radio_crc_mode_set()
 *              takes.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_channel_radio_crc_mode_get(uint8_t channel, uint8_t *mode);

/* ── Encryption (ANT+ AES-CTR) ─────────────────────────────────────────────── */

/*
 * Declared unconditionally, whatever CONFIG_ANT_DONGLE_ENCRYPTION says, since
 * a backend stands in for libant.a which exports them regardless. The bridge
 * compiles the three write paths out by default; the read path is always
 * present, and radiant_ant_capabilities_get() advertises the encrypted-channel bit
 * either way.
 *
 * A clean-room backend need not implement ANT+'s own AES-CTR - no Windows
 * host can reach it, it is malleable and unauthenticated. The honest
 * implementation accepts the reads and refuses radiant_ant_crypto_channel_enable()
 * for any non-zero mode with RADIANT_WIRE_INVALID_PARAMETER_PROVIDED. Its
 * replacement is a separate, optional design (docs/radiant-security.md), not
 * part of this contract.
 */

/**
 * Put a channel into (or out of) encrypted mode.
 *
 * @param channel     An assigned channel.
 * @param enable      0 disables; non-zero selects an encryption mode.
 * @param key_num     Which key installed by radiant_ant_crypto_key_set().
 * @param decimation  Rate at which encryption-info pages are interleaved.
 *
 * Returns 0, RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (channel, key number or mode out
 * of range, or encryption not implemented) or RADIANT_WIRE_CHANNEL_IN_WRONG_STATE.
 */
radiant_ant_err_t radiant_ant_crypto_channel_enable(uint8_t channel, uint8_t enable,
				      uint8_t key_num, uint8_t decimation);

/**
 * Install a 128-bit encryption key.
 *
 * @param key_num  Which key slot.
 * @param key      16 bytes. Copied before this returns. The length is not
 *                 expressed in the signature and is not carried by the serial
 *                 message either - it is fixed at 128 bits by the protocol and
 *                 stated here because there is nowhere else to state it.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (key_num out of range).
 */
radiant_ant_err_t radiant_ant_crypto_key_set(uint8_t key_num, const uint8_t *key);

/**
 * Write one piece of encryption configuration.
 *
 * @param type  RADIANT_WIRE_ENCRYPTION_INFO_SET_CRYPTO_ID (4 bytes of `info`),
 *              RADIANT_WIRE_ENCRYPTION_INFO_SET_CUSTOM_USER_DATA (19 bytes) or
 *              RADIANT_WIRE_ENCRYPTION_INFO_SET_RNG_SEED.
 * @param info  Copied before this returns. There is no length parameter, so
 *              the callee reads a fixed count per type and the *caller* must
 *              bound it. The bridge does exactly that, and refuses the RNG
 *              seed entirely because no size is defined for it anywhere - a
 *              backend must be able to assume the caller checked.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (unknown type).
 */
radiant_ant_err_t radiant_ant_crypto_info_set(uint8_t type, const uint8_t *info);

/**
 * Read one piece of encryption configuration.
 *
 * @param type  RADIANT_WIRE_ENCRYPTION_INFO_GET_SUPPORTED_MODE (writes 1 byte),
 *              RADIANT_WIRE_ENCRYPTION_INFO_GET_CRYPTO_ID (4 bytes) or
 *              RADIANT_WIRE_ENCRYPTION_INFO_GET_CUSTOM_USER_DATA (19 bytes).
 * @param info  Out. Write exactly what the type accounts for and no more:
 *              the caller's buffer is sized for the largest reply *including*
 *              the leading info-type byte that the bridge supplies itself, so
 *              zeroing the whole thing overruns it.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (unknown type).
 */
radiant_ant_err_t radiant_ant_crypto_info_get(uint8_t type, uint8_t *info);

/* ── RadiANT payload security (X_AUTH, X_CONF) ─────────────────────────────── */

#if defined(CONFIG_RADIANT_SEC_HOST_MESSAGES)

/*
 * Messages 0xF1-0xF4. NOT ANT protocol - ours, answered by no ANT device, and
 * described in docs/radiant-security.md.
 *
 * Declared inside the #ifdef (unlike the encryption block above) because
 * these four are implemented by exactly one backend, not every backend
 * standing in for libant.a; the bridge's dispatch is under the same symbol so
 * the two halves appear and disappear together.
 *
 * ORDERING: a channel needs its ID before its key (the device number is
 * bound into the KDF) and its period before its epoch (the period turns a
 * phase into a packet index). Both refused with RADIANT_WIRE_CHANNEL_IN_WRONG_STATE.
 * "Its period" means one the host set with radiant_ant_channel_period_set() on
 * this assignment, not the assign default. What they bound then stays put: a
 * keyed master refuses a new device number, and a channel with an epoch a new
 * period, both CHANNEL_IN_WRONG_STATE until an unassign (or, for the period,
 * a key with a different root, which ends the epoch). Review 2026-11-22.
 */

/**
 * Configure the transforms on one channel. Message 0xF1.
 *
 * @param switches  Bit 0 X_CONF, bit 1 X_AUTH, bit 2 drop an unverified window
 *                  instead of delivering it, bit 3 descriptor confidentiality
 *                  (refused in v1 - the descriptor has no counter and therefore
 *                  no nonce). Bits 7..4 reserved, must be 0. The two transforms
 *                  are independent, not a ladder.
 * @param w         MAC window, the literal 2, 4 or 8.
 * @param page_lo   Secured page range, both bounded to 0x01..0x1F so the
 * @param page_hi   descriptor and the ANT+ common pages stay in the clear
 *                  mechanically rather than by memory.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel out of range),
 * RADIANT_WIRE_INVALID_PARAMETER_PROVIDED or RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (no key yet).
 */
radiant_ant_err_t radiant_ant_sec_config(uint8_t channel, uint8_t switches, uint8_t w,
			   uint8_t page_lo, uint8_t page_hi);

/**
 * Install the one 16-byte root key for a channel. Message 0xF2.
 *
 * @param bits  Key length in bits. 128 and nothing else in v1.
 * @param key   Copied before this returns.
 *
 * WRITE ONLY. There is no read arm anywhere and MESG_REQUEST for 0xF2 answers
 * RADIANT_WIRE_INVALID_MESSAGE rather than a key. The caller should wipe its own copy of
 * the message body afterwards; that is worth doing and is not sufficient, since
 * the bytes also passed through the USB ring and the transport buffer beneath
 * it, neither of which is reachable from here.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE, RADIANT_WIRE_INVALID_PARAMETER_PROVIDED (unsupported
 * key length) or RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (no channel ID, or a wildcard one).
 */
radiant_ant_err_t radiant_ant_sec_key_set(uint8_t channel, uint8_t bits, const uint8_t *key);

/**
 * Set the epoch and its time anchor. Message 0xF3.
 *
 * @param flags          Bit 0: the epoch is coarse real time rather than a bare
 *                       ordinal. Other bits reserved, must be 0.
 * @param epoch          Refused if less than or equal to the current one, and
 *                       refused near 0xFFFFFFFF so a counter wrap has headroom.
 * @param us_into_epoch  The phase a receiver derives the packet counter from,
 *                       rather than from arrival history.
 *
 * No transform enables until this has been called after a reset: a reboot that
 * restarted the counter under an unchanged epoch would be a two-time pad for
 * X_CONF and a full session replay against X_AUTH.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE, RADIANT_WIRE_INVALID_PARAMETER_PROVIDED or
 * RADIANT_WIRE_CHANNEL_IN_WRONG_STATE (no key, or no channel period set by the
 * host on this assignment).
 */
radiant_ant_err_t radiant_ant_sec_epoch_set(uint8_t channel, uint8_t flags, uint32_t epoch,
			      uint64_t us_into_epoch);

/** 0xF4's payload length, in bytes. 31 since the state flags were appended at
 * [30] (bit 0 keyed, bit 1 armed), after verdict_events_dropped at [28..29]
 * and dropped_direction at [26..27]; 26-, 28- and 30-byte replies are the same
 * version without them, and a reader of one cannot tell armed from pending. */
#define RADIANT_ANT_SEC_STATUS_LEN     31u

/** 0xF4 [30] bit 0: a root is installed and X_CONF or X_AUTH is on. */
#define RADIANT_ANT_SEC_STATUS_KEYED   0x01u
/** 0xF4 [30] bit 1: keyed and an epoch is set, so the transforms run. Keyed
 * without it is PENDING: secured-range pages are withheld on TX and dropped
 * on RX until 0xF3. */
#define RADIANT_ANT_SEC_STATUS_ARMED   0x02u

/** 0xF4's structure version, carried at [1]. Fields are only ever appended and
 * an offset is never reused. It stays 1 throughout the beta, whatever is
 * appended: a reader tells which fields exist from the body length and treats
 * the version as a sanity check. */
#define RADIANT_ANT_SEC_STATUS_VERSION 1u

/**
 * Read a channel's security state. Message 0xF4, via MESG_REQUEST.
 *
 * @param out      RADIANT_ANT_SEC_STATUS_LEN bytes, laid out as
 *                 RADIANT_WIRE_MESG_RADIANT_SEC_STATUS_ID documents, with the structure
 *                 version RADIANT_ANT_SEC_STATUS_VERSION at [1]. Counters are u16 LE
 *                 and saturate rather than wrap.
 * @param out_len  Capacity of `out`; must be at least RADIANT_ANT_SEC_STATUS_LEN.
 *
 * An unkeyed channel answers with zeros and a CLEAR verdict rather than an
 * error: "no security on this channel" is a state a host must be able to read
 * without treating an ordinary channel as a fault.
 *
 * This is what makes deliver-as-unverified auditable. A host that does not
 * take the 0xF8 window-verdict events can still see that unverified windows
 * happened, and
 * "deliver but mark" only means something if unverified cannot be silently
 * treated as verified.
 *
 * Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range, or buffer too small).
 */
radiant_ant_err_t radiant_ant_sec_status_get(uint8_t channel, uint8_t *out, uint8_t out_len);

#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)

/**
 * Drive the pairing exchange. Message 0xF5.
 *
 * @param subcmd     RADIANT_WIRE_RADIANT_PAIR_LEAVE / _ENTER / _SCALAR / _EXCHANGE /
 *                   _NONCE / _PEER_COMMIT / _PEER_NONCE.
 * @param arg        The sub-command's argument: a timeout byte for _ENTER, 32
 *                   bytes for _SCALAR and _EXCHANGE, [role, 16-byte nonce] for
 *                   _NONCE, 16 bytes for _PEER_COMMIT and _PEER_NONCE, nothing
 *                   for _LEAVE.
 * @param reply      Out. Always leads with [channel, subcmd] so a host reading
 *                   a stream can tell which sub-command answered - a public
 *                   key, a commitment and a fingerprint are all "bytes after a
 *                   channel byte" otherwise. _SCALAR appends the 32-byte local
 *                   public key; _NONCE as responder appends the 16-byte
 *                   commitment; _PEER_NONCE appends the six-digit fingerprint
 *                   as a u24 LE.
 * @param reply_cap  Capacity of `reply`, at least 34 (the largest answer);
 *                   less is refused with RADIANT_WIRE_INVALID_MESSAGE.
 * @param reply_len  Out: bytes written.
 *
 * PAIRING HAPPENS IN THE CLEAR. An active attacker present during the exchange
 * can be the man in the middle, and the exchange succeeds anyway - that is what
 * an anonymous key agreement is, not a defect. The fingerprint is the whole
 * mitigation and it only works if a human compares it against the other end's.
 * The nonce commit/reveal (radiant_sec.h, pairing block) is what stops a MITM
 * grinding key pairs until the two fingerprints agree; the host sequence is in
 * docs/ant-serial-protocol.md under the pairing sub-commands. Out-of-band
 * pairing (a QR code, a typed key) is the recommended path for anything that
 * matters.
 *
 * Returns 0, RADIANT_WIRE_INVALID_MESSAGE (channel or lengths), RADIANT_WIRE_INVALID_PARAMETER_
 * PROVIDED (unknown or out-of-order sub-command, a small-order peer key, or a
 * nonce that does not open the commitment) or RADIANT_WIRE_CHANNEL_IN_WRONG_STATE.
 */
radiant_ant_err_t radiant_ant_sec_pair(uint8_t channel, uint8_t subcmd, const uint8_t *arg,
			 uint8_t arg_len, uint8_t *reply, uint8_t reply_cap,
			 uint8_t *reply_len);

#endif /* CONFIG_RADIANT_SEC_PAIRING_X25519 */

#endif /* CONFIG_RADIANT_SEC_HOST_MESSAGES */

/* ── Which acknowledged messages a slave answers ───────────────────────────── */

#if defined(CONFIG_RADIANT_ANT_ANSWER_FILTER)

/*
 * Is this acknowledged message, or burst, for this device? `payload` is the
 * eight bytes of its first packet. RADIO INTERRUPT CONTEXT (on MPSL, above the
 * kernel): O(1), plain reads only, no kernel call and no radiant_ant_* call.
 */
typedef bool (*radiant_ant_answer_filter_fn)(void *ctx, uint8_t channel,
					     const uint8_t payload[8]);

/*
 * The filter of one SLAVE channel (fn NULL: none, which answers everything; a
 * master channel ignores it). A message it returns false for is neither
 * acknowledged nor delivered, no packet of its burst is, and the channel stays
 * in step with the master by it. With a filter set, a packet from the middle of
 * a burst that this device did not accept is dropped too. Broadcasts are not
 * asked about. Set it while the channel is closed; it survives close, unassign
 * and open. Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_answer_filter_set(uint8_t channel,
						radiant_ant_answer_filter_fn fn,
						void *ctx);

#endif /* CONFIG_RADIANT_ANT_ANSWER_FILTER */

/* ── ACK fault injection (test instrument only) ────────────────────────────── */

#if defined(CONFIG_RADIANT_ACK_FAULTS)

/*
 * TEST INSTRUMENT ONLY; NEVER IN A DONGLE IMAGE. See radiant/Kconfig's
 * CONFIG_RADIANT_ACK_FAULTS. Not ANT protocol, not reachable from a host, and
 * implemented by the radiant backend alone - apps/trainer is the only caller.
 *
 * The values mirror radiant's enum radiant_reply_action one for one, and
 * radiant_ant.c asserts that at compile time.
 */
enum radiant_ant_reply_action {
	RADIANT_ANT_REPLY_ACK = 0, /* acknowledge, moved by offset_us */
	RADIANT_ANT_REPLY_MUTE,    /* deliver the command, send no ACK */
	RADIANT_ANT_REPLY_DEAF     /* deliver nothing, send nothing */
};

struct radiant_ant_reply_plan {
	enum radiant_ant_reply_action action;
	int32_t                offset_us; /* signed, from the normal 1560 us */
};

/*
 * Asked once per received acknowledged-data packet on the channel it was
 * registered for. RADIO INTERRUPT CONTEXT: O(1), no blocking, no radiant_ant_* call
 * other than radiant_ant_reply_stats_get(). `payload` is the eight data bytes and
 * `t_sync_us` the packet's radio-clock sync instant. `*out` arrives as
 * {RADIANT_ANT_REPLY_ACK, 0}, which is the unhooked behaviour.
 */
typedef void (*radiant_ant_reply_plan_fn)(void *ctx, uint8_t channel,
				   const uint8_t *payload, uint64_t t_sync_us,
				   struct radiant_ant_reply_plan *out);

/*
 * Register (or, with fn NULL, remove) the hook for one channel. Survives
 * open/close; call it before radiant_ant_channel_open() so no packet is answered
 * half-registered. Returns 0 or RADIANT_WIRE_INVALID_MESSAGE (channel out of range).
 */
radiant_ant_err_t radiant_ant_reply_plan_hook_set(uint8_t channel, radiant_ant_reply_plan_fn fn,
				    void *ctx);

/* The acknowledger's own record: acknowledgements that completed on the air,
 * and planned instants the radio could not reach. Plain reads; safe from the
 * hook. */
struct radiant_ant_reply_stats {
	uint32_t acks_sent;
	uint32_t too_early;
};

radiant_ant_err_t radiant_ant_reply_stats_get(uint8_t channel, struct radiant_ant_reply_stats *out);

#endif /* CONFIG_RADIANT_ACK_FAULTS */

/*
 * Loss and refusal events the runtime can report to the application.
 *
 * Each is a silent, device-side event with no RX_FAIL or reply beside it: a
 * sweep window that could not get on the air while a channel was still
 * searching, a received frame whose channel op had already moved on, a
 * scheduler window that never opened (MISSED, FAILED, or DENIED by the
 * arbiter), a malformed network-key request, or a key given a RadiANT-native
 * address. The dongle
 * application counts them for its 0xF6 health reply.
 *
 * OFF BY DEFAULT. Without CONFIG_RADIANT_ANT_HEALTH_HOOK every call compiles
 * to nothing - a macro, not an empty function, so an image that does not want
 * the hook is byte-identical to one built before the hook existed. With it,
 * the application defines radiant_ant_health_note().
 *
 * RADIO INTERRUPT CONTEXT for the SCHED_* and RX_NOT_OWNER events: the
 * implementation must be ISR-safe and must not block.
 */
enum radiant_ant_health_event {
	RADIANT_ANT_HEALTH_SWEEP_BUSY,
	RADIANT_ANT_HEALTH_RX_NOT_OWNER,
	RADIANT_ANT_HEALTH_SCHED_MISSED,
	RADIANT_ANT_HEALTH_SCHED_FAILED,
	RADIANT_ANT_HEALTH_SCHED_DENIED,
	RADIANT_ANT_HEALTH_KEY_REJECT,
	/* A key accepted with a RadiANT-native address (ADR 0029). */
	RADIANT_ANT_HEALTH_NATIVE_KEY,
};

#if defined(CONFIG_RADIANT_ANT_HEALTH_HOOK)
void radiant_ant_health_note(enum radiant_ant_health_event e);
#else
#define radiant_ant_health_note(e) ((void)0)
#endif

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/*
 * Device provenance's locked port wrapper (docs/radiant-provenance-spec.md 12;
 * radiant/src/node/radiant_node_provenance.c is its caller). Runs fn(arg) on
 * the calling thread with api_lock held, so the provenance core - which calls
 * radiant_sec_cmac() and radiant_sec_key_import(), whose shared AES key
 * schedule is not re-entrant - is serialised with every other radiant_sec
 * caller. api_lock itself stays private to this adapter.
 *
 * THREAD CONTEXT ONLY: RADIANT_WIRE_INVALID_MESSAGE from an ISR or with a
 * NULL fn. api_lock is a k_mutex, re-entrant for its owner, so fn may call
 * radiant_ant_* entry points. Compiled only with provenance, so every other
 * image is unchanged.
 */
radiant_ant_err_t radiant_ant_provenance_locked(void (*fn)(void *arg), void *arg);

/* True when no channel is open (searching or tracking): the one condition
 * under which provenance writes its certificate record (12.1.8: no flash
 * write under an open channel). Takes api_lock; thread context. */
bool radiant_ant_provenance_radio_quiet(void);
#endif

#endif /* RADIANT_RADIANT_ANT_H_ */
