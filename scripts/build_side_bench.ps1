# SPDX-License-Identifier: Apache-2.0

<#
.SYNOPSIS
    Build the images of the bench sitting of 2026-12-27 (tools\side_bench.py), old and new.

.DESCRIPTION
    docs\evidence\bench\2026-12-27-side-work-runbook.md says what each is for. Each commit
    gets a worktree of its own (C:\wt_sb_old and _new), so no other tree is touched. Up to
    three images are built at once.

    Each image says what it is, by its own name and its commit: "lever_a0.1a2b3c4d" in its shell
    prompt, or as the maker's name of its USB stick. tools\side_bench.py refuses a board that
    says something else. An image whose .config is not what its row says is refused here, and
    IMAGES lists only images of the two commits of this call.

    ASCII only: Windows PowerShell 5.1 reads .ps1 as ANSI without a BOM.

.PARAMETER New
    The commit with all of the side work. It is refused if one of $parts is not in it.
.PARAMETER Old
    The last commit before the three radio changes.
.PARAMETER Only
    A regular expression on the image names. Images that are there already stay.
.PARAMETER DryRun
    Print one line per image and check the files each needs. Builds and writes nothing. The last
    two fields: the image's own Kconfig lines, and all that its .config must have.

.EXAMPLE
    .\scripts\build_side_bench.ps1 -DryRun
    .\scripts\build_side_bench.ps1
    .\scripts\build_side_bench.ps1 -Only '^lever'
#>
[CmdletBinding()]
param(
    [string]$New = 'wip/sp-all',
    [string]$Old = '063d47f0',
    [string]$Only = '.',
    [string]$Out,
    [string]$TreeRoot = 'C:\wt_sb',
    [string]$NcsVersion = 'v3.4.3',
    [ValidateRange(1, 3)][int]$Jobs = 3,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).ProviderPath
if (-not $Out) { $Out = Join-Path $repo 'build\side_bench' }
$ncs = "C:\ncs\$NcsVersion"
$ble = (Join-Path $PSScriptRoot 'bench_ble') -replace '\\', '/'

$feather = 'adafruit_feather_nrf52840/nrf52840/uf2'
$promicro = 'promicro_nrf52840/nrf52840/uf2'
$l15 = 'nrf54l15dk/nrf54l15/cpuapp'
$sense = '-Dremote_EXTRA_DTC_OVERLAY_FILE=boards/sense_wake_nrf54l15dk_nrf54l15_cpuapp.overlay'
$ours = '-DRADIANT_BACKEND=nrf'
$four = 'shift_lever_four_button.conf'
$quiet = 'lowpower.conf;power_diag_quiet.conf'
$count = 'CONFIG_ANT_DONGLE_DIAG=y'        # page 3 of 0xF7

# n: the image. src: which commit. img: the sysbuild image whose conf files these are, or
# nothing: they go to the one there is. set: lines of its own. args: to CMake. want: must be in .config.
$rows = @()
foreach ($src in 'old', 'new') {
    foreach ($b in @{ n = 'feather'; board = $feather; uf2 = ';uf2_reboot.conf' }, @{ n = 'promicro'; board = $promicro; uf2 = '' }) {
        $way = 'CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST=y'     # the board's way back
        $rows += @{ n = "$($b.n)_direct_$src"; src = $src; app = 'dongle'; board = $b.board; ext = 'uf2'; usb = $true
            conf = "diag_counters.conf$($b.uf2)"; args = @('-DANT_RADIO=core', $ours); want = @($way, $count, '# CONFIG_BT is not set') }
        $rows += @{ n = "$($b.n)_ble_$src"; src = $src; app = 'dongle'; board = $b.board; ext = 'uf2'; usb = $true
            conf = "diag_counters.conf$($b.uf2);$ble/bench_ble.conf"
            args = @('-DANT_RADIO=core', $ours, "-DEXTRA_ZEPHYR_MODULES=$ble")
            want = @($way, $count, 'CONFIG_ANT_DONGLE_BLE_LOAD=y', 'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y',
                'CONFIG_RADIANT_GATE_MPSL_EXTEND=y', 'CONFIG_RADIANT_GATE_MPSL_TX_GROW=y',
                'CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD=y', 'CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX=y') }
    }
    $rows += @{ n = "l15_uart_$src"; src = $src; app = 'dongle'; board = $l15; ext = 'hex'; conf = 'diag_counters.conf'
        args = @('-DANT_RADIO=core', $ours); want = @($count, 'CONFIG_ANT_DONGLE_TRANSPORT_UART=y') }
    $rows += @{ n = "ti_$src"; src = $src; app = 'dongle_ti'; board = 'cc26x2r1_launchxl'; ext = 'hex'; conf = 'ti_health.conf;ti_diag.conf'
        args = @('-DANT_RADIO=core', '-DRADIANT_BACKEND=cc26xx', "-DEXTRA_ZEPHYR_MODULES=$($ncs -replace '\\', '/')/modules/hal/ti")
        want = @($count, 'CONFIG_RADIANT_DIAG_COUNTERS=y') }
}
$rows += @{ n = 'light_l15'; src = 'new'; app = 'bike_light'; img = 'bike_light'; board = $l15; ext = 'hex'; prompt = $true; args = @($ours) }
$rows += @{ n = 'light_feather'; src = 'new'; app = 'bike_light'; img = 'bike_light'; board = $feather; ext = 'uf2'; prompt = $true; args = @($ours); want = @('CONFIG_BIKE_LIGHT_UF2_REBOOT=y') }
# The Pro Micro has no button, so each of its images first runs, and is left again, on the Feather:
# side_bench.py takes "front_ant_feather" as the proof for "front_ant_promicro".
$rows += @{ n = 'front_dual_feather'; src = 'new'; app = 'equipment'; img = 'equipment'; board = $feather; ext = 'uf2'; prompt = $true
    conf = 'dual.conf;shifting_front.conf;shifting_ble.conf'; args = @($ours)
    want = @('CONFIG_EQUIPMENT_UF2_REBOOT=y', 'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y') }
foreach ($b in @{ n = 'feather'; board = $feather }, @{ n = 'promicro'; board = $promicro }) {
    $rows += @{ n = "front_ant_$($b.n)"; src = 'new'; app = 'equipment'; img = 'equipment'; board = $b.board; ext = 'uf2'; prompt = $true
        conf = 'ant.conf;shifting_front.conf'; args = @($ours); want = @('CONFIG_EQUIPMENT_UF2_REBOOT=y', '# CONFIG_BT is not set') }
}
$rows += @{ n = 'rear_feather'; src = 'new'; app = 'equipment'; img = 'equipment'; board = $feather; ext = 'uf2'; prompt = $true
    conf = 'ant.conf;shifting_rear.conf'; args = @($ours); want = @('CONFIG_EQUIPMENT_UF2_REBOOT=y') }
$rows += @{ n = 'rear_ble_feather'; src = 'new'; app = 'equipment'; img = 'equipment'; board = $feather; ext = 'uf2'; prompt = $true
    conf = 'dual.conf;shifting_rear.conf;shifting_ble.conf;ble_remote.conf'; args = @($ours); want = @('CONFIG_EQUIPMENT_UF2_REBOOT=y') }
foreach ($l in @{ n = 'lever_a'; c = $four; s = @() }, @{ n = 'lever_a0'; c = $four; s = @('CONFIG_REMOTE_LINGER_MS=0') },
    @{ n = 'lever_b'; c = "$four;$quiet;console_on.conf"; s = @(); w = @('CONFIG_REMOTE_BATTERY=y') },
    @{ n = 'lever_b0'; c = "$four;$quiet;console_on.conf"; s = @('CONFIG_REMOTE_LINGER_MS=0'); w = @('CONFIG_REMOTE_BATTERY=y') },
    @{ n = 'lever_quiet'; c = "$four;$quiet"; s = @(); w = @('CONFIG_REMOTE_BATTERY=y', 'CONFIG_RADIANT_POWER_DIAG=y'); mute = $true },
    @{ n = 'lever_ble'; c = 'shift_lever_ble.conf;lowpower.conf;console_on.conf'; s = @('CONFIG_REMOTE_BLE_IDLE_S=30'); w = @('CONFIG_REMOTE_BATTERY=y'); null = $true }) {
    $arg = @($(if ($l.null) { '-DRADIANT_BACKEND=null' } else { $ours }))
    if ($l.w) { $arg += $sense }
    $rows += @{ n = $l.n; src = 'new'; app = 'remote'; img = 'remote'; board = $l15; ext = 'hex'; prompt = -not $l.mute
        conf = $l.c; set = $l.s; args = $arg; want = @($l.w); elf = $l.mute }
}
$rows += @{ n = 'matter_fault'; src = 'new'; app = 'dongle_thread'; board = $l15; ext = 'hex'; conf = 'thread.conf;matter.conf;bench_br_clear_fault.conf'
    set = @('CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT=2'); args = @('-DANT_RADIO=core', $ours, '-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf') }

$commits = @{}
foreach ($p in @('old', $Old), @('new', $New)) {
    $commits[$p[0]] = "$(git -C $repo rev-parse --verify "$($p[1])^{commit}")".Trim()
    if (-not $commits[$p[0]]) { throw "no commit $($p[1])" }
}
# What the checks need of the new commit. The battery lever shows by its files, further down.
$parts = [ordered]@{ 'a51968aa' = 'the three radio changes (wip/sp-radio)'; '8405b99b' = 'the UART and the fault mode (wip/sp-small)'
    'dd28f15b' = 'the clocks that time a press (wip/sp-offset)' }
foreach ($c in $parts.Keys) {
    git -C $repo merge-base --is-ancestor $c $commits.new
    if ($LASTEXITCODE) {
        $why = "$New does not have $c, $($parts[$c])"
        if ($DryRun) { Write-Warning $why } else { throw "$why. Merge it first." }
    }
}

$names = @($rows | ForEach-Object { $_.n } | Where-Object { $_ -match $Only })
if (-not $names) { throw "no image matches '$Only'" }
$trees = @{}
foreach ($src in @($rows | Where-Object { $names -contains $_.n } | ForEach-Object { $_.src } | Sort-Object -Unique)) {
    $trees[$src] = "${TreeRoot}_$src"
    if ($DryRun) { continue }
    if (-not (Test-Path -LiteralPath $trees[$src])) {
        $ErrorActionPreference = 'Continue'
        git -C $repo worktree add --detach $trees[$src] $commits[$src] *> $null
        $ErrorActionPreference = 'Stop'
        if ($LASTEXITCODE) { throw "no worktree $($trees[$src])" }
    }
    if ("$(git -C $trees[$src] rev-parse HEAD)".Trim() -ne $commits[$src] -or (git -C $trees[$src] status --porcelain)) {
        throw "$($trees[$src]) is not a clean checkout of $($commits[$src]): remove that worktree first"
    }
}

if (-not $DryRun) { New-Item -ItemType Directory -Force $Out | Out-Null }
$todo = @()
foreach ($r in $rows) {
    if ($names -notcontains $r.n) { continue }
    $label = "$($r.n).$($commits[$r.src].Substring(0, 8))"
    $app = "apps/$($r.app)"
    # The last conf file wins: this one names the image.
    $lines = @($r.set | Where-Object { $_ })
    if ($r.prompt) { $lines += "CONFIG_SHELL_PROMPT_UART=`"${label}:~`$ `"", 'CONFIG_SHELL_PROMPT_BUFF_SIZE=40' }     # 20 is too short
    if ($r.usb) { $lines += "CONFIG_ANT_DONGLE_USB_MANUFACTURER=`"$label`"" }
    $conf = @($r.conf -split ';' | Where-Object { $_ })
    foreach ($f in $conf + @($r.args | Where-Object { $_ -match '_FILE=' } | ForEach-Object { ($_ -split '=', 2)[1] })) {
        if ([IO.Path]::IsPathRooted($f)) { if (-not (Test-Path -LiteralPath $f)) { throw "$($r.n): no $f" } }
        elseif (-not (git -C $repo ls-tree $commits[$r.src] -- "$app/$f")) { throw "$($r.n): no $app/$f in $label" }
    }
    $own = (Join-Path $Out "$($r.n).conf")
    if ($lines) {
        if (-not $DryRun) { [IO.File]::WriteAllText($own, ($lines -join "`n") + "`n") }
        $conf += $own -replace '\\', '/'
    }
    $pre = if ($r.img) { "$($r.img)_" } else { '' }
    $dir = "$($trees[$r.src])\build\$($r.n)"
    $west = @('-z', "$ncs\zephyr", 'build', '-s', "$($trees[$r.src])\apps\$($r.app)", '-d', $dir, '-b', $r.board, '-p', 'always', '--sysbuild', '--') + $r.args
    if ($conf) { $west += "-D${pre}EXTRA_CONF_FILE=$($conf -join ';')" }
    $backend = if ($r.args -contains '-DRADIANT_BACKEND=null') { 'NULL' } elseif ($r.app -eq 'dongle_ti') { 'CC26XX' } else { 'NRF' }
    $want = @($lines) + @($r.want | Where-Object { $_ }) + "CONFIG_RADIANT_BACKEND_$backend=y"
    if ($DryRun) { "$($r.n)|$label|$($r.board)|$app|$(($west -join ' ') -replace '^.*? -- ', '')|$($lines -join ' ; ')|$($want -join ' ; ')"; continue }
    $todo += @{ r = $r; dir = $dir; west = $west; label = $label; want = $want; log = (Join-Path $Out "$($r.n).log"); file = (Join-Path $Out "$($r.n).$($r.ext)") }
}
if ($DryRun) { return }

. (Join-Path $PSScriptRoot 'env.ps1') -NcsVersion $NcsVersion | Out-Null
$py = "-DWEST_PYTHON=$((Get-Command python).Source -replace '\\', '/')"
$westExe = (Get-Command west).Source
$failed = @()

function Complete-Image($t) {
    $r = $t.r
    $z = Join-Path $t.dir "$($r.app)\zephyr"
    if ($t.p.ExitCode -ne 0) { return "west rc $($t.p.ExitCode)" }
    $config = Get-Content -LiteralPath (Join-Path $z '.config')
    $miss = @($t.want | Where-Object { $config -notcontains $_ })
    if ($miss) { return ".config lacks: $($miss -join ', ')" }
    $merged = Join-Path $t.dir 'merged.hex'
    $from = if ($r.ext -eq 'hex' -and (Test-Path -LiteralPath $merged)) { $merged } else { Join-Path $z "zephyr.$($r.ext)" }
    Copy-Item $from $t.file
    if ($r.elf) { Copy-Item (Join-Path $z 'zephyr.elf') (Join-Path $Out "$($r.n).elf") }
    [IO.File]::WriteAllText("$($t.file).label", $t.label)
}

$left = [Collections.Queue]::new()
foreach ($t in $todo) {
    $was = "$($t.file).label"
    if ((Test-Path -LiteralPath $t.file) -and (Test-Path -LiteralPath $was) -and [IO.File]::ReadAllText($was) -eq $t.label) { Write-Host "have  $($t.r.n)"; continue }
    Remove-Item -LiteralPath $t.file, $was -ErrorAction Ignore
    $left.Enqueue($t)
}
$running = @()
while ($left.Count -or $running) {
    while ($left.Count -and $running.Count -lt $Jobs) {
        $t = $left.Dequeue()
        # A response of its own per image: cmd keeps west's stderr out of PowerShell's errors.
        $quoted = (@($t.west) + $py | ForEach-Object { "`"$_`"" }) -join ' '
        $bat = Join-Path $Out "$($t.r.n).cmd"
        [IO.File]::WriteAllText($bat, "@`"$westExe`" $quoted > `"$($t.log)`" 2>&1`r`n@exit /b %ERRORLEVEL%`r`n")
        $t.p = Start-Process -FilePath $bat -WorkingDirectory $ncs -PassThru -WindowStyle Hidden
        $null = $t.p.Handle     # else the exit code is lost
        $running += $t
    }
    Start-Sleep -Milliseconds 500
    foreach ($t in @($running | Where-Object { $_.p.HasExited })) {
        $running = @($running | Where-Object { $_ -ne $t })
        $why = Complete-Image $t
        if ($why) { $failed += "$($t.r.n): $why (read $($t.log))"; Write-Host "FAIL  $($t.r.n): $why" }
        else { Write-Host "built $($t.r.n)  $($t.label)" }
    }
}
foreach ($src in $trees.Keys) {
    if (git -C $trees[$src] status --porcelain) { $failed += "$($trees[$src]) changed during the build" }
}
# With -Only the folder can still hold images of an earlier commit: a sitting never mixes them.
$have = @(foreach ($r in $rows) {
    $f = Join-Path $Out "$($r.n).$($r.ext)"
    $want = "$($r.n).$($commits[$r.src].Substring(0, 8))"
    if ((Test-Path -LiteralPath $f) -and (Test-Path -LiteralPath "$f.label")) {
        $is = [IO.File]::ReadAllText("$f.label")
        if ($is -eq $want) { "$((Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash.ToLower())  $($r.n).$($r.ext)  $is" }
        else { Write-Warning "left out: $($r.n).$($r.ext) is $is, not $want. Build it again." }
    }
})
[IO.File]::WriteAllText((Join-Path $Out 'IMAGES'), ($have -join "`n") + "`n")
Write-Host "$($have.Count) of $($rows.Count) images in $Out"
if ($failed) { throw "$($failed.Count) image(s) failed:`n$($failed -join "`n")" }
