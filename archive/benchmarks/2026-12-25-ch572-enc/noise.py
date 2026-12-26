"""noise.py <out> stream | restarts <n>: raw samples of the CH572's noise source from enc_bench."""
import sys,time,serial
sys.path.insert(0,r"C:\wt_enc\radiant\port\ch572")
import flash
out,how=sys.argv[1:3]
def port():
    p=flash.wait_console(True,10); s=flash.open_console(p); s.dtr=True; s.set_buffer_size(rx_size=1<<20); return s
if how=="stream":
    s=port(); time.sleep(.3); s.reset_input_buffer(); s.write(b"n"); d=b""; t=time.time(); last=t
    while len(d)<16700*62 and time.time()-last<3:
        x=s.read(65536)
        if x: d+=x; last=time.time()
    n=len(d)//62; bad=[i for i in range(n) if d[62*i]|d[62*i+1]<<8!=i]
    print("%d frames in %.0f s, first out of step %s"%(n,time.time()-t,bad[:1]))
    if not bad and n==16700: open(out,"wb").write(b"".join(d[62*i+2:62*i+62] for i in range(n))[:1000000]); print("written")
else:
    f=open(out,"ab"); k=0; t=time.time()
    while k<int(sys.argv[3]):
        try:
            s=port(); s.reset_input_buffer(); s.write(b"p"); d=b""; e=time.time()+2
            while len(d)<7000 and time.time()<e: d+=s.read(7000-len(d))
            s.write(b"r"); s.flush(); time.sleep(.02)
            try: s.close()
            except Exception: pass
            flash.wait_console(False,3)
            if len(d)==7000: f.write(d); f.flush(); k+=1
            else: print("short",len(d),flush=True)
            if k%50==0: print(k,"%.0f s"%(time.time()-t),flush=True)
        except Exception as x: print("ERR",x,flush=True); time.sleep(1)
