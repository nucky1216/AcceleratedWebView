<#
.SYNOPSIS
    一键准备 AcceleratedWebView (Win64) 的全部预编译运行依赖：
      1) Binaries/Win64/CEF128Runtime/            (CEF 128 动态库与资源包，332.94 MB)
      2) Binaries/Win64/CEF128Host/AcceleratedWebViewHost.exe (独立 CEF 128 宿主进程，885 KB)

.DESCRIPTION
    本仓库为 100% 纯源码 Git 仓库（Binaries/、Intermediate/、*.exe 全部忽略）。
    拉取代码后直接运行本脚本（无需任何参数）即可自动配置全部 Win64 运行时二进制：
      - CEF 128 Runtime：优先检测本机 UE 5.8 本地复制（0 流量），若无则自动从 GitHub Release (v1.0.0) 下载校验并解压；
      - AcceleratedWebViewHost.exe：默认从 GitHub Release (v1.0.0) 下载校验并解压（也可加 -BuildHostFromSource 直接从源码编译）。

.EXAMPLE
    .\SetupCefRuntime.ps1
    .\SetupCefRuntime.ps1 -PreferDownload
    .\SetupCefRuntime.ps1 -BuildHostFromSource
    .\SetupCefRuntime.ps1 -FromZip "D:\CEF128Runtime-128.4.13-win64.zip" -FromHostZip "D:\AcceleratedWebViewHost-win64.zip"
    .\SetupCefRuntime.ps1 -FromLocalDir "\\Server\Share\CEF128Runtime"
#>
param(
    [string]$FromLocalDir = "",
    [string]$FromZip = "",
    [string]$FromUrl = "",
    [string]$FromHostZip = "",
    [string]$FromHostUrl = "",
    [switch]$PreferDownload,
    [switch]$BuildHostFromSource,
    [switch]$SkipHost,
    [switch]$SkipRuntime,
    [switch]$SkipHashCheck,
    [switch]$Force
)

$ErrorActionPreference = "Stop"

$DefaultRuntimeUrl    = "https://github.com/nucky1216/AcceleratedWebView/releases/download/v1.0.0/CEF128Runtime-128.4.13-win64.zip"
$ExpectedRuntimeSha   = "EE69CF0468479EA78DC603FFD137DAF68CB6D06635738330760959314697ECCF"

$DefaultHostUrl       = "https://github.com/nucky1216/AcceleratedWebView/releases/download/v1.0.0/AcceleratedWebViewHost-win64.zip"
$ExpectedHostSha      = "A2F4D3451CF6343CFFEDA378F2F64B6B91C80794FA6729A40F2FF837A7376ADA"

$PluginRoot    = Split-Path -Parent $PSScriptRoot
$RuntimeDir    = Join-Path $PluginRoot "Binaries\Win64\CEF128Runtime"
$HostDir       = Join-Path $PluginRoot "Binaries\Win64\CEF128Host"
$HostExePath   = Join-Path $HostDir "AcceleratedWebViewHost.exe"
$BuildHostPs1  = Join-Path $PluginRoot "Source\AcceleratedWebViewHost\BuildHost.ps1"

$RequiredRuntimeFiles = @(
    "libcef.dll",
    "chrome_elf.dll",
    "libEGL.dll",
    "libGLESv2.dll",
    "icudtl.dat",
    "resources.pak"
)

function Test-CefRuntimeValid([string]$Dir) {
    if (-not (Test-Path $Dir)) { return $false }
    foreach ($f in $RequiredRuntimeFiles) {
        if (-not (Test-Path (Join-Path $Dir $f))) { return $false }
    }
    return $true
}

function Expand-ZipFast([string]$ZipFile, [string]$DestDir) {
    New-Item -ItemType Directory -Force -Path $DestDir | Out-Null
    if (Get-Command tar.exe -ErrorAction SilentlyContinue) {
        tar.exe -xf $ZipFile -C $DestDir
        if ($LASTEXITCODE -ne 0) {
            throw "tar.exe extraction failed with exit code $LASTEXITCODE"
        }
    } else {
        Expand-Archive -Path $ZipFile -DestinationPath $DestDir -Force
    }
}

function Download-FileFast([string]$Url, [string]$OutFile) {
    Write-Host "[AWV Setup] Downloading: $Url"
    if (Get-Command curl.exe -ErrorAction SilentlyContinue) {
        curl.exe -fL --retry 3 --progress-bar -o $OutFile $Url
        if ($LASTEXITCODE -ne 0) {
            throw "curl.exe download failed with exit code $LASTEXITCODE"
        }
    } else {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $Url -OutFile $OutFile -UseBasicParsing
    }
}

function Verify-Sha256([string]$FilePath, [string]$ExpectedHash) {
    if ($SkipHashCheck) {
        Write-Host "[AWV Setup] Skipping SHA-256 verification (-SkipHashCheck)." -ForegroundColor Yellow
        return
    }
    $Actual = (Get-FileHash -Path $FilePath -Algorithm SHA256).Hash.ToUpperInvariant()
    if ($Actual -ne $ExpectedHash) {
        throw "SHA-256 mismatch for $FilePath!`n  Expected: $ExpectedHash`n  Actual  : $Actual`nPass -SkipHashCheck if using a custom archive."
    }
    Write-Host "[AWV Setup] SHA-256 verified OK: $Actual" -ForegroundColor Cyan
}

# ==============================================================================
# Step 1: CEF 128 Runtime -> Binaries/Win64/CEF128Runtime/
# ==============================================================================
if (-not $SkipRuntime) {
    if ((Test-CefRuntimeValid $RuntimeDir) -and (-not $Force)) {
        Write-Host "[AWV Setup] [1/2] CEF 128 Runtime already valid at: $RuntimeDir" -ForegroundColor Green
    } else {
        if ($Force -and (Test-Path $RuntimeDir)) {
            Remove-Item -Recurse -Force $RuntimeDir
        }
        New-Item -ItemType Directory -Force -Path $RuntimeDir | Out-Null

        if (-not [string]::IsNullOrWhiteSpace($FromLocalDir)) {
            if (-not (Test-Path $FromLocalDir)) { throw "Local directory not found: $FromLocalDir" }
            Write-Host "[AWV Setup] [1/2] Copying CEF 128 Runtime from: $FromLocalDir ..."
            Copy-Item -Path (Join-Path $FromLocalDir "*") -Destination $RuntimeDir -Recurse -Force
        } elseif (-not [string]::IsNullOrWhiteSpace($FromZip)) {
            if (-not (Test-Path $FromZip)) { throw "Zip file not found: $FromZip" }
            Verify-Sha256 $FromZip $ExpectedRuntimeSha
            Write-Host "[AWV Setup] [1/2] Extracting $FromZip -> $RuntimeDir ..."
            Expand-ZipFast $FromZip $RuntimeDir
        } else {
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
                Write-Host "[AWV Setup] [1/2] Found local UE 5.8 CEF 128 Runtime: $FoundLocalUe58"
                Copy-Item -Path (Join-Path $FoundLocalUe58 "*") -Destination $RuntimeDir -Recurse -Force
            } else {
                $DownloadUrl = if (-not [string]::IsNullOrWhiteSpace($FromUrl)) { $FromUrl } else { $DefaultRuntimeUrl }
                $TempZip = Join-Path $env:TEMP ("AWV_CEF128_" + [Guid]::NewGuid().ToString("N") + ".zip")
                try {
                    Write-Host "[AWV Setup] [1/2] Downloading CEF 128 Runtime (~140 MB)..."
                    Download-FileFast $DownloadUrl $TempZip
                    if ([string]::IsNullOrWhiteSpace($FromUrl)) {
                        Verify-Sha256 $TempZip $ExpectedRuntimeSha
                    }
                    Expand-ZipFast $TempZip $RuntimeDir
                } finally {
                    if (Test-Path $TempZip) { Remove-Item -Force $TempZip -ErrorAction SilentlyContinue }
                }
            }
        }

        if (-not (Test-Path (Join-Path $RuntimeDir "libcef.dll"))) {
            $NestedLibCef = Get-ChildItem -Path $RuntimeDir -Recurse -Filter "libcef.dll" -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($NestedLibCef) {
                $NestedRoot = $NestedLibCef.DirectoryName
                Copy-Item -Path (Join-Path $NestedRoot "*") -Destination $RuntimeDir -Recurse -Force
                Remove-Item -Path $NestedRoot -Recurse -Force -ErrorAction SilentlyContinue
            }
        }

        if (-not (Test-CefRuntimeValid $RuntimeDir)) {
            throw "CEF 128 Runtime verification failed! Missing required files in $RuntimeDir."
        }
        $RtFiles = Get-ChildItem -Path $RuntimeDir -Recurse -File
        $RtMB    = [math]::Round((($RtFiles | Measure-Object Length -Sum).Sum / 1MB), 2)
        Write-Host "[AWV Setup] [1/2] OK: CEF 128 Runtime ready ($($RtFiles.Count) files, $RtMB MB)" -ForegroundColor Green
    }
}

# ==============================================================================
# Step 2: AcceleratedWebViewHost.exe -> Binaries/Win64/CEF128Host/
# ==============================================================================
if (-not $SkipHost) {
    if ((Test-Path $HostExePath) -and (-not $Force) -and (-not $BuildHostFromSource)) {
        Write-Host "[AWV Setup] [2/2] AcceleratedWebViewHost.exe already present at: $HostExePath" -ForegroundColor Green
    } else {
        New-Item -ItemType Directory -Force -Path $HostDir | Out-Null

        if ($BuildHostFromSource) {
            Write-Host "[AWV Setup] [2/2] Building AcceleratedWebViewHost.exe from source via BuildHost.ps1..."
            & $BuildHostPs1
            if ($LASTEXITCODE -ne 0) { throw "BuildHost.ps1 failed with exit code $LASTEXITCODE" }
        } elseif (-not [string]::IsNullOrWhiteSpace($FromHostZip)) {
            if (-not (Test-Path $FromHostZip)) { throw "Host zip not found: $FromHostZip" }
            Verify-Sha256 $FromHostZip $ExpectedHostSha
            Write-Host "[AWV Setup] [2/2] Extracting $FromHostZip -> $HostDir ..."
            Expand-ZipFast $FromHostZip $HostDir
        } else {
            $HostUrl = if (-not [string]::IsNullOrWhiteSpace($FromHostUrl)) { $FromHostUrl } else { $DefaultHostUrl }
            $TempHostZip = Join-Path $env:TEMP ("AWV_Host_" + [Guid]::NewGuid().ToString("N") + ".zip")
            try {
                Write-Host "[AWV Setup] [2/2] Downloading AcceleratedWebViewHost.exe (~262 KB)..."
                Download-FileFast $HostUrl $TempHostZip
                if ([string]::IsNullOrWhiteSpace($FromHostUrl)) {
                    Verify-Sha256 $TempHostZip $ExpectedHostSha
                }
                Expand-ZipFast $TempHostZip $HostDir
            } finally {
                if (Test-Path $TempHostZip) { Remove-Item -Force $TempHostZip -ErrorAction SilentlyContinue }
            }
        }

        if (-not (Test-Path $HostExePath)) {
            throw "AcceleratedWebViewHost.exe missing after setup at: $HostExePath"
        }
        $HostKB = [math]::Round(((Get-Item $HostExePath).Length / 1KB), 1)
        Write-Host "[AWV Setup] [2/2] OK: AcceleratedWebViewHost.exe ready ($HostKB KB) at $HostExePath" -ForegroundColor Green
    }
}

Write-Host "[AWV Setup] ALL DEPENDENCIES READY!" -ForegroundColor Green
