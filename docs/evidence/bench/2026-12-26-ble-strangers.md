# Strangers on the Bluetooth links, 2026-12-26

Checked by: nothing re-runs this record. The limits below were committed before any run.

Boards: the Bluetooth lever (`shift_lever_ble.conf`) on an nRF54L15 DK, a rear gear changer with
both radios (`ble_remote.conf`, MPSL) on a Feather nRF52840, both of 1e2c281b. The stranger is a PC
that connects by address and never pairs.

## Limits

| Step | Pass |
|---|---|
| 1. Lever and gear changer pair, 20 presses 1.5 s apart | 20 results, none refused or expired |
| 2. Reconnect: gear changer restarted, then one press, 5 times | every press runs, within its age limit |
| 3. Stranger at a paired lever that advertises, 5 tries, gear changer off the air | never connected |
| 4. Stranger at a lever in its pairing call, 3 tries | let go 3 to 4.5 s after the link is up; the lever then still pairs |
| 5. Stranger at the gear changer, no window open, 3 tries | let go 10 to 11.5 s after the link is up; it then advertises again |
| 6. Lever presses while a stranger holds the gear changer, 5 presses | 5 results |
| 7. Boards | no restart, no fault in any step |

The PC's own times include its service discovery, so a step is judged from the moment the link is up as
the PC reports it, less at most 1 s.
