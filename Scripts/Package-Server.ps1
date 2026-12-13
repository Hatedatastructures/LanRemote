[CmdletBinding()]
param([ValidateSet('Windows','Linux','Both')][string]$Platform='Both',
    [string]$WindowsBinaries,[string]$LinuxHub,[string]$LinuxImages,[string]$LinuxNotices,
    [string]$VCRedistDirectory,[string]$OutputDirectory,
    [ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version)
$ErrorActionPreference='Stop'
$Repo=(Get-Item (Split-Path -Parent $PSScriptRoot)).FullName
if (!$Version -or $Platform -in 'Linux','Both') {
    $Project = Get-Content -LiteralPath "$Repo\Services\Hub\CMakeLists.txt" -Raw
    if ($Project -notmatch '(?m)^project\(lanremote_hub VERSION ([0-9]+\.[0-9]+\.[0-9]+) ') { throw 'Could not determine the Hub release version.' }
    if ($Version -and $Version -ne $Matches[1]) { throw "Linux release version $Version does not match Hub source version $($Matches[1])." }
    $Version = $Matches[1]
}
$Python = (Get-Command python.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
if (!$OutputDirectory) { $OutputDirectory="$Repo\dist\server" }
if (!$WindowsBinaries) { $WindowsBinaries="$Repo\out\HubWindows" }
if ($Platform -in 'Linux','Both') {
    if (!$LinuxHub) { $LinuxHub = "$Repo\out\server-linux\lanremote-hub" }
    if (!$LinuxImages) { $LinuxImages = "$Repo\out\server-linux\images.tar.gz" }
    if (!$LinuxNotices) { $LinuxNotices = "$Repo\out\server-linux\licenses" }
    foreach ($Required in $LinuxHub,$LinuxImages,(Join-Path $LinuxNotices 'ubuntu-packages.json')) {
        if (!(Test-Path -LiteralPath $Required -PathType Leaf)) { throw "Missing Linux release input $Required" }
    }
}
if (!$VCRedistDirectory -and $env:VCToolsRedistDir) { $VCRedistDirectory=Join-Path $env:VCToolsRedistDir 'x64\Microsoft.VC143.CRT' }
$Dest=[IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)).FullName
$Temp=(New-Item -ItemType Directory -Path (Join-Path $Dest ('.stage-'+[guid]::NewGuid().ToString('N')))).FullName
Add-Type -AssemblyName System.IO.Compression.FileSystem
function Add-File([string]$Source,[string]$Relative) {
    $Target=Join-Path $script:Payload $Relative
    $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Target))
    Copy-Item -LiteralPath (Get-Item -LiteralPath $Source).FullName -Destination $Target
}
function Write-Zip([string]$Suffix) {
    $Inventory=@(Get-ChildItem -LiteralPath $script:Payload -Recurse -File | Sort-Object FullName | ForEach-Object {
        [ordered]@{ path=$_.FullName.Substring($script:Payload.Length+1).Replace('\','/'); sha256=(Get-FileHash -LiteralPath $_.FullName).Hash.ToLowerInvariant() }
    })
    ConvertTo-Json -InputObject $Inventory | Set-Content -LiteralPath "$script:Payload\sha256.json" -Encoding utf8
    $File="LanRemote-Server-$Version-$Suffix.zip"
    [IO.Compression.ZipFile]::CreateFromDirectory($script:Payload,"$Temp\$File",[IO.Compression.CompressionLevel]::Optimal,$true)
    $Hash=(Get-FileHash -LiteralPath "$Temp\$File").Hash.ToLowerInvariant()
    "$Hash  $File" | Set-Content -LiteralPath "$Temp\$File.sha256" -Encoding ascii
    return $File
}
function Test-WindowsCandidate([string]$File) {
    $Extracted=Join-Path $Temp 'verify-windows'
    [IO.Compression.ZipFile]::ExtractToDirectory("$Temp\$File",$Extracted)
    $Hub=Join-Path $Extracted 'LanRemote-Server-Windows\bin\lanremote-hub.exe'
    $Openssl=(Get-Item -LiteralPath "$env:OPENSSL_ROOT_DIR\bin\openssl.exe").FullName
    Write-Host "Verifying eight-digit pairing codes in $File"
    & $Python -E -B "$Repo\Test\LanRemote\Hub\TestPairCodes.py" $Hub $Openssl
    if ($LASTEXITCODE) { throw "Pairing code verification failed for $File (exit $LASTEXITCODE)." }
}
try {
    $Candidates=@()
    if ($Platform -in 'Windows','Both') {
        $script:Payload=(New-Item -ItemType Directory -Path "$Temp\LanRemote-Server-Windows").FullName
        foreach($Name in 'lanremote-hub.exe','lanremote-turn.exe') { Add-File "$WindowsBinaries\$Name" "bin\$Name" }
        foreach($Name in 'libssl-3-x64.dll','libcrypto-3-x64.dll') { Add-File "$env:OPENSSL_ROOT_DIR\bin\$Name" "bin\$Name" }
        foreach($Name in 'msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll') { Add-File "$VCRedistDirectory\$Name" "bin\$Name" }
        Get-ChildItem -LiteralPath "$Repo\Packaging\Server\Windows" -File | ForEach-Object { Add-File $_.FullName $_.Name }
        Add-File "$Repo\Packaging\Server\deployment.example.json" 'deployment.example.json'
        Add-File "$Repo\Packaging\Server\hub-v2-wire.md" 'hub-v2-wire.md'
        Add-File "$env:OPENSSL_ROOT_DIR\LICENSE.txt" 'licenses\OpenSSL.txt'
        Add-File "$env:LR_BOOST_INCLUDE\LICENSE_1_0.txt" 'licenses\Boost.txt'
        $GoRoot=(& go env GOROOT).Trim(); Add-File "$GoRoot\LICENSE" 'licenses\Go.txt'
        Push-Location "$Repo\Services\Turn"
        try {
            $Modules=@(& go list -mod=readonly -deps -f '{{with .Module}}{{.Path}}|{{.Version}}|{{.Dir}}{{end}}' . | Where-Object { $_ -and !($_.StartsWith('lanremote/')) } | Sort-Object -Unique)
            if ($LASTEXITCODE -or !$Modules) { throw 'Could not enumerate the TURN runtime dependencies.' }
            $ModuleInfo=foreach($Entry in $Modules){
                $Name,$Revision,$Path=$Entry.Split('|'); $Label=$Name.Replace('/','_')
                $Notices=@(Get-ChildItem -LiteralPath $Path -File | Where-Object Name -match '^(LICENSE|COPYING|NOTICE|PATENTS|COPYRIGHT)')
                if (!$Notices) { throw "Missing license for $Name" }
                foreach($Notice in $Notices){ Add-File $Notice.FullName "licenses\$Label\$($Notice.Name)" }
                [ordered]@{ name=$Name; version=$Revision }
            }
        } finally { Pop-Location }
        [ordered]@{ version=$Version; architecture='windows/amd64'; go=(& go version); modules=@($ModuleInfo);
            openssl=(& "$env:OPENSSL_ROOT_DIR\bin\openssl.exe" version); crt=(Get-Item "$VCRedistDirectory\msvcp140.dll").VersionInfo.FileVersion } |
            ConvertTo-Json -Depth 5 | Set-Content -Encoding utf8 "$script:Payload\dependencies.json"
        $File=Write-Zip 'win-x64'
        Test-WindowsCandidate $File
        $Candidates+=$File
    }
    if ($Platform -in 'Linux','Both') {
        $script:Payload=(New-Item -ItemType Directory -Path "$Temp\LanRemote-Server-Linux").FullName
        Get-ChildItem -LiteralPath "$Repo\Packaging\Server\Linux" -File -Force | ForEach-Object { Add-File $_.FullName $_.Name }
        Add-File "$Repo\Packaging\Server\deployment.example.json" 'deployment.example.json'
        Add-File "$Repo\Packaging\Server\hub-v2-wire.md" 'hub-v2-wire.md'
        foreach ($Directory in 'Services\Hub','Test\LanRemote\Hub') {
            Get-ChildItem -LiteralPath (Join-Path $Repo $Directory) -File | ForEach-Object {
                Add-File $_.FullName (Join-Path $Directory $_.Name)
            }
        }
        Add-File $LinuxHub 'bin\lanremote-hub'
        Add-File $LinuxImages 'images.tar.gz'
        & $Python -E -B "$Repo\Scripts\Make-LinuxImages.py" --check-archive "$script:Payload\images.tar.gz" --version $Version
        if ($LASTEXITCODE) { throw "Offline image archive verification failed for Linux $Version (exit $LASTEXITCODE)." }
        $Compose="$script:Payload\compose.yaml"
        $Template=[IO.File]::ReadAllText($Compose)
        [IO.File]::WriteAllText($Compose,$Template.Replace('__LANREMOTE_SERVER_VERSION__',$Version))
        $Notices=(Get-Item -LiteralPath $LinuxNotices).FullName
        Get-ChildItem -LiteralPath $Notices -Recurse -File | ForEach-Object {Add-File $_.FullName ('licenses\'+$_.FullName.Substring($Notices.Length+1))}
        Add-File "$env:LR_BOOST_INCLUDE\LICENSE_1_0.txt" 'licenses\Boost.txt'
        [ordered]@{version=$Version; architecture='linux/amd64'; images=@("lanremote-hub:$Version","lanremote-coturn:$Version"); offlineImages=[bool]$LinuxImages} |
            ConvertTo-Json | Set-Content -Encoding utf8 "$script:Payload\dependencies.json"
        $Candidates+=(Write-Zip 'linux-amd64-compose')
    }
    foreach ($File in $Candidates) {
        Move-Item -LiteralPath "$Temp\$File" -Destination "$Dest\$File" -Force
        Move-Item -LiteralPath "$Temp\$File.sha256" -Destination "$Dest\$File.sha256" -Force
        Write-Host (Get-Content -LiteralPath "$Dest\$File.sha256")
    }
} finally {
    $Resolved=(Resolve-Path -LiteralPath $Temp).Path
    if ([IO.Path]::GetDirectoryName($Resolved) -eq $Dest -and [IO.Path]::GetFileName($Resolved) -match '^\.stage-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $Resolved -Recurse -Force
    }
}
