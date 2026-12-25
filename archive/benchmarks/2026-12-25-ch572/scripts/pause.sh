# pause.sh <rounds> <secs>: old and new driver in turn, BLE beside the heart rate, with the trace
cd /c/wt_ch572; for r in $(seq $1); do for v in old new; do
/c/ncs/toolchains/fd21892d0f/opt/bin/python.exe radiant/port/ch572/flash.py C:/wt_ch572/build/bench/bt_$v.bin >/dev/null; sleep 45
f=build/bench/pause_$v$r.txt; echo "== $v $r $(date +%T)"; (cd build/bench; PYTHONPATH='C:\Users\Colin\AppData\Local\Temp\claude\s\507659995797\scratchpad\blepkgs' /c/ncs/toolchains/5f5ef0cea0/opt/bin/python.exe trace.py $2 1) > $f 2>&1; grep -E "with BLE|ERR|ch572 ble|why [12]" -A0 $f | cut -c1-420; done; done
