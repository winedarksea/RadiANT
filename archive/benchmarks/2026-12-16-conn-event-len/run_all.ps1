# SPDX-License-Identifier: Apache-2.0
# A-B-B-A over the four images, a fresh flash before each arm. -Bleak is a pip --target dir.
param([string]$Root = 'C:\wt_cel', [Parameter(Mandatory)][string]$Bleak, [string]$Serial = '1057737173',
      [string]$Python = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe', [string]$Out = $PSScriptRoot)
$env:PYTHONPATH = $Bleak
$plan = @(@('t15_75', 1, 480), @('t15_25', 1, 480), @('t15_25', 2, 480), @('t15_75', 2, 480),
          @('t1s_75', 1, 900), @('t1s_25', 1, 900), @('t1s_25', 2, 900), @('t1s_75', 2, 900))
foreach ($p in $plan) {
    # A finished arm is kept, so an interrupted run can be resumed.
    if (Test-Path "$Out\$($p[0])_$($p[1]).json") { "ARM $($p[0]) $($p[1]) kept"; continue }
    $hex = "$Root\build\$($p[0])\treadmill\zephyr\zephyr.hex"
    & "$Root\scripts\flash_sim_jlink.ps1" -HexPath $hex -Serial $Serial | Out-Null
    if ($LASTEXITCODE) { "ARM $($p[0]) $($p[1]) FLASH FAILED"; continue }
    Start-Sleep 5
    & $Python "$PSScriptRoot\run_arm.py" --seconds $p[2] --out "$Out\$($p[0])_$($p[1])"
    "ARM $($p[0]) $($p[1]) exit $LASTEXITCODE"
}
'ALL DONE'
