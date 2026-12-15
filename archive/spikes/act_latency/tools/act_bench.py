# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Phase 0B bench driver: run one or more (link, period) arms on the wired
component/remote pair and save every latency sample.

  python act_bench.py --comp COM14 --remote COM12 --out DIR \
      --arm ack:512:1000 --arm burst2:512:1000 --arm cold:4084:200:1000:2000

An arm is link:period:presses[:gapmin:gapmax[:timeout]] (ms). b1/b3 arms ignore
the period. Writes DIR/<tag>.json with the stats line, remote counters and
every sample in microseconds, and appends a line to DIR/summary.csv. An arm
with 0 presses only measures radio time, for gapmin seconds.

--comp-pre / --rem-pre lines go out before the link is chosen (master on/off,
BLE connection parameters).

--comp-cmd / --rem-cmd lines are sent before each arm's presses start (after
the link and period), e.g. --comp-cmd "act shift 40 60". The component's
SHIFT/SLEEP/FWD lines, the remote's STATS/PWR/RI lines and the METER (radio
on-time, either stack) of both go to
DIR/extras.csv beside summary.csv.
"""
import csv
import argparse, json, os, re, sys, time
import serial

class Shell:
    def __init__(self, port):
        self.s = serial.Serial(port, 115200, timeout=0.1)
        self.s.dtr = True
        time.sleep(0.2)
        self.s.reset_input_buffer()

    def cmd(self, line, wait=1.0, until=None):
        self.s.reset_input_buffer()
        self.s.write((line + "\r\n").encode())
        buf = b""
        t_end = time.time() + wait
        while time.time() < t_end:
            b = self.s.read(65536)
            if b:
                buf += b
                if until and until.encode() in buf:
                    t_end = time.time() + 0.2
                    until = None
        return buf.decode(errors="replace")

def parse_kv(text, key):
    m = re.search(key + r" (.*)", text)
    if not m:
        return {}
    return dict(re.findall(r"(\w+)=(\S+)", m.group(1)))

def grab(text, key):
    for line in text.splitlines():
        if line.startswith(key + " "):
            return line.strip()
    return ""

def run_arm(comp, rem, arm, out, tag_extra, comp_cmds=(), rem_cmds=(), comp_pre=(), rem_pre=()):
    parts = arm.split(":")
    link, period, n = parts[0], int(parts[1]), int(parts[2])
    gmin, gmax = (int(parts[3]), int(parts[4])) if len(parts) > 4 else (150, 450)
    tmo = int(parts[5]) if len(parts) > 5 else 2000
    tag = f"{link}_{period}_{n}{tag_extra}"
    print(f"== arm {tag}", flush=True)
    r1 = link.startswith("r1")
    base = {"r1": "ack", "r1b1": "b1", "rikeep": "ri"}.get(link, link)
    sel = "ri keep" if link == "rikeep" else base   # the BLE link of --*-pre stays up
    comp.cmd("act stop")
    # the line: remote back to input before the component drives it
    rem.cmd("act r1 off")
    comp.cmd("act r1 off")
    for c in comp_pre:
        print("   comp:", comp.cmd(c, wait=2.0).strip().splitlines()[1:2])
    for c in rem_pre:
        print("   rem:", rem.cmd(c, wait=2.0).strip().splitlines()[1:2])
    comp.cmd(f"act link {sel}", wait=1.5)
    rem.cmd(f"act link {sel}", wait=1.5)
    if base not in ("b1", "b3", "bw"):
        print(comp.cmd(f"act period {period}", wait=3.0).strip().splitlines()[-2:])
        print(rem.cmd(f"act period {period}", wait=3.0).strip().splitlines()[-2:])
    # settle: synced (RadiANT) or connected+subscribed (b1)
    t0 = time.time()
    while time.time() - t0 < 30:
        st = rem.cmd("act status", wait=0.8)
        kv = parse_kv(st, "STATUS remote")
        ble = parse_kv(st, "BLE")
        if base in ("ack", "burst2", "burst3") and kv.get("synced") == "1":
            break
        if base in ("cold", "b3", "ri"):
            break
        if base in ("b1", "bw") and ble.get("notify") == "1":
            break
        time.sleep(1)
    else:
        print("   not ready after 30 s:", st.strip())
    for c in comp_cmds:
        print("   comp:", comp.cmd(c, wait=16 if c.startswith("act rate") else 1.5).strip().splitlines()[1:2])
    for c in rem_cmds:
        print("   rem:", rem.cmd(c, wait=1.5).strip().splitlines()[1:2])
    time.sleep(2 if n else 8)
    comp.cmd("act status reset")
    rem.cmd("act status reset")
    comp.cmd("act meter reset", wait=0.3)
    rem.cmd("act meter reset", wait=0.3)
    if r1:
        comp.cmd("act r1 on")    # component input first
        rem.cmd("act r1 on")     # then the remote drives
    if n:
        comp.cmd(f"act run {n} {gmin} {gmax} {tmo}")
    else:
        comp.cmd("act stats reset")
        time.sleep(gmin)
    t_start = time.time()
    while True:
        time.sleep(5 if n else 0)
        kv = parse_kv(comp.cmd("act stats"), "STATS")
        done = int(kv.get("ok", 0)) + int(kv.get("lost", 0))
        print(f"   {done}/{n} {kv.get('p95','-')} us p95", flush=True)
        if done >= n or time.time() - t_start > n * (gmax + tmo) / 1000 + 60:
            break
    if r1:
        rem.cmd("act r1 off")
        comp.cmd("act r1 off")
    meters = [parse_kv(x.cmd("act meter", wait=0.4), "METER") for x in (comp, rem)]
    time.sleep(1.5)   # the remote's power snapshot is published once a second
    stats_txt = comp.cmd("act stats")
    comp_status = comp.cmd("act status")
    rem_status = rem.cmd("act status")
    rem_stats = rem.cmd("act stats")
    dump = comp.cmd("act dump", wait=3.0, until="DUMP END")
    samples = []
    for line in dump.splitlines():
        if line.startswith("D "):
            samples += [int(x) for x in line[2:].split(",") if x.strip().isdigit()]
    rec = {
        "tag": tag, "link": link, "period": period, "presses": n,
        "gap_ms": [gmin, gmax], "timeout_ms": tmo, "time": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "stats": parse_kv(stats_txt, "STATS"), "comp_status": comp_status.strip(),
        "remote_status": rem_status.strip(), "samples_us": samples,
        "comp_meter": meters[0], "remote_meter": meters[1],
    }
    with open(os.path.join(out, tag + ".json"), "w") as f:
        json.dump(rec, f, indent=1)
    s = rec["stats"]
    line = ",".join(str(x) for x in [tag, link, period, n, s.get("ok"), s.get("lost"), s.get("dup"),
                                       s.get("late"), s.get("badtag"), s.get("p50"), s.get("p95"),
                                       s.get("p99"), s.get("max")])
    new = not os.path.exists(os.path.join(out, "summary.csv"))
    with open(os.path.join(out, "summary.csv"), "a") as f:
        if new:
            f.write("tag,link,period,presses,ok,lost,dup,late,badtag,p50_us,p95_us,p99_us,max_us\n")
        f.write(line + "\n")
    ex = [tag, " | ".join(comp_cmds), grab(comp_status, "SHIFT"), grab(comp_status, "SLEEP"),
          grab(comp_status, "FWD"), grab(comp_status, "SLOTS"), grab(rem_stats, "STATS"),
          grab(rem_status, "PWR"), grab(rem_status, "RI"),
          "METER " + " ".join(f"{k}={v}" for k, v in meters[0].items()),
          "METER " + " ".join(f"{k}={v}" for k, v in meters[1].items()),
          grab(comp_status, "BSB"), grab(rem_status, "BW")]
    new = not os.path.exists(os.path.join(out, "extras.csv"))
    with open(os.path.join(out, "extras.csv"), "a", newline="") as f:
        w = csv.writer(f)
        if new:
            w.writerow(["tag", "comp_cmds", "shift", "sleep", "fwd", "slots", "lever_stats",
                        "lever_pwr", "lever_ri", "comp_meter", "lever_meter", "comp_bsb",
                        "lever_bw"])
        w.writerow(ex)
    for x in ex[2:]:
        if x:
            print("   ", x)
    print("   ", stats_txt.strip().splitlines()[-2] if stats_txt.strip() else stats_txt, flush=True)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--comp", default="COM14")
    ap.add_argument("--remote", default="COM12")
    ap.add_argument("--out", required=True)
    ap.add_argument("--arm", action="append", required=True)
    ap.add_argument("--tag", default="")
    ap.add_argument("--comp-cmd", action="append", default=[])
    ap.add_argument("--rem-cmd", action="append", default=[])
    ap.add_argument("--comp-pre", action="append", default=[])
    ap.add_argument("--rem-pre", action="append", default=[])
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    comp, rem = Shell(a.comp), Shell(a.remote)
    for arm in a.arm:
        run_arm(comp, rem, arm, a.out, a.tag, a.comp_cmd, a.rem_cmd, a.comp_pre, a.rem_pre)

if __name__ == "__main__":
    main()
