#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Probe an ANT+ USB dongle over its raw bulk endpoints.

Speaks the ANT serial protocol directly with pyusb, so it works identically on
Windows (libusb-win32, the driver the README tells you to install), Linux
(libusb + the shipped udev rule) and macOS. It is the primary bring-up tool for
this firmware: there is no J-Link on the development machine, so RTT logs are
unreadable and this is how the board reports for duty.

    pip install pyusb
    python tools/ant_probe.py

Sequence: reset -> expect startup (0x6F) -> request capabilities (0x54) ->
request version (0x3E). Exit status is 0 only if every step succeeded.
"""

from __future__ import annotations

import argparse
import getpass
import sys
import time

try:
    import usb.core
    import usb.util
except ImportError:  # pragma: no cover - user-facing guidance
    sys.exit("pyusb is not installed. Run: pip install pyusb")

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

# Every protocol constant, and the framing rule itself, comes from the
# generated module. It is produced from protocol/ant_wire.yaml alongside
# radiant/include/radiant/radiant_wire.h, so the firmware and the tools cannot disagree about a value
# without the generator's --check failing first.
#
# The framing rule matters more than the constants. This file used to carry its
# own frame(), and the firmware carried a second one, and both left the SYNC
# byte out of the checksum - so they agreed with each other, disagreed with
# every real ANT host, and cost a week. There is now exactly one implementation
# of that rule in Python and one in C, generated from the same description.
#
# The names are the bare sdk-ant spellings. The RADIANT_WIRE_ prefix in the C header
# exists only to dodge a preprocessor collision with sdk-ant's own macros;
# Python has module namespaces and needs no such thing.
from ant_wire import (  # noqa: E402
    CAPABILITIES_OFFSET_ADVANCED_OPTIONS,
    CAPABILITIES_SERIAL_NUMBER_ENABLED,
    MESG_CAPABILITIES_ID,
    MESG_GET_SERIAL_NUM_ID,
    MESG_SERIAL_NUM_EXT_ID,
    MESG_REQUEST_ID,
    MESG_RESPONSE_EVENT_ID,
    MESG_STARTUP_MESG_ID,
    MESG_SYSTEM_RESET_ID,
    MESG_VERSION_ID,
    MAX_SIZE_VALUE,
    MSG_OVERHEAD,
    STARTUP_REASONS_BY_VALUE,
    SYNC_TX,
    frame,
    unframe,
)

VID = 0x0FCF
# Every ANT stick Dynastream shipped, newest first. This firmware presents as
# an ANT USB-m; the others are here so the tools keep working against a real
# stick, and across a rebuild that changes which one is impersonated.
PIDS = (0x1009, 0x1008, 0x1004)
PID = PIDS[0]
EP_OUT = 0x01
EP_IN = 0x81

# Not 250 ms: libusb-win32 cancels the pending transfer on timeout, and a
# cancel landing as the dongle answers loses that frame silently. 250 ms
# against a 249.7 ms ANT+ channel period meant nearly every read raced its own
# packet, costing ~0.4 points of fake packet loss (indistinguishable from real
# loss except that the radio logs RX_FAIL for on-air losses and nothing for
# this). Nothing wants this value short, so it just needs to clear the
# slowest period a tool waits on.
READ_TIMEOUT_MS = 1000


class FrameReader:
    """Reassembles ANT frames from bulk-IN packets."""

    def __init__(self, dev, timeout_ms: int = READ_TIMEOUT_MS):
        self.dev = dev
        self.timeout_ms = timeout_ms
        self.buf = bytearray()
        self.checksum_errors = 0
        self.discarded_bytes = 0

    def _fill(self) -> bool:
        try:
            data = self.dev.read(EP_IN, 64, timeout=self.timeout_ms)
        except usb.core.USBTimeoutError:
            # Expected whenever the dongle has nothing to say. Matching on the
            # message text instead would work on Linux and not on Windows,
            # where it reads "Operation timed out".
            return False
        except usb.core.USBError as exc:
            if getattr(exc, "errno", None) == 110:
                return False
            # libusb0 (libusb-win32) does not raise USBTimeoutError and leaves
            # errno as None, so a plain idle read looks like a hard failure and
            # takes the tool down mid-listen. Its message is the only thing
            # left to go on: "[_usb_reap_async] timeout error".
            if "timeout" in str(exc).lower():
                return False
            raise
        self.buf.extend(bytes(data))
        return True

    def next_frame(self, deadline: float):
        """Return (msg_id, payload) or None once `deadline` passes."""
        while True:
            # Resynchronise on SYNC. unframe() validates the byte again rather
            # than trusting it, but it does not resynchronise - finding the
            # start of a frame in a stream is this buffer's job and not its.
            while self.buf and self.buf[0] != SYNC_TX:
                del self.buf[0]
                self.discarded_bytes += 1

            if len(self.buf) >= 2:
                length = self.buf[1]
                # No ANT message is longer than MAX_SIZE_VALUE. A larger LEN
                # is a false SYNC or a corrupted header: waiting for that many
                # bytes would stall every real reply queued behind it.
                if length > MAX_SIZE_VALUE:
                    del self.buf[0]
                    self.discarded_bytes += 1
                    continue
                total = length + MSG_OVERHEAD
                if len(self.buf) >= total:
                    candidate = bytes(self.buf[:total])

                    # The checksum rule - SYNC included in the XOR - lives in
                    # ant_wire.unframe() and nowhere else here.
                    parsed = unframe(candidate)
                    if parsed is None:
                        # Drop only the SYNC byte, not the claimed span: a
                        # corrupted LEN can cover the next real frame, which
                        # the SYNC hunt then finds.
                        self.checksum_errors += 1
                        print(f"  ! checksum mismatch on {candidate.hex()}, resyncing")
                        del self.buf[0]
                        continue
                    del self.buf[:total]
                    return parsed

            if time.monotonic() > deadline:
                return None
            if not self._fill():
                self._skip_to_buffered_frame()

    def _skip_to_buffered_frame(self) -> None:
        """After an idle read, drop a head whose claimed span is incomplete
        when a complete, valid frame is already buffered behind it.

        A false SYNC with an in-range LEN claims bytes that may never come; on
        an idle stream the real reply behind it would otherwise be lost at the
        deadline. Only done once the dongle has gone quiet, so a genuine frame
        still arriving is never cut.
        """
        for i in range(1, len(self.buf) - 1):
            if self.buf[i] != SYNC_TX or self.buf[i + 1] > MAX_SIZE_VALUE:
                continue
            total = self.buf[i + 1] + MSG_OVERHEAD
            if i + total > len(self.buf):
                continue
            if unframe(bytes(self.buf[i:i + total])) is not None:
                del self.buf[:i]
                self.discarded_bytes += i
                return


def expect(reader: FrameReader, msg_id: int, timeout_s: float):
    """Read frames until one with `msg_id` arrives, or time out."""
    deadline = time.monotonic() + timeout_s
    while True:
        result = reader.next_frame(deadline)
        if result is None:
            return None
        got_id, payload = result
        if got_id == msg_id:
            return payload
        if got_id == MESG_RESPONSE_EVENT_ID and len(payload) >= 3:
            print(
                f"  . response ch={payload[0]} to 0x{payload[1]:02X} "
                f"code={payload[2]}"
            )
        else:
            print(f"  . unsolicited 0x{got_id:02X} {payload.hex()}")


def reset_stack(dev, reader: FrameReader, timeout_s: float = 3.0) -> bool:
    """Reset the ANT stack and wait for the startup message.

    Every host application opens a session with this, and channels left behind
    by the previous one are why: assigning a channel that is still assigned is
    refused with CHANNEL_IN_WRONG_STATE, so a tool that skips the reset
    inherits whatever the last tool forgot to clean up.
    """
    dev.write(EP_OUT, frame(MESG_SYSTEM_RESET_ID, b"\x00"))
    return expect(reader, MESG_STARTUP_MESG_ID, timeout_s) is not None


class SerialDevice:
    """A serial port wearing just enough of the pyusb device API.

    Builds for parts with no USB peripheral put the ANT serial protocol on a
    UART instead (CONFIG_ANT_DONGLE_TRANSPORT_UART) - the nRF54L15 has no USB
    device controller in silicon, so that is the only way to talk to one. The
    bytes are identical either way, which is the whole point: a USB ANT stick
    is a UART bridge with the UART hidden inside.

    Rather than fork every tool, this presents the four calls they make of a
    pyusb device - read, write, set_configuration, and the string lookups - so
    `--port COM8` works everywhere `--serial` does.
    """

    def __init__(self, port: str, baud: int):
        try:
            import serial
        except ImportError:  # pragma: no cover - user-facing guidance
            sys.exit("pyserial is not installed. Run: pip install pyserial")

        self._port = serial.Serial(port, baud, timeout=0)
        # Whatever the board said while nobody was listening is not an answer
        # to anything this session will ask. UART builds announce every boot
        # with an unsolicited STARTUP (0x6F + the hardware reset cause), and
        # a bridge chip such as the CP2102N buffers it until the port opens -
        # left there, it would satisfy reset_stack()'s wait before the reset
        # just sent had been processed.
        self._port.reset_input_buffer()
        self.name = port
        # The tools print these; a UART carries no descriptors, so report the
        # identity the firmware would have presented over USB.
        self.idVendor = VID
        self.idProduct = PID
        self.bcdDevice = 0
        self.iManufacturer = 0
        self.iProduct = 0
        self.iSerialNumber = 0

    def write(self, endpoint, data, timeout=None):
        return self._port.write(bytes(data))

    def read(self, endpoint, size, timeout=None):
        """Return as soon as ANY bytes have arrived, never after `size` of them.

        A bulk-IN read hands back one packet the moment the endpoint has one;
        `size` is a buffer bound, not an amount to wait for.
        `serial.Serial.read(size)` is the opposite and blocks for exactly
        `size` bytes or the timeout - which previously starved `ant_sim.py`'s
        EVENT_TX pacing (7-byte frames every 249.7 ms could never fill a
        64-byte read) and was misread as a dongle event-filter bug. So: block
        for the first byte, then take whatever else has already arrived.
        """
        # Only when it changes. In pyserial 3.5 every assignment is
        # SetCommTimeouts + GetCommState + SetCommState, which on a USB CDC
        # port means control requests to the device - ~20/s from ant_verify,
        # thousands per window. The 54L15 DK's J-Link OB VCOM is the port that
        # keeps dying with PermissionError 13/31, raised from SetCommState
        # ("Cannot configure port"). A bare reconfigure flood did NOT reliably
        # reproduce that death (1 in ~17 min, about the soak's own background
        # rate; 2026-11-07, TODO.md item 3), so this is not a fix - it is
        # hygiene: reconfiguring on every read buys nothing.
        wanted = (timeout or 0) / 1000.0
        if self._port.timeout != wanted:
            self._port.timeout = wanted
        data = self._port.read(1)
        if not data:
            # FrameReader treats this as "nothing to say yet", the same as an
            # idle bulk-IN endpoint. Returning empty would spin instead.
            raise usb.core.USBTimeoutError("timeout", None, None)
        pending = min(size - 1, self._port.in_waiting)
        if pending > 0:
            data += self._port.read(pending)
        return data

    def set_configuration(self):
        pass

    def close(self):
        self._port.close()


def read_root_key(arg: str) -> bytes:
    """The 16-byte root key a tool's --compat-key names: hex, or "-" to keep
    it out of the shell history and the process list. "-" asks at the terminal
    without echo, or takes a line from standard input when that is redirected.
    Git Bash's own window looks redirected too, and shows what is typed.
    """
    if arg == "-":
        if sys.stdin.isatty():
            arg = getpass.getpass("root key (32 hex digits, not shown): ")
        else:
            print("reading the root key from standard input (typed here, it "
                  "will be visible)", file=sys.stderr)
            arg = sys.stdin.readline()
    try:
        root = bytes.fromhex(arg)
    except ValueError:
        root = b""
    if len(root) != 16:
        # The text itself is not repeated: it may be most of a real key.
        sys.exit("the root key must be 32 hex digits")
    return root


def close_device(dev) -> None:
    """Release whichever kind of device open_device() handed back."""
    if isinstance(dev, SerialDevice):
        dev.close()
    else:
        usb.util.dispose_resources(dev)


def _serial_of(dev):
    try:
        text = usb.util.get_string(dev, dev.iSerialNumber)
    except (usb.core.USBError, ValueError):
        return None
    return _clean_serial(text)


def _clean_serial(text):
    """The serial as the device means it: up to the first NUL.

    The Garmin ANT USB-m's string descriptor is '006' followed by a NUL and
    ~25 bytes of firmware garbage ('006\\x00\\x06\\x9fR...GRMN...'). Windows
    shows it as '006'; pyusb returns all of it, so `--serial 006` (an
    endswith() match) could never select the reference stick. Measured
    2026-11-07.
    """
    if text is None:
        return None
    return text.split("\x00", 1)[0]


def _pip_libusb1():
    """The libusb-1.0 DLL from `pip install libusb`, if that package is here.

    Linux and macOS ship libusb where pyusb already looks. Windows does not, so
    `pip install libusb` is the least painful way to get one - but that package
    only unpacks the DLL, it does not put it anywhere pyusb searches. Handing
    the path over explicitly is what makes `pip install pyusb libusb` enough to
    run this on Windows.
    """
    import os

    import usb.backend.libusb1

    try:
        import libusb
    except ImportError:
        return None

    root = os.path.join(os.path.dirname(libusb.__file__), "_platform", "_windows")
    arch = "x64" if sys.maxsize > 2**32 else "x86"
    dll = os.path.join(root, arch, "libusb-1.0.dll")
    if not os.path.exists(dll):
        return None

    return usb.backend.libusb1.get_backend(find_library=lambda _: dll)


def _backends():
    """Every libusb backend that loads here, best first.

    libusb0 matters as much as libusb1 on Windows: the driver this project
    tells you to install is libusb-win32, because that is the one Zwift's
    ANT_DLL can talk to (see the README). A device bound to it is invisible to
    the libusb-1.0 backend, so trying only libusb1 makes the tools report "no
    libusb backend" on precisely the setup they are meant to test. Both are
    tried, and open_device() searches all of them before giving up.
    """
    import usb.backend.libusb0
    import usb.backend.libusb1

    candidates = [usb.backend.libusb1.get_backend(),
                  usb.backend.libusb0.get_backend(),
                  _pip_libusb1()]
    return [b for b in candidates if b is not None]


def ensure_configured(dev) -> None:
    """Select the device's configuration, unless it is already the active one.

    Linux turns a SET_CONFIGURATION for the current value into
    usb_reset_configuration(), which resets the host's data toggles. A dongle
    on Zephyr's new USB stack ignores the repeat and keeps its own, so it drops
    the first request after the open as a duplicate (9 of 10 opens on the
    bench, 0 of 10 without the call; TODO.md, USB_NEXT).

    Unchanged on Windows: libusb-win32 needs a known configuration before it
    lets a claim through, and itself sends nothing when the value is already
    set. Also set when the active one cannot be read.
    """
    if not sys.platform.startswith("win"):
        try:
            active = dev.get_active_configuration()
            if active.bConfigurationValue == dev[0].bConfigurationValue:
                return
        except (usb.core.USBError, NotImplementedError):
            pass  # not configured, or this backend cannot say
    dev.set_configuration()


def open_device(verbose: bool, wait_s: float = 0.0, serial: str | None = None,
                port: str | None = None, baud: int = 115200):
    if port is not None:
        dev = SerialDevice(port, baud)
        if verbose:
            print(f"Using {port} at {baud} baud (UART transport)")
        return dev

    backends = _backends()
    if not backends:
        sys.exit(
            "No libusb backend available.\n"
            "  Windows: install libusb-win32 (see the README), or pip install libusb\n"
            "  Linux:   apt install libusb-1.0-0 (or your distro's equivalent)\n"
            "  macOS:   brew install libusb"
        )

    # Poll rather than sleep-then-look. How long a re-enumeration takes is the
    # host's business, not ours: Windows has to rediscover the device and rebind
    # its driver, which is comfortably slower than the device itself reboots.
    deadline = time.monotonic() + wait_s
    while True:
        # First backend that sees anything wins. Concatenating them instead
        # would list one dongle twice if two backends can both reach it, which
        # reads as "two dongles attached" and stops the tool.
        found = []
        for backend in backends:
            found = [d for pid in PIDS
                     for d in usb.core.find(idVendor=VID, idProduct=pid,
                                            find_all=True, backend=backend)]
            if found:
                break
        if serial is not None:
            found = [d for d in found
                     if _serial_of(d) and _serial_of(d).endswith(serial)]
        dev = found[0] if found else None

        if len(found) > 1:
            sys.exit(
                f"{len(found)} ANT devices are attached. Pick one with "
                "--serial:\n  " +
                "\n  ".join(str(_serial_of(d)) for d in found)
            )
        if dev is not None or time.monotonic() >= deadline:
            break
        time.sleep(0.25)

    if dev is None:
        sys.exit(
            f"No ANT device found ({VID:04X}:"
            + "/".join(f"{p:04X}" for p in PIDS) + ").\n"
            "  Windows: check Device Manager shows it under 'libusb-win32 "
            "devices' bound to libusb0 (see the README).\n"
            "  Linux:   install 70-radiant-ant.rules (see host/linux/) and replug.\n"
            "  macOS:   nothing extra needed; try a different cable."
        )

    if verbose:
        print(f"Found {dev.idVendor:04X}:{dev.idProduct:04X}  "
              f"bcdDevice=0x{dev.bcdDevice:04X}")
        try:
            print(f"  manufacturer: {usb.util.get_string(dev, dev.iManufacturer)}")
            print(f"  product:      {usb.util.get_string(dev, dev.iProduct)}")
            print(f"  serial:       {usb.util.get_string(dev, dev.iSerialNumber)}")
        except (usb.core.USBError, ValueError) as exc:
            print(f"  (string descriptors unavailable: {exc})")

    # Linux only: usb_serial_simple binds these IDs as /dev/ttyUSBn even though
    # the interface is vendor-class, unless 70-radiant-ant.rules has released it.
    if hasattr(dev, "is_kernel_driver_active"):
        try:
            if dev.is_kernel_driver_active(0):
                dev.detach_kernel_driver(0)
        except (NotImplementedError, usb.core.USBError):
            pass

    try:
        ensure_configured(dev)
    except usb.core.USBError as exc:
        # WinUSB has already configured the device and refuses a redundant
        # SET_CONFIGURATION; the handle is still usable, so carry on.
        if verbose:
            print(f"  (set_configuration skipped: {exc})")

    return dev


# CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST in apps/dongle/Kconfig: a vendor,
# host-to-device, device-recipient request with wLength 0. Every field is
# matched by the firmware, so a build without the option simply STALLs it.
UF2_REBOOT_BMREQUESTTYPE = 0x40
UF2_REBOOT_BREQUEST = 0x57
UF2_REBOOT_WVALUE = 0x5546  # "UF"


def check_serial_number(dev, reader: FrameReader, timeout_s: float,
                        advertised: bool) -> list[str]:
    """Ask for 0x61 and 0xC6 and check them against each other.

    A device that does not advertise CAPABILITIES_SERIAL_NUMBER_ENABLED may
    refuse both, and that is not a failure (sdk-ant does). A device that
    advertises the bit must answer both with one serial, and 0xC6's trailing
    byte must be zero. On a USB device the serial is also compared with the
    tail of the iSerial string, where the radiant backend derives it from.
    That comparison is only reported, never failed, because another stack
    may use a different source.
    """
    replies = {}
    wait = timeout_s if advertised else min(timeout_s, 1.0)
    for msg_id in (MESG_GET_SERIAL_NUM_ID, MESG_SERIAL_NUM_EXT_ID):
        dev.write(EP_OUT, frame(MESG_REQUEST_ID, bytes([0x00, msg_id])))
        replies[msg_id] = expect(reader, msg_id, wait)

    sn = replies[MESG_GET_SERIAL_NUM_ID]
    ext = replies[MESG_SERIAL_NUM_EXT_ID]
    if sn is None and ext is None:
        if advertised:
            print("  FAIL: capability bit set but neither request answered")
            return ["serial"]
        print("  OK: not advertised and not answered")
        return []

    problems = []
    if sn is None or len(sn) != 4:
        problems.append(f"0x61 reply {sn.hex() if sn else None}")
    if ext is None or len(ext) != 5:
        problems.append(f"0xC6 reply {ext.hex() if ext else None}")
    elif sn is not None and (ext[:4] != sn or ext[4] != 0):
        problems.append(f"0xC6 {ext.hex()} does not match 0x61 {sn.hex()}")
    if not advertised:
        problems.append("answered, but the capability bit is not set")
    if problems:
        for problem in problems:
            print(f"  FAIL: {problem}")
        return ["serial"]

    value = int.from_bytes(sn, "little")
    print(f"  OK: serial 0x{value:08X} ({value}), 0xC6 agrees")
    usb_serial = _serial_of(dev) if hasattr(dev, "iSerialNumber") else None
    if usb_serial:
        tail = usb_serial[-8:].upper()
        verdict = "matches" if tail == f"{value:08X}" else "differs from"
        print(f"      {verdict} the USB iSerial tail {tail}")
    return []


def reboot_to_bootloader(dev) -> int:
    """Ask the dongle to reboot into its UF2 bootloader. 0 if it accepted."""
    if isinstance(dev, SerialDevice):
        print("--reboot-to-bootloader needs the USB transport, not --port")
        return 2
    try:
        dev.ctrl_transfer(UF2_REBOOT_BMREQUESTTYPE, UF2_REBOOT_BREQUEST,
                          UF2_REBOOT_WVALUE, 0, None, timeout=1000)
    except usb.core.USBError as exc:
        print(f"FAIL: the dongle refused the request ({exc}).\n"
              "  The image was built without "
              "CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST (uf2_reboot.conf).")
        return 1
    close_device(dev)
    print("OK: rebooting into the UF2 bootloader. The drive (FTHR840BOOT, "
          "NICENANO, ...) should mount in a few seconds;\n"
          "  then: scripts/flash_uf2.sh path/to/zephyr.uf2\n"
          "  or on Windows: scripts\\flash_uf2.ps1 -Uf2Path path\\to\\zephyr.uf2 -VolumeLabel NICENANO")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--timeout", type=float, default=3.0,
        help="seconds to wait for each reply (default: 3)",
    )
    parser.add_argument(
        "--serial",
        help="match a device whose serial ends with this, for when more "
             "than one dongle is attached",
    )
    parser.add_argument(
        "--port",
        help="talk to a UART build over this serial port (e.g. COM8, "
             "/dev/ttyACM1) instead of over USB",
    )
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("-q", "--quiet", action="store_true")
    parser.add_argument(
        "--reboot-to-bootloader", action="store_true",
        help="reboot the dongle into its UF2 bootloader instead of probing it "
             "(Pro Micro release images, or a build with uf2_reboot.conf)",
    )
    args = parser.parse_args()
    verbose = not args.quiet

    dev = open_device(verbose, serial=args.serial, port=args.port,
                      baud=args.baud)
    if args.reboot_to_bootloader:
        return reboot_to_bootloader(dev)
    reader = FrameReader(dev)

    failures = []
    serial_advertised = False

    print("\n[1/4] reset")
    dev.write(EP_OUT, frame(MESG_SYSTEM_RESET_ID, b"\x00"))
    payload = expect(reader, MESG_STARTUP_MESG_ID, args.timeout)
    if payload is None:
        print("  FAIL: no startup message (0x6F)")
        failures.append("startup")
    else:
        reason = payload[0] if payload else 0
        # The generated name rather than a prose gloss. The table this used to
        # carry described 0x00 as "power-on / command reset" and 0x20 as
        # "command reset", which is two names for one thing and one name for
        # two; STARTUP_POWER_ON_RESET and STARTUP_COMMAND_RESET are what the
        # protocol calls them and what radiant/include/radiant/radiant_wire.h says as well.
        print(f"  OK: startup, reason 0x{reason:02X} "
              f"({STARTUP_REASONS_BY_VALUE.get(reason, 'unknown')})")

    # A reset resets the ANT stack, not the device: the handle stays valid, the
    # same way it does for a real stick. If this ever needs a re-open, the
    # firmware is rebooting when it should not be.

    print("\n[2/4] request capabilities")
    dev.write(EP_OUT, frame(MESG_REQUEST_ID, bytes([0x00, MESG_CAPABILITIES_ID])))
    payload = expect(reader, MESG_CAPABILITIES_ID, args.timeout)
    if payload is None or len(payload) < 2:
        print("  FAIL: no capabilities message (0x54)")
        failures.append("capabilities")
    else:
        print(f"  OK: {payload.hex()}")
        print(f"      max channels: {payload[0]}, max networks: {payload[1]}")
        if len(payload) > CAPABILITIES_OFFSET_ADVANCED_OPTIONS:
            serial_advertised = bool(
                payload[CAPABILITIES_OFFSET_ADVANCED_OPTIONS]
                & CAPABILITIES_SERIAL_NUMBER_ENABLED)

    print("\n[3/4] request version")
    dev.write(EP_OUT, frame(MESG_REQUEST_ID, bytes([0x00, MESG_VERSION_ID])))
    payload = expect(reader, MESG_VERSION_ID, args.timeout)
    if payload is None:
        print("  FAIL: no version message (0x3E)")
        failures.append("version")
    else:
        text = payload.split(b"\x00")[0].decode("ascii", errors="replace")
        print(f"  OK: {text!r}")
        if text.startswith("STUB"):
            print("      (this is a stub build — the ANT radio is not present)")

    print("\n[4/4] request serial number (0x61, 0xC6)")
    failures.extend(check_serial_number(dev, reader, args.timeout,
                                        serial_advertised))

    close_device(dev)

    print()
    if failures:
        print(f"FAILED: {', '.join(failures)}")
        return 1
    print("PASS: reset -> startup -> capabilities -> version -> serial")
    return 0


if __name__ == "__main__":
    sys.exit(main())
