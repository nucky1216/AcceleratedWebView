<#
.SYNOPSIS
    从官方源码自主编译启用 H.264 / AAC 专利编解码器 (proprietary_codecs=true) 的 CEF Win64 动态库，
    并自动部署到 Plugins/AcceleratedWebView/Binaries/Win64/CEF128Runtime/ 与重新编译 Host 进程。

.DESCRIPTION
    适用场景：
      - 需要内网/完全自主可控源码构建、不依赖任何第三方预编译包；
      - 或需要指定特定 Chromium/CEF 分支（例如 UE 5.8 同源 branch 6613 / CEF 128，或最新稳定分支）。

    硬件与环境前置条件（Chromium 官方硬性要求）：
      - 磁盘空闲空间：>= 150 GB（强烈建议使用独立短路径目录如 H:\cef_build，避免超过 Windows 260 字符路径限制）；
      - 内存：>= 32 GB RAM；
      - 工具：Git、Python 3、Visual Studio 2022 + Desktop C++ Workload + Windows 10/11 SDK；
      - 网络：可正常访问 https://chromium.googlesource.com 与 https://bitbucket.org。

    如不想等待 2~6 小时源码编译，可直接运行同目录下的 SetupCefRuntime.ps1（默认使用带公开 .args.gn 与 SHA-256 校验的 H.264 CEF 预编译包，1 分钟就绪）。

.EXAMPLE
    .\BuildCefWithH264.ps1 -WorkDir "H:\cef_build" -Branch "6613"
    .\BuildCefWithH264.ps1 -WorkDir "H:\cef_build" -Branch "7871" -DeployToPlugin
#>
[CmdletBinding()]
param(
    [string]$WorkDir = "H:\cef_build",
    [string]$Branch = "6613",
    [switch]$IncludeHevc,
    [switch]$DeployToPlugin,
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"

$PluginRoot = Split-Path -Parent $PSScriptRoot
$RuntimeDir = Join-Path $PluginRoot "Binaries\Win64\CEF128Runtime"
$BuildHostPs1 = Join-Path $PluginRoot "Source\AcceleratedWebViewHost\BuildHost.ps1"

$GnDefines = "is_official_build=true proprietary_codecs=true ffmpeg_branding=Chrome symbol_level=0"
if ($IncludeHevc) {
    $GnDefines += " enable_platform_hevc=true enable_hevc_parser_and_hw_decoder=true"
}

Write-Host "=================================================================" -ForegroundColor Cyan
Write-Host " AcceleratedWebView - Custom CEF H.264 Source Builder (Win64)" -ForegroundColor Cyan
Write-Host "=================================================================" -ForegroundColor Cyan
Write-Host " WorkDir    : $WorkDir"
Write-Host " Branch     : $Branch (6613 = CEF 128 / Chromium 128)"
Write-Host " GN_DEFINES : $GnDefines"
Write-Host "=================================================================" -ForegroundColor Cyan

if ($WorkDir.Length -gt 24) {
    Write-Warning "WorkDir '$WorkDir' is longer than 24 chars; Chromium build strongly recommends a short path such as H:\cef_build to avoid MAX_PATH errors."
}

$DriveLetter = ($WorkDir.Substring(0, 1)).ToUpperInvariant()
$Drive = Get-PSDrive -Name $DriveLetter -ErrorAction SilentlyContinue
if ($Drive) {
    $FreeGB = [math]::Round($Drive.Free / 1GB, 1)
    Write-Host "[Precheck] Drive ${DriveLetter}: free space = $FreeGB GB"
    if ($FreeGB -lt 150) {
        throw "Insufficient disk space on ${DriveLetter}: ($FreeGB GB). Chromium + CEF source build requires at least 150 GB free."
    }
}

$AutomateDir = Join-Path $WorkDir "automate"
$ChromiumGitDir = Join-Path $WorkDir "chromium_git"
$DepotToolsDir = Join-Path $WorkDir "depot_tools"
$AutomateScript = Join-Path $AutomateDir "automate-git.py"

$CmdArgs = @(
    $AutomateScript,
    "--download-dir=$ChromiumGitDir",
    "--depot-tools-dir=$DepotToolsDir",
    "--branch=$Branch",
    "--minimal-distrib",
    "--no-debug-build",
    "--no-debug-tests",
    "--no-release-tests",
    "--x64-build"
)

if ($DryRun) {
    Write-Host "[DryRun] Would set env GN_DEFINES='$GnDefines'" -ForegroundColor Yellow
    Write-Host "[DryRun] Would execute: python $($CmdArgs -join ' ')" -ForegroundColor Yellow
    exit 0
}

New-Item -ItemType Directory -Force -Path $AutomateDir | Out-Null
New-Item -ItemType Directory -Force -Path $ChromiumGitDir | Out-Null

if (-not (Test-Path $AutomateScript)) {
    Write-Host "[1/3] Downloading official CEF automate-git.py ..."
    curl.exe -fL --retry 3 -o $AutomateScript "https://bitbucket.org/chromiumembedded/cef/raw/master/tools/automate/automate-git.py"
    if ($LASTEXITCODE -ne 0) { throw "Failed to download automate-git.py" }
}

$env:GN_DEFINES = $GnDefines
$env:CEF_ARCHIVE_FORMAT = "tar.bz2"
$env:DEPOT_TOOLS_WIN_TOOLCHAIN = "0"

Write-Host "[2/3] Launching CEF automate-git.py (this typically takes 2-6 hours on first run)..." -ForegroundColor Green
& python @CmdArgs
if ($LASTEXITCODE -ne 0) {
    throw "CEF automate-git.py build failed with exit code $LASTEXITCODE"
}

$DistribRoot = Join-Path $ChromiumGitDir "chromium\src\cef\binary_distrib"
$BuiltSdk = Get-ChildItem -Path $DistribRoot -Directory -Filter "cef_binary_*windows64_minimal" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (-not $BuiltSdk) {
    throw "Build completed, but could not locate cef_binary_*windows64_minimal under $DistribRoot"
}

Write-Host "[3/3] Custom H.264 CEF SDK built at: $($BuiltSdk.FullName)" -ForegroundColor Green

if ($DeployToPlugin) {
    Write-Host "[Deploy] Deploying Release + Resources -> $RuntimeDir ..."
    if (Test-Path $RuntimeDir) { Remove-Item -Recurse -Force $RuntimeDir }
    New-Item -ItemType Directory -Force -Path $RuntimeDir | Out-Null
    Copy-Item -Path (Join-Path $BuiltSdk.FullName "Release\*") -Destination $RuntimeDir -Recurse -Force -Exclude "*.lib","bootstrap*.exe"
    Copy-Item -Path (Join-Path $BuiltSdk.FullName "Resources\*") -Destination $RuntimeDir -Recurse -Force

    Write-Host "[Deploy] Rebuilding AcceleratedWebViewHost.exe against newly built H.264 CEF SDK..."
    & $BuildHostPs1 -CefSdkRoot $BuiltSdk.FullName -RebuildWrapper
    if ($LASTEXITCODE -ne 0) {
        throw "BuildHost.ps1 failed against custom H.264 CEF SDK!"
    }
    Write-Host "[Deploy] DONE! Plugin is now powered by your self-compiled H.264 CEF runtime." -ForegroundColor Green
}
