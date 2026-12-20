# SPDX-License-Identifier: Apache-2.0
param([int]$Rounds = 3, [int]$Seconds = 60, [string]$Prefix = 'ab')
# Alternate direct / MPSL-old / MPSL-new on the L15 DK, each arm one Garmin window.
$py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
$arms = [ordered]@{
    direct = 'C:\wt_ecimg\build\ecomp_d2793274\direct\ec_bench_direct_l15_shifting_rear.hex'
    mold   = 'C:\wt_ecimg\build\ecomp_d2793274\mpsl\ec_bench_mpsl_l15_shifting_rear.hex'
    mnew   = 'C:\wt_ec7m\build\mpsl_new\equipment\zephyr\zephyr.hex'
}
Set-Location C:\wt_ec7m
for ($r = 1; $r -le $Rounds; $r++) {
    $order = @($arms.Keys)
    if ($r % 2 -eq 0) { [array]::Reverse($order) }
    foreach ($a in $order) {
        .\scripts\flash_sim_jlink.ps1 -HexPath $arms[$a] -Serial 1057737173 *>&1 | Out-Null
        Start-Sleep -Seconds (6 + (Get-Random -Maximum 5))
        & $py _ec7m\bench.py "${Prefix}_r${r}_$a" $Seconds | Select-Object -First 1
    }
}
