# P5/P6 bench images (hand west from C:\ncs\v3.4.0). hr_transmitter, lowpower + power_diag_quiet.
param([string[]]$Arms = @('p56_m', 'p56_base', 'p56_h1', 'p56_h2', 'p56_cb', 'p56_all', 'p56_52_m', 'p56_52_cb'))
$ErrorActionPreference = 'Stop'
. C:\wt_bate2\scripts\env.ps1 | Out-Null
$b = 'C:/wt_bate2/build'
$l15 = 'nrf54l15dk/nrf54l15/cpuapp'
$n52 = 'nrf52840dk/nrf52840'
$rows = @{
    'p56_m'     = @{ tree = 'C:\wt_bate2';      board = $l15; frag = '' }
    'p56_base'  = @{ tree = 'C:\wt_bate2_base'; board = $l15; frag = '' }
    'p56_h1'    = @{ tree = 'C:\wt_bate2';      board = $l15; frag = ";$b/p56_h1.conf" }
    'p56_h2'    = @{ tree = 'C:\wt_bate2';      board = $l15; frag = ";$b/p56_h2.conf" }
    'p56_cb'    = @{ tree = 'C:\wt_bate2';      board = $l15; frag = ";$b/p56_cb.conf" }
    'p56_all'   = @{ tree = 'C:\wt_bate2';      board = $l15; frag = ";$b/p56_all.conf" }
    'p56_52_m'  = @{ tree = 'C:\wt_bate2';      board = $n52; frag = '' }
    'p56_52_cb' = @{ tree = 'C:\wt_bate2';      board = $n52; frag = ";$b/p56_cb.conf" }
}
Push-Location C:\ncs\v3.4.0
try {
    foreach ($a in $Arms) {
        $r = $rows[$a]
        $app = "$($r.tree)\radiant\samples\hr_transmitter"
        $d = "C:\wt_bate2\build\$a"
        $log = "C:\wt_bate2\build\$a.log"
        cmd /c "west -z C:\ncs\v3.4.0\zephyr build -s $app -d $d -b $($r.board) -p always -- `"-DEXTRA_CONF_FILE=lowpower.conf;power_diag_quiet.conf$($r.frag)`" > $log 2>&1"
        "=== $a rc=$LASTEXITCODE"
        if ($LASTEXITCODE -ne 0) { Get-Content $log -Tail 30; throw "build $a failed" }
        $cfg = Get-Content "$d\hr_transmitter\zephyr\.config"
        ($cfg | Select-String '^CONFIG_(RADIANT_POWER_DIAG|RADIANT_NRF_LOW_POWER|RADIANT_NRF_LP_CONSTLAT_AT_XOTUNED|RADIANT_NRF_LP_CONSTLAT_GAP|RADIANT_NRF_LP_SHORT_RELEASE|RADIANT_API_IDLE_WAKE_MS)=') -join ' '
        (Get-FileHash "$d\hr_transmitter\zephyr\zephyr.hex" -Algorithm MD5).Hash.Substring(0, 8)
    }
} finally { Pop-Location }
