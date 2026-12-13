[CmdletBinding()]
param(
    [ValidateSet('Windows','Linux','Both')][string]$Platform = 'Both',
    [switch]$DeveloperShell,
    [switch]$RunTests,
    [string]$VCRedistDirectory,
    [string]$LinuxHub,
    [string]$LinuxImages,
    [string]$LinuxNotices,
    [string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE) { throw "$Program failed with exit code $LASTEXITCODE" }
}
$ArgsForPackage = @{ Platform=$Platform; VCRedistDirectory=$VCRedistDirectory;
    LinuxHub=$LinuxHub; LinuxImages=$LinuxImages; LinuxNotices=$LinuxNotices; OutputDirectory=$OutputDirectory }
if ($Platform -in 'Windows','Both') {
    if ($DeveloperShell) {
        $Build = Join-Path $Repo 'out\HubWindows'
        $Binaries = $Build
        $Generator = @('-G','NMake Makefiles')
    } else {
        $Build = Join-Path $Repo 'out\HubVisualStudio'
        $Binaries = Join-Path $Build 'Release'
        $Generator = @('-G','Visual Studio 17 2022','-A','x64')
    }
    $PreviousPath = $env:PATH
    try {
        $env:PATH = (Join-Path $env:OPENSSL_ROOT_DIR 'bin') + ';' + $PreviousPath
        $Source = Join-Path $Repo 'Services\Hub'
        Invoke-Checked cmake (@('-S',$Source,'-B',$Build) + $Generator + @('-DCMAKE_BUILD_TYPE=Release',
            "-DOPENSSL_ROOT_DIR=$env:OPENSSL_ROOT_DIR","-DHUB_BOOST_INCLUDE_DIR=$env:LR_BOOST_INCLUDE",
            "-DBUILD_TESTING=$(if ($RunTests) {'ON'} else {'OFF'})"))
        Invoke-Checked cmake @('--build',$Build,'--config','Release')
        if ($RunTests) { Invoke-Checked ctest @('--test-dir',$Build,'-C','Release','--no-tests=error','--output-on-failure') }
        Push-Location (Join-Path $Repo 'Services\Turn')
        try {
            if ($RunTests) { Invoke-Checked go @('test','-mod=readonly','./...') }
            Invoke-Checked go @('build','-mod=readonly','-trimpath','-o',(Join-Path $Binaries 'lanremote-turn.exe'),'.')
        } finally { Pop-Location }
    } finally { $env:PATH = $PreviousPath }
    $ArgsForPackage.WindowsBinaries = $Binaries
}
& (Join-Path $PSScriptRoot 'Package-Server.ps1') @ArgsForPackage
