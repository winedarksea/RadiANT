# Bluetooth LE provenance carriage

The smart trainer carries the signed device certificate, nonce-bound
statement, session opening statement and signed close over GATT as byte
strings. Their layouts and signature domains are defined in the device
provenance specification. BLE checkpoints carry the full semantic fields
and the leftmost 64 bits of the existing 128-bit AES-CMAC. There is one
candidate for the verifier to authenticate. [Provenance specification, §12.7](radiant-provenance-spec.md#127-bluetooth-le-carriage)

## GATT service and framing

| Attribute | UUID | Operation |
| --- | --- | --- |
| Provenance service | `8f3c2e10-6b5a-4d8f-9c72-1e4a6b3d0000` | Primary service |
| Request | `8f3c2e10-6b5a-4d8f-9c72-1e4a6b3d0001` | Write with response |
| Object | `8f3c2e10-6b5a-4d8f-9c72-1e4a6b3d0002` | Notify |

Each characteristic value starts with four bytes. In a write the first byte
is the request opcode. In a notification it is the object kind. The next
three are the transfer ID, zero-based fragment index and fragment count.
The remaining bytes are the object or request fragment in order. A normal
ATT write or notification uses three bytes of the negotiated MTU before
the characteristic value. The resulting fragment budget is `ATT_MTU - 7`
bytes, which is 16 bytes at the default 23-byte ATT MTU. The envelope is
local to BLE and is outside the signed or MACed payload.

| Request opcode | Body |
| --- | --- |
| `1` GET_CERT | Suite selector byte (`0` = the device's own suite), then four zero bytes |
| `2` GET_STATEMENT | Suite selector byte, three zero bytes and a 16-byte verifier nonce |
| `4` OPEN_SESSION | 64-byte verifier public key, T code byte and 15-byte context hash |
| `5` SESSION_CTL | The five-byte session-control encoding from §12.3.3 |
| `6` GET_SEGMENTS | Large-object carriage only: the five-byte payload from §12.3.3 |

| Notification kind | Assembled body |
| --- | --- |
| `0` | 120-byte certificate |
| `1` | 118-byte statement or 152-byte session opening statement |
| `2` | Seven-byte advisory status body from §12.3.5 without the page number |
| `3` | Session checkpoint or compact notice |
| `4` | 127-byte signed close |
| `5` | One large-object segment (§12.3.16): object kind, segment index, `u16` object length, then up to 256 bytes |

The suite selector and kind `5` come from ADR 0030. A suite 1 trainer
serves selectors `0` and `1` and never sends kind `5`; every suite 1 object
fits one transfer of the envelope above. A kind `5` body carries the
segment with no padding, `min(256, L - 256 i)` bytes, so a full segment is
260 bytes: 17 fragments at the default MTU. The fragment count is the
envelope's one byte, and a central must accept any count up to 255. A
GET_SEGMENTS that repeats the last one's transfer ID and payload is an
exact repeat and is ignored; a new transfer ID asks again.

A checkpoint body is 21 bytes. The first three bytes are subtype `1`, slot,
and T code. They are followed by the 32-bit tick, 16-bit epoch, 32-bit
accumulator and 8-byte CMAC prefix. Integers are little-endian. A compact
notice uses eight bytes. Its first byte identifies the notice subtype and
the next seven bytes carry the compact authenticated notice fields and tag
from §12.3.7. The different fixed lengths distinguish a T-change notice
from a checkpoint. The compact control and notice layouts keep their
existing four-byte tags. Object transfer IDs identify groups of fragments
and have no authentication role.

A complete request costs the request-frame token bucket once. GET_STATEMENT
and OPEN_SESSION cost four tokens and GET_CERT one. SESSION_CTL costs none,
so a close is never refused. A request the bucket refuses fails its last GATT
write with ATT error `0x0E` and is not processed. The relay may retry it. On
ANT each 8-byte frame costs one token as it arrives. The device sends a
queued session notice once, because the link layer already retransmits;
ANT repeats notices to cover broadcast loss.

The trainer sends up to 16 notifications on each 250 ms node tick and stops
early when the stack has no buffer. An object waits up to one tick before
its first fragment. A full kind-5 segment is 17 fragments at the default
MTU, so it spans two 16-notification ticks.

The proof uses a one-second base tick. T codes 0 to 3 represent 1, 2, 4
and 8 seconds respectively. Device time in echoes and closes still counts
1/64-second steps. The verifier selects the tick duration from the entrant's
configured carriage. Dividing the close's device time by 64 gives the low
26 bits of the signed tick in this carriage.

## Reference firmware

Build the experimental smart trainer image from the Zephyr workspace. Use an
absolute path for `<repo>`.

```text
west build -b nrf54l15dk/nrf54l15/cpuapp -s <repo>/apps/smart_trainer --no-sysbuild -- "-DEXTRA_CONF_FILE=ble.conf;provenance_ble.conf"
```

Follow the development certificate provisioning steps for equipment class 1.
This preset serves provenance over BLE alongside the ANT FE-C fitness stream
and BLE FTMS. The regular smart trainer presets continue to serve ANT
provenance. [Factory provisioning steps](provenance-manufacturer-guide.md#3-provisioning-one-step-at-the-factory)

## Host proof

Install the optional `bleak` Python package for the BLE central. The trainer's
simulated rider supplies power during the bench run. With the trainer powered
and provisioned, use its BLE address and FE-C device number.

```text
python tools/ant_provenance_ble_race.py --address <ble-address> --device-number <fec-number> --output ble-race.json
```

The bench fetches a certificate and a fresh nonce-bound statement, verifies
both with the existing trust code, and opens a session through the reference
race server. It waits for one-second checkpoints and an authenticated
keepalive echo before asking the server to close the session. The JSON records
the server's signed close and final checkpoint verdicts, plus elapsed times
from the first request write to the last notification of each measured object.
The simulator's demo trust and source settings limit the result to a
provenance carriage proof.

Two Windows traps cost the first bench sitting its connection:

- **Stale bond.** Windows keeps a bond per address. The scale's WSS bonds,
  and every `-Erase` flash gives the DK new keys at the same factory
  address. Windows then fails the encrypted reconnect, and Bleak reports
  "Could not get GATT services: Unreachable". Remove the device from
  Windows Bluetooth settings before the run and again after a WSS test. The
  provenance service itself needs no pairing.
- **Discovery.** The trainer advertises once a second beside the ANT gate.
  Three of ten 20-second scans missed it while it was advertising. The
  bench now scans for 60 seconds by default (`--scan-timeout`).

## Bench result, 2026-12-01

The device under test was an nRF54L15 DK running the `provenance_ble.conf`
image, with a class 1 demo certificate and the simulated rider at 200 W. The
central was Bleak 3.1.0 on Windows 11 with an RZ616 adapter. The verifier
used demo trust. Windows negotiated a 65-byte ATT MTU, which gives 58-byte
fragments. The trainer's ANT coexistence policy moves the link from 13 to
43 ms intervals during discovery to 1000 ms five seconds after it connects
(`RADIANT_BLE_CONN_MIN_INTERVAL_UNITS`).

Each object's time runs from the first request write to the last
notification of the object.

| Object | Bytes | Notifications | Connection interval | Three runs |
| --- | --- | --- | --- | --- |
| Certificate | 120 | 3 | 13 to 43 ms | 54, 193, 234 ms |
| Nonce-bound statement | 118 | 3 | 13 to 43 ms | 247, 247, 261 ms |
| Session opening statement | 152 | 3 | 1000 ms | 3.33, 3.50, 3.53 s |
| Signed close | 127 | 3 | 1000 ms | 3.00, 4.00, 5.00 s |

At the 1000 ms interval a write with response takes about two connection
events. The 80-byte open needs two writes. The open and close times are
dominated by the coexistence interval and fall near whole seconds. The
earlier ANT sitting on the same trainer held the certificate after 28.5 s,
opened the session 40.0 s after the request, and verified the close 37.2 s
after the finish. [ANT bench results](evidence/provenance-bench-results-20261201.md#appssmart_trainer-serving-fe-c-carriage)

All three runs passed with the same session outcome. The certificate chain
and statement verified, with only the demo chain's development reasons. Each
run's race server accepted five consecutive one-second checkpoints at T code
0, one authenticated keepalive echo and the signed close. The server verified
the final value and released the session without using the failure budget.
Every run's first open came back RATE_LIMITED for 10 s, because the bench
had fetched a nonce-bound statement 0.2 s earlier and the device signs at
most one statement every 10 s. The server opened a second slot when the wait
ended.

Two firmware defects surfaced on the bench and are fixed:

- The adapter fed OPEN_SESSION to the core as 16 ANT frames in one instant.
  Each frame cost a bucket token, so the burst ran out mid-request and the
  core dropped the rest without a status. The session never opened.
  `radiant.unit.provenance_ble` now covers the single charge.
- Every compact notice went out three times, and the node tick sent one
  fragment per 250 ms.

The scale image passed a WSS smoke test against the same central. Windows
bonded over an encrypted link and found DIS. It read the feature value
`0x00000018` (0.1 kg resolution). A 70.00 kg stable reading arrived as the
indication `00 b0 36`.

## Manufacturer integration

Implement the provenance service on the same GATT server as the fitness
profile. The central subscribes to the object characteristic before writing
a request with response. Keep GATT assembly and fragmentation outside the
signing code. Verify certificates, freshness challenges, checkpoint MACs,
time echoes and the signed close at the verifier or race server. Bind the
scored stream using the race server's existing source and settings checks.

If the device accepts one central, the game client holding the fitness
connection relays provenance. A sidecar can relay from a second central on
equipment explicitly designed to support one. In either case the central
is untrusted, and the race server makes its decision from the signed and
MACed data.

The scale simulator has an independent BLE Weight Scale Service. It advertises
`0x181D`, exposes Device Information Service, and sends stable weight readings
in SI units through encrypted indications on `0x2A9D`. The indication
payload uses 0.005 kg units. Its signed weigh-in remains on ANT. [Scale build and operation](../apps/scale/README.md) · [Bluetooth SIG Weight Scale Service](https://www.bluetooth.com/specifications/specs/weight-scale-service-1-0-1/)

## Scope of the proof

The host verifier and race server keep every acceptance rule. They gain a
carriage setting that the entrant's configuration fixes, `ant` or `ble`. The
`ble` setting selects the one-second tick and the full-field checkpoint, and
it admits T code 0 at the line.

The proof ran on one DK and one Windows central over a short session.
Follow-up work includes:

- loss and reconnection characterization;
- discovery reliability;
- multiple centrals;
- stock-app compatibility;
- a link-layer pairing and bonding policy for the provenance service;
- a connection interval chosen for provenance rather than for ANT
  coexistence;
- power cost;
- an iOS or Apple TV relay;
- signed weight over BLE;
- release image qualification.
