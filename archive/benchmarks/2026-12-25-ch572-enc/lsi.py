import sys,time,re,collections,math
sys.path.insert(0,r"C:\wt_enc\build\bench")
from two import *
c=ch(); c.p.write(b"l"); time.sleep(5); L=[x[1] for x in c.lines]; c.close()
v=[int(x,16) for l in L if "lsi" not in l for x in l.split()]
print(L[-1],len(v)); v=[x for x in v if x<10**6]; m=sum(v)/len(v); sd=(sum((x-m)**2 for x in v)/len(v))**.5
print("period mean %.1f sd %.1f min %d max %d cycles"%(m,sd,min(v),max(v)))
for bits in 1,2,3,4:
    k=collections.Counter(x%(1<<bits) for x in v); p=max(k.values())/len(v); print(bits,"low bits:",dict(sorted(k.items())),"min-entropy %.2f"%-math.log2(p))
d=[b-a for a,b in zip(v,v[1:])]
print("values:",v[:24]); r=sum((a-m)*(b-m) for a,b in zip(v,v[1:]))/len(v)/sd**2; print("lag-1 correlation %.3f"%r)
k=collections.Counter(v); print("distinct",len(k),"most common %.3f"%(k.most_common(1)[0][1]/len(v)))
