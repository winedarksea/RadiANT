param($Com, $Uf2, $Label)
$py='C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'; $t='C:\wt_act0b\archive\spikes\act_latency\tools\sh.py'
try { & $py $t $Com "act uf2" 2>$null | Out-Null } catch {}
$d=$null; for ($i=0; $i -lt 40 -and -not $d; $i++) { Start-Sleep -Milliseconds 500; $d = Get-Volume | Where-Object { $_.FileSystemLabel -eq $Label -and $_.DriveLetter } | Select-Object -First 1 }
if (-not $d) { "no drive $Label"; exit 1 }
Copy-Item $Uf2 "$($d.DriveLetter):\" ; "copied $Uf2"
for ($i=0; $i -lt 30; $i++) { Start-Sleep 1; try { $o = & $py $t $Com "act status" 2>$null; if ($o -match 'STATUS') { $o | Select-String STATUS; exit 0 } } catch {} }
"port $Com did not come back"; exit 2
