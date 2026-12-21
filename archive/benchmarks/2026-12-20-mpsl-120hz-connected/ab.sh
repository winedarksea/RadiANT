# A/B sitting: usage ab.sh <prefix> <rounds>
P=/c/ncs/toolchains/5f5ef0cea0/opt/bin/python.exe
DIRECT='C:\wt_ecimg\build\ecomp_967da687\direct\ec_bench_direct_l15_shifting_rear.hex'
MASTER='C:\wt_ecimg\build\ecomp_967da687\mpsl\ec_bench_mpsl_l15_shifting_rear.hex'
DIAG='C:\wt_ec7n\build\diag\equipment\zephyr\zephyr.hex'
E5='C:\wt_ec7n\build\e5\equipment\zephyr\zephyr.hex'
ARMS=("direct|$DIRECT|" "mpsl_idle|$MASTER|" "mpsl_c15|$MASTER|--ble" "diag_c15|$DIAG|--ble --diag --int 12" "diag_c15_lat1|$DIAG|--ble --diag --int 12 --lat 1" "diag_c15_lat3|$DIAG|--ble --diag --int 12 --lat 3" "diag_c30|$DIAG|--ble --diag --int 24" "diag_c7p5|$DIAG|--ble --diag --int 6" "2m_c15|$E5|--ble --diag --int 12")
cur=""
for r in $(seq 1 $2); do
  if [ $((r % 2)) -eq 0 ]; then idx=$(seq $((${#ARMS[@]}-1)) -1 0); else idx=$(seq 0 $((${#ARMS[@]}-1))); fi
  for i in $idx; do
    IFS='|' read -r name hex args <<< "${ARMS[$i]}"
    if [ "$hex" != "$cur" ]; then
      powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Set-Location C:\wt_ec7n; .\scripts\flash_sim_jlink.ps1 -HexPath $hex -Serial 1057737173 *>&1 | Out-Null"
      cur="$hex"
    fi
    sleep $((6 + RANDOM % 5))
    $P _ec7n/run.py ${1}_r${r}_$name $args --seconds 60 | head -1
  done
done
