param(
    [switch]$Show,
    [switch]$NoDismiss
)

$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot 'x64\Release\MyFinderBattery\MyFinderBattery.exe'
if (-not (Test-Path -LiteralPath $exe)) {
    throw 'MyFinderBattery.exe not found. Run build.ps1 first.'
}

$arguments = @()
if ($Show) { $arguments += '--show' }
if ($NoDismiss) { $arguments += '--no-dismiss' }
Start-Process -FilePath $exe -ArgumentList $arguments
