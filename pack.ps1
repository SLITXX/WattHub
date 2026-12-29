# 打包成可直接发给朋友的精简压缩包。
# 用法：.\pack.ps1            （输出到桌面 Watt Hub-x64.zip）
#       .\pack.ps1 -OutputPath "D:\xxx.zip"
#       .\pack.ps1 -StripFont -OutputPath "...\SystemFont.zip"（移除内嵌字体，使用系统字体）
param(
    [string]$OutputPath = (Join-Path ([Environment]::GetFolderPath('Desktop')) 'Watt Hub-x64.zip'),
    [string]$Source = (Join-Path $env:LOCALAPPDATA 'Programs\MyFinderBatteryWinUI'),
    [switch]$StripFont
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath (Join-Path $Source 'MyFinderBattery.exe'))) {
    throw "Source not found: $Source. Run install.ps1 first."
}

$stageRoot = Join-Path $env:TEMP ('mfb-pack-' + [guid]::NewGuid().ToString('N'))
$stage = Join-Path $stageRoot 'Watt Hub-x64'

try {
    New-Item -ItemType Directory -Path $stage -Force | Out-Null
    & robocopy $Source $stage /E /XF settings.json battery-history.json /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE)" }

    # 精简：删调试符号
    Get-ChildItem -LiteralPath $stage -Filter '*.pdb' -File -ErrorAction SilentlyContinue |
        Remove-Item -Force -ErrorAction SilentlyContinue

    # 系统字体版：移除内嵌字体，并让 cleanup 删除旧安装目录里的字体
    if ($StripFont) {
        Remove-Item -LiteralPath (Join-Path $stage 'Assets\Fonts\ChillRoundGothicGSFlexBlack.otf') -Force -ErrorAction SilentlyContinue
    }

    # 精简：只保留中文/英文语言目录
    $keep = @('zh-CN', 'en-us', 'en-US', 'Assets', 'engine', 'Microsoft.UI.Xaml')
    Get-ChildItem -LiteralPath $stage -Directory -ErrorAction SilentlyContinue |
        Where-Object {
            $_.Name -notin $keep -and $_.Name -match '^[A-Za-z]{2,3}(-[A-Za-z0-9]+)+$'
        } |
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue

    # 精简：引擎里的上游文档
    Get-ChildItem -LiteralPath (Join-Path $stage 'engine') -Filter 'upstream-*.md' -File -ErrorAction SilentlyContinue |
        Remove-Item -Force -ErrorAction SilentlyContinue

    # 单独的清理脚本：批处理里直接写正则容易被 cmd 的转义规则破坏，放到 ps1 里更稳。
    $cleanup = @'
$target = Join-Path $env:LOCALAPPDATA "Programs\MyFinderBatteryWinUI"
$keep = @("zh-CN", "en-us", "en-US", "Assets", "engine", "Microsoft.UI.Xaml")
Get-ChildItem -LiteralPath $target -Directory -ErrorAction SilentlyContinue |
    Where-Object {
        $_.Name -notin $keep -and $_.Name -match "^[A-Za-z]{2,3}(-[A-Za-z0-9]+)+$"
    } |
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
Get-ChildItem -LiteralPath $target -Filter "*.pdb" -File -ErrorAction SilentlyContinue |
    Remove-Item -Force -ErrorAction SilentlyContinue
'@
    Set-Content -Path (Join-Path $stage 'cleanup.ps1') -Value $cleanup -Encoding UTF8
    if ($StripFont) {
        Add-Content -Path (Join-Path $stage 'cleanup.ps1') -Encoding UTF8 -Value @'
Remove-Item -LiteralPath (Join-Path $target "Assets\Fonts\ChillRoundGothicGSFlexBlack.otf") -Force -ErrorAction SilentlyContinue
'@
    }

    # 安装脚本：复制后调用 cleanup.ps1，避免覆盖安装时保留旧的 MUI 目录
    $install = @'
@echo off
setlocal
set "SRC=%~dp0"
set "DST=%LOCALAPPDATA%\Programs\MyFinderBatteryWinUI\"
echo Installing Watt Hub...
taskkill /IM MyFinderBattery.exe /F >nul 2>&1
timeout /t 1 /nobreak >nul
robocopy "%SRC%." "%DST%" /E /XF settings.json battery-history.json cleanup.ps1 /NFL /NDL /NJH /NJS /NP >nul
if errorlevel 8 (
  echo Copy failed. Please run this file as your normal user account.
  pause
  exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%SRC%cleanup.ps1"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$ws=New-Object -ComObject WScript.Shell; $exe=Join-Path $env:LOCALAPPDATA 'Programs\MyFinderBatteryWinUI\MyFinderBattery.exe'; $dir=Join-Path ([Environment]::GetFolderPath('Programs')); $p=Join-Path $dir 'Watt Hub.lnk'; $s=$ws.CreateShortcut($p); $s.TargetPath=$exe; $s.WorkingDirectory=(Split-Path $exe); $s.IconLocation=$exe+',0'; $s.Description='Watt Hub'; $s.Save(); Remove-Item -LiteralPath (Join-Path $dir 'WattHub.lnk') -Force -ErrorAction SilentlyContinue"
start "" "%DST%MyFinderBattery.exe"
echo Done. The app is running in the notification area.
pause
'@
    Set-Content -Path (Join-Path $stage 'Install.bat') -Value $install -Encoding ASCII

    if (Test-Path -LiteralPath $OutputPath) {
        Remove-Item -LiteralPath $OutputPath -Force
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::CreateFromDirectory(
        $stage, $OutputPath, [System.IO.Compression.CompressionLevel]::Optimal, $true)

    $info = Get-Item -LiteralPath $OutputPath
    Write-Host ("Packed: {0}  ({1:N1} MB, {2} languages)" -f
        $info.FullName, ($info.Length / 1MB),
        ((Get-ChildItem -LiteralPath $stage -Directory |
            Where-Object { $_.Name -match '^[A-Za-z]{2,3}(-[A-Za-z0-9]+)+$' }).Count))
}
finally {
    if (Test-Path -LiteralPath $stageRoot) {
        Remove-Item -LiteralPath $stageRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
