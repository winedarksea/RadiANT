"""stk.py <elf>: which functions the deepest use of the CH572's stack went through (an image with the X command)."""
import sys,subprocess,bisect
from two import *
G=r"C:/ncs/toolchains/fd21892d0f/opt/zephyr-sdk/riscv64-zephyr-elf/bin/riscv64-zephyr-elf-"
c=ch(); print(c.cmd("C",.4)[-1][:90]); w=[]
for k in range(100):
    r=[l for l in c.cmd("X "+chr(97+k//16)+chr(97+k%16),.12) if l]
    if not r: break
    w+=[int(x,16) for x in r[-1].split()]
print(c.cmd("X",.3)); c.close()
S=sorted((int(l.split()[0],16),l.split()[2]) for l in subprocess.run([G+"nm",sys.argv[1]],capture_output=True,text=True).stdout.splitlines() if len(l.split())==3 and l.split()[1] in "tT"); A=[a for a,_ in S]
print(len(w)*4,"bytes in use")
for i,v in enumerate(w):
    if 0x2000<=v<0x20000 or 0x20000000<=v<0x20002000:
        k=bisect.bisect_right(A,v)-1
        if 0<v-A[k]<0x800: print(i*4,hex(v),S[k][1],"+%d"%(v-A[k]))
