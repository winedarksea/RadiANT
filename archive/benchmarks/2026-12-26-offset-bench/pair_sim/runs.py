"""runs.py <tag>: the times from the press to the start of the shift, 4 runs of each code and radio"""
import random,subprocess,sys,re
from concurrent.futures import ThreadPoolExecutor
t0=sys.argv[1]; b="bld_"+t0; e=lambda n:f"{b}/{n}/zephyr/zephyr.exe"
P="app_"+t0+"/radiant/tests/pair_eq/pair.py"
def one(j):
    code,radio,seed=j
    o=f"out_{t0}_{code}{radio}{seed}.log"
    a=["nice","python3",P,e(f"rear_{code}{radio}"),e(f"front_{code}{radio}"),e(f"lever_{code}"),"L_CTRL=0","L_JOIN=3000000",
       f"L_PRESS={9000000+seed*1234}",f"L_PRESS_EVERY={700000+seed*1301}","END=250000000",f"SEED={seed}","LOSS=50","REPORT=20000000"]
    if radio=="m": a+=["MPSL=1","R_BLE_EVERY=23117","R_BLE=3500","F_BLE_EVERY=23117","F_BLE=3500","RUN=16"]
    with open(o,"w") as f: subprocess.run(a,stdout=f,stderr=subprocess.STDOUT,timeout=1500)
jobs=[(c,r,s) for s in (1,2,3,4) for r in "dm" for c in ("off","on")]
with ThreadPoolExecutor(6) as ex: list(ex.map(one,jobs))
def took(t):
    ev=sorted((int(x),w,k) for w,x,k in re.findall(r"^([RFL]) (\d+) us (press|shift)",t,re.M))
    out=[];p=None;lost=0
    for x,w,k in ev:
        if k=="press":
            if p is not None: lost+=1
            p=x
        elif w=="R" and p is not None: out.append((x-p)/1000); p=None
    return out,lost
for r in "dm":
    both=[]
    for c in ("off","on"):
        T=[];L=0;cnt=[]
        for s in (1,2,3,4):
            t=open(f"out_{t0}_{c}{r}{s}.log",errors="replace").read(); a,l=took(t); T+=a; L+=l
            m=re.findall(r"R (\d+) COUNT next_slot (\d+) offset (\d+) on_slot (\d+)",t); cnt.append(m[-1] if m else None)
        T.sort(); n=len(T); q=lambda p:T[min(n-1,int(p*n))]
        print(r,c,"n",n,"lost",L,"mean %.2f P50 %.2f P90 %.2f P95 %.2f P99 %.2f max %.1f"%(sum(T)/n,q(.5),q(.9),q(.95),q(.99),T[-1]),cnt[0])
        both.append(T)
    g=random.Random(1); p95=lambda v: sorted(v)[int(.95*len(v))]
    d=sorted(p95(g.choices(both[1],k=len(both[1])))-p95(g.choices(both[0],k=len(both[0]))) for _ in range(2000))
    print(r,"P95, new less old: %.1f, 95 %% interval %.1f to %.1f"%(p95(both[1])-p95(both[0]),d[50],d[1949]))
print("SIM_DONE")
