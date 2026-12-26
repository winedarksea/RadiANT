"""ent.py <r7.bin> <outdir>: restarts x 7000 samples to NIST's input files, and simple figures."""
import sys,collections,math
d=open(sys.argv[1],"rb").read(); n=len(d)//7000; rows=[d[7000*i:7000*i+7000] for i in range(n)]
def h(x): return -math.log2(max(collections.Counter(x).values())/len(x))
r=sorted(h(x) for x in rows); print(n,"restarts; most common value per row min %.2f median %.2f max %.2f bits"%(r[0],r[n//2],r[-1]))
def markov(x):
    # over the low nibble pairs: most likely 2-step transition
    c=collections.Counter(zip(x,x[1:])); f=collections.Counter(x[:-1]); return -math.log2(max(v/f[a] for (a,b),v in c.items() if f[a]>200))
m=sorted(markov(x) for x in rows); print("likeliest next value given this one, per row min %.2f median %.2f"%(m[0],m[n//2]))
run=max(max(len(list(g)) for _,g in __import__("itertools").groupby(x)) for x in rows); print("longest run",run)
s=0
for x in rows:
    for w in range(0,7000-511,512): s=max(s,x[w:w+512].count(x[w]))
print("most alike in 512:",s)
c1=collections.Counter(x[0] for x in rows); print("first sample over restarts %.2f"%h([x[0] for x in rows]))
if n>=1000:
    open(sys.argv[2]+"/seq.bin","wb").write(b"".join(rows)[:1000000]); open(sys.argv[2]+"/rst.bin","wb").write(b"".join(x[:1000] for x in rows[:1000]))
