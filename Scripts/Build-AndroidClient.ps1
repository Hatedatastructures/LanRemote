param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",
    [string]$TargetPlatform = "android-arm64",
    [string]$FlutterRoot = "",
    [string]$JavaHome = "",
    [string]$AndroidHome = "",
    [string]$PubCache = "",
    [string]$OutputDir = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
if ([string]::IsNullOrWhiteSpace($FlutterRoot)) {
    $LocalFlutter = Get-ChildItem -LiteralPath (Join-Path $RepoRoot ".deps") -Directory -Filter "flutter-*" -ErrorAction SilentlyContinue |
        Select-Object -First 1 | ForEach-Object { Join-Path $_.FullName "flutter" }
    if ($LocalFlutter -and (Test-Path -LiteralPath (Join-Path $LocalFlutter "bin\flutter.bat"))) {
        $FlutterRoot = $LocalFlutter
    } elseif ($Cmd = Get-Command flutter.bat -ErrorAction SilentlyContinue) {
        $FlutterRoot = Split-Path -Parent (Split-Path -Parent $Cmd.Source)
    }
}
if ([string]::IsNullOrWhiteSpace($JavaHome)) { $JavaHome = $env:JAVA_HOME }
if ([string]::IsNullOrWhiteSpace($AndroidHome)) {
    $AndroidHome = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { $env:ANDROID_SDK_ROOT }
}
if ([string]::IsNullOrWhiteSpace($PubCache)) {
    $LocalPubCache = Join-Path $RepoRoot ".deps\flutter-pub-cache"
    $PubCache = if ($env:PUB_CACHE) { $env:PUB_CACHE } elseif (Test-Path -LiteralPath $LocalPubCache) { $LocalPubCache } else { "" }
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) { $OutputDir = Join-Path $RepoRoot "dist\android" }

if ([string]::IsNullOrWhiteSpace($FlutterRoot)) { throw "Set -FlutterRoot or add flutter to PATH." }
if ([string]::IsNullOrWhiteSpace($JavaHome)) { throw "Set -JavaHome or JAVA_HOME to a JDK 17 installation." }
if ([string]::IsNullOrWhiteSpace($AndroidHome)) { throw "Set -AndroidHome or ANDROID_HOME to the Android SDK." }

$FlutterBat = Join-Path $FlutterRoot "bin\flutter.bat"
if (-not (Test-Path $FlutterBat)) { throw "Flutter executable not found at $FlutterBat" }
if (-not (Test-Path $JavaHome)) { throw "JDK 17 not found at $JavaHome" }
if (-not (Test-Path $AndroidHome)) { throw "Android SDK not found at $AndroidHome" }

$env:JAVA_HOME = $JavaHome
$env:ANDROID_HOME = $AndroidHome
$env:ANDROID_SDK_ROOT = $AndroidHome
if (-not [string]::IsNullOrWhiteSpace($PubCache)) { $env:PUB_CACHE = $PubCache }
$env:PATH = "$JavaHome\bin;$FlutterRoot\bin;$AndroidHome\platform-tools;$env:PATH"

$ProjectDir = Join-Path $PSScriptRoot "..\Apps\CrossPlatform"
Push-Location $ProjectDir
try {
    $Flag = if ($Configuration -eq "Release") { "--release" } else { "--debug" }
    & $FlutterBat build apk $Flag --target-platform $TargetPlatform
    if ($LASTEXITCODE -ne 0) { throw "flutter build apk failed with exit code $LASTEXITCODE" }

    $ApkName = if ($Configuration -eq "Release") { "app-release.apk" } else { "app-debug.apk" }
    $SourceApk = Join-Path $ProjectDir "build\app\outputs\flutter-apk\$ApkName"
    if (-not (Test-Path $SourceApk)) { throw "Built APK not found at $SourceApk" }

    New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
    $Pubspec = Get-Content (Join-Path $ProjectDir "pubspec.yaml") -Raw
    $Version = if ($Pubspec -match 'version:\s*([0-9]+\.[0-9]+\.[0-9]+)') { $Matches[1] } else { "0.6.50" }
    $Suffix = $Configuration.ToLowerInvariant()
    $DestApk = Join-Path $OutputDir "LanRemote-$Version-android-$Suffix.apk"
    Copy-Item -Force $SourceApk $DestApk
    $Hash = (Get-FileHash -Algorithm SHA256 $DestApk).Hash.ToLowerInvariant()
    Set-Content -Path "$DestApk.sha256" -Value "$Hash  $(Split-Path $DestApk -Leaf)" -Encoding Ascii
    Write-Host "APK packaged: $DestApk (SHA-256: $Hash)"
}
finally {
    Pop-Location
}
