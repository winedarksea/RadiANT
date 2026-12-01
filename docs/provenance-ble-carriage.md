# Bluetooth LE provenance carriage

The smart trainer carries the signed device certificate, nonce-bound
statement, session opening statement and signed close over GATT as byte
strings. Their layouts and signature domains are defined in the device
provenance specification. BLE checkpoints carry the full semantic fields
and the leftmost 64 bits of the existing 128-bit AES-CMAC. There is one
candidate for the verifier to authenticate. [Provenance specification, §12.7](radiant-security.md#127-bluetooth-le-carriage)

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
| `1` GET_CERT | Five zero bytes |
| `2` GET_STATEMENT | Four zero bytes and a 16-byte verifier nonce |
| `4` OPEN_SESSION | 64-byte verifier public key, T code byte and 15-byte context hash |
| `5` SESSION_CTL | The five-byte session-control encoding from §12.3.3 |

| Notification kind | Assembled body |
| --- | --- |
| `0` | 120-byte certificate |
| `1` | 118-byte statement or 152-byte session opening statement |
| `2` | Seven-byte advisory status body from §12.3.5 without the page number |
| `3` | Session checkpoint or compact notice |
| `4` | 127-byte signed close |

A checkpoint body is 21 bytes. The first three bytes are subtype `1`, slot,
and T code. They are followed by the 32-bit tick, 16-bit epoch, 32-bit
accumulator and 8-byte CMAC prefix. Integers are little-endian. A compact
notice uses eight bytes. Its first byte identifies the notice subtype and
the next seven bytes carry the compact authenticated notice fields and tag
from §12.3.7. The different fixed lengths distinguish a T-change notice
from a checkpoint. The compact control and notice layouts keep their
existing four-byte tags. Object transfer IDs identify groups of fragments
and have no authentication role.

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

Follow-up work includes loss and reconnection characterization, multiple
centrals, stock-app compatibility, a link-layer pairing and bonding policy
for the provenance service, power cost, an iOS or Apple TV relay, signed
weight over BLE, and release image qualification.
