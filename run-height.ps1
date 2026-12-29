Get-Process MyFinderBattery -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 800
Start-Process -FilePath (Join-Path $env:LOCALAPPDATA 'Programs\MyFinderBatteryWinUI\MyFinderBattery.exe')
