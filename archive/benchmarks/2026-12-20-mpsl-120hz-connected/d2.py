"""Delta of D2 counters between the eq status commands of a run log."""
import re, sys
f = sys.argv[1]
lines = open(f, encoding="utf-8").read().splitlines()
marks = [i for i, l in enumerate(lines) if ">>> eq status" in l]
a, b = marks[0], marks[-1]
def grab(rng, tag):
    last = None
    for i in rng:
        if tag + " " in lines[i]:
            last = lines[i]
    return last
for tag in ["D2STAT", "D2HI", "D2SL", "D2XT", "D2START", "UNPEND"]:
    x = grab(range(0, a), tag) or grab(range(a, b), tag)
    y = grab(range(0, len(lines)), tag)
    if not x or not y:
        continue
    tx = float(x.split()[0]); ty = float(y.split()[0])
    nx = [int(v) for v in re.findall(r"(?<![\w.-])(\d+)(?![\w.])", x.split(tag, 1)[1])]
    ny = [int(v) for v in re.findall(r"(?<![\w.-])(\d+)(?![\w.])", y.split(tag, 1)[1])]
    print("%s dt=%.1fs" % (tag, ty - tx))
    print("   " + y.split(tag, 1)[1].strip()[:200])
    print("   delta: " + " ".join(str(q - p) for p, q in zip(nx, ny)))
