# SPDX-License-Identifier: Apache-2.0

<#
.SYNOPSIS
    Copy the built UF2 image onto the Feather's bootloader volume.

.DESCRIPTION
    Replaces the macOS scripts/flash_uf2.sh. `west flash` is not usable here:
    the uf2 runner dies with "ValueError: uf2 doesn't support --dev-id option".

    Double-tap RESET on the Feather first so FTHR840BOOT mounts. The
    bootloader reboots into the new application as soon as the copy
    completes, which makes the volume vanish mid-write - Copy-Item reporting
    a disconnect at the very end is normal and is treated as success.

    Copy trap (Pro Micro, 2026-11-28): after a 1200-baud touch, a copy can
    report success while the bootloader never takes the image; the board
    then comes back on the OLD application, and CURRENT.UF2 on the next
    bootloader mount proves it. Two guards: the copy goes through
    `cmd /c copy /b` (the method that took when Copy-Item did not), and the
    script fails unless the volume unmounts within -EjectSeconds of the copy
    (the bootloader reboots on a taken image; a volume still mounted means
    nothing was flashed). The unmount is necessary, not sufficient: when the
    image matters, re-enter the bootloader and compare CURRENT.UF2, or check
    the application's own version string after it enumerates.

.PARAMETER Uf2Path
    UF2 image to flash. Defaults to the newest zephyr.uf2 under build\.

.PARAMETER VolumeLabel
    Bootloader volume label. FTHR840BOOT for the Feather nRF52840 Express.

.PARAMETER TimeoutSeconds
    How long to wait for the volume to appear. 0 means do not wait.

.PARAMETER EjectSeconds
    How long the volume may stay mounted after the copy before the flash is
    declared failed.

.NOTES
    Paths never reach cmd's command line. cmd.exe is started with a constant
    command that names the source and target only as %RADIANT_UF2_SRC% and
    %RADIANT_UF2_DST%, set in its environment: cmd expands those in one pass
    before it tokenizes, inside quotes, so a file or folder name holding
    & | < > ^ ( ) % or ! stays data. tools\test_flash_windows.py checks this
    with hostile names.

    TEST ONLY: with $env:UF2_VOLUME set to a directory, that directory stands
    in for the bootloader volume (the same variable flash_uf2.sh reads). It
    counts as mounted while it holds INFO_UF2.TXT, and -VolumeLabel is
    ignored. Leave it unset for a real flash.

    ASCII only: Windows PowerShell 5.1 reads .ps1 as ANSI without a BOM.

.EXAMPLE
    .\scripts\flash_uf2.ps1
    .\scripts\flash_uf2.ps1 -Uf2Path build\stage2\zephyr\zephyr.uf2 -TimeoutSeconds 30
#>
[CmdletBinding()]
param(
    [string]$Uf2Path,
    [string]$VolumeLabel = 'FTHR840BOOT',
    [int]$TimeoutSeconds = 0,
    [int]$EjectSeconds = 15
)

$ErrorActionPreference = 'Stop'

if (-not $Uf2Path) {
    # sysbuild nests the image one level deeper (build\<dir>\radiant_dongle\zephyr\)
    # than a plain application build does, so search rather than hardcode.
    $buildRoot = Join-Path $PSScriptRoot '..\build'
    $candidate = Get-ChildItem -LiteralPath $buildRoot -Filter zephyr.uf2 -Recurse -File -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending |
        Select-Object -First 1

    if (-not $candidate) {
        throw "No zephyr.uf2 found under $buildRoot. Build first (see README.md)."
    }

    $Uf2Path = $candidate.FullName
    Write-Host "Using newest image: $Uf2Path"
}

# -LiteralPath throughout: without it [ and ] in a real file name are
# wildcards and the file looks missing.
if (-not (Test-Path -LiteralPath $Uf2Path -PathType Leaf)) {
    throw "No UF2 image at $Uf2Path. Build first (see README.md)."
}
$Uf2Path = (Resolve-Path -LiteralPath $Uf2Path).ProviderPath

# The mounted volume's root (E:\), or nothing. See the test seam in .NOTES.
function Get-BootVolume {
    param([string]$Label)
    if ($env:UF2_VOLUME) {
        if (Test-Path -LiteralPath (Join-Path $env:UF2_VOLUME 'INFO_UF2.TXT') -PathType Leaf) {
            return $env:UF2_VOLUME
        }
        return
    }
    Get-Volume -FileSystemLabel $Label -ErrorAction SilentlyContinue |
        Where-Object { $_.FileSystemLabel -eq $Label -and $_.DriveLetter } |
        Select-Object -First 1 |
        ForEach-Object { "$($_.DriveLetter):\" }
}

# cmd's `copy /b` with both paths passed through the environment, never on
# its command line: see .NOTES. The command string is a constant. cmd.exe is
# named by its System32 path rather than $env:ComSpec, which the caller's
# environment controls; /d skips AutoRun, /v:off keeps ! literal, /s makes the
# outer quotes the only ones stripped.
function Invoke-CmdCopy {
    param([string]$Source, [string]$Destination)
    foreach ($p in @($Source, $Destination)) {
        # NTFS and FAT cannot hold a double quote in a name, so this never
        # fires on a real path; it keeps the "value stays inside the quotes"
        # invariant from resting on the file system alone.
        if ($p.Contains('"')) {
            throw "Refusing a path containing a double quote: $p"
        }
    }
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = Join-Path $env:SystemRoot 'System32\cmd.exe'
    $psi.Arguments = '/d /v:off /s /c "copy /b "%RADIANT_UF2_SRC%" "%RADIANT_UF2_DST%" >nul"'
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.EnvironmentVariables['RADIANT_UF2_SRC'] = $Source
    $psi.EnvironmentVariables['RADIANT_UF2_DST'] = $Destination
    $proc = [System.Diagnostics.Process]::Start($psi)
    $proc.WaitForExit()
    $proc.ExitCode
}

$volume = Get-BootVolume -Label $VolumeLabel
if (-not $volume -and $TimeoutSeconds -gt 0) {
    Write-Host "Waiting up to $TimeoutSeconds s for $VolumeLabel - double-tap RESET now..."
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while (-not $volume -and (Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 500
        $volume = Get-BootVolume -Label $VolumeLabel
    }
}

if (-not $volume) {
    throw @"
Bootloader volume '$VolumeLabel' is not mounted.
Double-tap RESET on the Feather until it appears, then re-run.
If it never appears, try a different USB cable - some are charge-only.
"@
}

$target = Join-Path $volume (Split-Path $Uf2Path -Leaf)
$sizeKb = [math]::Round((Get-Item -LiteralPath $Uf2Path).Length / 1KB, 1)
Write-Host "Copying $Uf2Path ($sizeKb KB) to $target"

# cmd's binary copy, not Copy-Item: see the copy trap in the help text. Its
# exit code is not trusted either way (the volume can vanish mid-write); the
# unmount below is the check.
$null = Invoke-CmdCopy -Source $Uf2Path -Destination $target

$deadline = (Get-Date).AddSeconds($EjectSeconds)
while ((Get-BootVolume -Label $VolumeLabel) -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 500
}
if (Get-BootVolume -Label $VolumeLabel) {
    throw @"
'$VolumeLabel' is still mounted $EjectSeconds s after the copy: the bootloader did
not take the image (see the copy trap in Get-Help). Nothing was flashed.
"@
}
Write-Host "Volume unmounted after the copy - the bootloader took the image and rebooted."

Write-Host "Flashed. The board should re-enumerate as VID_0FCF&PID_1009 within a few seconds."
Write-Host "Check with: Get-PnpDevice | Where-Object InstanceId -match 'VID_0FCF'"
