# SPDX-License-Identifier: Apache-2.0
<#
.SYNOPSIS
    Build the two images of one arm of tools\first_press_bench.py from this checkout.

.DESCRIPTION
    -Arm old: a checkout of wip/rr-c1-old, which has the time stamps and not the fix. -Arm new:
    of the commit to be tested. Each image says its name and its commit in its shell's prompt, and is written
    to -Out with its checksum in IMAGES; the other arm's lines there stay. So both arms go to
    the same -Out, from two checkouts. The checkout must be clean.
    Boards: the lever for the nRF54L15 DK, the rear gear changer for the Feather nRF52840.
    docs\evidence\bench\2026-12-29-first-press-runbook.md has the exact lines.

.EXAMPLE
    .\scripts\build_first_press.ps1 -Arm new -Out C:\images
#>
param(
    [Parameter(Mandatory)][ValidateSet('old', 'new')][string]$Arm,
    [Parameter(Mandatory)][string]$Out,
    [string]$NcsVersion = 'v3.4.3'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if (git -C $repo status --porcelain --untracked-files=no) { throw "$repo is not clean: commit first" }
$commit = "$(git -C $repo rev-parse HEAD)".Trim().Substring(0, 8)
. (Join-Path $PSScriptRoot 'env.ps1') -NcsVersion $NcsVersion | Out-Null
$ncs = "C:\ncs\$NcsVersion"
$py = "-DWEST_PYTHON=$((Get-Command python).Source -replace '\\', '/')"
$west = (Get-Command west).Source
New-Item -ItemType Directory -Force $Out | Out-Null

$rows = @(
    @{ n = 'lever'; app = 'remote'; board = 'nrf54l15dk/nrf54l15/cpuapp'; ext = 'hex'
        conf = 'shift_lever_ble.conf;lowpower.conf;console_on.conf'; set = 'CONFIG_REMOTE_BLE_TIMES=y'
        args = @('-DRADIANT_BACKEND=null', '-Dremote_EXTRA_DTC_OVERLAY_FILE=boards/sense_wake_nrf54l15dk_nrf54l15_cpuapp.overlay')
        want = @('CONFIG_REMOTE_BATTERY=y', 'CONFIG_REMOTE_BLE_IDLE_S=1200', 'CONFIG_BT_CTLR_PRIVACY=y') },
    @{ n = 'rear'; app = 'equipment'; board = 'adafruit_feather_nrf52840/nrf52840/uf2'; ext = 'uf2'
        conf = 'dual.conf;shifting_rear.conf;shifting_ble.conf;ble_remote.conf'; set = 'CONFIG_EQUIPMENT_BLE_REMOTE_TIMES=y'
        args = @('-DRADIANT_BACKEND=nrf')
        want = @('CONFIG_EQUIPMENT_UF2_REBOOT=y', 'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y') }
)
foreach ($r in $rows) {
    $name = "$($r.n)_$Arm"
    $lines = @($r.set, "CONFIG_SHELL_PROMPT_UART=`"$name.${commit}:~`$ `"", 'CONFIG_SHELL_PROMPT_BUFF_SIZE=40')
    $own = Join-Path $Out "$name.conf"
    [IO.File]::WriteAllText($own, ($lines -join "`n") + "`n")
    $dir = Join-Path $repo "build\fp_$name"
    $line = @('-z', "$ncs\zephyr", 'build', '-s', "$repo\apps\$($r.app)", '-d', $dir, '-b', $r.board, '-p', 'always', '--sysbuild', '--') +
        $r.args + "-D$($r.app)_EXTRA_CONF_FILE=$($r.conf);$($own -replace '\\', '/')" + $py
    # cmd keeps west's stderr out of PowerShell's errors
    $bat = Join-Path $Out "$name.cmd"
    $log = Join-Path $Out "$name.log"
    $quoted = ($line | ForEach-Object { "`"$_`"" }) -join ' '
    [IO.File]::WriteAllText($bat, "@`"$west`" $quoted > `"$log`" 2>&1`r`n@exit /b %ERRORLEVEL%`r`n")
    $r.p = Start-Process -FilePath $bat -WorkingDirectory $ncs -PassThru -WindowStyle Hidden
    $null = $r.p.Handle         # else the exit code is lost
    $r.name = $name; $r.dir = $dir; $r.lines = $lines; $r.log = $log
}
$have = @()
$list = Join-Path $Out 'IMAGES'
if (Test-Path -LiteralPath $list) { $have = @([IO.File]::ReadAllLines($list) | Where-Object { $_ -and $_ -notmatch "_$Arm\." }) }
foreach ($r in $rows) {
    $r.p.WaitForExit()
    if ($r.p.ExitCode) { throw "$($r.name): west rc $($r.p.ExitCode), read $($r.log)" }
    $z = Join-Path $r.dir "$($r.app)\zephyr"
    $config = Get-Content -LiteralPath (Join-Path $z '.config')
    $miss = @($r.lines + $r.want | Where-Object { $config -notcontains $_ })
    if ($miss) { throw "$($r.name): .config lacks $($miss -join ', ')" }
    $file = Join-Path $Out "$($r.name).$($r.ext)"
    $merged = Join-Path $r.dir 'merged.hex'
    Copy-Item $(if ($r.ext -eq 'hex' -and (Test-Path -LiteralPath $merged)) { $merged } else { Join-Path $z "zephyr.$($r.ext)" }) $file
    $have += "$((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLower())  $($r.name).$($r.ext)  $($r.name).$commit"
    Write-Host "built $($r.name).$($r.ext)  $commit"
}
[IO.File]::WriteAllText($list, ($have -join "`n") + "`n")
