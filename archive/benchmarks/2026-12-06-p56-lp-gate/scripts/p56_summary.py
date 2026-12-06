"""P5/P6 summary: per arm, three receivers' loss, power_diag S0->S4 rates, pooled
register samples, lp_stats S1_lp->S3_lp fault delta, api_stats S2_api->S3_api wakes.

Usage: python p56_summary.py RUNDIR OUTJSON LABEL [LABEL ...]
"""
import json, os, struct, sys

G1 = r"C:\Users\Colin\ant_dongle\archive\benchmarks\2026-11-18-power-g1\scripts"
sys.path.insert(0, G1)
import g1_lpdecode  # noqa: E402
from g1_summary import verify, rates, snaps, jload, wilson  # noqa: E402

FAULTS = ("late_anchors", "late_wakes", "hfxo_late_edge2", "range_errors", "spurious", "hfxo_errors",
          "edge_order", "disagreements")


def sym_bytes(j):
    """Last snapshot's raw bytes of a -Symbol read (format as jlink_peek writes it)."""
    sn = j["diag"]["snapshots"]
    for s in reversed(sn):
        w = s.get("words")
        if s.get("ok") and w:
            return struct.pack(f"<{len(w)}I", *[x & 0xFFFFFFFF for x in w])
    return None


def api(d, lab):
    pa, pb = (os.path.join(d, f"{lab}_{t}.json") for t in ("S2_api", "S3_api"))
    if not (os.path.exists(pa) and os.path.exists(pb)):
        return None
    ja, jb = jload(pa), jload(pb)
    a, b = sym_bytes(ja), sym_bytes(jb)
    if not a or not b:
        return None
    span = jb["host_end_unix"] - ja["host_start_unix"]
    u = lambda buf, off: struct.unpack_from("<I", buf, off)[0]
    r = dict(size=len(b), span_s=round(span, 1),
             housekeeps_per_s=round(((u(b, 8) - u(a, 8)) & 0xFFFFFFFF) / span, 3))
    if len(b) >= 0xB0:
        for n, off in (("event", 0xA0), ("tick", 0xA4), ("deadline", 0xA8), ("idle", 0xAC)):
            r[f"wakes_{n}_per_s"] = round(((u(b, off) - u(a, off)) & 0xFFFFFFFF) / span, 3)
    return r


def arm(d, lab):
    r = dict(label=lab)
    for name in ("promicro", "ti", "garmin"):
        vp = os.path.join(d, f"{lab}_verify_{name}.json")
        if os.path.exists(vp):
            try:
                r[f"rx_{name}"] = verify(vp)
            except Exception as e:  # noqa: BLE001
                r[f"rx_{name}"] = dict(error=str(e))
    ses = {t: jload(os.path.join(d, f"{lab}_{t}.json")) for t in ("S0", "S1_lp", "S3_lp", "S4")
           if os.path.exists(os.path.join(d, f"{lab}_{t}.json"))}
    pool = dict(valid=0, hfxo_running=0, constlat_valid=0, constlat_on=0)
    for t in ("S0", "S4"):
        sm = (ses.get(t) or {}).get("samples") or {}
        for k in pool:
            pool[k] += int(sm.get(k) or 0)
    if pool["valid"]:
        r["samples_pooled"] = dict(pool, hfxo_ci95_pct=[round(100 * x, 2) for x in
                                                         wilson(pool["hfxo_running"], pool["valid"])])
    if "S0" in ses and "S4" in ses:
        s0, s4 = snaps(ses["S0"]), snaps(ses["S4"])
        if s0 and s4:
            r["pd_S0_S4"] = rates(s0[0], s4[-1])
    if "S1_lp" in ses and "S3_lp" in ses:
        _, sa = g1_lpdecode.load(os.path.join(d, f"{lab}_S1_lp.json"))
        _, sb = g1_lpdecode.load(os.path.join(d, f"{lab}_S3_lp.json"))
        if not sa or not sb:
            r["lp_faults"] = None
            r["lp_error"] = "S1_lp or S3_lp has no decodable snapshot"
            r["api"] = api(d, lab)
            return r
        x, y = sa[0][1], sb[-1][1]
        delta = {k: y[k] - x[k] for k in g1_lpdecode.FIELDS if k not in g1_lpdecode.GAUGES}
        r["lp_faults"] = sum(delta.get(k, 0) for k in FAULTS)
        r["lp_delta"] = delta
    r["api"] = api(d, lab)
    return r


def main():
    d, outj = sys.argv[1], sys.argv[2]
    res = {lab: arm(d, lab) for lab in sys.argv[3:]}
    with open(outj, "w", encoding="utf-8") as f:
        json.dump(res, f, indent=1)
    print("| arm | PM loss % | TI loss % | Garmin loss % | hfxo_req % | µs/req | XO sampled | CONSTLAT sampled | "
          "CPU ‰ | wakes/s | housekeeps/s | wakes ev/tick/dl/idle per s | lp faults |")
    print("|---" * 13 + "|")
    for lab, r in res.items():
        pd = r.get("pd_S0_S4") or {}
        sp = r.get("samples_pooled") or {}
        ap = r.get("api") or {}
        w = "/".join(str(ap.get(f"wakes_{n}_per_s", "-")) for n in ("event", "tick", "deadline", "idle"))
        lo = lambda n: (r.get(f"rx_{n}") or {}).get("loss_pct")
        print(f"| {lab} | {lo('promicro')} | {lo('ti')} | {lo('garmin')} | {pd.get('hfxo_req_pct')} | "
              f"{pd.get('hfxo_us_per_request')} | {sp.get('hfxo_running')}/{sp.get('valid')} | "
              f"{sp.get('constlat_on')}/{sp.get('constlat_valid')} | {pd.get('cpu_permille')} | "
              f"{pd.get('idle_per_s')} | {ap.get('housekeeps_per_s')} | {w} | {r.get('lp_faults')} |")


if __name__ == "__main__":
    main()
