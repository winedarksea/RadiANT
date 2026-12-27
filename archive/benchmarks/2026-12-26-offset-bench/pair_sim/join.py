"""join.py <tag>: 40 runs of each code and radio with the first press 2 s after the lever wakes: how many
presses the lever refuses because it has not joined yet (error -107)"""
import subprocess,re,collections,sys
from concurrent.futures import ThreadPoolExecutor
t0=sys.argv[1]; b="bld_"+t0; e=lambda n:f"{b}/{n}/zephyr/zephyr.exe"
P="app_"+t0+"/radiant/tests/pair_eq/pair.py"
def bursts(t):
    """(how often the last frame went, whether an answer with its counter came within 0.35 s) of each burst of the lever that the rear acknowledged to its end"""
    ev=[(int(x),w,c,p) for w,x,c,p in re.findall(r"^([RL]) (\d+) AIR 6737 ctl (\w\w) (\w{16})",t,re.M)]
    ans=[(x,int(p[4:6],16)) for x,w,c,p in ev if w=="R" and p[:2]=="21"]
    out=[];cur=None
    L=[z for z in ev if z[1]=="L"]; R=[z for z in ev if z[1]=="R"]
    i=0
    while i<len(L):
        x,_,c,p=L[i]
        if c=="82" and p[:2]=="20":
            cnt=int(p[6:8],16); j=i+1; last=0; xl=None
            while j<len(L) and L[j][0]-L[j-1][0]<4000 and L[j][2] in("92","a2","b2"):
                if L[j][2] in ("a2",) or (L[j][2]=="b2"): last+=1; xl=L[j][0]
                j+=1
            if last:
                acked=any(0<z[0]-xl<2500 and z[2]=="f2" or 0<z[0]-xl<2500 and z[2]=="e2" for z in R)
                ok=any(xl<a<xl+350000 and n==cnt for a,n in ans)
                out.append((last,acked,ok))
            i=j if j>i+1 else i+1
        else: i+=1
    return out
def one(j):
    code,radio,seed=j
    a=["nice","python3",P,e(f"rear_{code}{radio}"),e(f"front_{code}{radio}"),e(f"lever_{code}"),"L_CTRL=0",f"L_JOIN={3000000+(seed-1)*1237}",
       f"L_PRESS={5000000+seed*1234}","L_PRESS_EVERY=700000","END=20000000",f"SEED={seed}","LOSS=50","REPORT=5000000","V=1"]
    if radio=="m": a+=["MPSL=1","R_BLE_EVERY=23117","R_BLE=3500","F_BLE_EVERY=23117","F_BLE=3500","RUN=16"]
    r=subprocess.run(a,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=500)
    t=r.stdout.decode(errors="replace")
    if t.count("-107")>2 or seed==1: open(f"out_{t0}_join_{code}{radio}{seed}.log","w").write(t)
    return j,t.count("-107"),len(re.findall(r"^L \d+ us press",t,re.M)),len(re.findall(r"^R \d+ us shift",t,re.M)),bursts(t)
jobs=[(c,r,s) for s in range(1,41) for r in "dm" for c in ("off","on")]
with ThreadPoolExecutor(12) as ex: R=list(ex.map(one,jobs))
for r in "dm":
    for c in ("off","on"):
        q=[x for x in R if x[0][0]==c and x[0][1]==r]
        print(r,c,"runs",len(q),"presses",sum(x[2] for x in q),"shifts",sum(x[3] for x in q),"refused",sum(x[1] for x in q),"runs with refused:",[(x[0][2],x[1]) for x in q if x[1]])
        print("   bursts (times the last frame went, acked, answered):",sorted(collections.Counter(z for x in q for z in x[4]).items()))
print("JOIN_DONE")
