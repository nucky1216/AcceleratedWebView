<#
.SYNOPSIS
    一键准备 AcceleratedWebView 所需的 CEF 128 运行时动态库至 Binaries/Win64/CEF128Runtime/。

.DESCRIPTION
    默认无需任何参数即可一键完成：
      1) 若 Plugins/AcceleratedWebView/Binaries/Win64/CEF128Runtime/ 已就绪，直接校验通过退出；
      2) 若未指定 -PreferDownload 且本机装有 UE 5.8，优先从本机 UE 5.8 毫秒级复制（0 网络流量）；
      3) 否则自动从 GitHub Release (v1.0.0) 下载 CEF128Runtime-128.4.13-win64.zip，做 SHA-256 完整性校验并自动解压。

.EXAMPLE
    .\SetupCefRuntime.ps1
    .\SetupCefRuntime.ps1 -PreferDownload
    .\SetupCefRuntime.ps1 -FromZip "E:\Downloads\CEF128Runtime-128.4.13-win64.zip"
    .\SetupCefRuntime.ps1 -FromLocalDir "\\Server\Share\CEF128Runtime"
    .\SetupCefRuntime.ps1 -FromUrl "https://github.com/nucky1216/AcceleratedWebView/releases/download/v1.0.0/CEF128Runtime-128.4.13-win64.zip"
#>
param(
    [string]$FromLocalDir = "",
    [string]$FromZip = "",
    [string]$FromUrl = "",
    [switch]$PreferDownload,
    [switch]$SkipHashCheck,
    [switch]$Force
)

$ErrorActionPreference = "Stop"

$DefaultReleaseUrl = "https://github.com/nucky1216/AcceleratedWebView/releases/download/v1.0.0/CEF128Runtime-128.4.13-win64.zip"
$ExpectedSha256    = "EE69CF0468479EA78DC603FFD137DAF68CB6D06635738330760959314697ECCF"

$PluginRoot = Split-Path -Parent $PSScriptRoot
$TargetDir  = Join-Path $PluginRoot "Binaries\Win64\CEF128Runtime"
$RequiredFiles = @(
    "libcef.dll",
    "chrome_elf.dll",
    "libEGL.dll",
    "libGLESv2.dll",
    "icudtl.dat",
    "resources.pak"
)

function Test-CefRuntimeValid([string]$Dir) {
    if (-not (Test-Path $Dir)) { return $false }
    foreach ($f in $RequiredFiles) {
        if (-not (Test-Path (Join-Path $Dir $f))) { return $false }
    }
    return $true
}

function Expand-ZipFast([string]$ZipFile, [string]$DestDir) {
    if (Get-Command tar.exe -ErrorAction SilentlyContinue) {
        tar.exe -xf $ZipFile -C $DestDir
        if ($LASTEXITCODE -ne 0) {
            throw "tar.exe extraction failed with exit code $LASTEXITCODE"
        }
    } else {
        Expand-Archive -Path $ZipFile -DestinationPath $DestDir -Force
    }
}

function Verify-ZipSha256([string]$ZipFile) {
    if ($SkipHashCheck) {
        Write-Host "[AWV Setup] Skipping SHA-256 verification (-SkipHashCheck)." -ForegroundColor Yellow
        return
    }
    $Actual = (Get-FileHash -Path $ZipFile -Algorithm SHA256).Hash.ToUpperInvariant()
    if ($Actual -ne $ExpectedSha256) {
        throw "SHA-256 mismatch for $ZipFile!`n  Expected: $ExpectedSha256`n  Actual  : $Actual`nPass -SkipHashCheck if using a custom archive."
    }
    Write-Host "[AWV Setup] SHA-256 verified OK: $Actual" -ForegroundColor Cyan
}

if ((Test-CefRuntimeValid $TargetDir) -and (-not $Force)) {
    Write-Host "[AWV Setup] CEF 128 Runtime already exists and is valid at: $TargetDir" -ForegroundColor Green
    Write-Host "[AWV Setup] Use -Force to reinstall."
    exit 0
}

if ($Force -and (Test-Path $TargetDir)) {
    Remove-Item -Recurse -Force $TargetDir
}
New-Item -ItemType Directory -Force -Path $TargetDir | Out-Null

# 1. Explicit local directory copy
if (-not [string]::IsNullOrWhiteSpace($FromLocalDir)) {
    if (-not (Test-Path $FromLocalDir)) {
        throw "Local directory not found: $FromLocalDir"
    }
    Write-Host "[AWV Setup] Copying CEF 128 Runtime from: $FromLocalDir -> $TargetDir ..."
    Copy-Item -Path (Join-Path $FromLocalDir "*") -Destination $TargetDir -Recurse -Force
}
# 2. Explicit local zip archive
elseif (-not [string]::IsNullOrWhiteSpace($FromZip)) {
    if (-not (Test-Path $FromZip)) {
        throw "Zip file not found: $FromZip"
    }
    Verify-ZipSha256 $FromZip
    Write-Host "[AWV Setup] Extracting $FromZip -> $TargetDir ..."
    Expand-ZipFast $FromZip $TargetDir
}
# 3. Auto-detect local UE 5.8 first (unless -PreferDownload or -FromUrl is set), else download GitHub Release zip
else {
    $FoundLocalUe58 = ""
    if ((-not $PreferDownload) -and [string]::IsNullOrWhiteSpace($FromUrl)) {
        $Candidates = @(
            "F:\UnrealEngine\UE_5.8\Engine\Binaries\ThirdParty\CEF3\Win64\128.4.13+ge76af7e+chromium-128.0.6613.138+v2",
            "C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\ThirdParty\CEF3\Win64\128.4.13+ge76af7e+chromium-128.0.6613.138+v2",
            "D:\UnrealEngine\UE_5.8\Engine\Binaries\ThirdParty\CEF3\Win64\128.4.13+ge76af7e+chromium-128.0.6613.138+v2",
            "E:\UnrealEngine\UE_5.8\Engine\Binaries\ThirdParty\CEF3\Win64\128.4.13+ge76af7e+chromium-128.0.6613.138+v2"
        )
        foreach ($Cand in $Candidates) {
            if (Test-CefRuntimeValid $Cand) {
                $FoundLocalUe58 = $Cand
                break
            }
        }
    }

    if (-not [string]::IsNullOrWhiteSpace($FoundLocalUe58)) {
        Write-Host "[AWV Setup] Found local UE 5.8 CEF 128 Runtime: $FoundLocalUe58"
        Write-Host "[AWV Setup] Copying locally -> $TargetDir ..."
        Copy-Item -Path (Join-Path $FoundLocalUe58 "*") -Destination $TargetDir -Recurse -Force
    } else {
        $DownloadUrl = if (-not [string]::IsNullOrWhiteSpace($FromUrl)) { $FromUrl } else { $DefaultReleaseUrl }
        $TempZip = Join-Path $env:TEMP ("AWV_CEF128_" + [Guid]::NewGuid().ToString("N") + ".zip")
        try {
            Write-Host "[AWV Setup] Downloading CEF 128 Runtime (~140 MB) from:"
            Write-Host "  $DownloadUrl"
            if (Get-Command curl.exe -ErrorAction SilentlyContinue) {
                curl.exe -fL --retry 3 --progress-bar -o $TempZip $DownloadUrl
                if ($LASTEXITCODE -ne 0) {
                    throw "curl.exe download failed with exit code $LASTEXITCODE"
                }
            } else {
                [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
                Invoke-WebRequest -Uri $DownloadUrl -OutFile $TempZip -UseBasicParsing
            }
            if ([string]::IsNullOrWhiteSpace($FromUrl)) {
                Verify-ZipSha256 $TempZip
            }
            Write-Host "[AWV Setup] Extracting archive -> $TargetDir ..."
            Expand-ZipFast $TempZip $TargetDir
        } finally {
            if (Test-Path $TempZip) { Remove-Item -Force $TempZip -ErrorAction SilentlyContinue }
        }
    }
}

# Handle archives that contain a single nested version folder (e.g. 128.4.13+.../libcef.dll)
if (-not (Test-Path (Join-Path $TargetDir "libcef.dll"))) {
    $NestedLibCef = Get-ChildItem -Path $TargetDir -Recurse -Filter "libcef.dll" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($NestedLibCef) {
        $NestedRoot = $NestedLibCef.DirectoryName
        Write-Host "[AWV Setup] Flattening nested archive folder: $NestedRoot ..."
        Copy-Item -Path (Join-Path $NestedRoot "*") -Destination $TargetDir -Recurse -Force
        Remove-Item -Path $NestedRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}

if (-not (Test-CefRuntimeValid $TargetDir)) {
    throw "CEF 128 Runtime verification failed! Missing required files in $TargetDir (expected: $($RequiredFiles -join ', '))."
}

$AllFiles = Get-ChildItem -Path $TargetDir -Recurse -File
$TotalMB  = [math]::Round((($AllFiles | Measure-Object Length -Sum).Sum / 1MB), 2)
Write-Host "[AWV Setup] SUCCESS: CEF 128 Runtime ready ($($AllFiles.Count) files, $TotalMB MB) at $TargetDir" -ForegroundColor Green
