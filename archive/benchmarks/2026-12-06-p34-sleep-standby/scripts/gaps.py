import sys, datetime
for f in sys.argv[1:]:
    t0=None; ts=[]; pl=[]
    for line in open(f):
        if line.startswith('#'):
            if 'listen_start_unix=' in line: t0=float(line.split('=')[1])
            continue
        p=line.split(); ts.append(float(p[0])); pl.append(p[3])
    L=lambda t: datetime.datetime.fromtimestamp(t0+t).strftime('%H:%M:%S.%f')[:-3]
    print(f, len(ts), 'pkts', L(ts[0]), '..', L(ts[-1]))
    for i in range(1,len(ts)):
        if ts[i]-ts[i-1] > 1.5:
            print(f'  gap {L(ts[i-1])} -> {L(ts[i])}  ({ts[i]-ts[i-1]:.2f} s)  first after: {pl[i]} {pl[i+1] if i+1<len(pl) else ""}')
