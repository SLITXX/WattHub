param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'

$msbuildCandidates = @(
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\amd64\MSBuild.exe',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe',
    'C:\Program Files\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe',
    'C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe',
    'C:\Program Files\Microsoft Visual Studio\2022\Professional\MSBuild\Current\Bin\MSBuild.exe'
)

$msbuild = $msbuildCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $msbuild) {
    throw 'MSBuild.exe not found. Install VS 2022 Build Tools with the C++ workload and Windows SDK.'
}

Push-Location $PSScriptRoot
try {
    & $msbuild '.\MyFinderBattery.vcxproj' '/restore' '/m' '/nologo' "/p:Configuration=$Configuration" '/p:Platform=x64'
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed (exit $LASTEXITCODE)"
    }

    $outputDirectory = Join-Path $PSScriptRoot "x64\$Configuration\MyFinderBattery"
    $engineSource = $env:MYFINDER_ENGINE_SOURCE
    if (-not $engineSource) {
        $vendorEngine = Join-Path $PSScriptRoot 'vendor\engine-1.3.9'
        if (Test-Path -LiteralPath (Join-Path $vendorEngine 'server.py')) {
            $engineSource = $vendorEngine
        }
        else {
            $engineSource = Join-Path $env:LOCALAPPDATA 'Programs\MyFinderDeviceBattery\engine'
        }
    }
    $engineTarget = Join-Path $outputDirectory 'engine'
    if (Test-Path -LiteralPath $engineSource) {
        if (-not (Test-Path -LiteralPath $engineTarget)) {
            Copy-Item -LiteralPath $engineSource -Destination $engineTarget -Recurse -Force
        }
        elseif ((Get-Command robocopy -ErrorAction SilentlyContinue)) {
            & robocopy $engineSource $engineTarget /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
        }
        else {
            Copy-Item -LiteralPath $engineSource -Destination $engineTarget -Recurse -Force
        }
        Write-Host "Engine: $engineTarget"
    }
    else {
        Write-Warning "Device engine not found. Set MYFINDER_ENGINE_SOURCE to the engine folder or install the original app."
    }

    # AppNotificationManager 在自包含部署下还需要 Insights 的资源 DLL。
    # 它随 Windows App Runtime 安装在 SystemApps 里，NuGet 包不带。
    $insightsCandidates = @(
        (Join-Path $env:WINDIR 'SystemApps\Microsoft.WindowsAppRuntime.CBS.2_8wekyb3d8bbwe\Microsoft.WindowsAppRuntime.Insights.Resource.dll'),
        (Join-Path $env:WINDIR 'SystemApps\Microsoft.WindowsAppRuntime.CBS_8wekyb3d8bbwe\Microsoft.WindowsAppRuntime.Insights.Resource.dll'),
        'C:\Program Files\Zen Browser\Microsoft.WindowsAppRuntime.Insights.Resource.dll'
    )
    $insights = $insightsCandidates |
        Where-Object { $_ -and (Test-Path -LiteralPath $_) } |
        Select-Object -First 1
    if ($insights) {
        Copy-Item -LiteralPath $insights -Destination $outputDirectory -Force
        Write-Host "App notifications: $insights"
    }
    else {
        Write-Warning 'Microsoft.WindowsAppRuntime.Insights.Resource.dll not found; Windows toast falls back to tray balloon.'
    }

    # WinUI 应用用动态 CRT：把 x64 VC++ 运行库放到 exe 旁边，
    # 目标机器没装 VC++ Redistributable 也能直接启动。
    $vsRoot = $null
    try {
        $vsRoot = (Get-Item -LiteralPath $msbuild).Directory.Parent.Parent.Parent.Parent.FullName
    }
    catch {
        $vsRoot = $null
    }
    $redistRoot = if ($vsRoot) { Join-Path $vsRoot 'VC\Redist\MSVC' } else { $null }
    if ($redistRoot -and (Test-Path -LiteralPath $redistRoot)) {
        $crt = Get-ChildItem -LiteralPath $redistRoot -Directory |
            Sort-Object Name -Descending |
            ForEach-Object { Join-Path $_.FullName 'x64\Microsoft.VC143.CRT' } |
            Where-Object { Test-Path -LiteralPath $_ } |
            Select-Object -First 1
        if ($crt) {
            Copy-Item -Path (Join-Path $crt '*.dll') -Destination $outputDirectory -Force
            Write-Host "VC runtime: $crt"
        }
    }

    Write-Host "Output: $outputDirectory\MyFinderBattery.exe"
}
finally {
    Pop-Location
}
