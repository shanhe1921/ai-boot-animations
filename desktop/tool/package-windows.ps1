# SPDX-License-Identifier: GPL-3.0-only
# Windows 构建与 Inno Setup 安装包打包脚本（x64 / MSVC + Ninja + Qt 6.11 + .NET 10）
# 用法：
#   powershell -ExecutionPolicy Bypass -File desktop\tool\package-windows.ps1
#   powershell -ExecutionPolicy Bypass -File desktop\tool\package-windows.ps1 -StageOnly
#   powershell -ExecutionPolicy Bypass -File desktop\tool\package-windows.ps1 -Clean
[CmdletBinding()]
param(
    [switch]$StageOnly,
    [switch]$Clean,
    [string]$QtRoot = $env:QT_ROOT,
    [string]$DotnetRoot = $env:DOTNET_ROOT,
    [string]$IsccPath = $env:ISCC
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
$env:DOTNET_NOLOGO = '1'

$ToolDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = (Resolve-Path (Join-Path $ToolDir '..\..')).Path
$DesktopDir = Join-Path $Root 'desktop'
$App = 'AuraStage'
$Arch = 'x64'
$BuildDir = Join-Path $Root "build\desktop-win-$Arch"
$ReleaseDir = Join-Path $Root 'build\release'
$StageDir = Join-Path $ReleaseDir "$App-win-$Arch"

function Fail([string]$Message) {
    throw "打包中止：$Message"
}

function Import-VsDevEnv {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) {
        return
    }
    $vswhereCandidates = @(
        "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe",
        "$env:ProgramFiles\Microsoft Visual Studio\Installer\vswhere.exe"
    )
    $vswhere = $vswhereCandidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if (-not $vswhere) {
        Fail '找不到 Visual Studio（缺少 vswhere.exe）。请安装 Visual Studio 2022（含「使用 C++ 的桌面开发」工作负载）或在 x64 Native Tools 命令行中运行。'
    }
    $vsInstall = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
    if (-not $vsInstall) {
        Fail '找不到支持 x64 MSVC 的 Visual Studio 2022 安装，请安装 C++ 桌面开发工具集。'
    }
    $vcvars = Join-Path $vsInstall 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path $vcvars)) {
        Fail "找不到 $vcvars。"
    }
    Write-Host "正在导入 Visual Studio x64 构建环境：$vsInstall …"
    $envLines = & cmd.exe /d /s /c "`"$vcvars`" >nul && set"
    if ($LASTEXITCODE -ne 0) {
        Fail '导入 Visual Studio x64 构建环境失败。'
    }
    foreach ($line in $envLines) {
        $idx = $line.IndexOf('=')
        if ($idx -gt 0) {
            $name = $line.Substring(0, $idx)
            $val = $line.Substring($idx + 1)
            [Environment]::SetEnvironmentVariable($name, $val, 'Process')
        }
    }
    # Add VS-bundled CMake and Ninja to PATH as fallback when not globally installed.
    $vsExtras = @(
        (Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'),
        (Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja')
    )
    foreach ($extra in $vsExtras) {
        if ((Test-Path $extra) -and ($env:Path -notlike "*$extra*")) {
            $env:Path = "$extra;$env:Path"
        }
    }
}

function Find-Qt6Root([string]$Explicit) {
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Explicit) { $candidates.Add($Explicit) }
    foreach ($pattern in @(
        (Join-Path $Root 'build\idea-sdks\qt-6.11.*'),
        'C:\Qt\6.11.*\msvc2022_64',
        'C:\Qt\6.11.*\msvc*_64',
        "$env:USERPROFILE\Qt\6.11.*\msvc2022_64",
        "$env:USERPROFILE\Qt\6.11.*\msvc*_64"
    )) {
        Get-ChildItem -Path $pattern -Directory -ErrorAction SilentlyContinue |
            Sort-Object Name -Descending |
            ForEach-Object { $candidates.Add($_.FullName) }
    }
    foreach ($dir in $candidates) {
        $cfg = Join-Path $dir 'lib\cmake\Qt6\Qt6Config.cmake'
        if (Test-Path $cfg) {
            return (Resolve-Path $dir).Path
        }
    }
    Fail '找不到 Qt 6.11（msvc2022_64）。请安装 Qt 6.11 并设置环境变量 QT_ROOT 或传入 -QtRoot 参数。'
}

function Find-Dotnet10([string]$Explicit) {
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Explicit) { $candidates.Add((Join-Path $Explicit 'dotnet.exe')) }
    $fromPath = Get-Command dotnet.exe -ErrorAction SilentlyContinue
    if ($fromPath) { $candidates.Add($fromPath.Source) }
    $candidates.Add("$env:ProgramFiles\dotnet\dotnet.exe")
    $candidates.Add("$env:USERPROFILE\.dotnet\dotnet.exe")
    foreach ($exe in ($candidates | Select-Object -Unique)) {
        if (-not $exe -or -not (Test-Path $exe)) { continue }
        $sdks = & $exe --list-sdks 2>$null
        if ($LASTEXITCODE -eq 0 -and ($sdks | Where-Object { $_ -match '^10\.' })) {
            return (Resolve-Path $exe).Path
        }
    }
    Fail '找不到 .NET 10 SDK。请安装 .NET 10 SDK 并设置环境变量 DOTNET_ROOT 或传入 -DotnetRoot 参数。'
}

function Find-Iscc([string]$Explicit) {
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Explicit) { $candidates.Add($Explicit) }
    $fromPath = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($fromPath) { $candidates.Add($fromPath.Source) }
    $candidates.Add("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe")
    $candidates.Add("$env:ProgramFiles\Inno Setup 6\ISCC.exe")
    $candidates.Add("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe")
    foreach ($exe in ($candidates | Select-Object -Unique)) {
        if ($exe -and (Test-Path $exe)) {
            return (Resolve-Path $exe).Path
        }
    }
    Fail '找不到 Inno Setup 6（ISCC.exe）。请先安装 Inno Setup 6（例如执行：winget install JRSoftware.InnoSetup），或通过 -IsccPath / 环境变量 ISCC 指定路径。'
}

function Get-ProjectVersion {
    $cmakeFile = Join-Path $DesktopDir 'CMakeLists.txt'
    $content = Get-Content -Path $cmakeFile -Raw -Encoding UTF8
    if ($content -match 'project\([^)]*VERSION\s+([0-9.]+)') {
        return $Matches[1]
    }
    return '0.0.0'
}

Import-VsDevEnv

foreach ($tool in @('cmake', 'ninja', 'git', 'cl')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        Fail "缺少构建工具 $tool，请确认已安装 Visual Studio 2022 C++ 工具集、CMake 3.24+、Ninja 与 Git。"
    }
}

$qt = Find-Qt6Root $QtRoot
$dotnet = Find-Dotnet10 $DotnetRoot
$version = Get-ProjectVersion
$env:Path = "$(Join-Path $qt 'bin');$(Split-Path -Parent $dotnet);$env:Path"

New-Item -ItemType Directory -Force -Path $ReleaseDir | Out-Null
if ($Clean -and (Test-Path $BuildDir)) {
    Write-Host "正在清理构建目录 $BuildDir …"
    Remove-Item -Recurse -Force $BuildDir
}

Write-Host "正在配置 $App（Windows $Arch），Qt 目录为 $qt …"
& cmake -S $DesktopDir -B $BuildDir -G Ninja `
    -DCMAKE_BUILD_TYPE=Release `
    "-DCMAKE_PREFIX_PATH=$qt" `
    "-DQt6_DIR=$(Join-Path $qt 'lib\cmake\Qt6')" `
    "-Ddotnet_sdk:FILEPATH=$dotnet"
if ($LASTEXITCODE -ne 0) { Fail 'CMake 配置失败。' }

& cmake --build $BuildDir --target $App --parallel
if ($LASTEXITCODE -ne 0) { Fail '编译失败。' }

# Deploy into an isolated staging directory before atomically replacing the release folder.
$tmpStage = Join-Path $ReleaseDir ".stage.$([Guid]::NewGuid().ToString('N').Substring(0, 8))"
$backupStage = $null
try {
    Write-Host "正在部署 $App 运行目录 …"
    & cmake --install $BuildDir --config Release --prefix $tmpStage
    if ($LASTEXITCODE -ne 0) { Fail 'CMake 安装部署失败。' }

    $binDir = Join-Path $tmpStage 'bin'
    $requiredFiles = @(
        (Join-Path $binDir "$App.exe"),
        (Join-Path $binDir "SteamWorkshop-$Arch.exe"),
        (Join-Path $binDir 'Qt6Core.dll'),
        (Join-Path $binDir 'Qt6Gui.dll'),
        (Join-Path $binDir 'Qt6Network.dll'),
        (Join-Path $binDir 'Qt6Widgets.dll'),
        (Join-Path $binDir 'assets\LibreBodoni-Italic.ttf'),
        (Join-Path $binDir 'assets\LICENSE')
    )
    foreach ($file in $requiredFiles) {
        if (-not (Test-Path $file)) {
            Fail "部署缺少必要文件：$file"
        }
    }
    $qwindowsCandidates = @(
        (Join-Path $binDir 'plugins\platforms\qwindows.dll'),
        (Join-Path $binDir 'platforms\qwindows.dll'),
        (Join-Path $tmpStage 'plugins\platforms\qwindows.dll')
    )
    if (-not ($qwindowsCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1)) {
        Fail '部署缺少 Qt 平台插件 qwindows.dll，请检查 Qt 部署脚本输出。'
    }

    if (Test-Path $StageDir) {
        $backupStage = Join-Path $ReleaseDir ".previous.$([Guid]::NewGuid().ToString('N').Substring(0, 8))"
        Move-Item -Path $StageDir -Destination $backupStage
    }
    Move-Item -Path $tmpStage -Destination $StageDir
    if ($backupStage -and (Test-Path $backupStage)) {
        Remove-Item -Recurse -Force $backupStage
        $backupStage = $null
    }
} catch {
    if ($backupStage -and (Test-Path $backupStage) -and -not (Test-Path $StageDir)) {
        Move-Item -Path $backupStage -Destination $StageDir -ErrorAction SilentlyContinue
    }
    if (Test-Path $tmpStage) {
        Remove-Item -Recurse -Force $tmpStage -ErrorAction SilentlyContinue
    }
    throw
}

Write-Host "运行目录已就绪：$StageDir"
if ($StageOnly) {
    exit 0
}

$iscc = Find-Iscc $IsccPath
$issFile = Join-Path $ToolDir 'installer-windows.iss'
if (-not (Test-Path $issFile)) {
    Fail "找不到 Inno Setup 配置文件：$issFile"
}
$setupBase = "$App-$version-windows-$Arch-setup"
$setupExe = Join-Path $ReleaseDir "$setupBase.exe"
$licenseFile = Join-Path $Root 'LICENSE'
$iconFile = Join-Path $DesktopDir 'icons\Cat.ico'

Write-Host "正在使用 Inno Setup 生成安装包：$setupBase.exe …"
& $iscc `
    "/DAppVersion=$version" `
    "/DSourceDir=$StageDir" `
    "/DOutputDir=$ReleaseDir" `
    "/DOutputBaseFilename=$setupBase" `
    "/DLicenseFile=$licenseFile" `
    "/DIconFile=$iconFile" `
    $issFile
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $setupExe)) {
    Fail 'Inno Setup 打包失败。'
}

$sizeMB = [Math]::Round((Get-Item $setupExe).Length / 1MB, 2)
Write-Host "Windows 安装包已生成：$setupExe（$sizeMB MB）"
