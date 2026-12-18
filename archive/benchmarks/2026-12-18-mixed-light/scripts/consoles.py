# consoles.py SECS EVERY [PB_PORT] [Z_PORT] [t:z:cmd|t:p:cmd ...]: log both lights' consoles in one file,
# tagged PB (the PB-03F light, 115200) and Z (the Zephyr bike_light shell on the nRF52 DK VCOM, which needs
# DTR). Every EVERY s it asks PB for c, k, s and Z for `light counts` and `light status`. Extra one-off
# commands go at given times, e.g. 20:z:light counts reset. Times are seconds from the start.
import os, sys, time, threading, serial
SECS, EVERY = float(sys.argv[1]), float(sys.argv[2])
PBP = sys.argv[3] if len(sys.argv) > 3 else "COM18"; ZP = sys.argv[4] if len(sys.argv) > 4 else "COM15"
plan = sorted((float(a.split(":", 2)[0]), a.split(":", 2)[1], a.split(":", 2)[2]) for a in sys.argv[5:])
t0 = time.time(); lk = threading.Lock(); stop = False
def out(tag, l):
    with lk: print("%8.3f %s %s" % (time.time() - t0, tag, l), flush=True)
def port(name, dtr):
    s = serial.Serial(); s.port = name; s.baudrate = 115200; s.timeout = 0.05; s.dtr = dtr; s.rts = False; s.open(); return s
ports = {"p": port(PBP, False), "z": port(ZP, True)}
def pump(tag, s):
    buf = ""
    while not stop:
        d = s.read(4096).decode("latin1")
        if not d: continue
        buf += d; *done, buf = buf.split("\n")
        for l in done:
            l = l.rstrip("\r").replace("\x1b[m", "")
            if l.strip() and not l.strip().startswith("uart:~$") : out(tag, l)
for k, tag in (("p", "PB"), ("z", "Z ")): threading.Thread(target=pump, args=(tag, ports[k]), daemon=True).start()
def send(k, c): out(">>", "%s %s" % (k.upper(), c)); ports[k].write((c + "\r").encode())
nxt = t0 + 1
while time.time() < t0 + SECS:
    time.sleep(0.05)
    while plan and time.time() - t0 >= plan[0][0]:
        _, k, c = plan.pop(0); send(k, c)
    if time.time() >= nxt:
        for k, c in (("p", "c"), ("p", "k"), ("p", "s"), ("z", "light counts"), ("z", "light status")):
            send(k, c); time.sleep(0.25)
        nxt += EVERY
stop = True; time.sleep(0.2)
