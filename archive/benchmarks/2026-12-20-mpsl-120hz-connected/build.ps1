param([string]$Name, [string]$Conf = '', [string]$Extra = '')
# Build the L15 shifting_rear dual bench image from C:\wt_ec7n into build\<Name>.
. C:\wt_ec7n\scripts\env.ps1 -NcsVersion v3.4.3 | Out-Null
$cf = 'dual.conf;shifting_rear.conf;shifting_ble.conf'
if ($Conf -ne '') { $cf = "$cf;$Conf" }
$bd = "C:\wt_ec7n\build\$Name"
Push-Location C:\ncs\v3.4.3
cmd /c "west -z C:\ncs\v3.4.3\zephyr build -s C:\wt_ec7n\apps\equipment --sysbuild -d $bd -b nrf54l15dk/nrf54l15/cpuapp -p always -- -DRADIANT_BACKEND=nrf `"-Dequipment_EXTRA_CONF_FILE=$cf`" $Extra > C:\wt_ec7n\_ec7n\$Name.build.log 2>&1"
$rc = $LASTEXITCODE
Pop-Location
Get-Content C:\wt_ec7n\_ec7n\$Name.build.log | Select-String "FLASH:|RAM:|error|Error" | Select-Object -Last 8 | % Line
"rc=$rc"
