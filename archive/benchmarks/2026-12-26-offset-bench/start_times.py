"""How long one `eq gear` takes on the rear, and the real press-to-gear time from single, randomly timed looks.
looktime.py <off|on> <out.jsonl> [presses]"""
import sys,time,random,json,types,statistics as st
sys.path.insert(0,r"C:\wt_lr_ob\tools")
import offset_bench as ob
code,out=sys.argv[1:3]; n=int(sys.argv[3]) if len(sys.argv)>3 else 90
a=types.SimpleNamespace(images=r"C:\wt_lr_ob\build\offset_bench\22e51d60",out=out,lever_port="COM11",near_port="COM5",lever_jlink="1057737173",stick="006")
rig=ob.Rig(a); rig.stick=object()          # the stick is not needed: never opened
print("flashed",rig.prepare(code,"m")); time.sleep(3)
f=open(out,"a"); rnd=random.Random(time.time())
def ask(who="rear"):
    s=rig.shell[who].s; s.read(s.in_waiting or 1); t0=time.perf_counter(); s.write(b"eq gear\r\n"); s.flush()
    got=b""; tg=None
    while time.perf_counter()-t0<1:
        new=s.read(max(1,s.in_waiting))
        if new:
            got+=new; x=ob.ANSI.sub("",got.decode("utf-8","replace"))
            if tg is None and ob.GEAR.search(x): tg=time.perf_counter()
            b=x.split("\n",1)
            if len(b)>1 and ob.LABEL.search(b[1]) and ob.read_gear(b[1]): break
    return t0,tg,time.perf_counter(),ob.read_gear(x),len(got)
g=ask()[3]; rows=[]
rig.press(ob.control("rear",1,g)); time.sleep(1.5)
L=[]
for _ in range(60):
    t0,tg,t1,_,k=ask(); L.append((1e3*(tg-t0),1e3*(t1-t0),k)); time.sleep(rnd.uniform(.02,.08))
print(code,"idle looks: gear line after %.1f (sd %.1f) ms, whole answer %.1f (sd %.1f) ms, %d bytes"%(st.mean(x[0] for x in L),st.pstdev(x[0] for x in L),st.mean(x[1] for x in L),st.pstdev(x[1] for x in L),L[-1][2]))
f.write(json.dumps({"code":code,"idle":L})+"\n")
for i in range(n):
    g=ask()[3]; time.sleep(rnd.uniform(.1,.2)); d=rnd.uniform(0,.018)
    p=time.perf_counter(); rig.press(ob.control("rear",rnd.choice((1,-1)),g))
    while time.perf_counter()-p<d: pass
    t0,tg,t1,h,_=ask(); end=p+0.75
    seen=ob.begun(g,h)
    time.sleep(max(0,end-time.perf_counter())); z=ask()[3]
    r={"code":code,"ask":1e3*(t0-p),"gear":1e3*(tg-p),"end":1e3*(t1-p),"seen":seen,"ran":ob.executed(g,z)}
    rows.append(r); f.write(json.dumps(r)+"\n")
f.close(); print("ran",sum(r["ran"]==1 for r in rows),"of",n)
for lo in range(0,60,4):
    q=[r["seen"] for r in rows if lo<=r["gear"]<lo+4]
    if q: print("gear line %3d-%3d ms after the press: moving %d of %d"%(lo,lo+4,sum(q),len(q)))
for s in rig.shell.values(): s and s.close()
