[CmdletBinding()]
param(
    [string]$JdkHome = $env:JAVA_HOME,
    [string]$AndroidSdk = $env:ANDROID_HOME
)
$ErrorActionPreference = 'Stop'
if (!$JdkHome) { $JdkHome = 'I:\code\Menu\.tools\jdk17\jdk-17.0.20.1+1' }
if (!$AndroidSdk) { $AndroidSdk = 'I:\AndroidTool' }

$Repo = Split-Path -Parent $PSScriptRoot
$SrcDir = Join-Path $Repo 'Apps\CrossPlatform\android\phone-daemon\src'
$OutDir = Join-Path $Repo 'Apps\CrossPlatform\android\app\src\main\assets'
$TempDir = Join-Path ([System.IO.Path]::GetTempPath()) ('lr-phone-daemon-' + [guid]::NewGuid().ToString('N'))

$Javac = Join-Path $JdkHome 'bin\javac.exe'
$PlatformJar = Get-ChildItem (Join-Path $AndroidSdk 'platforms') -Directory |
    Sort-Object Name -Descending | ForEach-Object { Join-Path $_.FullName 'android.jar' } |
    Where-Object { Test-Path $_ } | Select-Object -First 1
$D8 = Get-ChildItem (Join-Path $AndroidSdk 'build-tools') -Directory |
    Sort-Object Name -Descending | ForEach-Object { Join-Path $_.FullName 'd8.bat' } |
    Where-Object { Test-Path $_ } | Select-Object -First 1

if (!(Test-Path $Javac)) { throw "javac not found: $Javac" }
if (!$PlatformJar) { throw "android.jar not found under $AndroidSdk\platforms" }
if (!$D8) { throw "d8.bat not found under $AndroidSdk\build-tools" }

New-Item -ItemType Directory -Force -Path $TempDir, $OutDir | Out-Null
try {
    $ClassesDir = Join-Path $TempDir 'classes'
    New-Item -ItemType Directory -Force -Path $ClassesDir | Out-Null
    $JavaFiles = Get-ChildItem $SrcDir -Recurse -Filter '*.java' | ForEach-Object { $_.FullName }
    & $Javac -encoding UTF-8 --release 11 -cp $PlatformJar -d $ClassesDir @JavaFiles
    if ($LASTEXITCODE -ne 0) { throw "javac failed ($LASTEXITCODE)" }

    $ClassFiles = Get-ChildItem $ClassesDir -Recurse -Filter '*.class' | ForEach-Object { $_.FullName }
    $DexOut = Join-Path $TempDir 'dex'
    New-Item -ItemType Directory -Force -Path $DexOut | Out-Null
    $env:JAVA_HOME = $JdkHome
    & $D8 --min-api 29 --lib $PlatformJar --output $DexOut @ClassFiles
    if ($LASTEXITCODE -ne 0) { throw "d8 failed ($LASTEXITCODE)" }

    $DexSrc = Join-Path $DexOut 'classes.dex'
    $DexDst = Join-Path $OutDir 'phone_host_daemon.dex'
    Copy-Item -Force $DexSrc $DexDst
    $WinDst = Join-Path $Repo 'Packaging\Windows\phone_host_daemon.dex'
    Copy-Item -Force $DexSrc $WinDst
    Write-Output ("Built phone_host_daemon.dex (" + (Get-Item $DexDst).Length + " bytes)")
} finally {
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $TempDir
}
