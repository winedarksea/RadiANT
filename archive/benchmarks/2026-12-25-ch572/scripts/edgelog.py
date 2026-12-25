# edgelog.py <port> <secs> <out>: log the console with times, ask s every 2 s
import serial,sys,time
s=serial.Serial(sys.argv[1],115200,timeout=0.2); s.dtr=True
end=time.time()+float(sys.argv[2]); nxt=0
with open(sys.argv[3],'a',encoding='utf-8') as f:
    while time.time()<end:
        if time.time()>nxt: s.write(b's\n'); nxt=time.time()+2
        l=s.readline()
        if l: f.write(time.strftime('%H:%M:%S ')+l.decode(errors='replace').rstrip()+'\n'); f.flush()
