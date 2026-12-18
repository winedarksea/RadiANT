# The PB-03F light's console: print lines with times, send commands at given times.
#   console.py COM18 SECS [t:cmd ...]     e.g. 10:c 20:s
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pbx import Pb
pb = Pb(sys.argv[1]); secs = float(sys.argv[2])
plan = sorted((float(a.split(":", 1)[0]), a.split(":", 1)[1]) for a in sys.argv[3:])
t0 = time.time()
while time.time() < t0 + secs:
    time.sleep(0.05)
    for t, l in pb.take(): print("%7.3f %s" % (t - t0, l), flush=True)
    while plan and time.time() - t0 >= plan[0][0]:
        c = plan.pop(0)[1]; print("%7.3f >> %s" % (time.time() - t0, c), flush=True); pb.s.write((c + "\r").encode())
pb.stop = True
