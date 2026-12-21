# usage: exp.sh <name> [int]   flash build/<name>, probe + 30 s counters with the link at <int>
P=/c/ncs/toolchains/5f5ef0cea0/opt/bin/python.exe
n=$1; i=${2:-12}
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Set-Location C:\wt_ec7n; .\scripts\flash_sim_jlink.ps1 -HexPath C:\wt_ec7n\build\\$n\equipment\zephyr\zephyr.hex -Serial 1057737173 *>&1 | Out-Null"
sleep $((6 + RANDOM % 5))
$P _ec7n/run.py x_${n}_i$i --ble --diag --int $i --probe --seconds 30 | head -1
$P _ec7n/d2.py _ec7n/out/x_${n}_i$i.log | grep -A2 "D2SL\|D2XT" | grep delta
$P _ec7n/prb.py _ec7n/out/x_${n}_i$i.log 0 | grep -E "^tx|len"
grep -E "phy tx|dle tx|link role" _ec7n/out/x_${n}_i$i.log | tail -3
