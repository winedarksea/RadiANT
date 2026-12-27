# SPDX-License-Identifier: Apache-2.0

<#
.SYNOPSIS
    Build every image of the timing offset's bench run, from one commit.

.DESCRIPTION
    docs\evidence\bench\2026-12-26-timing-offset-runbook.md. Eleven images: the rear
    gear changer (Feather), the front one (Pro Micro) and the lever (nRF54L15 DK),
    each without (off) and with (on) CONFIG_RADIANT_FAST_SLOT_OFFSET, the two gear
    changers for the direct radio and beside Bluetooth (MPSL); and the neighbour's
    gear changer (nRF5340 DK, network core), which turns the offset on at run time.

    Each image carries its own name in its shell prompt, "on.m.1a2b3c4d:~$ ": code,
    radio, commit. tools\offset_bench.py reads it and refuses boards that do not
    belong together.

    A tree with changes, or with a new file git does not know, is refused: the name
    would be a lie. So is an image whose
    .config is not what its name says.

    ASCII only: Windows PowerShell 5.1 reads .ps1 as ANSI without a BOM.

.PARAMETER Only
    A regular expression on the image names, to build some again. Images of the same
    commit that are there already stay.

.EXAMPLE
    .\scripts\build_offset_bench.ps1
    .\scripts\build_offset_bench.ps1 -Only 'rear_.*_on'
#>
[CmdletBinding()]
param([string]$Only = '.', [string]$NcsVersion = 'v3.4.3')

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).ProviderPath
. (Join-Path $PSScriptRoot 'env.ps1') -NcsVersion $NcsVersion | Out-Null
$ncs = "C:\ncs\$NcsVersion"

$dirty = git -C $repo status --porcelain --untracked-files=all
if ($dirty) { throw "The tree has changes. Commit them first:`n$($dirty -join "`n")" }
$commit = (git -C $repo rev-parse HEAD).Trim()
$sha = $commit.Substring(0, 8)

$feather = 'adafruit_feather_nrf52840/nrf52840/uf2'
$promicro = 'promicro_nrf52840/nrf52840/uf2'
$rear = 'shifting_rear_link.conf;shifting_button_pair.conf;shifting_leader.conf'
$front = 'shifting_front_link.conf;shifting_button_pair.conf'
$uf2 = 'CONFIG_EQUIPMENT_UF2_REBOOT=y'
$rearSet = @($uf2, 'CONFIG_EQUIPMENT_SHIFTING_PAIR_PROX_BIN=0')

$sets = @(
    @{ n = 'rear_direct'; radio = 'd'; app = 'apps\equipment'; image = 'equipment'; board = $feather; ext = 'uf2'
       conf = "ant.conf;shifting_rear.conf;$rear"; set = $rearSet }
    @{ n = 'rear_mpsl'; radio = 'm'; app = 'apps\equipment'; image = 'equipment'; board = $feather; ext = 'uf2'
       conf = "dual.conf;shifting_rear.conf;shifting_ble.conf;$rear;ble_remote.conf"; set = $rearSet }
    @{ n = 'front_direct'; radio = 'd'; app = 'apps\equipment'; image = 'equipment'; board = $promicro; ext = 'uf2'
       conf = "ant.conf;shifting_front.conf;$front"; set = @($uf2) }
    @{ n = 'front_mpsl'; radio = 'm'; app = 'apps\equipment'; image = 'equipment'; board = $promicro; ext = 'uf2'
       conf = "dual.conf;shifting_front.conf;shifting_ble.conf;$front"; set = @($uf2) }
    @{ n = 'lever'; radio = 'x'; app = 'apps\remote'; image = 'remote'; board = 'nrf54l15dk/nrf54l15/cpuapp'
       ext = 'hex'; conf = 'shift_lever_four_button.conf'; set = @() }
)
$todo = @()
foreach ($s in $sets) {
    foreach ($code in 'off', 'on') {
        $t = $s.Clone()
        $t.n = "$($s.n)_$code"
        $t.label = "$code.$($s.radio).$sha"
        $t.offset = if ($code -eq 'on') { 'CONFIG_RADIANT_FAST_SLOT_OFFSET=y' } else { 'CONFIG_RADIANT_FAST_SLOT_OFFSET=n' }
        $todo += $t
    }
}
$todo += @{ n = 'near'; radio = 'x'; app = 'archive\spikes\act_latency'; image = $null
    board = 'nrf5340dk/nrf5340/cpunet'; ext = 'hex'; conf = 'component.conf;offset.conf'; set = @()
    label = "near.x.$sha"; offset = 'CONFIG_RADIANT_FAST_SLOT_OFFSET=y' }

$out = Join-Path $repo "build\offset_bench\$sha"
New-Item -ItemType Directory -Force $out | Out-Null
$failed = @()
Push-Location $ncs
try {
    foreach ($t in $todo) {
        if ($t.n -notmatch $Only) { continue }
        # The last conf file wins, so this one names the image and sets the option.
        $own = Join-Path $out "$($t.n).conf"
        $lines = @("CONFIG_SHELL_PROMPT_UART=`"$($t.label):~`$ `"", $t.offset) + $t.set
        [IO.File]::WriteAllText($own, ($lines -join "`n") + "`n")
        $dir = Join-Path $repo "build\ob\$($t.n)"
        $extra = "$($t.conf);$($own -replace '\\', '/')"
        $west = @('-z', "$ncs\zephyr", 'build', '-s', (Join-Path $repo $t.app), '-d', $dir, '-b', $t.board, '-p', 'always')
        $py = "-DWEST_PYTHON=$((Get-Command python).Source -replace '\\', '/')"
        if ($t.image) {
            $west += @('--sysbuild', '--', '-DRADIANT_BACKEND=nrf', $py, "-D$($t.image)_EXTRA_CONF_FILE=$extra")
            $z = Join-Path $dir "$($t.image)\zephyr"
        } else {
            $west += @('--no-sysbuild', '--', '-DRADIANT_BACKEND=nrf', $py, "-DEXTRA_CONF_FILE=$extra")
            $z = Join-Path $dir 'zephyr'
        }
        $log = Join-Path $out "$($t.n).log"
        # Windows PowerShell turns a program's stderr into errors, so not with Stop.
        $ErrorActionPreference = 'Continue'
        & west @west *> $log
        $rc = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        $why = $null
        if ($rc -ne 0) { $why = "west rc $rc" }
        else {
            $config = Get-Content -LiteralPath (Join-Path $z '.config')
            $want = @('CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_KERNEL_SHELL=y', $lines[0]) + $t.set
            $want += if ($t.offset.EndsWith('=y')) { $t.offset } else { '# CONFIG_RADIANT_FAST_SLOT_OFFSET is not set' }
            if ($t.image) { $want += if ($t.radio -eq 'm') { 'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y' } else { '# CONFIG_BT is not set' } }
            $miss = @($want | Where-Object { $config -notcontains $_ })
            if ($miss) { $why = ".config lacks: $($miss -join ', ')" }
        }
        if ($why) { $failed += "$($t.n): $why (read $log)"; Write-Host "FAIL  $($t.n): $why"; continue }
        Copy-Item (Join-Path $z "zephyr.$($t.ext)") (Join-Path $out "$($t.n).$($t.ext)")
        Write-Host "built $($t.n)  $($t.label)"
    }
} finally { Pop-Location }

if ((git -C $repo rev-parse HEAD).Trim() -ne $commit -or (git -C $repo status --porcelain --untracked-files=all)) {
    throw 'The tree changed while the images were built: build again.'
}
$have = foreach ($t in $todo) {
    $f = Join-Path $out "$($t.n).$($t.ext)"
    if (Test-Path -LiteralPath $f) {
        "$((Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash.ToLower())  $($t.n).$($t.ext)"
    }
}
[IO.File]::WriteAllText((Join-Path $out 'SHA256SUMS'), ((@($have) -join "`n") + "`n"))
if ($failed) { throw "$($failed.Count) image(s) failed:`n$($failed -join "`n")" }
Write-Host "$(@($have).Count) of $($todo.Count) images of $commit in $out"
