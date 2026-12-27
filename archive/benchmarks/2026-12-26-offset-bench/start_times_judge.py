import json,random,statistics as st,sys
R=[];blk=-1
for f in sys.argv[1:]:
    for l in open(f):
        r=json.loads(l)
        if "idle" in r: blk+=1; print(blk,r["code"],"answer %.1f ms"%st.mean(x[1] for x in r["idle"])); continue
        r["b"]=blk; R.append(r)
for b in range(blk+1):
    q=[r for r in R if r["b"]==b]; g=[r["gear"]-r["ask"] for r in q]
    print(b,q[0]["code"],"n",len(q),"ran",sum(r["ran"]==1 for r in q),"ask->gear median %.1f max %.1f, over 12: %d"%(st.median(g),max(g),sum(x>12 for x in g)))
R=[r for r in R if r["gear"]-r["ask"]<=12]
def m(q,lo0=8,hi=28,w=2):
    t=float(lo0)
    for lo in range(lo0,hi,w):
        v=[r["seen"] for r in q if lo<=r["gear"]<lo+w]
        t+=w*(1-sum(v)/len(v)) if v else (w if lo<12 else 0)
    return t
def boot(q): return [m([random.choice(q) for _ in q]) for _ in range(3000)]
a=[r for r in R if r["code"]=="off"]; b=[r for r in R if r["code"]=="on"]
for n,q in(("off",a),("on",b)):
    print(n,[(lo,sum(r["seen"] for r in q if lo<=r["gear"]<lo+2),sum(lo<=r["gear"]<lo+2 for r in q)) for lo in range(8,30,2)], "after 24 ms not moving: %d of %d"%(sum(not r["seen"] for r in q if r["gear"]>=24),sum(r["gear"]>=24 for r in q)))
d=sorted(y-x for x,y in zip(boot(a),boot(b)))
print("mean start: old %.1f new %.1f, diff %+.1f ms, 95%% %.1f..%.1f"%(m(a),m(b),m(b)-m(a),d[75],d[2925]))
