"""eb.py <image dir> <commands> [secs]: flash an enc_bench image, run the commands, print."""
import sys,time,subprocess
sys.path.insert(0,r"C:\wt_enc\build\bench")
from two import *
subprocess.run([sys.executable,r"C:\wt_enc\radiant\port\ch572\flash.py",sys.argv[1]],check=True)
time.sleep(2); c=ch(); t=float(sys.argv[3]) if len(sys.argv)>3 else 6
for k in sys.argv[2]: c.p.write(k.encode()); time.sleep(t)
print("\n".join(x[1] for x in c.lines)); c.close()
