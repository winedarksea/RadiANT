"""summary.csv from the per-run logs/JSON in out/: run, image arm, received, loss, device slots/s,
blocked share and refused-extension share over the window (diagnostic images only)."""
import csv, glob, json, os, re, sys
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "out")
rows = []
for logp in sorted(glob.glob(os.path.join(OUT, "*.log"))):
    run = os.path.basename(logp)[:-4]
    if not re.match(r"(ab1_r1|ab3_r1|fx_r\d|x_|pr_|sw_|lat|t1_)", run):
        continue
    if run.startswith("ab1_r2"):
        continue
    lines = open(logp, encoding="utf-8").read().splitlines()
    sl = [(float(l.split()[0]), int(l.split("slot events")[1].split()[0])) for l in lines if "radio: slot events" in l]
    rate = (sl[-1][1] - sl[0][1]) / (sl[-1][0] - sl[0][0]) if len(sl) >= 2 and sl[-1][1] > sl[0][1] else ""
    rec, loss = "", ""
    jp = logp[:-4] + ".json"
    if os.path.exists(jp):
        try:
            tr = json.load(open(jp))["dongles"]["006"]["summary"]["tracked"]["20431:0x67"]
            rec, loss = tr["received"], "%.2f" % tr["loss_pct"]
        except Exception:
            pass
    def last(tag, upto=None):
        v = None
        for l in lines[:upto]:
            if tag + " " in l:
                v = l
        return v
    marks = [i for i, l in enumerate(lines) if ">>> eq status" in l]
    blk = xt = ""
    if marks:
        a = last("D2SL", marks[0]) ; b = last("D2SL")
        c = last("D2XT", marks[0]) ; d = last("D2XT")
        def nums(l, tag): return [int(x) for x in re.findall(r"=(\d+)", l.split(tag, 1)[1])]
        if a and b and a != b:
            pa, pb = nums(a, "D2SL"), nums(b, "D2SL")
            if pb[1] > pa[1]:
                blk = "%.1f" % (100.0 * (pb[2] - pa[2]) / (pb[1] - pa[1]))
        if c and d and c != d:
            ca, cb = nums(c, "D2XT"), nums(d, "D2XT")
            if cb[1] + cb[2] > ca[1] + ca[2]:
                xt = "%.1f" % (100.0 * (cb[2] - ca[2]) / ((cb[1] - ca[1]) + (cb[2] - ca[2])))
    link = ""
    for l in lines:
        m = re.search(r"link role=\d int=(\d+) lat=(\d+)", l)
        if m:
            link = "%s/%s" % m.groups()
    rows.append([run, rec, loss, "%.1f" % rate if rate != "" else "", blk, xt, link])
w = csv.writer(sys.stdout, quoting=csv.QUOTE_ALL, lineterminator="\n")
w.writerow(["run", "received_60s_or_30s", "loss_pct", "device_slots_per_s", "blocked_pct", "ext_refused_pct", "link_int_units/lat"])
w.writerows(rows)
