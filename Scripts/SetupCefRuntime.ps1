<#
.SYNOPSIS
    一键准备 AcceleratedWebView (Win64) 的全部运行依赖：
      1) Binaries/Win64/CEF128Runtime/                      (CEF 运行时动态库与资源包)
      2) Binaries/Win64/CEF128Host/AcceleratedWebViewHost.exe (独立 CEF 宿主进程)

.DESCRIPTION
    本仓库为 100% 纯源码 Git 仓库（Binaries/、Intermediate/、*.exe 全部忽略）。
    支持两种编解码器配置档案 (-CodecProfile)：

      - H264（默认推荐）：
          自动拉取带公开 .args.gn (proprietary_codecs=true, ffmpeg_branding="Chrome") 与官方 SHA-256 校验的
          CEF 150 (150.0.26+chromium-150.0.7871.323) Windows64 套件，部署至 Binaries/Win64/CEF128Runtime/，
          并自动调用 Source/AcceleratedWebViewHost/BuildHost.ps1 编译与之 100% ABI 匹配的 AcceleratedWebViewHost.exe
          （原生支持 HTML5 <video> 播放本地/网络 H.264 MP4 + awvlocal:// HTTP 206 流式 Range）。

      - OpenSource（无 H.264，轻量兼容 UE 5.8 CEF 128）：
          优先从本机 UE 5.8 本地复制 CEF 128 运行时（0 流量），若无则从本仓库 GitHub Release v1.0.0 下载校验，
          适合仅需 WebM(VP9/AV1) 或纯无专利风险场景。

    如需完全自主从官方源码编译带 H.264 的 CEF 动态库，请运行同目录下的 BuildCefWithH264.ps1。

.EXAMPLE
    .\SetupCefRuntime.ps1
    .\SetupCefRuntime.ps1 -CodecProfile H264 -Force
    .\SetupCefRuntime.ps1 -CodecProfile OpenSource -Force
    .\SetupCefRuntime.ps1 -FromCefSdkArchive "D:\cef_binary_150.0.26_windows64_minimal.tar.bz2" -Force
#>
param(
    [ValidateSet("H264", "OpenSource")]
    [string]$CodecProfile = "H264",
    [string]$FromLocalDir = "",
    [string]$FromZip = "",
    [string]$FromUrl = "",
    [string]$FromCefSdkArchive = "",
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

# --- H.264 / AAC proprietary_codecs=true CEF 150 distribution (transparent CI build with .args.gn & SHA-256) ---
$DefaultH264SdkUrl   = "https://github.com/KodeinKoders/BoCEFwPC/releases/download/150.0.26%2Bg3457369%2Bchromium-150.0.7871.323/cef_binary_150.0.26%2Bg3457369%2Bchromium-150.0.7871.323_windows64_minimal.tar.bz2"
$ExpectedH264SdkSha  = "443FF434D0D277014886F93D5713B4153CE6C842D4285207D528B8C385B5D98C"
$DefaultH264SdkName  = "cef_binary_150.0.26+g3457369+chromium-150.0.7871.323_windows64_minimal"

# --- Open-source CEF 128 distribution (UE 5.8 compatible, VP8/VP9/AV1 only) ---
$DefaultOsRuntimeUrl = "https://github.com/nucky1216/AcceleratedWebView/releases/download/v1.0.0/CEF128Runtime-128.4.13-win64.zip"
$ExpectedOsRuntimeSha = "EE69CF0468479EA78DC603FFD137DAF68CB6D06635738330760959314697ECCF"
$DefaultOsHostUrl    = "https://github.com/nucky1216/AcceleratedWebView/releases/download/v1.0.0/AcceleratedWebViewHost-win64.zip"
$ExpectedOsHostSha   = "A2F4D3451CF6343CFFEDA378F2F64B6B91C80794FA6729A40F2FF837A7376ADA"

$PluginRoot    = Split-Path -Parent $PSScriptRoot
$ProjectRoot   = Resolve-Path (Join-Path $PluginRoot "..\..")
$RuntimeDir    = Join-Path $PluginRoot "Binaries\Win64\CEF128Runtime"
$HostDir       = Join-Path $PluginRoot "Binaries\Win64\CEF128Host"
$HostExePath   = Join-Path $HostDir "AcceleratedWebViewHost.exe"
$BuildHostPs1  = Join-Path $PluginRoot "Source\AcceleratedWebViewHost\BuildHost.ps1"
$SdkCacheRoot  = Join-Path $ProjectRoot "Saved\ThirdPartyCache\CEF150_H264"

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

function Expand-ArchiveFast([string]$ArchiveFile, [string]$DestDir) {
    New-Item -ItemType Directory -Force -Path $DestDir | Out-Null
    $Lower = $ArchiveFile.ToLowerInvariant()
    if ($Lower.EndsWith(".tar.bz2") -or $Lower.EndsWith(".tbz2")) {
        tar.exe -xjf $ArchiveFile -C $DestDir
        if ($LASTEXITCODE -ne 0) { throw "tar.exe -xjf extraction failed ($LASTEXITCODE)" }
    } elseif (Get-Command tar.exe -ErrorAction SilentlyContinue) {
        tar.exe -xf $ArchiveFile -C $DestDir
        if ($LASTEXITCODE -ne 0) { throw "tar.exe -xf extraction failed ($LASTEXITCODE)" }
    } else {
        Expand-Archive -Path $ArchiveFile -DestinationPath $DestDir -Force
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
    if ($SkipHashCheck -or [string]::IsNullOrWhiteSpace($ExpectedHash)) {
        Write-Host "[AWV Setup] Skipping SHA-256 verification." -ForegroundColor Yellow
        return
    }
    $Actual = (Get-FileHash -Path $FilePath -Algorithm SHA256).Hash.ToUpperInvariant()
    if ($Actual -ne $ExpectedHash) {
        throw "SHA-256 mismatch for $FilePath!`n  Expected: $ExpectedHash`n  Actual  : $Actual`nPass -SkipHashCheck if using a custom archive."
    }
    Write-Host "[AWV Setup] SHA-256 verified OK: $Actual" -ForegroundColor Cyan
}

# ==============================================================================
# Profile A: H264 (CEF 150 proprietary_codecs=true + ffmpeg_branding="Chrome")
# ==============================================================================
if ($CodecProfile -eq "H264") {
    Write-Host "[AWV Setup] CodecProfile = H264 (CEF 150 with proprietary_codecs=true / H.264 / AAC)" -ForegroundColor Cyan

    $ExtractedSdkDir = Join-Path $SdkCacheRoot $DefaultH264SdkName
    $NeedSdk = $Force -or ((-not $SkipRuntime) -and (-not (Test-CefRuntimeValid $RuntimeDir))) -or ((-not $SkipHost) -and ((-not (Test-Path $HostExePath)) -or $BuildHostFromSource))

    if ($NeedSdk -and [string]::IsNullOrWhiteSpace($FromLocalDir)) {
        if (-not (Test-Path (Join-Path $ExtractedSdkDir "Release\libcef.dll"))) {
            New-Item -ItemType Directory -Force -Path $SdkCacheRoot | Out-Null
            $ArchivePath = $FromCefSdkArchive
            if ([string]::IsNullOrWhiteSpace($ArchivePath)) {
                $ArchivePath = Join-Path $SdkCacheRoot ($DefaultH264SdkName + ".tar.bz2")
                if (-not (Test-Path $ArchivePath)) {
                    $UrlToGet = if (-not [string]::IsNullOrWhiteSpace($FromUrl)) { $FromUrl } else { $DefaultH264SdkUrl }
                    Write-Host "[AWV Setup] [1/3] Downloading H.264 CEF 150 SDK (~157.5 MB)..."
                    Download-FileFast $UrlToGet $ArchivePath
                } else {
                    Write-Host "[AWV Setup] [1/3] Reusing cached archive: $ArchivePath"
                }
                if ([string]::IsNullOrWhiteSpace($FromUrl)) {
                    Verify-Sha256 $ArchivePath $ExpectedH264SdkSha
                }
            } else {
                if (-not (Test-Path $ArchivePath)) { throw "Archive not found: $ArchivePath" }
            }
            Write-Host "[AWV Setup] [1/3] Extracting CEF SDK archive -> $SdkCacheRoot ..."
            Expand-ArchiveFast $ArchivePath $SdkCacheRoot
            $FoundDir = Get-ChildItem -Path $SdkCacheRoot -Directory -Filter "cef_binary_*windows64*" | Select-Object -First 1
            if ($FoundDir) { $ExtractedSdkDir = $FoundDir.FullName }
        } else {
            Write-Host "[AWV Setup] [1/3] Reusing extracted H.264 CEF SDK: $ExtractedSdkDir" -ForegroundColor Green
        }
    }

    if (-not $SkipRuntime) {
        if ((Test-CefRuntimeValid $RuntimeDir) -and (-not $Force)) {
            Write-Host "[AWV Setup] [2/3] CEF Runtime already valid at: $RuntimeDir (use -Force to replace)" -ForegroundColor Green
        } else {
            if (Test-Path $RuntimeDir) { Remove-Item -Recurse -Force $RuntimeDir }
            New-Item -ItemType Directory -Force -Path $RuntimeDir | Out-Null
            if (-not [string]::IsNullOrWhiteSpace($FromLocalDir)) {
                Copy-Item -Path (Join-Path $FromLocalDir "*") -Destination $RuntimeDir -Recurse -Force
            } else {
                Write-Host "[AWV Setup] [2/3] Deploying H.264 CEF Runtime (Release + Resources) -> $RuntimeDir ..."
                Copy-Item -Path (Join-Path $ExtractedSdkDir "Release\*") -Destination $RuntimeDir -Recurse -Force -Exclude "*.lib","bootstrap*.exe"
                Copy-Item -Path (Join-Path $ExtractedSdkDir "Resources\*") -Destination $RuntimeDir -Recurse -Force
            }
            if (-not (Test-CefRuntimeValid $RuntimeDir)) {
                throw "H.264 CEF Runtime verification failed in $RuntimeDir!"
            }
            $RtFiles = Get-ChildItem -Path $RuntimeDir -Recurse -File
            $RtMB    = [math]::Round((($RtFiles | Measure-Object Length -Sum).Sum / 1MB), 2)
            Write-Host "[AWV Setup] [2/3] OK: H.264 CEF Runtime ready ($($RtFiles.Count) files, $RtMB MB)" -ForegroundColor Green
        }
    }

    if (-not $SkipHost) {
        if ((Test-Path $HostExePath) -and (-not $Force) -and (-not $BuildHostFromSource)) {
            Write-Host "[AWV Setup] [3/3] AcceleratedWebViewHost.exe already present at: $HostExePath" -ForegroundColor Green
        } else {
            New-Item -ItemType Directory -Force -Path $HostDir | Out-Null
            if (-not [string]::IsNullOrWhiteSpace($FromHostZip)) {
                Expand-ArchiveFast $FromHostZip $HostDir
            } elseif (-not [string]::IsNullOrWhiteSpace($FromHostUrl)) {
                $TmpHost = Join-Path $env:TEMP ("AWV_Host_" + [Guid]::NewGuid().ToString("N") + ".zip")
                try {
                    Download-FileFast $FromHostUrl $TmpHost
                    Expand-ArchiveFast $TmpHost $HostDir
                } finally {
                    if (Test-Path $TmpHost) { Remove-Item -Force $TmpHost -ErrorAction SilentlyContinue }
                }
            } else {
                Write-Host "[AWV Setup] [3/3] Building ABI-matched AcceleratedWebViewHost.exe via BuildHost.ps1..."
                & $BuildHostPs1 -CefSdkRoot $ExtractedSdkDir
                if ($LASTEXITCODE -ne 0) { throw "BuildHost.ps1 failed with exit code $LASTEXITCODE" }
            }
            if (-not (Test-Path $HostExePath)) {
                throw "AcceleratedWebViewHost.exe missing after setup at: $HostExePath"
            }
            $HostKB = [math]::Round(((Get-Item $HostExePath).Length / 1KB), 1)
            Write-Host "[AWV Setup] [3/3] OK: AcceleratedWebViewHost.exe ready ($HostKB KB)" -ForegroundColor Green
        }
    }

    Write-Host "[AWV Setup] ALL H.264 DEPENDENCIES READY!" -ForegroundColor Green
    exit 0
}

# ==============================================================================
# Profile B: OpenSource (UE 5.8 CEF 128 — VP8/VP9/AV1 only, no H.264)
# ==============================================================================
Write-Host "[AWV Setup] CodecProfile = OpenSource (CEF 128.4.13, VP8/VP9/AV1)" -ForegroundColor Cyan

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
            Copy-Item -Path (Join-Path $FromLocalDir "*") -Destination $RuntimeDir -Recurse -Force
        } elseif (-not [string]::IsNullOrWhiteSpace($FromZip)) {
            if (-not (Test-Path $FromZip)) { throw "Zip file not found: $FromZip" }
            Verify-Sha256 $FromZip $ExpectedOsRuntimeSha
            Expand-ArchiveFast $FromZip $RuntimeDir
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
                    if (Test-CefRuntimeValid $Cand) { $FoundLocalUe58 = $Cand; break }
                }
            }

            if (-not [string]::IsNullOrWhiteSpace($FoundLocalUe58)) {
                Write-Host "[AWV Setup] [1/2] Found local UE 5.8 CEF 128 Runtime: $FoundLocalUe58"
                Copy-Item -Path (Join-Path $FoundLocalUe58 "*") -Destination $RuntimeDir -Recurse -Force
            } else {
                $DownloadUrl = if (-not [string]::IsNullOrWhiteSpace($FromUrl)) { $FromUrl } else { $DefaultOsRuntimeUrl }
                $TempZip = Join-Path $env:TEMP ("AWV_CEF128_" + [Guid]::NewGuid().ToString("N") + ".zip")
                try {
                    Download-FileFast $DownloadUrl $TempZip
                    if ([string]::IsNullOrWhiteSpace($FromUrl)) {
                        Verify-Sha256 $TempZip $ExpectedOsRuntimeSha
                    }
                    Expand-ArchiveFast $TempZip $RuntimeDir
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

if (-not $SkipHost) {
    if ((Test-Path $HostExePath) -and (-not $Force) -and (-not $BuildHostFromSource)) {
        Write-Host "[AWV Setup] [2/2] AcceleratedWebViewHost.exe already present at: $HostExePath" -ForegroundColor Green
    } else {
        New-Item -ItemType Directory -Force -Path $HostDir | Out-Null
        if ($BuildHostFromSource) {
            & $BuildHostPs1 -CefSdkRoot "F:\UnrealEngine\UE_5.8\Engine\Source\ThirdParty\CEF3\cef_binary_128.4.13+ge76af7e+chromium-128.0.6613.138+v2_windows64"
            if ($LASTEXITCODE -ne 0) { throw "BuildHost.ps1 failed with exit code $LASTEXITCODE" }
        } elseif (-not [string]::IsNullOrWhiteSpace($FromHostZip)) {
            Verify-Sha256 $FromHostZip $ExpectedOsHostSha
            Expand-ArchiveFast $FromHostZip $HostDir
        } else {
            $HostUrl = if (-not [string]::IsNullOrWhiteSpace($FromHostUrl)) { $FromHostUrl } else { $DefaultOsHostUrl }
            $TempHostZip = Join-Path $env:TEMP ("AWV_Host_" + [Guid]::NewGuid().ToString("N") + ".zip")
            try {
                Download-FileFast $HostUrl $TempHostZip
                if ([string]::IsNullOrWhiteSpace($FromHostUrl)) {
                    Verify-Sha256 $TempHostZip $ExpectedOsHostSha
                }
                Expand-ArchiveFast $TempHostZip $HostDir
            } finally {
                if (Test-Path $TempHostZip) { Remove-Item -Force $TempHostZip -ErrorAction SilentlyContinue }
            }
        }
        $HostKB = [math]::Round(((Get-Item $HostExePath).Length / 1KB), 1)
        Write-Host "[AWV Setup] [2/2] OK: AcceleratedWebViewHost.exe ready ($HostKB KB)" -ForegroundColor Green
    }
}

Write-Host "[AWV Setup] ALL OPENSOURCE DEPENDENCIES READY!" -ForegroundColor Green
