# A heart-rate strap that moves its slots, 2026-12-26

Heart-rate strap #11625 shares its time between our dongle and a watch. The dongle lost it for 8 slots (2 s),
went to search and found it again, 12 times in 4 minutes. This folder has the scripts that show why, and the
model that chose the fix. The recordings are not copied here:

- `captures/zwift-20261125-212555.pcap` (not in git): USB traffic of the dongle, a Pro Micro at 65261e6.
- `archive/captures/radio/2026-11-25-legacy-hrm-sniff.log`: a radio sniffer beside the strap, the same evening.

## The cause

`sniff.py`, the strap's own timing. It runs 32 us a slot fast. After a slot in which the watch sent it a
request, its next frame comes another 90 us early:

```text
strap frames 178  requests 15
request after the strap's frame: 2232 to 2276 us
next period, no request heard: n=157  mean   -32.1 us  sd 12.2  min  -126  max    -4
next period, a request heard: n= 15  mean  -121.7 us  sd 11.0  min  -128  max   -91
requests heard per round [4, 4, 3, 4]  rounds apart (s) [10.83, 11.08, 10.83]
```

(The -126 without a request is in the middle of a round: the sniffer missed that request.)

`track.py`, the dongle's side. The same rounds, about every 10.8 s, moved the strap 270 to 450 us each. There
were 22 of them and one single move. All 12 searches fall in a round; the other 10 rounds were followed:

```text
frames heard 864; searches 12, of them in a round 12
```

The dongle listened 128 us (4 x the 32 us residual) either side of the expected instant, and 25 us more for each
miss. The first moved frame is 124 us early, on the edge. If it is lost, the next is 248 us out against 153, the
next 372 against 178, and the window never catches up. If it is heard, the average grows and the rest are heard too.

## The fix, and what else was tried

`rules.py` is a model, not a measurement. Per 23 rounds (the capture has 12 searches), 5 % of frames lost at random:

| Window made 400 us longer on each side | searches | slots lost | receive time a slot |
|---|---|---|---|
| never (before) | 11.1 | 14.1 % | 174 us |
| after 1 miss | 0.9 | 7.0 % | 150 us |
| **after 2 misses in a row (taken)** | 0.8 | 8.3 % | 133 us |
| after 2, and again after 4 | 0.0 | 7.9 % | 130 us |
| after 2 and every later one | 0.0 | 7.8 % | 130 us |
| never, but 6 x the residual | 1.2 | 5.8 % | 220 us |
| never, but at least 160 us | 2.8 | 7.1 % | 161 us |

- After 1 miss: an ordinary sensor with 5 % loss would get a longer window in 4.7 % of its slots, instead of 0.25 %.
- After 2 and 4: a little better here, but by the fifth slot the strap is up to 570 us out against 628, so it
  holds for four requests a round and not for five. The third slot is 372 out against 578, however many follow.
- 6 x the residual does nothing for a strap with an exact clock (7.6 searches), and costs every slot.

**Refused windows.** Beside Bluetooth or another sensor's slot a window can be refused, and a longer one more
often. With the longer window only when nothing was refused, 5 % of refusals leave 5.2 searches of 12.9. With
up to two refusals allowed: 0.9. With 20 % refused: 16.7 before, 4.1 now. The limit of two stops a neighbour that
always refuses the longer window from holding the channel there.

**The cost** for a sensor nobody moves: 1 us of receive time a slot at 5 % loss (101 to 102 us), 33 us at 30 %
loss (139 to 172 us, about 0.013 % of the time), and one longer window before the search when it is switched off.

**Not tested:** the fix on air with this strap and watch, or with any other strap.

## Running it

```text
python tools/decode_pcap.py captures/zwift-20261125-212555.pcap > pc.txt
python archive/benchmarks/2026-12-26-strap-jumps/track.py pc.txt
python archive/benchmarks/2026-12-26-strap-jumps/sniff.py archive/captures/radio/2026-11-25-legacy-hrm-sniff.log
python archive/benchmarks/2026-12-26-strap-jumps/rules.py
```
