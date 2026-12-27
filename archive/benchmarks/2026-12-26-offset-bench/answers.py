"""In which answer after a press run 2 saw its shift, and what the times of the forwarded ones say.
answers.py run2.jsonl [console.log]

Without the log only the forwarded ones. The log of the run (5 MB) is not in this folder;
answers.txt is what this said with it."""
import json
import random
import re
import statistics as st
import sys
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import offset_bench as ob  # noqa: E402

segs = [r for r in map(json.loads, open(sys.argv[1])) if r["row"] == "segment"]
if len(sys.argv) > 2:
    text = ob.ANSI.sub("", open(sys.argv[2], "rb").read().decode("utf-8", "replace"))
    runs, now = [], ""          # the answers up to each `eq gear heard`: R the rear's, F the front's
    for a in re.split(r"(?=(?:on|off)\.[dm]\.[0-9a-f]{8}:~\$ eq gear)", text.replace("\r", ""))[1:]:
        m = re.match(r"(?:on|off)\.[dm]\.\S+ eq gear( heard)?\n", a)
        if m and m[1]:
            runs.append(now)
            now = ""
        elif m:
            g = ob.GEAR.search(a)
            now += "?" if g is None else "R" if g[2] == "12" else "F"
    assert len(runs) == 15 * len(segs)
    seen = defaultdict(lambda: defaultdict(list))
    for j, s in enumerate(segs):
        for p, said in zip(s["presses"], runs[15 * j + 1:15 * j + 15]):
            own = "F" if p["who"] == "front" else "R"
            n = len(said) - len(said.lstrip(own)) - (own == "R")    # the last R came after it
            if p["ms"] is not None and not s["near"]:
                seen[p["who"], s["radio"], s["code"]][n].append(p["ms"])
    for key, by in seen.items():
        print("no neighbour", *key, "; ".join(
            f"answer {n or '?'}: {len(v)} presses, mean {st.mean(v):.1f} ms"
            for n, v in sorted(by.items())))
        if key[0] == "rear":
            print("  so one answer takes about %.0f ms" % (st.mean(by[2]) - st.mean(by[1])))

rnd = random.Random(1)
for radio in "dm":
    ms, by = {}, {}
    for s in segs:
        if s["radio"] == radio and not s["near"]:
            v = [p["ms"] for p in s["presses"] if p["who"] == "front" and p["ms"] is not None]
            ms.setdefault(s["code"], []).extend(v)
            by.setdefault((s["code"], s["block"]), []).extend(v)
    a, b = ms["off"], ms["on"]
    d = sorted(st.mean(rnd.choices(b, k=len(b))) - st.mean(rnd.choices(a, k=len(a)))
               for _ in range(3000))
    print(f"forwarded, no neighbour, {ob.RADIOS[radio]}: old {st.mean(a):.1f}, new {st.mean(b):.1f}, "
          f"{st.mean(b) - st.mean(a):+.1f} ms, 95 % interval {d[75]:.1f} to {d[2925]:.1f}; by block "
          + ", ".join(f"{c} {st.mean(v):.1f}" for (c, _), v in sorted(by.items())))
