[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [switch]$CoreOnly,
    [switch]$RunTests,
    [switch]$SkipApp, # Compatibility with callers that requested only the native build.
    [switch]$Package,
    [switch]$ServerPackages,
    [string]$LinuxHub,
    [string]$LinuxImages,
    [string]$LinuxNotices,
    [switch]$DeveloperShell,
    [string]$RestoreSources,
    [string]$WindowsSdkRoot,
    [string]$VCRedistDirectory,
    [ValidateRange(1,32)]
    [int]$Jobs = 8
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot

function Invoke-Native([string]$File, [string[]]$Arguments) {
    & $File @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$File failed with exit code $LASTEXITCODE" }
}

if ($Package) {
    throw '-Package has moved to Build-FlutterWorkspace.ps1 -FlutterSdk <path> -ReleasePackage.'
}
if ($PSBoundParameters.ContainsKey('RestoreSources')) {
    throw '-RestoreSources was used for the retired WinUI NuGet restore. Remove it from the CMake build command.'
}
if ($PSBoundParameters.ContainsKey('WindowsSdkRoot')) {
    throw '-WindowsSdkRoot was used for the retired WinUI build. Load the desired SDK in an x64 Visual Studio developer shell and use -DeveloperShell.'
}
if ($ServerPackages -and ($CoreOnly -or $Configuration -ne 'Release')) {
    throw '-ServerPackages requires Release and the native Windows toolchain.'
}

$OriginalPath = $env:PATH
$OriginalPluginPath = $env:GST_PLUGIN_SYSTEM_PATH_1_0
$OriginalRegistry = $env:GST_REGISTRY
Push-Location $Repo
try {
    $Cmake = (Get-Command cmake -ErrorAction Stop).Source
    $Ctest = (Get-Command ctest -ErrorAction Stop).Source
    if ($CoreOnly) {
        Invoke-Native $Cmake @('--preset','core')
        Invoke-Native $Cmake @('--build','--preset','core','--config',$Configuration,'--parallel',$Jobs)
        if ($RunTests) { Invoke-Native $Ctest @('--preset','core','-C',$Configuration) }
        return
    }

    foreach ($Name in 'LR_BOOST_INCLUDE','OPENSSL_ROOT_DIR','LR_GST_ROOT') {
        $Value = [Environment]::GetEnvironmentVariable($Name)
        if (!$Value -or !(Test-Path -LiteralPath $Value -PathType Container)) {
            throw "Set $Name to the corresponding x64 development directory."
        }
    }
    $Preset = 'windows-x64'
    $BuildDirectory = 'out\windows-x64'
    if ($DeveloperShell) {
        Get-Command cl.exe,nmake.exe -ErrorAction Stop | Out-Null
        $Preset = 'windows-x64-shell'
        $BuildDirectory = 'out\windows-x64-nmake'
    }
    $Gst = (Resolve-Path -LiteralPath $env:LR_GST_ROOT).Path
    $env:PATH = (Join-Path $env:OPENSSL_ROOT_DIR 'bin') + ';' + (Join-Path $Gst 'bin') + ';' + $env:PATH
    $env:GST_PLUGIN_SYSTEM_PATH_1_0 = Join-Path $Gst 'lib\gstreamer-1.0'
    $env:GST_REGISTRY = Join-Path $Repo "$BuildDirectory\gst-registry.bin"

    Invoke-Native $Cmake @('--preset',$Preset,"-DCMAKE_BUILD_TYPE=$Configuration",
        '-UOPENSSL_INCLUDE_DIR','-UOPENSSL_APPLINK_SOURCE','-ULIB_EAY_*','-USSL_EAY_*','-ULR_GST_*.*')
    $Flags = @('--build','--preset',$Preset,'--config',$Configuration)
    if (!$DeveloperShell) { $Flags += @('--parallel',$Jobs) }
    Invoke-Native $Cmake $Flags
    if ($RunTests) { Invoke-Native $Ctest @('--preset',$Preset,'-C',$Configuration) }

    if ($ServerPackages) {
        & (Join-Path $PSScriptRoot 'Build-Server.ps1') -DeveloperShell:$DeveloperShell -RunTests:$RunTests `
            -LinuxHub $LinuxHub -LinuxImages $LinuxImages -LinuxNotices $LinuxNotices -VCRedistDirectory $VCRedistDirectory
    }
} finally {
    Pop-Location
    $env:PATH = $OriginalPath
    $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $OriginalPluginPath
    $env:GST_REGISTRY = $OriginalRegistry
}
