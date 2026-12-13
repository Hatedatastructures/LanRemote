[CmdletBinding()]
param(
    [string]$BuildDirectory,
    [string]$GStreamerRoot = $env:LR_GST_ROOT,
    [switch]$Desktop
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
if (!$BuildDirectory) {
    $BuildDirectory = @('out/windows-x64/Release','out/windows-x64-nmake') |
        ForEach-Object { Join-Path $Repo $_ } |
        Where-Object { Test-Path (Join-Path $_ 'lr_peer.exe') } |
        Select-Object -First 1
}
if (!$BuildDirectory -or !$GStreamerRoot -or !$env:OPENSSL_ROOT_DIR) {
    throw 'Build the Windows CMake targets, then set LR_GST_ROOT and OPENSSL_ROOT_DIR.'
}
$OldPath = $env:PATH
$OldPlugins = $env:GST_PLUGIN_SYSTEM_PATH_1_0
$OldRegistry = $env:GST_REGISTRY
try {
    $env:PATH = (Join-Path $env:OPENSSL_ROOT_DIR 'bin') + ';' + (Join-Path $GStreamerRoot 'bin') + ';' + $env:PATH
    $env:GST_PLUGIN_SYSTEM_PATH_1_0 = Join-Path $GStreamerRoot 'lib/gstreamer-1.0'
    $env:GST_REGISTRY = Join-Path $BuildDirectory 'gst-registry.bin'
    if ($Desktop) { & (Join-Path $BuildDirectory 'lr_remote_tests.exe') --desktop }
    else { & (Join-Path $BuildDirectory 'lr_peer.exe') }
    if ($LASTEXITCODE) { throw "Media verification returned exit code $LASTEXITCODE." }
} finally {
    $env:PATH = $OldPath
    $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $OldPlugins
    $env:GST_REGISTRY = $OldRegistry
}
