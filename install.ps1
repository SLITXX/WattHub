param(
    [switch]$SkipShortcuts,
    [switch]$NoStart
)

$ErrorActionPreference = 'Stop'

$source = Join-Path $PSScriptRoot 'x64\Release\MyFinderBattery'
if (-not (Test-Path -LiteralPath (Join-Path $source 'MyFinderBattery.exe'))) {
    throw 'Build output not found. Run build.ps1 first.'
}

$targetRoot = Join-Path $env:LOCALAPPDATA 'Programs\MyFinderBatteryWinUI'
$startupFolder = [Environment]::GetFolderPath('Startup')
$startupLink = Join-Path $startupFolder 'Watt Hub.lnk'
$legacyStartupLink = Join-Path $startupFolder 'WattHub.lnk'
$oldStartupLink = Join-Path $startupFolder 'MyFinder Battery.lnk'
# 旧品牌快捷方式迁移到 Watt Hub，保留用户已经开启的开机自启。
foreach ($old in @($oldStartupLink, $legacyStartupLink)) {
    if ((Test-Path -LiteralPath $old) -and -not (Test-Path -LiteralPath $startupLink)) {
        Move-Item -LiteralPath $old -Destination $startupLink -Force
    }
    Remove-Item -LiteralPath $old -Force -ErrorAction SilentlyContinue
}
# 保留用户在设置里选的开机自启方式：原来没有启动快捷方式就不要重新创建。
$hadStartup = Test-Path -LiteralPath $startupLink
$running = Get-Process MyFinderBattery -ErrorAction SilentlyContinue
if ($running) {
    $running | Stop-Process -Force
    $running | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
}
Start-Sleep -Milliseconds 300

New-Item -ItemType Directory -Path $targetRoot -Force | Out-Null
& robocopy $source $targetRoot /MIR /XF settings.json battery-history.json /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE)" }

# 运行时不需要的调试符号与 Windows ML/AI 组件（实测移除后应用正常）。
$pdbs = @(Get-ChildItem -LiteralPath $targetRoot -Filter '*.pdb' -File -ErrorAction SilentlyContinue)
foreach ($pdb in $pdbs) {
    if ($null -ne $pdb) {
        Remove-Item -LiteralPath $pdb.FullName -Force -ErrorAction SilentlyContinue
    }
}
Remove-Item -LiteralPath (Join-Path $targetRoot 'engine\research') -Recurse -Force -ErrorAction SilentlyContinue
foreach ($name in @('DirectML.dll', 'onnxruntime.dll')) {
    Remove-Item -LiteralPath (Join-Path $targetRoot $name) -Force -ErrorAction SilentlyContinue
}
$aiFiles = @(Get-ChildItem -LiteralPath $targetRoot -Filter 'Microsoft.Windows.AI.*' -File -ErrorAction SilentlyContinue)
foreach ($aiFile in $aiFiles) {
    if ($null -ne $aiFile) {
        Remove-Item -LiteralPath $aiFile.FullName -Force -ErrorAction SilentlyContinue
    }
}

# 运行时用不到的引擎组件与 WinAppSDK 可选模块（2026-11-10 实测通过）。
$optionalFiles = @(
    'engine\runtime\_ssl.pyd',
    'engine\runtime\libssl-3.dll',
    'engine\runtime\_sqlite3.pyd',
    'engine\runtime\sqlite3.dll',
    'engine\runtime\python.cat',
    'engine\python314._pth.in',
    'engine\upstream-protocols.md',
    'Microsoft.Windows.Search.dll',
    'Microsoft.Windows.Widgets.dll',
    'PerceptiveStreaming.dll',
    'Microsoft.UI.Xaml.Phone.dll',
    'Microsoft.Web.WebView2.Core.dll',
    'Microsoft.Web.WebView2.Core.winmd'
)
foreach ($relative in $optionalFiles) {
    Remove-Item -LiteralPath (Join-Path $targetRoot $relative) -Force -ErrorAction SilentlyContinue
}
Get-ChildItem -LiteralPath (Join-Path $targetRoot 'engine') -Recurse -Directory -Filter '__pycache__' -ErrorAction SilentlyContinue |
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
# WinUI 语言资源只保留中文/英文，其余 80 多个 MUI 目录没有用处。
# 注意：输出目录里带着完整的 MUI 语言集，robocopy /MIR 会把它们全部同步回来，
# 所以每次安装后都必须重新清理一遍，否则安装目录会重新涨到 90 个目录。
$keepDirectories = @('zh-CN', 'en-us', 'en-US', 'Assets', 'engine', 'Microsoft.UI.Xaml')
Get-ChildItem -LiteralPath $targetRoot -Directory -ErrorAction SilentlyContinue |
    Where-Object {
        $_.Name -notin $keepDirectories -and
        $_.Name -match '^[A-Za-z]{2,3}(-[A-Za-z0-9]+)+$'
    } |
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
# WinUI 初始化需要 en-us / zh-CN 的 MUI 资源；镜像后显式补一次，
# 避免目录被留在空状态导致启动时 XAML 初始化直接崩溃。
foreach ($lang in @('en-us', 'zh-CN')) {
    $from = Join-Path $source $lang
    $to = Join-Path $targetRoot $lang
    if (Test-Path -LiteralPath $from) {
        New-Item -ItemType Directory -Path $to -Force | Out-Null
        Copy-Item -Path (Join-Path $from '*') -Destination $to -Recurse -Force
    }
}
Write-Host ('Language directories kept: ' + ((Get-ChildItem -LiteralPath $targetRoot -Directory).Name -join ', '))

if (-not $SkipShortcuts) {
    $exe = Join-Path $targetRoot 'MyFinderBattery.exe'
    $shell = New-Object -ComObject WScript.Shell
    $shortcuts = @(Join-Path ([Environment]::GetFolderPath('Programs')) 'Watt Hub.lnk')
    foreach ($old in @('WattHub.lnk', 'MyFinder Battery.lnk')) {
        Remove-Item -LiteralPath (Join-Path ([Environment]::GetFolderPath('Programs')) $old) -Force -ErrorAction SilentlyContinue
    }
    if ($hadStartup) {
        $shortcuts += $startupLink
    }
    foreach ($shortcutPath in $shortcuts) {
        $link = $shell.CreateShortcut($shortcutPath)
        $link.TargetPath = $exe
        $link.WorkingDirectory = $targetRoot
        $link.IconLocation = "$exe,0"
        $link.Description = 'Watt Hub'
        $link.Save()
    }
    Write-Host "Shortcuts updated."
}

if (-not $NoStart) {
    Start-Process -FilePath (Join-Path $targetRoot 'MyFinderBattery.exe') -WorkingDirectory $targetRoot
}

Write-Host "Installed to $targetRoot"
