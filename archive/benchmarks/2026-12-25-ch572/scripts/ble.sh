# ble.sh [build] -- args for ble2.py
cd /c/wt_ch572
if [ "$1" = b ]; then shift; TAIL=6 bash build/b572.sh spike ble_spike | grep -E "error|warning|RAM"; /c/ncs/toolchains/fd21892d0f/opt/bin/python.exe radiant/port/ch572/flash.py C:/wt_ch572/build/spike/ch572_ble_spike.bin | tail -1; fi
cd build/bench; PYTHONPATH=<folder with bleak> /c/ncs/toolchains/5f5ef0cea0/opt/bin/python.exe ble2.py "$@"
