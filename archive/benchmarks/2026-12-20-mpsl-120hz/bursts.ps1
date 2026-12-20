# SPDX-License-Identifier: Apache-2.0
param([int]$Rounds = 2, [string]$Prefix = 'in3', [int]$Packets = 3, [string]$MpslHex = 'C:\wt_ecimg\build\ecomp_d2793274\common\ec_bench_common_b0_mpsl_l15.hex')
# Alternate the B0 direct and an MPSL dongle image for the inbound burst arm.
# The MPSL arm's COM11 console is captured beside it (gate counters on a STATS_LOG image).
$py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
$arms = [ordered]@{
    mpsl   = $MpslHex
    direct = 'C:\wt_ecimg\build\ecomp_d2793274\common\ec_bench_common_b0_direct_l15.hex'
}
Set-Location C:\wt_ec7m
for ($r = 1; $r -le $Rounds; $r++) {
    $order = @($arms.Keys)
    if ($r % 2 -eq 0) { [array]::Reverse($order) }
    foreach ($a in $order) {
        .\scripts\flash_sim_jlink.ps1 -HexPath $arms[$a] -Serial 1057737173 -Erase *>&1 | Out-Null
        Start-Sleep -Seconds (4 + (Get-Random -Maximum 4))
        $lc = $null
        if ($a -eq 'mpsl') {
            $lc = Start-Process -FilePath $py -ArgumentList '_ec7m\logcap.py', "_ec7m\out\${Prefix}_r${r}_$a.log", '115' -PassThru -NoNewWindow
        }
        $out = & $py tools\ant_ack_pair.py --master-serial 006 --slave-port COM10 --master-bursts 100 `
            --burst-packets $Packets --json-bursts "_ec7m\out\${Prefix}_r${r}_$a.json" 2>&1
        $line = $out | Select-String "the master was told|slave whole|slave broken" | % { $_.Line.Trim() }
        "${Prefix}_r${r}_$a : $($line -join ' | ')"
        if ($lc) { $lc.WaitForExit(); }
    }
}
