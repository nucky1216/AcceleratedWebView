[CmdletBinding()]
param(
    [string]$CefSdkRoot = "",
    [string]$Configuration = "Release",
    [switch]$RebuildWrapper
)

$ErrorActionPreference = "Stop"

$HostSourceDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$PluginRoot = Resolve-Path (Join-Path $HostSourceDir "..\..")
$ProjectRoot = Resolve-Path (Join-Path $PluginRoot "..\..")
$CommonIncDir = Join-Path $PluginRoot "Source\AcceleratedWebViewCommon\Public"
$OutBinDir = Join-Path $PluginRoot "Binaries\Win64\CEF128Host"
$InterDir = Join-Path $PluginRoot "Intermediate\Build\Win64\AcceleratedWebViewHost"

# Auto-discover CEF SDK if not explicitly provided:
# Prefer locally cached H.264 CEF 150 SDK, then fall back to local UE 5.8 CEF 128 SDK.
if ([string]::IsNullOrWhiteSpace($CefSdkRoot)) {
    $Candidates = @()
    $CachedH264 = Join-Path $ProjectRoot "Saved\ThirdPartyCache\CEF150_H264"
    if (Test-Path $CachedH264) {
        $Found = Get-ChildItem -Path $CachedH264 -Directory -Filter "cef_binary_*windows64*" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($Found) { $Candidates += $Found.FullName }
    }
    $Candidates += @(
        "F:\UnrealEngine\UE_5.8\Engine\Source\ThirdParty\CEF3\cef_binary_128.4.13+ge76af7e+chromium-128.0.6613.138+v2_windows64",
        "C:\Program Files\Epic Games\UE_5.8\Engine\Source\ThirdParty\CEF3\cef_binary_128.4.13+ge76af7e+chromium-128.0.6613.138+v2_windows64"
    )
    foreach ($C in $Candidates) {
        if (Test-Path (Join-Path $C "Release\libcef.lib")) {
            $CefSdkRoot = $C
            break
        }
    }
}

if ([string]::IsNullOrWhiteSpace($CefSdkRoot) -or (-not (Test-Path $CefSdkRoot))) {
    throw "CEF SDK directory not found: $CefSdkRoot. Pass -CefSdkRoot or run Scripts/SetupCefRuntime.ps1 -WithH264."
}

$CefLib = Join-Path $CefSdkRoot "Release\libcef.lib"
if (-not (Test-Path $CefLib)) { throw "Missing libcef.lib at $CefLib" }

New-Item -ItemType Directory -Force -Path $OutBinDir | Out-Null
New-Item -ItemType Directory -Force -Path $InterDir | Out-Null

# Locate Visual Studio vcvars64.bat via vswhere
$VsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $VsWhere)) { throw "vswhere.exe not found" }
$VsPath = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ([string]::IsNullOrWhiteSpace($VsPath)) { throw "No Visual Studio installation with C++ x64 build tools found" }
$VcVars = Join-Path $VsPath "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $VcVars)) { throw "vcvars64.bat not found at $VcVars" }

# Locate or build libcef_dll_wrapper.lib directly via MSVC (zero CMake dependency!)
$OptFlags = if ($Configuration -eq "Debug") { "/Od /Zi /MDd /D_DEBUG" } else { "/O2 /Zi /MD /DNDEBUG" }
$PrebuiltWrapper = Join-Path $CefSdkRoot "VS2015\libcef_dll_wrapper\Release\libcef_dll_wrapper.lib"
$CefWrapperLib = ""

if ((-not $RebuildWrapper) -and ($Configuration -eq "Release") -and (Test-Path $PrebuiltWrapper)) {
    $CefWrapperLib = $PrebuiltWrapper
} else {
    $SdkLeaf = Split-Path -Leaf $CefSdkRoot
    $SafeKey = ($SdkLeaf -replace '[^A-Za-z0-9_\-]', '_') + "_" + $Configuration
    $WrapperOutDir = Join-Path $InterDir ("wrapper_" + $SafeKey)
    $WrapperObjDir = Join-Path $WrapperOutDir "obj"
    $CefWrapperLib = Join-Path $WrapperOutDir "libcef_dll_wrapper.lib"

    if ($RebuildWrapper -or (-not (Test-Path $CefWrapperLib))) {
        Write-Output "[AWV BuildHost] Compiling libcef_dll_wrapper.lib from $CefSdkRoot\libcef_dll (MSVC /MP parallel)..."
        New-Item -ItemType Directory -Force -Path $WrapperObjDir | Out-Null

        $LibCefDllDir = Join-Path $CefSdkRoot "libcef_dll"
        if (-not (Test-Path $LibCefDllDir)) {
            throw "Missing libcef_dll source folder at $LibCefDllDir"
        }

        $WrapperSources = Get-ChildItem -Path $LibCefDllDir -Recurse -Filter "*.cc" | Where-Object {
            $Name = $_.Name.ToLowerInvariant()
            ($Name -ne "libcef_dll_dylib.cc") -and
            (-not $Name.EndsWith("_mac.cc")) -and
            (-not $Name.EndsWith("_linux.cc")) -and
            (-not $Name.EndsWith("_posix.cc")) -and
            (-not $_.FullName.ToLowerInvariant().Contains("\test\"))
        }

        if ($WrapperSources.Count -eq 0) {
            throw "No libcef_dll .cc source files found under $LibCefDllDir"
        }

        $RspPath = Join-Path $WrapperOutDir "compile_wrapper.rsp"
        $RspLines = @(
            "/nologo",
            "/c",
            "/MP",
            "/std:c++20",
            "/EHsc",
            "/W0",
            "/bigobj",
            "/DUNICODE",
            "/D_UNICODE",
            "/DWIN32",
            "/D_WINDOWS",
            "/DNOMINMAX",
            "/DWIN32_LEAN_AND_MEAN",
            "/DWRAPPING_CEF_SHARED"
        )
        $RspLines += ($OptFlags -split '\s+')
        $RspLines += "/I`"$CefSdkRoot`""
        $RspLines += "/Fo`"$WrapperObjDir\\`""
        $RspLines += "/Fd`"$WrapperOutDir\wrapper.pdb`""
        foreach ($F in $WrapperSources) {
            $RspLines += "`"$($F.FullName)`""
        }
        Set-Content -Path $RspPath -Value ($RspLines -join "`r`n") -Encoding ASCII

        $LibRspPath = Join-Path $WrapperOutDir "archive_wrapper.rsp"
        $BuildWrapperBat = Join-Path $WrapperOutDir "build_wrapper.bat"
        $WrapperBatContent = @"
@echo off
call "$VcVars" >nul
if errorlevel 1 exit /b 1
cl.exe @"$RspPath"
if errorlevel 1 exit /b 1
dir /b /s "$WrapperObjDir\*.obj" > "$LibRspPath"
lib.exe /nologo /OUT:"$CefWrapperLib" @"$LibRspPath"
exit /b %ERRORLEVEL%
"@
        Set-Content -Path $BuildWrapperBat -Value $WrapperBatContent -Encoding ASCII
        & cmd.exe /c "`"$BuildWrapperBat`""
        if ($LASTEXITCODE -ne 0) {
            throw "libcef_dll_wrapper.lib build failed with exit code $LASTEXITCODE"
        }
        Write-Output "[AWV BuildHost] Built wrapper library: $CefWrapperLib ($($WrapperSources.Count) translation units)"
    } else {
        Write-Output "[AWV BuildHost] Reusing cached wrapper library: $CefWrapperLib"
    }
}

$OutExe = Join-Path $OutBinDir "AcceleratedWebViewHost.exe"
$OutPdb = Join-Path $InterDir "AcceleratedWebViewHost.pdb"
$SrcFiles = @(
    (Join-Path $HostSourceDir "HostGpuBridge.cpp"),
    (Join-Path $HostSourceDir "HostLocalScheme.cpp"),
    (Join-Path $HostSourceDir "HostCefClient.cpp"),
    (Join-Path $HostSourceDir "HostMain.cpp")
)

$SrcArgs = ($SrcFiles | ForEach-Object { "`"$_`"" }) -join " "

$BuildBat = Join-Path $InterDir "build_host.bat"
$BatContent = @"
@echo off
call "$VcVars" >nul
if errorlevel 1 exit /b 1
cl.exe /nologo /std:c++20 /EHsc /W3 /DUNICODE /D_UNICODE /DWIN32 /D_WINDOWS /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DWRAPPING_CEF_SHARED $OptFlags /I"$CefSdkRoot" /I"$CommonIncDir" /I"$HostSourceDir" /Fo"$InterDir\\" /Fd"$InterDir\host.pdb" $SrcArgs /Fe"$OutExe" /link /SUBSYSTEM:WINDOWS /INCREMENTAL:NO /DEBUG /PDB:"$OutPdb" /IGNORE:4099 "$CefLib" "$CefWrapperLib" delayimp.lib d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib shell32.lib user32.lib advapi32.lib ole32.lib /DELAYLOAD:libcef.dll
exit /b %ERRORLEVEL%
"@

Set-Content -Path $BuildBat -Value $BatContent -Encoding ASCII

Write-Output "[AWV BuildHost] Building AcceleratedWebViewHost.exe using $VsPath and CEF SDK $CefSdkRoot ..."
& cmd.exe /c "`"$BuildBat`""
if ($LASTEXITCODE -ne 0) {
    throw "AcceleratedWebViewHost.exe build failed with exit code $LASTEXITCODE"
}

Write-Output "[AWV BuildHost] SUCCESS: $OutExe"
Get-Item $OutExe | Select-Object FullName, Length, LastWriteTime
