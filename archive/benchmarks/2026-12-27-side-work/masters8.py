import json, statistics as st, sys, math
sys.path.insert(0, r"C:\wt_sp_radio\tools")
import side_bench as B
out = r"C:\wt_sp_radio\build\side_masters8"
def report(rows):
    for kind in B.WHAT:
        d = []; tot = {"old": [0, 0], "new": [0, 0]}
        for r in rows:
            s = {}
            for b in B.DUTS:
                f, n = (sum(r["masters"][b][kind][c][i] for c in (0, 1)) for i in (0, 1))
                code = r["images"][b]; s[code] = 100 * f / n; tot[code][0] += f; tot[code][1] += n
            d.append(s["new"] - s["old"])
        m = st.fmean(d); se = st.stdev(d) / math.sqrt(len(d)) if len(d) > 1 else float("nan")
        print(f"{kind}: old {tot['old']} new {tot['new']} diff {m:+.1f} +- {se:.1f}, t {m / se:.2f} (1 % at 3.00 for 8), each {[round(x, 1) for x in d]}", flush=True)
if __name__ == "__main__":
    rig = B.Rig(r"C:\wt_sp_radio\build\side_bench", out, sys.argv[1], "coordinator")
    rig.begin("radio ble") if hasattr(rig, "begin") else None
    rows = []
    try:
        for codes in (("old","new"),("new","old"),("new","old"),("old","new"),("old","new"),("new","old"),("new","old"),("old","new")):
            images = dict(zip(B.DUTS, codes))
            B.lay(rig, {b: f"{b}_ble_{c}" for b, c in images.items()})
            row = {"images": images, "masters": B.masters(rig)}
            rows.append(row); open(out + ".jsonl", "a").write(json.dumps(row) + "\n"); print(json.dumps(row), flush=True)
    finally:
        rig.close()
    report(rows)
