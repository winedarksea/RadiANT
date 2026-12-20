# SPDX-License-Identifier: Apache-2.0
param([string]$Name, [string]$Radio = 'dual', [string]$Extra = '')
# Build the L15 shifting_rear bench image from this worktree into build\<Name>.
. C:\wt_ec7m\scripts\env.ps1 -NcsVersion v3.4.3 | Out-Null
$conf = if ($Radio -eq 'dual') { 'dual.conf;shifting_rear.conf;shifting_ble.conf' } else { 'ant.conf;shifting_rear.conf' }
$bd = "C:\wt_ec7m\build\$Name"
Push-Location C:\ncs\v3.4.3
cmd /c "west -z C:\ncs\v3.4.3\zephyr build -s C:\wt_ec7m\apps\equipment --sysbuild -d $bd -b nrf54l15dk/nrf54l15/cpuapp -p always -- -DRADIANT_BACKEND=nrf `"-Dequipment_EXTRA_CONF_FILE=$conf`" $Extra > C:\wt_ec7m\_ec7m\$Name.build.log 2>&1"
$rc = $LASTEXITCODE
Pop-Location
Get-Content C:\wt_ec7m\_ec7m\$Name.build.log | Select-String "FLASH:|RAM:|error|Error" | Select-Object -Last 8 | % Line
"rc=$rc"
