# SPDX-License-Identifier: GPL-3.0-only
# Windows 一键增量编译并启动脚本
# 用法：
#   powershell -ExecutionPolicy Bypass -File desktop\tool\run-windows.ps1
#   powershell -ExecutionPolicy Bypass -File desktop\tool\run-windows.ps1 -NoBuild
#   powershell -ExecutionPolicy Bypass -File desktop\tool\run-windows.ps1 -Quiet
[CmdletBinding()]
param(
    [switch]$NoBuild,
    [switch]$Clean,
    [switch]$Quiet,
    [string]$QtRoot = $env:QT_ROOT,
    [string]$DotnetRoot = $env:DOTNET_ROOT,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$AppArgs
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$ToolDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = (Resolve-Path (Join-Path $ToolDir '..\..')).Path
$App = 'AuraStage'
$ExePath = Join-Path $Root "build\release\$App-win-x64\bin\$App.exe"

if (-not $NoBuild) {
    $pkgScript = Join-Path $ToolDir 'package-windows.ps1'
    $pkgArgs = @{ StageOnly = $true }
    if ($Clean) { $pkgArgs.Clean = $true }
    if ($QtRoot) { $pkgArgs.QtRoot = $QtRoot }
    if ($DotnetRoot) { $pkgArgs.DotnetRoot = $DotnetRoot }
    & $pkgScript @pkgArgs
    if ((Test-Path variable:LASTEXITCODE) -and $LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

if (-not (Test-Path $ExePath)) {
    throw "启动中止：找不到可执行文件 $ExePath，请先去掉 -NoBuild 执行编译。"
}

$launchArgs = New-Object System.Collections.Generic.List[string]
if ($Quiet) { $launchArgs.Add('--quiet') }
if ($AppArgs) {
    foreach ($arg in $AppArgs) { $launchArgs.Add($arg) }
}

Write-Host "正在启动 $ExePath，如旧版仍在托盘运行，请先退出旧版。"
if ($launchArgs.Count -gt 0) {
    Start-Process -FilePath $ExePath -ArgumentList $launchArgs
} else {
    Start-Process -FilePath $ExePath
}
