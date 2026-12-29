# ble_bench: when does this chip answer?

**Status:** both images build. Neither has been run.

A Bluetooth answer must start 150 µs after the packet before it ends, give or
take 2 µs. A radio that misses this cannot hold a connection. The Bluetooth
trainer ([`../trainer_ble/`](../trainer_ble/)) places its answers by times taken
from the maker's SDK, and only a second radio can say whether they are right.

Two boards measure it:

- **The PB-03F runs `ble_bench`**, two advertisers on channel 37 that take turns.
  `D2:41:44:52:00:01` answers as the trainer does: the radio's interrupt checks
  the packet, and the radio is started at a set time. For
  `D2:41:44:52:00:02` the radio answers by itself, in the mode the SDK calls RTX.
- **An nRF52 DK (nRF52832) runs [`timer/`](timer/)**. It asks boards of ours for
  their scan response and times the answer with its 16 MHz timer. The radio's
  events drive that timer, so the processor's speed is not in the result. The
  timer is written for the nRF52832's registers: the nRF5340 and nRF54L15 kits
  cannot run it.

**The timer transmits to four addresses and no others:** the two above, the
trainer's (`D2:41:44:52:9D:56` for its default number; `-DTIMER_TRAINER_NUMBER`
for another) and one board that checks the timer (`-DTIMER_CHECK_ADDR`). The
radio matches the address while the advertisement is still arriving, and only
then is its transmitter armed.

## Build

```sh
cmake -G Ninja -B build/ble_bench -DPHY62XX_SDK_DIR=<SDK> \
      -DCMAKE_TOOLCHAIN_FILE=radiant/port/phy62xx/arm-gcc.cmake \
      -DARM_GCC_PREFIX=arm-none-eabi- radiant/port/phy62xx/ble_bench
cmake --build build/ble_bench
west build --no-sysbuild -b nrf52dk/nrf52832 -d build/ble_timer radiant/port/phy62xx/ble_bench/timer \
      -- -DTIMER_CHECK_ADDR=<address of the checking board>
```

## Run

The PB-03F needs an image in flash that has the RAM loader: a light with its
console, or the [ANT+ trainer](../README.md#the-trainers).

1. **Check the timer first.** Put a Zephyr Bluetooth sample that can be scanned
   (`samples/bluetooth/peripheral`) on another board of ours, an nRF52840 or
   nRF54L15 kit for example. It prints its random address at start: build the
   timer with that address, flash it to the nRF52 DK and open its console
   (115200). The row of that board must read 150 ± 2 µs. If it does not, stop:
   the timer is wrong. Zephyr places its answer by the same two radio delays as
   the timer, so this finds a mistake in the timer, not a small error in the
   delays.
2. Load the bench, with the boards about a metre apart:

   ```sh
   python radiant/port/phy62xx/loader/ramload.py COM20 build/ble_bench/ble_bench.elf \
       --stage2 build/ble_bench/phy62xx_stage2.bin --watch 5
   ```

3. Reset the nRF52 DK, so both count from about the same time. Read both rows
   after at least 1000 answers each (about a minute and a half). `ble_bench`
   prints its own side with `s`.
4. **Under load:** send `U 1` to the bench, which then sends on its console
   without a pause, reset the nRF52 DK and read the rows again. `U 0` ends it.

| What the rows show | What to do |
|---|---|
| `:01` has a steady gap that is not 150 | `I <n>` on the bench moves its answers by n quarter µs (160 either way at most). Find the value that gives 150.0, and take n / 4 off `BLE_EXTRA_US` in [`../ble/ble_radio.h`](../ble/ble_radio.h). Not `BLE_SETTLE_US`: the radio is set to that one too, so a change of it cancels out |
| `:01` never answers, and `late` stays 0 | Its answers may be so far off that the timer misses them. It hears gaps from about 40 to 450 µs. Try `I -160` to `I 160` in steps of 40 |
| `:01` has a mean of 150, but gaps outside 148 to 152 | The software answer is not steady enough. Use the radio's own |
| `:02` has a steady gap | `H <us>` sets its interval register (54 at the start). This is the way out if `:01` fails |

**If the processor's clock matters.** The image runs at 48 MHz, and the SDK's
headers assume 16 (`components/ble/controller/ll_hw_drv.h`, `HCLK16M`). The
SDK's sources write the radio's settle time, `BLE_SETTLE_US`, to its register as
microseconds at every clock (`ll_hw_set_trx_settle()` in
`lib/ble_controller/ll_hw_drv.c`; `lib/rf/patch.c` gives the same value whatever
`g_system_clk` is); only the intervals are multiplied by the clock. If the settle
time counted the processor's cycles after all, its 54 would be about 1 µs, and the
first run would show `:01` answering about 53 µs early, near 97 µs. If it counted
cycles of a 16 MHz clock that now runs at 48, near 114 µs.

## Pass

For `:01`, with and without the load:

- at least 1000 answers;
- at least 99 % of the requests answered;
- no answer outside 148 to 152 µs;
- `late` 0 on the bench.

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
comes from). How well those two delays hold for the DK's chip is the uncertainty,
about 0.6 µs.
