# net.sh <script> args...: a net test against the 5340, with the CH572's console before and after
PY=/c/ncs/toolchains/5f5ef0cea0/opt/bin/python.exe; cd /c/wt_ch572/build/bench; export PYTHONPATH=<folder with bleak>
s=$1; shift; $PY chs.py c >/dev/null; $PY net/$s.py "$@" | grep -v " OK:" > last_$s.txt; grep -c FAILED last_$s.txt; grep -vE "SEND shared: settings index 2|TX_FAILED" last_$s.txt | cut -c1-${W:-200} | tail -60; $PY chs.py s c k
