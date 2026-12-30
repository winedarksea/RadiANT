# ble_bench: when does this chip answer?

**Status:** run on 2026-12-30 ([record](../../../../docs/evidence/bench/2026-12-30-pb03f-trainers.md)):
`ble_bench` answers after 150.2 to 151.1 µs, with and without the load.

A Bluetooth answer must start 150 µs after the packet before it ends, give or
take 2 µs. A radio that misses this cannot hold a connection. The Bluetooth
trainer ([`../trainer_ble/`](../trainer_ble/)) places its answers by times taken
from the maker's SDK, and only a second radio can say whether they are right.

Two boards measure it:

- **The PB-03F runs `ble_bench`**, an advertiser on channel 37,
  `D2:41:44:52:00:01`. It answers as the trainer does: the radio's interrupt checks
  the packet, and the radio is started at a set time. It answers a scan request
  for its own address and nothing else.
- **An nRF52 DK (nRF52832) runs [`timer/`](timer/)**. It asks boards of ours for
  their scan response and times the answer with its 16 MHz timer. The radio's
  events drive that timer, so the processor's speed is not in the result. The
  timer is written for the nRF52832's registers: the nRF5340 and nRF54L15 kits
  cannot run it.

**The timer transmits to three addresses and no others:** the one above, the
trainer's (`D2:41:44:52:9D:56` for its default number; `-DTIMER_TRAINER_NUMBER`
for another, 1 to 65535) and one board that checks the timer (`-DTIMER_CHECK_ADDR`). The
radio matches the address while the advertisement is still arriving, and only
then is its transmitter armed.

## Build

`ble_bench`, from the repository. `scripts/build_all.ps1 -Only pb03f_ble_bench
-Phy62xxSdkDir <SDK>` does the same, into the same folder:

```sh
cmake -G Ninja -B build/pb03f_ble_bench -DPHY62XX_SDK_DIR=<SDK> \
      -DCMAKE_TOOLCHAIN_FILE=radiant/port/phy62xx/arm-gcc.cmake \
      -DARM_GCC_PREFIX=arm-none-eabi- radiant/port/phy62xx/ble_bench
cmake --build build/pb03f_ble_bench
```

The timer, in PowerShell. `west build` works only inside the NCS workspace, so run it
from there, with full paths to this repository (`$repo`). `build_all.ps1` does not
build it:

```powershell
. $repo\scripts\env.ps1
Push-Location C:\ncs\v3.4.3
west build --no-sysbuild -b nrf52dk/nrf52832 -s $repo/radiant/port/phy62xx/ble_bench/timer `
     -d $repo/build/ble_timer -- "-DTIMER_CHECK_ADDR=<address of the checking board>"
Pop-Location
```

Flash it to the nRF52 DK by that board's J-Link number. A bare `west flash` may
take another board when several are plugged in:

```powershell
& $repo\scripts\flash_sim_jlink.ps1 -HexPath $repo\build\ble_timer\zephyr\zephyr.hex `
     -Serial 1050377268 -Device nRF52832_xxAA
```

## Run

The PB-03F needs an image in flash that has the RAM loader: a light with its
console, or the [ANT+ trainer](../README.md#the-trainers).

1. **Check the timer first.** Put a Zephyr Bluetooth sample that can be scanned
   (`samples/bluetooth/peripheral`) on another board of ours, an nRF52840 or
   nRF54L15 kit for example. It prints its random address at start: build the
   timer with that address, flash it as above and open the nRF52 DK's console
   (115200). The row of that board must read 150 ± 2 µs. If it does not, stop:
   the timer is wrong. Zephyr places its answer by the same two radio delays as
   the timer, so this finds a mistake in the timer, not a small error in the
   delays. The line `own requests` is a second check, of those delays
   ([below](#what-the-gap-is)). Better is the listening image: it measures them.
2. Load the bench, with the boards about a metre apart:

   ```sh
   python radiant/port/phy62xx/loader/ramload.py COM20 build/pb03f_ble_bench/ble_bench.elf \
       --stage2 build/pb03f_ble_bench/phy62xx_stage2.bin --watch 5
   ```

3. Reset the nRF52 DK, so both count from about the same time. Read the row
   after at least 1000 answers (it is asked 50 times a second at most).
   `ble_bench` prints its own side with `s`.
4. **Under load:** send `U 1` to the bench, reset the nRF52 DK and read the row
   again. `U 0` ends it.

**What `U 1` does.** It gives the processor the trainer's work, without the
trainer's pauses. The trainer's own model runs back to back, where the trainer
runs it 4 times a second. Between two runs the clock is read, with interrupts locked for
a few instructions. A line goes to the console every 20 ms. And the interrupt
works 20 µs longer before its answer is ready, in place of the trainer's work on
a connection's packet; `think` must show it. The 20 µs are a guess: the trainer's
`B` shows its real `think` once a phone is connected. There is no load by another interrupt,
because the trainer has none while it waits for a packet: its only other one is
the alarm that starts the listening.

| What the rows show | What to do |
|---|---|
| A steady gap that is not 150 | `I <n>` on the bench moves its answers by n quarter µs (160 either way at most). Find the value that gives 150.0, and take n / 4 off `BLE_EXTRA_US` in [`../ble/ble_radio.h`](../ble/ble_radio.h). Not `BLE_SETTLE_US`: the radio is set to that one too, so a change of it cancels out |
| No answer, and `late` stays 0 | Its answers may be so far off that the timer misses them. It hears gaps from about 40 to 1400 µs. Try `I -160` to `I 160` in steps of 40 |
| A mean of 150, but gaps outside 148 to 152 | The software answer is not steady enough: stop, and do not try a phone. The radio has a mode that answers by itself (RTX), but alone it answers every packet on the channel, strangers' too, so this image does not have it |

**If the processor's clock matters.** The image runs at 48 MHz, and the SDK's
headers assume 16 (`components/ble/controller/ll_hw_drv.h`, `HCLK16M`). The
SDK's sources write the radio's settle time, `BLE_SETTLE_US`, to its register as
microseconds at every clock (`ll_hw_set_trx_settle()` in
`lib/ble_controller/ll_hw_drv.c`; `lib/rf/patch.c` gives the same value whatever
`g_system_clk` is); only the intervals are multiplied by the clock. If the settle
time counted the processor's cycles after all, its 54 would be about 1 µs, and the
first run would show the bench answering about 53 µs early, near 97 µs. If it counted
cycles of a 16 MHz clock that now runs at 48, near 114 µs.

## Pass

With and without the load:

- at least 1000 answers;
- at least 99 % of the requests answered;
- no answer outside 148 to 152 µs;
- `late` 0 on the bench.

The timer's own doubt is up to 2 µs unless its constant was measured. An answer nearer
than that to 148 or 152 µs is not decided by it, whatever it prints.

The timer prints the share answered, the smallest, mean and largest gap, the
distribution in bins of 0.25 µs, and `PASS` or `FAIL`. It cannot see why an answer
is missing. Compare its `asked` with the bench's `timer's` count for that address:
a request the bench did not count was lost on the air (a `broken` one arrived
damaged). One the bench counted, but the timer has no answer for, was made too
late to send (`late`), fell outside the timer's window, or the answer was lost.
With the boards a metre apart, loss should be well under 1 %.

`handler a..b/4 us after the anchor` on the bench is how long after the packet's
end the interrupt handler was entered, plus a constant we do not know. A spread of
more than about 1 µs means the interrupt is sometimes late, and the answer with
it. That the radio's anchor works this way in a single receive has not been seen
on a chip: a wild spread may only say that it does not.

The trainer can then be tried with a phone. The timer reads the advertising
trainer too, as one more row. It cannot measure inside a connection: there, read
the trainer's `B` (`late`, `think` and the handler's spread) while the phone is
connected.

## What the gap is

From the request's last bit to the answer's first, on the air. The timer takes its
own radio's delays as Zephyr's Bluetooth controller does, 9.4 µs on receive and
0.6 µs on send, so the gap is the time between its two captured events less
48.8 µs ([`timer/src/main.c`](timer/src/main.c) has the sum and where each number
comes from). How well those two delays hold for the DK's chip is the uncertainty.
On the one DK measured (2026-12-30) the rows read 0.81 µs too long.

`own requests` checks it by another way. The nRF52832 starts each request itself,
150 µs after the advertisement, by its `TIFS` register, and the timer times that
gap with the same delays. If they are right the line reads 150. If it reads 150 + d,
either the delays are off or that register is, by d in all. Nordic gives no
tolerance for the register, so this is a check and not a calibration.

**`-DTIMER_LISTEN=ON`** builds an image that sends nothing. While another scanner is
at work (a PC with an active Bluetooth scan), it hears that scanner's request to a
board of ours and the board's answer. Both times come from one receiver, so no
delay has to be known. It is slower, because the other scanner decides when to ask.
A board's mean by listening, less its mean by asking, is what to add to every row of
the asking timer.
