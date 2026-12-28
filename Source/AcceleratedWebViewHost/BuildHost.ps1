[CmdletBinding()]
param(
    [string]$CefSdkRoot = "F:\UnrealEngine\UE_5.8\Engine\Source\ThirdParty\CEF3\cef_binary_128.4.13+ge76af7e+chromium-128.0.6613.138+v2_windows64",
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"

$HostSourceDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$PluginRoot = Resolve-Path (Join-Path $HostSourceDir "..\..")
$CommonIncDir = Join-Path $PluginRoot "Source\AcceleratedWebViewCommon\Public"
$OutBinDir = Join-Path $PluginRoot "Binaries\Win64\CEF128Host"
$InterDir = Join-Path $PluginRoot "Intermediate\Build\Win64\AcceleratedWebViewHost"

if (-not (Test-Path $CefSdkRoot)) {
    throw "CEF 128 SDK directory not found: $CefSdkRoot"
}

$CefLib = Join-Path $CefSdkRoot "Release\libcef.lib"
$CefWrapperLib = Join-Path $CefSdkRoot "VS2015\libcef_dll_wrapper\Release\libcef_dll_wrapper.lib"
if (-not (Test-Path $CefLib)) { throw "Missing libcef.lib at $CefLib" }
if (-not (Test-Path $CefWrapperLib)) { throw "Missing libcef_dll_wrapper.lib at $CefWrapperLib" }

New-Item -ItemType Directory -Force -Path $OutBinDir | Out-Null
New-Item -ItemType Directory -Force -Path $InterDir | Out-Null

# Locate Visual Studio vcvars64.bat via vswhere
$VsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $VsWhere)) { throw "vswhere.exe not found" }
$VsPath = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ([string]::IsNullOrWhiteSpace($VsPath)) { throw "No Visual Studio installation with C++ x64 build tools found" }
$VcVars = Join-Path $VsPath "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $VcVars)) { throw "vcvars64.bat not found at $VcVars" }

$OutExe = Join-Path $OutBinDir "AcceleratedWebViewHost.exe"
$OutPdb = Join-Path $InterDir "AcceleratedWebViewHost.pdb"
$SrcFiles = @(
    (Join-Path $HostSourceDir "HostGpuBridge.cpp"),
    (Join-Path $HostSourceDir "HostCefClient.cpp"),
    (Join-Path $HostSourceDir "HostMain.cpp")
)

$OptFlags = if ($Configuration -eq "Debug") { "/Od /Zi /MDd /D_DEBUG" } else { "/O2 /Zi /MD /DNDEBUG" }
$SrcArgs = ($SrcFiles | ForEach-Object { "`"$_`"" }) -join " "

$BuildBat = Join-Path $InterDir "build_host.bat"
$BatContent = @"
@echo off
call "$VcVars" >nul
if errorlevel 1 exit /b 1
cl.exe /nologo /std:c++17 /EHsc /W3 /UNICODE /D_UNICODE /DWIN32 /D_WINDOWS /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DWRAPPING_CEF_SHARED $OptFlags /I"$CefSdkRoot" /I"$CommonIncDir" /I"$HostSourceDir" /Fo"$InterDir\\" /Fd"$InterDir\host.pdb" $SrcArgs /Fe"$OutExe" /link /SUBSYSTEM:WINDOWS /INCREMENTAL:NO /DEBUG /PDB:"$OutPdb" /IGNORE:4099 "$CefLib" "$CefWrapperLib" delayimp.lib d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib shell32.lib user32.lib advapi32.lib ole32.lib /DELAYLOAD:libcef.dll
exit /b %ERRORLEVEL%
"@

Set-Content -Path $BuildBat -Value $BatContent -Encoding ASCII

Write-Output "[AWV BuildHost] Building AcceleratedWebViewHost.exe using $VsPath ..."
& cmd.exe /c "`"$BuildBat`""
if ($LASTEXITCODE -ne 0) {
    throw "AcceleratedWebViewHost.exe build failed with exit code $LASTEXITCODE"
}

Write-Output "[AWV BuildHost] SUCCESS: $OutExe"
Get-Item $OutExe | Select-Object FullName, Length, LastWriteTime
