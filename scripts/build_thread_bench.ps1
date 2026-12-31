# SPDX-License-Identifier: Apache-2.0
<#
.SYNOPSIS
    Build the images of docs\evidence\bench\2026-12-31-thread-dongle-runbook.md.

.DESCRIPTION
    new       this checkout: the Matter bridge for the nRF54L15 DK
    old       the same bridge from the commit before ADR 0021 decision 14
    burst     this checkout: the MQTT bridge that controls components (ecomp.conf)
    oldburst  that bridge from the commit before decision 14: the control for bursts
    listener  this checkout: the plain USB dongle for the Feather nRF52840
    lead_a, lead_b   not for a board: a Thread image from before and from after
              ADR 0021 decision 15. If they differ only in the build time, the decision
              is not in it.
    Each bridge says its name and commit in its boot line. Every image is written to -Out
    with its checksum in IMAGES. The checkout must be clean. Older commits are exported
    into build\, so no other worktree is touched.

.PARAMETER Network
    A network.conf (apps\dongle_thread\network.conf.example) for the burst image. Without
    it that image has the fixed bench network and stays detached beside another border
    router. The file holds the network's key: keep it out of git, and the image too.

.EXAMPLE
    .\scripts\build_thread_bench.ps1
    .\scripts\build_thread_bench.ps1 -Only burst -Network C:\private\network.conf
#>
param(
    [string[]]$Only = @('new', 'old', 'burst', 'oldburst', 'listener', 'lead_a', 'lead_b'),
    [string]$Out,
    [string]$Network,
    [string]$NcsVersion = 'v3.4.3',
    [int]$Jobs = 3
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (-not $Out) { $Out = Join-Path $repo 'build\tb' }
if (git -C $repo status --porcelain --untracked-files=no) { throw "$repo is not clean: commit first" }
$head = "$(git -C $repo rev-parse HEAD)".Trim().Substring(0, 8)
. (Join-Path $PSScriptRoot 'env.ps1') -NcsVersion $NcsVersion | Out-Null
$ncs = "C:\ncs\$NcsVersion"
$python = (Get-Command python).Source
$west = (Get-Command west).Source
New-Item -ItemType Directory -Force $Out | Out-Null

$l15 = 'nrf54l15dk/nrf54l15/cpuapp'
$gate = @('CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y', 'CONFIG_ANT_DONGLE_HEALTH_COUNTERS=y')
# Decision 15 needs this option, and no Thread image has it.
$noLead = '# CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD is not set'
$matter = @{ app = 'dongle_thread'; board = $l15; sysbuild = $true; conf = 'thread.conf;matter.conf;health.conf'
    # Discovery then looks for heart-rate straps only, and cannot pick up a real trainer.
    lines = @('CONFIG_ANT_DONGLE_PROFILES_EXTRA=n', 'CONFIG_RADIANT_LOG_LEVEL_INF=y')
    want = $gate + $noLead + @('CONFIG_CHIP=y', 'CONFIG_OPENTHREAD_MTD=y', '# CONFIG_ANT_DONGLE_PROFILES_EXTRA is not set') }
$burstNet = if ($Network) { (Resolve-Path -LiteralPath $Network).Path -replace '\\', '/' } else { 'bench_thread.conf' }
$thread = @{ app = 'dongle_thread'; board = $l15; sysbuild = $false; conf = 'thread.conf'; lines = @(); want = @($noLead) }
$bridge = @{ app = 'dongle_thread'; board = $l15; sysbuild = $false
    conf = "thread.conf;bridge.conf;$burstNet;ecomp.conf;health.conf"; lines = @('CONFIG_RADIANT_LOG_LEVEL_INF=y')
    want = $gate + $noLead + @('CONFIG_RADIANT_GATE_MPSL_EXTEND=y') }
$rows = @(
    $matter + @{ n = 'new'; from = $head }
    $matter + @{ n = 'old'; from = '02123d1a' }     # the parent of 3c7bdf3f, decision 14
    $bridge + @{ n = 'burst'; from = $head }
    $bridge + @{ n = 'oldburst'; from = '02123d1a' }
    @{ n = 'listener'; from = $head; app = 'dongle'; board = 'adafruit_feather_nrf52840/nrf52840/uf2'; sysbuild = $false
        conf = ''; lines = @(); want = @('CONFIG_RADIANT_BACKEND_NRF=y') }
    $thread + @{ n = 'lead_a'; from = 'cebdacdd' }  # the parent of bdb16f1b, decision 15
    $thread + @{ n = 'lead_b'; from = 'bdb16f1b' }
) | Where-Object { $Only -contains $_.n }

function Start-Image($r) {
    $src = $repo
    $lead = $r.n -like 'lead_*'
    if ($r.from -ne $head) {
        # One folder for the lead pair, one after the other: a path in an image must not differ.
        $src = Join-Path $repo $(if ($lead) { 'build\src_lead' } else { "build\src_$($r.from)" })
        if ($lead -and (Test-Path -LiteralPath $src)) { Remove-Item -LiteralPath $src -Recurse -Force }
        if (-not (Test-Path -LiteralPath $src)) {
            New-Item -ItemType Directory -Force $src | Out-Null
            $tar = "$src.tar"
            git -C $repo archive --format=tar -o $tar $r.from
            if ($LASTEXITCODE) { throw "git archive $($r.from) failed" }
            & "$env:SystemRoot\System32\tar.exe" -xf $tar -C $src
            if ($LASTEXITCODE) { throw "tar of $($r.from) failed" }
            Remove-Item -LiteralPath $tar
        }
    }
    $r.dir = Join-Path $repo $(if ($lead) { 'build\tb_lead' } else { "build\tb_$($r.n)" })
    $lines = @($r.lines)
    if ($r.app -eq 'dongle_thread' -and -not $lead) {
        $lines += "CONFIG_NCS_APPLICATION_BOOT_BANNER_STRING=`"tb-$($r.n).$($r.from)`""
    }
    $conf = $r.conf
    if ($lines) {
        $own = Join-Path $Out "$($r.n).conf"
        [IO.File]::WriteAllText($own, ($lines -join "`n") + "`n")
        $conf += ";$($own -replace '\\', '/')"
    }
    $r.lines = $lines
    $line = @('-z', "$ncs\zephyr", 'build', '-s', "$src\apps\$($r.app)", '-d', $r.dir, '-b', $r.board, '-p', 'always')
    $line += if ($r.sysbuild) { '--sysbuild' } else { '--no-sysbuild' }
    $line += @('--', '-DANT_RADIO=core', '-DRADIANT_BACKEND=nrf', "-DWEST_PYTHON=$($python -replace '\\', '/')")
    if ($conf) { $line += "-DEXTRA_CONF_FILE=$conf" }
    if ($r.sysbuild) { $line += '-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf' }
    # cmd keeps west's stderr out of PowerShell's errors
    $bat = Join-Path $Out "$($r.n).cmd"
    $r.log = Join-Path $Out "$($r.n).log"
    $quoted = ($line | ForEach-Object { "`"$_`"" }) -join ' '
    [IO.File]::WriteAllText($bat, "@`"$west`" $quoted > `"$($r.log)`" 2>&1`r`n@exit /b %ERRORLEVEL%`r`n")
    $r.p = Start-Process -FilePath $bat -WorkingDirectory $ncs -PassThru -WindowStyle Hidden
    $null = $r.p.Handle         # else the exit code is lost
}

function Complete-Image($r) {
    $r.p.WaitForExit()
    if ($r.p.ExitCode) { throw "$($r.n): west rc $($r.p.ExitCode), read $($r.log)" }
    $z = Join-Path $r.dir $(if ($r.sysbuild) { "$($r.app)\zephyr" } else { 'zephyr' })
    $config = Get-Content -LiteralPath (Join-Path $z '.config')
    # An option that depends on another may be missing instead of "not set".
    $miss = @(@($r.lines) + $r.want | Where-Object {
        if ($_ -match '^# (CONFIG_\w+) is not set$') { $config -contains "$($Matches[1])=y" }
        elseif ($_ -match '^(CONFIG_\w+)=n$') { $config -contains "$($Matches[1])=y" }
        else { $config -notcontains $_ }
    })
    if ($miss) { throw "$($r.n): .config is not as asked: $($miss -join ', ')" }
    $ext = if ($r.n -eq 'listener') { 'uf2' } elseif ($r.n -like 'lead_*') { 'bin' } else { 'hex' }
    $file = Join-Path $Out "$($r.n).$ext"
    $merged = Join-Path $r.dir 'merged.hex'
    Copy-Item $(if ($ext -eq 'hex' -and (Test-Path -LiteralPath $merged)) { $merged } else { Join-Path $z "zephyr.$ext" }) $file
    $line = "$((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLower())  $($r.n).$ext  $($r.n).$($r.from)"
    $list = Join-Path $Out 'IMAGES'
    $have = @()
    if (Test-Path -LiteralPath $list) {
        $have = @([IO.File]::ReadAllLines($list) | Where-Object { $_ -and ($_ -split '\s+')[1] -ne "$($r.n).$ext" })
    }
    [IO.File]::WriteAllText($list, ((@($have) + $line | Sort-Object { ($_ -split '\s+')[1] }) -join "`n") + "`n")
    Write-Host $line
}

$side = @($rows | Where-Object { $_.n -notlike 'lead_*' })
foreach ($r in $side) {
    while (@($side | Where-Object { $_.p -and -not $_.p.HasExited }).Count -ge $Jobs) { Start-Sleep -Milliseconds 500 }
    Start-Image $r
}
foreach ($r in $side) { Complete-Image $r }
foreach ($r in $rows | Where-Object { $_.n -like 'lead_*' }) { Start-Image $r; Complete-Image $r }
