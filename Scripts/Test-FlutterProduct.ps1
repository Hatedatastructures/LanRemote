#requires -Version 5.1
<#
.SYNOPSIS
Verify an extracted Flutter Windows release, compare two packaged GUIs, or exercise two real Flutter clients.
.DESCRIPTION
Integrity (default) checks the ZIP, its .sha256 sidecar when present and every entry in LanRemote/sha256.json.
Benchmark starts each release serially with the same three synthetic peers. Each round alternates the launch order.
The OS file cache stays in place. Raw launch observations and one-second idle process samples are in benchmark.json.

Pair can provision a disposable relay from -LoopbackServerArchive. Alternatively, supply a running local test
Hub and TURN, the server configuration directory and the original --seed-hub fixture.
The two DPAPI identities must belong to this Windows logon and be admitted by the Hub. Each GUI gets only its
own identity in a fresh TEST profile. PrepareHubFixture generates a fixture for a test administrator to admit.
All runs Benchmark followed by Pair. Run GUI modes in an interactive desktop, serially with builds.

Each invocation creates a new directory under EvidenceRoot. The pair journal uses UTC and monotonic milliseconds.
PNG evidence uses PrintWindow on owned workspace windows. The first frame comes from the native viewer diagnostic.
Extracted packages and disposable test profiles are removed after each run. Reports, screenshots, and generated
Hub fixtures are retained. Use -KeepWorkFiles when debugging needs the extracted packages or profiles.
.EXAMPLE
.\Scripts\Test-FlutterProduct.ps1 -Archive $candidate
.EXAMPLE
.\Scripts\Test-FlutterProduct.ps1 -Mode Benchmark -Archive $candidate -LegacyArchive $old -SeedTool $probe -Runs 4 -IdleSeconds 15
.EXAMPLE
.\Scripts\Test-FlutterProduct.ps1 -Mode Pair -Archive $candidate -HubConfigDirectory $config -HubFixtureDirectory $fixture
.EXAMPLE
.\Scripts\Test-FlutterProduct.ps1 -Mode PrepareHubFixture -Archive $candidate -SeedTool $probe
.PARAMETER Labels
Override individual Flutter accessible names, for example -Labels @{ Verify='配对'; ApprovePair='允许' }.
An exact name or wildcard pattern must identify one enabled control of its role in the owning window.
.PARAMETER MsaaScript
Location of the source MSAA probe. Defaults to Test/LanRemote/Integration/Flutter-Msaa.ps1 relative to the repository.
.PARAMETER FixedQuality
Use the Quality preference controls to pin resolution and frame rate before Pair tests that need a continuous session.
.PARAMETER PairingOnly
Verify relay enrollment and an authenticated pair through the two packaged clients. Capture and streaming measurements are separate.
.PARAMETER QualitySamples
After the QHD switch, collect this many subsequent diagnostic samples at five-second intervals.
Use with Pair, FixedQuality and SessionMatrix.
.PARAMETER QualityMotion
Also sample QHD while an owned test window changes continuously without activating it.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][Alias('CandidateArchive')][string]$Archive,
    [Alias('BaselineArchive')][string]$LegacyArchive,
    [ValidateSet('Integrity','Benchmark','Pair','Appearance','All','PrepareHubFixture')][string]$Mode = 'Integrity',
    [Alias('SeedTool','WorkspaceProbe')][string]$Probe,
    [Alias('EvidenceDirectory')][string]$EvidenceRoot,
    [ValidateRange(1,30)][int]$Runs = 4,
    [ValidateRange(1,300)][int]$SettleSeconds = 5,
    [ValidateRange(1,600)][int]$IdleSeconds = 15,
    [string]$HubConfigDirectory,
    [string]$HubFixtureDirectory,
    [string]$LoopbackServerArchive,
    [string]$MsaaScript,
    [hashtable]$Labels = @{},
    [switch]$RoundTripFiles,
    [switch]$FixedQuality,
    [switch]$InitialAv1,
    [switch]$SessionMatrix,
    [switch]$PairingOnly,
    [ValidateRange(0, 12)][int]$QualitySamples = 0,
    [switch]$QualityMotion,
    [switch]$VerifyUpgrade,
    [switch]$KeepWorkFiles
)
$ErrorActionPreference = 'Stop'
# Windows PowerShell 5.1 can bind -File parameter defaults before it has set PSScriptRoot.
if (!$Probe) { $Probe = Join-Path $PSScriptRoot '..\out\windows-x64-nmake\lr_remote_tests.exe' }
if (!$EvidenceRoot) { $EvidenceRoot = Join-Path $PSScriptRoot '..\out\flutter-product' }
if (!$MsaaScript) { $MsaaScript = Join-Path $PSScriptRoot '..\Test\LanRemote\Integration\Flutter-Msaa.ps1' }

function Assert-ProductPath([string]$Name) {
    # ZIP and JSON paths use the same Windows spelling rules, including case-insensitive uniqueness.
    if (!$Name -or $Name -match '(^|/)(\.{1,2}|(?:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.[^/]*)?)(/|$)' -or
        $Name -match '[<>:"|?*\x00-\x1f]|^/|//|/$|[ .](/|$)') { throw "Invalid payload path '$Name'." }
}

function Clear-ProductWorkFiles([string]$Directory, [bool]$KeepHubFixture) {
    $Root = (Resolve-Path -LiteralPath $Directory).ProviderPath
    $Disposable = @('candidate','candidate-peer','legacy','TEST-tools','TEST-seed','TEST-seed-profile','TEST-relay',
        'TEST-pair-host','TEST-pair-viewer','TEST-files','TEST-appearance','TEST-appearance-seeded')
    if (!$KeepHubFixture) { $Disposable += 'TEST-hub-identities' }
    $Removed = @()
    $Errors = @()
    foreach ($Entry in Get-ChildItem -LiteralPath $Root -Directory -Force) {
        if ($Entry.Name -notin $Disposable -and $Entry.Name -notmatch '^TEST-[0-9]{2}-(?:candidate|legacy)$') {
            continue
        }
        try {
            $Target = (Resolve-Path -LiteralPath $Entry.FullName).ProviderPath
            if ((Split-Path -LiteralPath $Target) -ine $Root -or
                ($Entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
                (Get-ChildItem -LiteralPath $Target -Force -Recurse -Attributes ReparsePoint | Select-Object -First 1)) {
                throw "Unexpected path or reparse point in test directory $($Entry.Name)."
            }
            Remove-Item -LiteralPath $Target -Recurse -Force -ErrorAction Stop
            $Removed += $Entry.Name
        } catch {
            $Errors += $_.Exception.Message
        }
    }
    [ordered]@{
        status = if ($Errors.Count) { 'FAIL' } else { 'PASS' }
        removed = $Removed
        errors = $Errors
    }
}

function Test-ProductInventory([string]$Root, [string]$Source, $Pending) {
    $ManifestPath = Join-Path $Root 'sha256.json'
    if (!$Pending.Remove('sha256.json')) { throw "Missing LanRemote/sha256.json in $Source." }
    # 5.1 emits a top-level JSON array as one pipeline object. Assign before enumerating it.
    $Inventory = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($ManifestPath))
    foreach ($Item in $Inventory) {
        $Name = ([string]$Item.path).Replace('\','/')
        Assert-ProductPath $Name
        if (!$Pending.Remove($Name) -or $Item.sha256 -notmatch '^[0-9a-f]{64}$') {
            throw "Missing, duplicate or invalid inventory entry '$Name' in $Source."
        }
        $Actual = (Get-FileHash -LiteralPath (Join-Path $Root $Name) -Algorithm SHA256).Hash
        if ($Actual -ine $Item.sha256) { throw "Payload SHA-256 mismatch for '$Name' in $Source. Computed $Actual." }
    }
    if ($Pending.Count) { throw "Unlisted ZIP payload in $Source ($($Pending -join ', '))." }
    return @($Inventory).Count
}

function Expand-ProductArchive([string]$ZipPath, [string]$Destination, [switch]$Flutter) {
    $Source = (Get-Item -LiteralPath $ZipPath).FullName
    $Root = Join-Path $Destination 'LanRemote'
    $Pending = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $Seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $Stream = [IO.File]::Open($Source, 'Open', 'Read', 'Read')
    try {
        $Hash = (Get-FileHash -Algorithm SHA256 -InputStream $Stream).Hash
        $HasSidecar = Test-Path -LiteralPath "$Source.sha256" -PathType Leaf
        if ($HasSidecar) {
            $Expected = ((Get-Content -LiteralPath "$Source.sha256" -Raw).Trim() -split '\s+')[0]
            if ($Expected -ine $Hash) { throw "ZIP SHA-256 sidecar mismatch for $Source." }
        }
        $Stream.Position = 0
        $ArchiveReader = [IO.Compression.ZipArchive]::new($Stream, [IO.Compression.ZipArchiveMode]::Read, $true)
        try {
            foreach ($Entry in $ArchiveReader.Entries) {
                $Name = $Entry.FullName.Replace('\','/')
                $DirectoryEntry = $Name.EndsWith('/')
                $Name = $Name.TrimEnd('/')
                Assert-ProductPath $Name
                if (!(($DirectoryEntry -and $Name -ceq 'LanRemote') -or $Name.StartsWith('LanRemote/', [StringComparison]::Ordinal)) -or
                    !$Seen.Add($Name)) { throw "Unexpected or duplicate ZIP entry '$Name'." }
                if ($DirectoryEntry) { continue }
                $Path = Join-Path $Destination $Name
                $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path))
                [IO.Compression.ZipFileExtensions]::ExtractToFile($Entry, $Path, $false)
                $null = $Pending.Add($Name.Substring('LanRemote/'.Length))
            }
        } finally { $ArchiveReader.Dispose() }
    } finally { $Stream.Dispose() }

    $Verified = Test-ProductInventory $Root $Source $Pending
    $Required = @('LanRemote.exe')
    if ($Flutter) { $Required += 'flutter_windows.dll','data/app.so','data/icudtl.dat' }
    foreach ($Name in $Required) {
        if (!(Test-Path -LiteralPath (Join-Path $Root $Name) -PathType Leaf)) { throw "Missing release file $Name in $Source." }
    }
    [ordered]@{
        archive = $Source; zipSha256 = $Hash; sidecarVerified = $HasSidecar; directory = $Root
        verifiedPayloadFiles = $Verified; inventorySha256 = (Get-FileHash -LiteralPath (Join-Path $Root 'sha256.json')).Hash
        exeSha256 = (Get-FileHash -LiteralPath (Join-Path $Root 'LanRemote.exe')).Hash
        productVersion = (Get-Item -LiteralPath (Join-Path $Root 'LanRemote.exe')).VersionInfo.ProductVersion
    }
}

function New-ProductHubFixture([string]$Tool, [string]$PackageRoot, [string]$Directory) {
    # Old lr_remote_tests versions treat unknown switches as a media test.
    if (![Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($Tool)).Contains('--seed-hub')) {
        throw 'The supplied probe lacks --seed-hub.'
    }
    $Fixture = Join-Path $Directory 'TEST-hub-identities'
    $Info = New-IsolatedStartInfo $Tool (Join-Path $Directory 'TEST-seed-profile') $Directory $PackageRoot
    $Info.Arguments = '--seed-hub "' + $Fixture + '"'
    $P = [Diagnostics.Process]::Start($Info)
    try {
        if (!$P.WaitForExit(15000) -or $P.ExitCode -ne 0) { throw 'TEST Hub identity generation failed.' }
    } finally {
        try { if (!$P.HasExited) { $P.Kill(); $P.WaitForExit() } } finally { $P.Dispose() }
    }
    $null = Get-ProductFixtureIds $Fixture
    return $Fixture
}

function Get-ProductFixtureIds([string]$Fixture) {
    $Ids = @([IO.File]::ReadAllLines((Join-Path $Fixture 'devices.allow')))
    if ($Ids.Count -ne 2 -or $Ids[0] -notmatch '^[0-9a-f]{64}$' -or $Ids[1] -notmatch '^[0-9a-f]{64}$' -or
        $Ids[0] -ieq $Ids[1]) { throw 'Expected two distinct fingerprints in the --seed-hub fixture.' }
    foreach ($Role in 'host','viewer') {
        if (!(Get-Item -LiteralPath (Join-Path $Fixture "$Role\identity.bin")).Length) { throw "Empty $Role TEST identity." }
    }
    return $Ids
}

function Get-ProductHub([string]$ConfigRoot, [string]$FixtureRoot) {
    $Config = (Get-Item -LiteralPath $ConfigRoot).FullName
    $Fixture = (Get-Item -LiteralPath $FixtureRoot).FullName
    $Ids = @(Get-ProductFixtureIds $Fixture)
    $Hub = ConvertFrom-StringData (Get-Content -LiteralPath (Join-Path $Config 'hub.conf') -Raw -Encoding UTF8)
    $Turn = ConvertFrom-StringData (Get-Content -LiteralPath (Join-Path $Config 'turn.conf') -Raw -Encoding UTF8)
    $Port = [int]$Hub.listen_port
    if ($Hub.listen_address -notin '127.0.0.1','0.0.0.0' -or $Port -lt 1 -or $Port -gt 65535 -or
        $Turn.public_ip -ne '127.0.0.1') { throw 'Pair requires a loopback-reachable Hub and loopback TURN public_ip.' }
    $Pin = (Get-Content -LiteralPath (Join-Path $Config 'identity/server-pin.sha256') -Raw).Trim()
    $Admitted = @(Get-Content -LiteralPath (Join-Path $Config $Hub.devices) -Encoding UTF8)
    if ($Pin -notmatch '^[0-9a-f]{64}$' -or $Ids[0] -notin $Admitted -or $Ids[1] -notin $Admitted) {
        throw 'Check the Hub pin and admission of both TEST fixture fingerprints.'
    }
    [ordered]@{ address = '127.0.0.1'; port = $Port; pin = $Pin; hostId = $Ids[0]; viewerId = $Ids[1]; fixture = $Fixture }
}

function Start-ProductLoopbackRelay([string]$ServerArchive, [string]$Fixture, [string]$Directory,
    [Collections.Generic.List[Diagnostics.Process]]$Workers) {
    $Source = (Get-Item -LiteralPath $ServerArchive).FullName
    $Expected = ([IO.File]::ReadAllText("$Source.sha256").Trim() -split '\s+')[0]
    if ($Expected -notmatch '^[0-9a-f]{64}$' -or (Get-FileHash -LiteralPath $Source).Hash -ine $Expected) {
        throw 'The Windows relay ZIP does not match its SHA-256 sidecar.'
    }
    $Work = [IO.Directory]::CreateDirectory((Join-Path $Directory 'TEST-relay')).FullName
    [IO.Compression.ZipFile]::ExtractToDirectory($Source, $Work)
    $Server = Join-Path $Work 'LanRemote-Server-Windows'
    $Config = Join-Path $Work 'config'
    $HubReservation = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $TurnReservation = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $UdpReservation = [Net.Sockets.UdpClient]::new([Net.IPEndPoint]::new([Net.IPAddress]::Loopback, 0))
    try {
        $HubReservation.Start()
        $TurnReservation.Start()
        $HubPort = $HubReservation.LocalEndpoint.Port
        $TurnPort = $TurnReservation.LocalEndpoint.Port
        $UdpPort = $UdpReservation.Client.LocalEndPoint.Port
    } finally {
        $HubReservation.Stop()
        $TurnReservation.Stop()
        $UdpReservation.Dispose()
    }
    $Ids = @(Get-ProductFixtureIds $Fixture)
    & "$Server\New-ServerConfig.ps1" -Directory $Config -CertificateName localhost -ListenIP '127.0.0.1' `
        -PublicIP '127.0.0.1' -HubListenIP '127.0.0.1' -HubPort $HubPort -TurnTcpPort $TurnPort `
        -UdpPort $UdpPort -MinPort 42000 -MaxPort 42031 -Devices $Ids | Out-Null
    foreach ($Role in 'turn','hub') {
        $Info = [Diagnostics.ProcessStartInfo]::new()
        $Info.FileName = Join-Path $Server "bin\lanremote-$Role.exe"
        $Info.WorkingDirectory = $Config
        $Info.Arguments = "--config `"$Config\$Role.conf`""
        $Info.UseShellExecute = $false
        $Info.CreateNoWindow = $true
        $Workers.Add([Diagnostics.Process]::Start($Info))
    }
    $null = Wait-Workspace 'owned Hub and TURN loopback listeners' {
        if ($Workers | Where-Object HasExited) { throw 'The disposable relay exited during startup.' }
        $Network = [Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties()
        $Tcp = @($Network.GetActiveTcpListeners() | Where-Object Port -in $HubPort,$TurnPort)
        $Udp = @($Network.GetActiveUdpListeners() | Where-Object Port -eq $UdpPort)
        $Tcp.Count -eq 2 -and $Udp.Count -eq 1 -and
            @(@($Tcp) + @($Udp) | Where-Object { $_.Address.ToString() -ne '127.0.0.1' }).Count -eq 0
    } 10
    Get-ProductHub $Config $Fixture
}

function Write-PairEvent([string]$Step, $Facts, [double]$Ms = $PairClock.Elapsed.TotalMilliseconds,
                         [string]$Utc = [datetime]::UtcNow.ToString('o')) {
    $EventRecord = [ordered]@{ step = $Step; utc = $Utc; elapsedMs = $Ms; facts = $Facts }
    [IO.File]::AppendAllText($Journal, ($EventRecord | ConvertTo-Json -Compress -Depth 6) + [Environment]::NewLine,
        [Text.UTF8Encoding]::new($false))
}

function Get-FlutterNodes($Client) {
    if ($Client.Process.HasExited) { throw "TEST GUI $($Client.Process.Id) exited." }
    [FlutterAccessibility]::Read($Client.Window, $Client.Process.Id) | Where-Object { !($_.Flags -band 0x18000) }
}

function Find-FlutterAction($Client, [string]$Action, [int[]]$Role = @(43), [bool]$Enabled = $true) {
    $Found = @(Get-FlutterNodes $Client | Where-Object {
        $_.Role -in $Role -and $_.Name -clike $Ui[$Action] -and (!$Enabled -or !($_.Flags -band 1))
    })
    if ($Found.Count -gt 1) { throw "Ambiguous Flutter action '$Action' ($($Ui[$Action]), role $Role)." }
    if ($Found.Count) { $Found[0] }
}

function Wait-FlutterAction($Client, [string]$Action, [int[]]$Role = @(43)) {
    $AppProcess = $Client.Process
    Wait-Workspace "Flutter $Action '$($Ui[$Action])' (role $Role)" { Find-FlutterAction $Client $Action $Role } 25
}

function Invoke-FlutterAction($Client, [string]$Action, [int[]]$Role = @(43), [string]$Event) {
    $Node = Wait-FlutterAction $Client $Action $Role
    $Utc = [datetime]::UtcNow.ToString('o')
    $Ms = $PairClock.Elapsed.TotalMilliseconds
    $Node.Press()
    if ($Event) {
        Write-PairEvent $Event @{ pid = $Client.Process.Id; action = $Action } $Ms $Utc
        return $Ms
    }
}

function Open-ProductFrameRateMenu($Client) {
    $Selection = Wait-Workspace 'current frame rate limit in the quality dialog' {
        Get-FlutterNodes $Client | Where-Object {
            $_.Role -in 43,44,45,46,37,34,33 -and
                ($_.Name -match '\d+\s*帧/秒|自定义帧率|帧率上限' -or $_.Value -match '\d+\s*帧/秒|自定义帧率') -and
                !($_.Flags -band 1)
        } | Select-Object -First 1
    } 10
    $Selection.Press()
}

function Set-ProductRelayOnly($Client) {
    if (Find-FlutterAction $Client 'AdvancedNetwork' @(43,34,37,44,45)) {
        Invoke-FlutterAction $Client 'AdvancedNetwork' @(43,34,37,44,45)
    }
    Invoke-FlutterAction $Client 'NetworkPreferences' @(43,34,37)
    Invoke-FlutterAction $Client 'RelayOnly' @(43,44,45)
    Invoke-FlutterAction $Client 'SaveNetworkPreferences'
}

function Set-FlutterField($Client, [string]$Action, [string]$Value) {
    $AppProcess = $Client.Process
    $Field = Wait-FlutterAction $Client $Action 42
    if ($Field.Value -ceq $Value) { return }
    try { $Field.Edit($Value) } catch [System.Management.Automation.MethodInvocationException] {
        [LanRemoteWorkspace.Window]::Activate($Client.Window, $AppProcess.Id)
        $Field.Click($Client.Window, $AppProcess.Id)
        Start-Sleep -Milliseconds 180
        # A custom Hub port can have an existing value. Clear only this owned edit before typing.
        $Old = [string]$Field.Value
        if ($Old.Length) {
            [FlutterAccessibility]::SendKey($Client.Window, $AppProcess.Id, 0x23)
            for ($I = 0; $I -lt $Old.Length; $I++) { [FlutterAccessibility]::SendKey($Client.Window, $AppProcess.Id, 8) }
            $null = Wait-Workspace "empty Flutter field $Action" {
                $Current = Find-FlutterAction $Client $Action 42
                $Current -and !$Current.Value
            } 5
        }
        [FlutterAccessibility]::Type($Client.Window, $AppProcess.Id, $Value)
    }
    $null = Wait-Workspace "verified value in Flutter field $Action" {
        $Current = Find-FlutterAction $Client $Action 42
        $Current -and $Current.Value -ceq $Value
    } 6
}

function Confirm-FlutterRequest($Receiver, [string]$ApproveAction, [string]$ViewerPin) {
    $AppProcess = $Receiver.Process
    [LanRemoteWorkspace.Window]::Activate($Receiver.Window, $AppProcess.Id)
    $null = Wait-FlutterAction $Receiver $ApproveAction
    Invoke-FlutterAction $Receiver 'InspectPeer'
    $null = Wait-Workspace 'requesting certificate equals the TEST viewer fingerprint' {
        Get-FlutterNodes $Receiver | Where-Object { $_.Name -ieq $ViewerPin -or $_.Value -ieq $ViewerPin } |
            Select-Object -First 1
    } 6
    $Close = Find-FlutterAction $Receiver 'Close'
    if ($Close) { $Close.Press() } else { [FlutterAccessibility]::SendKey($Receiver.Window, $AppProcess.Id, 0x1b) }
    $null = Wait-Workspace 'request certificate dialog closed' {
        !(Get-FlutterNodes $Receiver | Where-Object { $_.Name -ieq $ViewerPin -or $_.Value -ieq $ViewerPin })
    } 6
    Invoke-FlutterAction $Receiver $ApproveAction -Event "dispatch.$ApproveAction"
}

function Test-PairedDeviceIdentity($Client, [string]$Expected) {
    Invoke-FlutterAction $Client 'Manage'
    Invoke-FlutterAction $Client 'PeerDetails' @(12,43)
    $AppProcess = $Client.Process
    $null = Wait-Workspace 'saved peer certificate equals the other isolated device fingerprint' {
        Get-FlutterNodes $Client | Where-Object { $_.Name -ieq $Expected -or $_.Value -ieq $Expected } |
            Select-Object -First 1
    } 8
    Invoke-FlutterAction $Client 'Close'
    $null = Wait-FlutterAction $Client 'Manage'
}

function Find-ProductFrame([string[]]$Lines, [int]$Skip, [long]$Generation = -1, [switch]$Live) {
    for ($I = $Skip; $I -lt $Lines.Count; $I++) {
        $Line = $Lines[$I]
        if ($Line -notmatch '\bphase=4 host=0 generation=([1-9]\d*)\b') { continue }
        $Gen = [long]$Matches[1]
        if ($Generation -ge 0 -and $Gen -ne $Generation) { continue }
        if ($Line -notmatch '\bwidth=[1-9]\d* height=[1-9]\d*\b' -or $Line -notmatch '\bfirst_sink_ms=(\d+)\b') { continue }
        $SinkMs = [long]$Matches[1]
        if ($Line -notmatch '\breceive_fps=(\d+(?:\.\d+)?)(?=\s|$)') { continue }
        $Fps = [double]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture)
        if ($Live -and $Fps -le 0) { continue }
        return [ordered]@{ lineNumber = $I + 1; raw = $Line; generation = $Gen; firstSinkMs = $SinkMs; receiveFps = $Fps }
    }
}

function Read-ProductLog([string]$Path) {
    $Share = [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
    $Reader = [IO.StreamReader]::new([IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, $Share))
    try {
        $Text = $Reader.ReadToEnd()
        $End = $Text.LastIndexOf([char]10)
        if ($End -ge 0) { $Text.Substring(0, $End).TrimEnd([char]13) -split '\r?\n' }
    } finally {
        $Reader.Dispose()
    }
}

function Invoke-ProductFilePicker($Client, [string]$Action, [string]$Path, [string]$Fixture, [bool]$Overwrite) {
    $Node = Wait-FlutterAction $Client $Action
    [LanRemoteWorkspace.Window]::Activate($Client.Window, $Client.Process.Id)
    # Post to the owned Flutter child before its native file dialog enters a modal loop.
    $Node.Click($Client.Window, $Client.Process.Id)
    & (Join-Path $PSScriptRoot 'Select-TestFile.ps1') -OwnerId $Client.Process.Id -Fixture $Fixture -File $Path -Overwrite:$Overwrite
}

function Open-ProductSessionPanel([IntPtr]$Session, [int]$Owner) {
    $Panel = [LanRemoteWorkspace.Window]::GetDlgItem($Session, 115)
    if (![LanRemoteWorkspace.Window]::Owned($Panel, $Owner) -or
        [LanRemoteWorkspace.Window]::ClassName($Panel) -cne 'LanRemote.SessionPanel') { return }
    [LanRemoteWorkspace.Window]::Activate($Session, $Owner)
    if (![LanRemoteWorkspace.Window]::IsWindowVisible($Panel)) {
        $Button = [LanRemoteWorkspace.Window]::GetDlgItem($Session, 103)
        [LanRemoteWorkspace.Window]::ClickButton($Button, $Owner)
    }
    Wait-Workspace 'visible native session controls' {
        if ([LanRemoteWorkspace.Window]::IsWindowVisible($Panel)) { $Panel }
    }
}

function Wait-ProductQualityWindow([IntPtr]$Session, [int]$Owner) {
    Wait-Workspace 'owned session settings' {
        $Native = [LanRemoteWorkspace.Window]
        $Pane = $Native::GetDlgItem($Session, 196)
        if ($Native::Owned($Pane, $Owner) -and $Native::IsWindowVisible($Pane)) { return $Pane }
        $Legacy = $Native::VisibleWindows($Owner) |
            Where-Object { $Native::Owner($_) -eq $Session } |
            Select-Object -First 1
        if ($Legacy) { return $Legacy }
        $Panel = $Native::GetDlgItem($Session, 115)
        foreach ($Id in 145,146) {
            $Options = $Native::GetDlgItem($Panel, $Id)
            if ($Native::Owned($Options, $Owner) -and $Native::IsWindowVisible($Options) -and
                    $Native::IsWindowEnabled($Options)) {
                $Native::ClickButton($Options, $Owner)
                break
            }
        }
    } 20
}

function Measure-ProductQuality($Viewer, [long]$Generation, [int]$Width, [int]$Height, [bool]$Motion) {
    $Activity = $null
    try {
        if ($Motion) {
            $Activity = [Windows.Forms.Form]::new()
            $Activity.Text = 'LanRemote · 动态采集测试'
            $Activity.BackColor = [Drawing.Color]::MidnightBlue
            $Activity.ShowInTaskbar = $false
            $Activity.FormBorderStyle = [Windows.Forms.FormBorderStyle]::FixedToolWindow
            $Area = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
            if (![LanRemoteWorkspace.Window]::SetWindowPos($Activity.Handle, [IntPtr](-1),
                $Area.Right - 490, $Area.Bottom - 244, 480, 224, 0x0050) -or
                ![LanRemoteWorkspace.Window]::IsWindowVisible($Activity.Handle)) {
                throw 'Could not show the non-activating test window.'
            }
        }
        $FirstSample = @(Read-ProductLog $Viewer.Log).Count
        $Sampling = [Diagnostics.Stopwatch]::StartNew()
        $NextRead = 0.0
        $Repaints = 0
        while ($Sampling.Elapsed.TotalSeconds -lt (5 * $QualitySamples + 12)) {
            if ($Viewer.Process.HasExited) { throw 'The viewer exited during QHD sampling.' }
            if ($Motion) {
                [Windows.Forms.Application]::DoEvents()
                $Value = [int](48 + 39 * [Math]::Sin($Sampling.Elapsed.TotalSeconds * 3))
                $Color = [Drawing.Color]::FromArgb(24, $Value, $Value + 72)
                if ($Activity.BackColor -ne $Color) {
                    $Activity.BackColor = $Color
                    $Activity.Refresh()
                    $Repaints++
                }
            }
            if ($Sampling.Elapsed.TotalMilliseconds -ge $NextRead) {
                $NextRead = $Sampling.Elapsed.TotalMilliseconds + 200
                $Lines = @(Read-ProductLog $Viewer.Log | Select-Object -Skip $FirstSample)
                if ($Lines | Where-Object {
                    $_ -notmatch "\bphase=4 host=0 generation=$Generation\b" -or
                        $_ -notmatch "\bwidth=$Width height=$Height\b"
                }) {
                    throw 'The QHD session or output size changed during the sampling interval.'
                }
                if ($Lines.Count -ge $QualitySamples) {
                    Write-PairEvent 'session.QHDHold' @{
                        generation = $Generation
                        width = $Width
                        height = $Height
                        stimulus = if ($Motion) { 'moving-owned-window' } else { 'ambient-desktop' }
                        repaintRequests = $Repaints
                        samples = @($Lines | Select-Object -First $QualitySamples)
                    }
                    return
                }
            }
            Start-Sleep -Milliseconds $(if ($Motion) { 12 } else { 90 })
        }
        throw 'Timed out waiting for QHD frame rate samples.'
    } finally {
        if ($Activity) { $Activity.Dispose() }
    }
}

function Test-ProductQualityMatrix($Viewer, [IntPtr]$Session, [long]$Generation, [string]$Directory, [bool]$CaptureDetails) {
    $Native = [LanRemoteWorkspace.Window]
    $Owner = $Viewer.Process.Id
    $Source = [Windows.Forms.Screen]::PrimaryScreen.Bounds
    $Choices = @(
        @{ Label='return1080p'; Resolution='1080p*'; Width=1920; Height=1080; SwitchCodec=$false },
        @{ Label='QHD'; Resolution='2K QHD*'; Width=2560; Height=1440; SwitchCodec=$true },
        @{ Label='fourK'; Resolution='4K*'; Width=3840; Height=2160; SwitchCodec=$false }
    )
    foreach ($Choice in $Choices) {
        $Scale = [math]::Min(1.0, [math]::Min($Choice.Width / $Source.Width, $Choice.Height / $Source.Height))
        $ExpectedWidth = [int][math]::Floor($Source.Width * $Scale) -band -2
        $ExpectedHeight = [int][math]::Floor($Source.Height * $Scale) -band -2
        $Panel = Open-ProductSessionPanel $Session $Owner
        $Native::ClickButton($Native::GetDlgItem($Panel, 101), $Owner)
        $Tool = Wait-ProductQualityWindow $Session $Owner
        $Quality = [pscustomobject]@{ Process=$Viewer.Process; Window=$Tool }
        $Ui.MatrixResolution = $Choice.Resolution
        Invoke-FlutterAction $Quality 'MatrixResolution'
        if ($Choice.SwitchCodec) {
            Write-PairEvent 'session.QHDPreview' (Save-StableProductWindow $Quality $Directory 'session-qhd-preview')
            Invoke-FlutterAction $Quality 'SwitchToAv1'
        }
        $FromLine = @(Read-ProductLog $Viewer.Log).Count
        $Submitted = Invoke-FlutterAction $Quality 'ApplyQuality' -Event "dispatch.$($Choice.Label)"
        $Changed = Wait-Workspace "$($Choice.Label) applied at its expected WGC size" {
            $Lines = @(Read-ProductLog $Viewer.Log | Select-Object -Skip $FromLine)
            if (!$Choice.SwitchCodec -and ($Lines | Where-Object { $_ -match '\bphase=[0-35] host=0\b' })) {
                throw 'The same-codec update interrupted the active session.'
            }
            $Matching = @($Lines | Where-Object {
                $_ -match "\bwidth=$ExpectedWidth height=$ExpectedHeight\b" -and
                    $_ -match '\bvideo_change_ms=\d+\b'
            })
            $Frame = Find-ProductFrame $Matching 0 -Live
            if ($Frame -and (($Frame.generation -ne $Generation) -eq $Choice.SwitchCodec)) { $Frame }
        } 32
        $Generation = $Changed.generation
        $Changed['observedMs'] = $PairClock.Elapsed.TotalMilliseconds - $Submitted
        Write-PairEvent "session.$($Choice.Label)" $Changed
        if ($QualitySamples -and $Choice.Label -eq 'QHD') {
            Measure-ProductQuality $Viewer $Generation $ExpectedWidth $ExpectedHeight $false
            if ($QualityMotion) { Measure-ProductQuality $Viewer $Generation $ExpectedWidth $ExpectedHeight $true }
        }
        if ($CaptureDetails -and $Choice.Label -eq 'QHD') {
            $Panel = Open-ProductSessionPanel $Session $Owner
            $Native::ClickButton($Native::GetDlgItem($Panel, 102), $Owner)
            $Mode = $Native::GetDlgItem($Panel, 113)
            if ($Native::IsWindowVisible($Mode) -and $Native::Text($Mode, $Owner) -eq '连接详情') {
                $Native::ClickButton($Mode, $Owner)
            }
            $Details = Wait-Workspace 'separate observed capture and decode dimensions in session details' {
                $Text = $Native::Text($Native::GetDlgItem($Panel, 109), $Owner)
                if ($Text -match "实际采集\s+$($Source.Width) × $($Source.Height)" -and
                    $Text -match "实际解码\s+$ExpectedWidth × $ExpectedHeight" -and
                    $Text -match '采集帧率\s+[\d.]+ fps') { $Text }
            } 10
            Write-PairEvent 'session.captureDetails' @{
                text = $Details
                screenshot = Save-WorkspaceImage $Panel 'session-capture-details' ''
            }
            $Native::ClickButton($Native::GetDlgItem($Session, 103), $Owner)
        }
    }

    $Panel = Open-ProductSessionPanel $Session $Owner
    $Native::ClickButton($Native::GetDlgItem($Panel, 101), $Owner)
    $Tool = Wait-ProductQualityWindow $Session $Owner
    $Quality = [pscustomobject]@{ Process=$Viewer.Process; Window=$Tool }
    $Ui.MatrixResolution = '8K*'
    $FromLine = @(Read-ProductLog $Viewer.Log).Count
    Invoke-FlutterAction $Quality 'MatrixResolution'
    Invoke-FlutterAction $Quality 'ApplyQuality'
    $null = Wait-Workspace 'visible 8K source requirement' {
        Get-FlutterNodes $Quality | Where-Object Name -Match '需要原生 8K 显示器' | Select-Object -First 1
    } 8
    $Retained = Wait-Workspace 'existing generation after rejection of 8K on the current source' {
        Find-ProductFrame @(Read-ProductLog $Viewer.Log) $FromLine -Generation $Generation -Live
    } 15
    Write-PairEvent 'session.overspecRetained' $Retained
    Invoke-FlutterAction $Quality 'CancelPanel'
    $null = Wait-Workspace 'closed rejected draft' { !$Native::IsWindowVisible($Tool) }
}

function Test-FixedWorkspace($Client, $Size) {
    $Window = $Client.Window
    $Owner = $Client.Process.Id
    $Area = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
    if ([math]::Abs(($Size.left - $Area.Left) * 2 + $Size.widthPx - $Area.Width) -gt 1 -or
        [math]::Abs(($Size.top - $Area.Top) * 2 + $Size.heightPx - $Area.Height) -gt 1) {
        throw 'The workspace did not start centered in the working area.'
    }
    $Hits = [ordered]@{}
    foreach ($Point in @(
        @{ Name='caption'; X=120; Y=22; Expected=2 },
        @{ Name='dragAfterTools'; X=-208; Y=22; Expected=2 },
        @{ Name='displays'; X=-168; Y=22; Expected=1 },
        @{ Name='account'; X=-128; Y=22; Expected=1 },
        @{ Name='minimize'; X=-69; Y=22; Expected=8 },
        @{ Name='close'; X=-23; Y=22; Expected=20 },
        @{ Name='leftEdge'; X=1; Y=110; Expected=1 },
        @{ Name='rightEdge'; X=-1; Y=110; Expected=1 }
    )) {
        $X = $Size.left + [int]($Point.X * $Size.dpi / 96)
        if ($Point.X -lt 0) { $X += $Size.widthPx }
        $Y = $Size.top + [int]($Point.Y * $Size.dpi / 96)
        $Packed = (($Y -band 0xffff) -shl 16) -bor ($X -band 0xffff)
        $Hit = [LanRemoteWorkspace.Window]::WorkspaceMessage($Window, $Owner, 0x84, 0, $Packed)
        if ($Hit -ne $Point.Expected) { throw "Unexpected workspace hit $($Point.Name) = $Hit." }
        $Hits[$Point.Name] = $Hit
    }
    # Try a resize, a caption double-click and a system maximize command on the isolated window.
    if (![LanRemoteWorkspace.Window]::SetWindowPos($Window, [IntPtr]::Zero, 0, 0, 500, 420, 0x16)) {
        throw 'Could not submit the resize probe.'
    }
    $null = Set-ProductWindowSize $Client
    $null = [LanRemoteWorkspace.Window]::WorkspaceMessage($Window, $Owner, 0xA3, 2, 0)
    if ([LanRemoteWorkspace.Window]::IsZoomed($Window)) { throw 'Caption double-click maximized the workspace.' }
    $null = [LanRemoteWorkspace.Window]::WorkspaceMessage($Window, $Owner, 0x112, 0xF030, 0)
    if ([LanRemoteWorkspace.Window]::IsZoomed($Window)) { throw 'The workspace maximized.' }
    $null = Set-ProductWindowSize $Client
    $null = [LanRemoteWorkspace.Window]::WorkspaceMessage($Window, $Owner, 0x112, 0xF020, 0)
    $null = Wait-Workspace 'workspace minimizes' { [LanRemoteWorkspace.Window]::IsIconic($Window) } 5
    $null = [LanRemoteWorkspace.Window]::WorkspaceMessage($Window, $Owner, 0x112, 0xF120, 0)
    $null = Wait-Workspace 'workspace restores' { ![LanRemoteWorkspace.Window]::IsIconic($Window) } 5
    $null = Set-ProductWindowSize $Client
    [LanRemoteWorkspace.Window]::Close($Window, $Owner)
    $null = Wait-Workspace 'close hides workspace to tray' { ![LanRemoteWorkspace.Window]::IsWindowVisible($Window) } 5
    # TrayMessage + NIN_SELECT, without interacting with the user's notification area.
    $null = [LanRemoteWorkspace.Window]::WorkspaceMessage($Window, $Owner, 0x8155, 0, 0x400)
    $null = Wait-Workspace 'tray activation restores workspace' { [LanRemoteWorkspace.Window]::IsWindowVisible($Window) } 5
    $null = Set-ProductWindowSize $Client
    [ordered]@{ size=$Size; hitTests=$Hits; resizeBlocked=$true; maximizeBlocked=$true; minimizeRestore=$true; trayRestore=$true }
}

function Test-ProductAppearance($Candidate, [string]$Directory, [string]$Tool) {
    $Ui = @{
        Devices='我的设备'; Receive='本机接收'; Settings='设置'; Light='浅色'; Dark='深色'
        Assist='远程协助'; Helper='协助别人'; ConfigureAssist='配置服务'; Directory='全部设备'
        General='常规'; Network='网络与服务'; Diagnostics='本机与诊断'; NetworkOptions='网络偏好*'
        Technical='连接诊断'; OnlineFilter='在线 (*)'; Study='书房工作站，*'
        QualitySettings='画质'; Performance='高性能模式*'; Compatibility='兼容模式*'
        Add='添加设备'; Cancel='取消'; Manage='管理 书房工作站'
        Rename='编辑备注'; Name='名称*'; Save='保存'
    }
    $PairClock = [Diagnostics.Stopwatch]::StartNew()
    $Shots = [ordered]@{}
    $Client = $null
    try {
        $Profile = Join-Path $Directory 'TEST-appearance'
        $Client = Start-ProductClient $Candidate.directory $Profile $Directory
        $Shots.Window = Set-ProductWindowSize $Client 1040 670
        $Fixed = $Shots.Window.fixed
        if ($Fixed) {
            $null = Wait-FlutterAction $Client 'Add'
            $Shots.Frame = Test-FixedWorkspace $Client $Shots.Window
            $Ui.Performance = '高性能'
        }
        if (Get-FlutterNodes $Client | Where-Object Name -EQ '接收已关闭') {
            throw 'The device workspace is still showing the persistent receive badge.'
        }
        Invoke-FlutterAction $Client 'Settings'
        Invoke-FlutterAction $Client 'Light' @(34,43,44,45)
        Invoke-FlutterAction $Client 'Devices'
        $Shots.Light = Save-StableProductWindow $Client $Directory 'devices-light'
        if ($Fixed) {
            Invoke-FlutterAction $Client 'Receive'
            $Shots.ReceiveLight = Save-StableProductWindow $Client $Directory 'receive-light'
            Invoke-FlutterAction $Client 'Assist'
            $null = Wait-FlutterAction $Client 'ConfigureAssist'
            $Shots.Assist = Save-StableProductWindow $Client $Directory 'assistance-light'
            Invoke-FlutterAction $Client 'Helper'
            $Shots.Helper = Save-StableProductWindow $Client $Directory 'helper-light'
            if ($Shots.Assist.sha256 -eq $Shots.Helper.sha256) { throw 'Assistance directions have identical content.' }
        }
        Invoke-FlutterAction $Client 'Settings'
        if ($Fixed) {
            $Shots.Settings = Save-StableProductWindow $Client $Directory 'settings-light'
            Invoke-FlutterAction $Client 'Network'
            $null = Wait-FlutterAction $Client 'NetworkOptions'
            $Shots.Network = Save-StableProductWindow $Client $Directory 'network-light'
            Invoke-FlutterAction $Client 'Diagnostics'
            $null = Wait-FlutterAction $Client 'Technical'
            $Shots.Diagnostics = Save-StableProductWindow $Client $Directory 'diagnostics-light'
            Invoke-FlutterAction $Client 'General'
        }
        Invoke-FlutterAction $Client 'Dark' @(34,43,44,45)
        if (!$Fixed) { Invoke-FlutterAction $Client 'QualitySettings' @(34,37,43,45) }
        $Shots.QualitySettings = Save-StableProductWindow $Client $Directory 'quality-settings-dark'
        $Choices = @(12,34,37,41,43,44,45,46,47,56,57,58)
        Get-FlutterNodes $Client | Where-Object { $_.Name -or $_.Value } |
            Select-Object Name,Value,Role,Action | ConvertTo-Json -Depth 3 |
            Set-Content -LiteralPath (Join-Path $Directory 'quality-settings-controls.json') -Encoding UTF8
        Invoke-FlutterAction $Client 'Compatibility' $Choices
        $Settings = Join-Path $Profile 'LanRemote\video-settings.txt'
        $null = Wait-Workspace 'saved H.264 compatibility mode' {
            (Test-Path -LiteralPath $Settings) -and (Get-Content -LiteralPath $Settings -Raw) -match '\bLRP2 2 1 0 1 2\s*$'
        } 6
        $PreviousClient = $Client
        $Client = $null
        Stop-ProductClient $PreviousClient
        Move-Item -LiteralPath $PreviousClient.Log -Destination (Join-Path $Profile 'before-restart.log')
        $Client = Start-ProductClient $Candidate.directory $Profile $Directory
        $null = Set-ProductWindowSize $Client 1040 670
        Invoke-FlutterAction $Client 'Settings'
        if (!$Fixed) { Invoke-FlutterAction $Client 'QualitySettings' @(34,37,43,45) }
        $null = Wait-FlutterAction $Client 'Performance' $Choices
        $Shots.RestoredPreferences = Save-StableProductWindow $Client $Directory 'quality-settings-restored'
        Invoke-FlutterAction $Client 'Performance' $Choices
        $null = Wait-Workspace 'saved performance mode after reopening settings' {
            (Get-Content -LiteralPath $Settings -Raw) -match '\bLRP2 2 1 0 1 1\s*$'
        } 6

        if (!$Fixed) { $Shots.Narrow = Set-ProductWindowSize $Client 500 640 }
        Invoke-FlutterAction $Client 'Receive'
        $Shots.Receive = Save-StableProductWindow $Client $Directory 'receive-dark'
        if ($Fixed) {
            Invoke-FlutterAction $Client 'Assist'
            $null = Wait-FlutterAction $Client 'ConfigureAssist'
            $Shots.AssistDark = Save-StableProductWindow $Client $Directory 'assistance-dark'
        }
        Invoke-FlutterAction $Client 'Devices'
        if ($Fixed) {
            $null = Wait-FlutterAction $Client 'Add'
            $Shots.DevicesDark = Save-StableProductWindow $Client $Directory 'devices-dark'
            if ($Shots.Light.medianLuma -lt 150 -or $Shots.DevicesDark.medianLuma -gt 105) {
                throw 'Unexpected light or dark workspace colors after preference changes.'
            }
        }
        Invoke-FlutterAction $Client 'Add'
        $Shots.Pairing = Save-StableProductWindow $Client $Directory 'pairing-dark'
        Invoke-FlutterAction $Client 'Cancel'
        Stop-ProductClient $Client
        $Client = $null

        $Profile = Join-Path $Directory 'TEST-appearance-seeded'
        $null = New-WorkspaceSeed $Tool $Candidate.directory $Profile $Directory
        $Client = Start-ProductClient $Candidate.directory $Profile $Directory
        $null = Set-ProductWindowSize $Client 500 640
        if ($Fixed) {
            $null = Wait-FlutterAction $Client 'Manage'
            $Shots.Selected = Save-StableProductWindow $Client $Directory 'device-selected'
            Invoke-FlutterAction $Client 'Directory'
            $null = Wait-FlutterAction $Client 'OnlineFilter'
            $Shots.Directory = Save-StableProductWindow $Client $Directory 'devices-list'
            Invoke-FlutterAction $Client 'Settings'
            Invoke-FlutterAction $Client 'Dark' @(34,43,44,45)
            $null = Wait-Workspace 'dark theme saved' { (Find-FlutterAction $Client 'Dark' 43).Flags -band 2 }
            Invoke-FlutterAction $Client 'Directory'
            $null = Wait-FlutterAction $Client 'OnlineFilter'
            $Shots.DirectoryDark = Save-StableProductWindow $Client $Directory 'devices-list-dark'
            Invoke-FlutterAction $Client 'Study'
            $null = Wait-Workspace 'selected desktop is shown' { !(Find-FlutterAction $Client 'OnlineFilter') }
            $Shots.SelectedDark = Save-StableProductWindow $Client $Directory 'device-selected-dark'
        }
        Invoke-FlutterAction $Client 'Manage'
        Invoke-FlutterAction $Client 'Rename' @(12,43)
        $LongName = '书房开发工作站每天晚上通过局域网连接的测试设备'
        Set-FlutterField $Client 'Name' $LongName
        Invoke-FlutterAction $Client 'Save'
        $null = Wait-Workspace 'saved long Chinese device label' {
            Get-FlutterNodes $Client | Where-Object { $_.Name -like "*$LongName*" } | Select-Object -First 1
        } 8
        $Shots.LongChinese = Save-StableProductWindow $Client $Directory 'device-long-label'
    } finally {
        if ($Client) { Stop-ProductClient $Client }
    }
    return $Shots
}

function Test-ProductAuthorizedReconnect($Receiver, $Viewer, [IntPtr]$Session) {
    Invoke-FlutterAction $Receiver 'Devices'
    Invoke-FlutterAction $Receiver 'Manage'
    Invoke-FlutterAction $Receiver 'GrantDirect' @(43,12)
    Invoke-FlutterAction $Receiver 'AllowDirect' 43
    Invoke-FlutterAction $Receiver 'Manage'
    $null = Wait-FlutterAction $Receiver 'DirectEnabled' @(43,12)
    [FlutterAccessibility]::SendKey($Receiver.Window, $Receiver.Process.Id, 0x1b)
    $null = Wait-Workspace 'closed receiver permission menu' {
        !(Find-FlutterAction $Receiver 'DirectEnabled' @(43,12))
    } 8
    $Native = [LanRemoteWorkspace.Window]
    $Id = $Viewer.Process.Id
    $Panel = Open-ProductSessionPanel $Session $Id
    $Native::ClickButton($Native::GetDlgItem($Panel, 105), $Id)
    $null = Wait-Workspace 'disconnect after saving direct permission' {
        !$Native::IsWindowVisible($Session) -and
            (Read-ProductLog $Viewer.Log | Select-Object -Last 1) -match '\bphase=0 host=0\b' -and
            (Read-ProductLog $Receiver.Log | Select-Object -Last 1) -match '\bphase=0 host=0\b'
    } 20
    $Start = @(Read-ProductLog $Viewer.Log).Count
    $ReceiverStart = @(Read-ProductLog $Receiver.Log).Count
    $Click = Invoke-FlutterAction $Viewer 'Connect' -Event 'dispatch.authorizedReconnect'
    $Frame = Wait-Workspace 'first frame on authorized reconnect' {
        if (Find-FlutterAction $Receiver 'ApproveControl') {
            throw 'The authorized reconnect requested approval again.'
        }
        Find-ProductFrame @(Read-ProductLog $Viewer.Log) $Start
    } 40
    $Confirmed = @(Read-ProductLog $Receiver.Log | Select-Object -Skip $ReceiverStart |
        Where-Object { $_ -match '\bphase=2 host=1\b' })
    if ($Confirmed.Count) { throw 'The receiver entered a confirmation phase after direct authorization.' }
    $Frame['connectToObservationMs'] = $PairClock.Elapsed.TotalMilliseconds - $Click
    Write-PairEvent 'authorizedReconnect' $Frame
}

function Test-ProductFileRoundTrip($Receiver, $Viewer, [string]$Directory, [IntPtr]$Session) {
    $Fixture = [IO.Directory]::CreateDirectory((Join-Path $Directory 'TEST-files')).FullName
    for ($Index = 0; $Index -lt 2; $Index++) {
        $Sender = if ($Index -eq 0) { $Receiver } else { $Viewer }
        $Target = if ($Index -eq 0) { $Viewer } else { $Receiver }
        $Source = Join-Path $Fixture "发送样本-$Index.bin"
        $Destination = Join-Path $Fixture "接收样本-$Index.bin"
        $Content = [byte[]]::new(125000 + $Index * 13000)
        [Random]::new(202605 + $Index).NextBytes($Content)
        [IO.File]::WriteAllBytes($Source, $Content)
        $Overwrite = $Index -eq 1
        if ($Overwrite) { [IO.File]::WriteAllText($Destination, 'previous test file') }
        if (!(Find-FlutterAction $Sender 'SendFile')) {
            $Panel = if ($Index -eq 1) { Open-ProductSessionPanel $Session $Sender.Process.Id }
            if ($Panel) {
                $Tools = [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 117)
                if ([LanRemoteWorkspace.Window]::IsWindowVisible($Tools)) {
                    [LanRemoteWorkspace.Window]::ClickButton($Tools, $Sender.Process.Id)
                }
                [LanRemoteWorkspace.Window]::ClickButton(
                    [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 121), $Sender.Process.Id)
            } else { Invoke-FlutterAction $Sender 'OpenFiles' @(43,12) }
        }
        Invoke-ProductFilePicker $Sender 'SendFile' $Source $Fixture $false
        Invoke-ProductFilePicker $Target 'ReceiveFile' $Destination $Fixture $Overwrite
        $Hash = (Get-FileHash -LiteralPath $Source).Hash
        # The media governor can reserve all but the 32 Kbps file floor.
        $BudgetSeconds = [int][math]::Ceiling($Content.Length * 8 / 32000) + 12
        $null = Wait-Workspace 'receiver file has the source SHA-256' {
            (Test-Path -LiteralPath $Destination -PathType Leaf) -and (Get-FileHash -LiteralPath $Destination).Hash -eq $Hash
        } $BudgetSeconds
        Write-PairEvent 'file.receipt' @{ direction = if ($Index -eq 0) { 'host-to-viewer' } else { 'viewer-to-host' }
            bytes=$Content.Length; sha256=$Hash; overwrite=$Overwrite }
        foreach ($Client in $Sender,$Target) {
            if (Find-FlutterAction $Client 'Close') { Invoke-FlutterAction $Client 'Close' }
        }
    }
}

function Invoke-ProductPair($Candidate, $Hub, [string]$Directory, $Overrides, $UpgradeFrom, $FocusChecks) {
    $ProductVersion = [version]'0.0.0'
    $VersionLabel = ([string]$Candidate.productVersion -split '\+')[0]
    $UsesQualityWindow = [version]::TryParse($VersionLabel, [ref]$ProductVersion) -and $ProductVersion -ge [version]'0.6.3'
    $UsesLiveVideo = $ProductVersion -ge [version]'0.6.4'
    $SupportsRelayOnly = $ProductVersion -ge [version]'0.6.5'
    $InteractiveOwner = $ProductVersion -ge [version]'0.6.6'
    $Ui = @{
        Devices = '我的设备'; Receive = '本机接收'; Settings = if ($UsesQualityWindow) { '设置' } else { '我的' }; Configure = '配置'
        NetworkSettings = '网络'; NetworkTab = '网络与服务'; LegacyNetworkSettings = '连接与代理*'; SelfHosted = '自建服务*'
        AdvancedNetwork = '高级网络设置*'
        NetworkPreferences = '网络偏好*'; RelayOnly = '仅中继*'; SaveNetworkPreferences = '保存网络偏好'
        EnableHub = '启用自建服务*'; Address = '服务器 IPv4*'; Port = 'TCP 端口*'; Pin = '服务证书 SHA-256*'; Save = '保存'
        AllowReceive = '允许远控*'; Add = '添加设备'; Remote = '异地*'
        MakeCode = if ($SupportsRelayOnly) { '生成*添加码' } else { '生成公网添加码' }
        Code = '公网添加码*'; LegacyCode = '添加码*'; Verify = '核对设备'
        InspectPeer = '核对证书'; Close = '关闭'; ApprovePair = '允许配对'; Connect = '连接*'; ApproveControl = '允许本次远控'
        DismissNotice = '关闭提示'; Manage = '管理 {peer}'; PeerDetails = '设备详情'; RevokeTrust = '撤销信任'; Revoke = '撤销'
        OpenFiles = '文件传输*'; SendFile = '发送文件'; ReceiveFile = '接收文件'
        ApplyQuality = '应用到本次会话'; CancelPanel = '取消'
        QualityCategory = if ($UsesQualityWindow) { '画质预设*' } else { '画质与显示*' }; DefaultQuality = '默认画质*'; ClearPreset = '清晰*'
        AdvancedQuality = '高级参数*'; AdaptFrameRate = '自动调整帧率*'
        ThirtyFps = '30'; ThirtyFpsMenu = '30 帧/秒*'; LowerResolution = '720p*'; SwitchToAv1 = '切换到 AV1'
        CloseDisplays = '完成'
        GrantDirect = '允许直接访问本机'; AllowDirect = '允许'; DirectEnabled = '恢复逐次确认'
    }
    foreach ($Key in $Overrides.Keys) {
        if (!$Ui.ContainsKey($Key) -or !($Overrides[$Key] -is [string]) -or [string]::IsNullOrWhiteSpace($Overrides[$Key])) {
            throw "Invalid Flutter label override '$Key'."
        }
        $Ui[$Key] = $Overrides[$Key]
    }
    # Both isolated processes advertise the local computer name. Nearby devices can also have a Manage button.
    $Ui.Manage = $Ui.Manage.Replace('{peer}', [Management.Automation.WildcardPattern]::Escape([Environment]::MachineName))
    $Listeners = [Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners()
    if (!($Listeners | Where-Object { $_.Port -eq $Hub.port -and $_.Address.ToString() -in '127.0.0.1','0.0.0.0' })) {
        throw "The configured TEST Hub is not listening on 127.0.0.1:$($Hub.port)."
    }
    $Journal = Join-Path $Directory 'pair.jsonl'
    $PairClock = [Diagnostics.Stopwatch]::StartNew()
    $Clients = @{}
    $Failure = $null
    Write-PairEvent 'start' @{ hubAddress = $Hub.address; hubPort = $Hub.port; hubPin = $Hub.pin
        hostId = $Hub.hostId; viewerId = $Hub.viewerId; exeSha256 = $Candidate.exeSha256; labels = $Ui }
    try {
        foreach ($Role in 'host','viewer') {
            $ProfileRoot = Join-Path $Directory "TEST-pair-$Role"
            $Data = [IO.Directory]::CreateDirectory((Join-Path $ProfileRoot 'LanRemote')).FullName
            Copy-Item -LiteralPath (Join-Path $Hub.fixture "$Role\identity.bin") -Destination (Join-Path $Data 'identity.bin')
            if ($Role -eq 'viewer' -and $FixedQuality -and $UsesLiveVideo) {
                # 0.6.4 exposes quality only during a connection. Seed this isolated test profile.
                $Profile = if ($InitialAv1) { 'LR3 2560 1440 30 9600 100 0 1 1000000 0 0 LRP1 0 0 0 1' }
                    else { 'LR3 1920 1080 60 12000 35 0 0 1000000 0 0 LRP1 0 0 0 1' }
                [IO.File]::WriteAllText((Join-Path $Data 'video-settings.txt'), $Profile)
            }
            $Payload = if ($Role -eq 'host') { $Candidate.directory }
                elseif ($UpgradeFrom) { $UpgradeFrom.directory }
                else { $Candidate.peerDirectory }
            $Client = Start-ProductClient $Payload $ProfileRoot $Directory
            $Clients[$Role] = $Client
            $Size = Set-ProductWindowSize $Client
            Write-PairEvent "$Role.started" @{ pid = $Client.Process.Id; log = $Client.Log; window = $Size; startUtc = $Client.StartUtc }
            Invoke-FlutterAction $Client 'Settings'
            $Entry = Wait-Workspace 'network settings category or classic configuration' {
                $Category = Find-FlutterAction $Client 'NetworkSettings' @(43,34,37)
                if (!$Category) { $Category = Find-FlutterAction $Client 'NetworkTab' @(43) }
                if (!$Category) { $Category = Find-FlutterAction $Client 'LegacyNetworkSettings' @(43,34,37) }
                if ($Category) { return @{ node = $Category; category = $true } }
                $Inline = Find-FlutterAction $Client 'SelfHosted' @(43)
                if ($Inline) { return @{ node = $Inline; category = $false } }
                $Classic = Find-FlutterAction $Client 'Configure'
                if ($Classic) { return @{ node = $Classic; category = $false } }
            }
            $Entry.node.Press()
            if ($Entry.category) {
                Invoke-FlutterAction $Client 'SelfHosted' @(43,34,37)
            }
            if ($ProductVersion -ge [version]'0.6.37') {
                $Ui.ConnectionCode = '服务连接码*'
                $Ui.JoinRelay = '验证并连接'
                $Field = Wait-FlutterAction $Client 'ConnectionCode' 42
                [LanRemoteWorkspace.Window]::Activate($Client.Window, $Client.Process.Id)
                if (!($Field.Flags -band 4)) { $Field.Focus() }
                [FlutterAccessibility]::Type($Client.Window, $Client.Process.Id,
                    "LRH1:$($Hub.address):$($Hub.port):$($Hub.pin)")
                Invoke-FlutterAction $Client 'JoinRelay'
            } else {
                Invoke-FlutterAction $Client 'EnableHub' 44
                Set-FlutterField $Client 'Address' $Hub.address
                Set-FlutterField $Client 'Port' ([string]$Hub.port)
                Set-FlutterField $Client 'Pin' $Hub.pin
                Invoke-FlutterAction $Client 'Save'
            }
            $null = Wait-Workspace "$Role saved TEST Hub settings" { Test-Path -LiteralPath (Join-Path $Data 'internet.bin') }
            if ($SupportsRelayOnly) { Set-ProductRelayOnly $Client }
        }
        $Receiver = $Clients.host
        $Viewer = $Clients.viewer
        if ($FixedQuality -and !$UsesLiveVideo) {
            Invoke-FlutterAction $Viewer 'QualityCategory' @(43,34,37)
            Invoke-FlutterAction $Viewer 'DefaultQuality' @(43,34,37)
            Invoke-FlutterAction $Viewer 'ClearPreset'
            Invoke-FlutterAction $Viewer 'AdvancedQuality' @(41,43,34,37,45)
            Invoke-FlutterAction $Viewer 'AdaptFrameRate' 44
            Invoke-FlutterAction $Viewer 'Save'
            Write-PairEvent 'viewer.fixedQuality' @{ preset='清晰'; adaptiveFrameRate = $false }
        }
        Invoke-FlutterAction $Viewer 'Devices'
        $null = Wait-FlutterAction $Viewer 'Add'
        if (Find-FlutterAction $Viewer 'Connect' 43 $false) { throw 'Viewer already has a trusted device.' }
        Invoke-FlutterAction $Receiver 'Receive'
        $null = Wait-FlutterAction $Receiver 'AllowReceive' 44
        if ($PairingOnly) {
            Write-PairEvent 'receiver.ready' @{ pid = $Receiver.Process.Id }
        } else {
            Write-PairEvent 'receiver.ready' (Save-StableProductWindow $Receiver $Directory 'flutter-receiving')
        }
        Invoke-FlutterAction $Receiver 'AllowReceive' 44
        if ($SupportsRelayOnly) {
            $Direct = Get-NetTCPConnection -OwningProcess $Receiver.Process.Id -State Listen -ErrorAction SilentlyContinue |
                Where-Object LocalPort -in 45861,45862
            if ($Direct) { throw 'Relay-only package test opened a LAN control or pairing listener.' }
            Write-PairEvent 'receiver.relayOnly' @{ directLanListeners = 0 }
        }
        $null = Invoke-FlutterAction $Receiver 'MakeCode' -Event 'dispatch.makeCode'
        $Code = Wait-Workspace 'relay pairing code from the owned receiver' {
            foreach ($Node in (Get-FlutterNodes $Receiver)) {
                foreach ($Value in @($Node.Name, $Node.Value)) {
                    if ($Value -cmatch '^(LR2:\S+|[0-9]{8})$') { return $Value.Trim() }
                }
            }
        }
        if ($Code -cmatch '^[0-9]{8}$') {
            Write-PairEvent 'receiver.codeReady' @{ protocol = 'numeric'; digits = $Code.Length }
        } else {
            $Fields = $Code.Split(':')
            if ($Fields.Count -ne 6 -or $Fields[1] -cne $Hub.address -or $Fields[2] -cne [string]$Hub.port -or
                $Fields[3] -ine $Hub.hostId -or $Fields[4] -ine $Hub.pin -or $Fields[5] -notmatch '^[0-9a-f]{64}$') {
                throw 'Receiver code does not match the expected TEST host, Hub endpoint and pin.'
            }
            Write-PairEvent 'receiver.codeVerified' @{ protocol = 'LR2'; receiverFingerprint = $Hub.hostId }
        }
        Invoke-FlutterAction $Receiver 'Devices'
        Invoke-FlutterAction $Viewer 'Add'
        $null = Wait-FlutterAction $Viewer 'Verify'
        $SegmentRoles = @(43,44,45,37)
        $EntryKind = Wait-Workspace 'public pairing tab or preview code field' {
            if (Find-FlutterAction $Viewer 'Remote' $SegmentRoles) { return 'remote' }
            if (Find-FlutterAction $Viewer 'LegacyCode' 42) { return 'legacy' }
        }
        if ($EntryKind -eq 'remote') {
            Invoke-FlutterAction $Viewer 'Remote' $SegmentRoles
            Set-FlutterField $Viewer 'Code' $Code
        } else { Set-FlutterField $Viewer 'LegacyCode' $Code }
        $Fields = $Code = $null
        $PairLine = @(Get-Content -LiteralPath $Viewer.Log).Count
        $HostLine = @(Get-Content -LiteralPath $Receiver.Log).Count
        $RequestedMs = Invoke-FlutterAction $Viewer 'Verify' -Event 'dispatch.verify'
        $PairApproval = Wait-Workspace 'local pairing prompt or completed portable pairing on both clients' {
            if (Find-FlutterAction $Receiver 'ApprovePair') { return 'prompt' }
            if ($Size.fixed -and
                (Get-Content -LiteralPath $Receiver.Log | Select-Object -Skip $HostLine | Where-Object { $_ -match '\bstatus=paired\b' }) -and
                (Get-Content -LiteralPath $Viewer.Log | Select-Object -Skip $PairLine | Where-Object { $_ -match '\bstatus=paired\b' })) {
                return 'automatic'
            }
        } 25
        $ApprovedMs = if ($PairApproval -eq 'prompt') {
            Confirm-FlutterRequest $Receiver 'ApprovePair' $Hub.viewerId
        }
        $Paired = Wait-Workspace 'new authenticated pair in viewer diagnostics' {
            Get-Content -LiteralPath $Viewer.Log | Select-Object -Skip $PairLine |
                Where-Object { $_ -match '\bstatus=paired\b' } | Select-Object -First 1
        }
        Write-PairEvent 'paired' @{ raw = $Paired.PSObject.BaseObject; approval = $PairApproval
            requestToTrustObservedMs = $PairClock.Elapsed.TotalMilliseconds - $RequestedMs
            approvalToTrustObservedMs = if ($null -ne $ApprovedMs) { $PairClock.Elapsed.TotalMilliseconds - $ApprovedMs } }
        $null = Wait-FlutterAction $Viewer 'Manage'
        if ($PairApproval -eq 'automatic') {
            Test-PairedDeviceIdentity $Receiver $Hub.viewerId
            Test-PairedDeviceIdentity $Viewer $Hub.hostId
            Write-PairEvent 'pairedDevice.identities' @{ hostMatched=$true; viewerMatched=$true }
        }
        # 0.5 shows a second Connect action in the success notice. Use the device row.
        $Notice = Find-FlutterAction $Viewer 'DismissNotice'
        if ($Notice) {
            $Notice.Press()
            $null = Wait-Workspace 'dismissed paired notice' { !(Find-FlutterAction $Viewer 'DismissNotice') }
        }
        $null = Wait-FlutterAction $Viewer 'Connect'
        if ($PairingOnly) {
            Write-PairEvent 'pairedDevice.connectAvailable' @{ peer = $Hub.hostId }
            return
        }
        if ($UpgradeFrom) {
            $LegacyFromLine = @(Read-ProductLog $Viewer.Log).Count
            $null = Invoke-FlutterAction $Viewer 'Connect' -Event 'dispatch.legacyConnect'
            $null = Confirm-FlutterRequest $Receiver 'ApproveControl' $Hub.viewerId
            $LegacyFrame = Wait-Workspace 'new receiver streams to the previous release' {
                Find-ProductFrame @(Read-ProductLog $Viewer.Log) $LegacyFromLine
            } 55
            Write-PairEvent 'viewer.legacyFrame' $LegacyFrame
            $Profile = $Viewer.ProfileRoot
            $Config = Join-Path $Profile 'LanRemote'
            $BeforeUpgrade = [ordered]@{}
            foreach ($Name in 'identity.bin','trust.bin','video-settings.txt','internet.bin') {
                $BeforeUpgrade[$Name] = (Get-FileHash -LiteralPath (Join-Path $Config $Name)).Hash
            }
            $LegacyLog = $Viewer.Log
            $ReceiverFromLine = @(Read-ProductLog $Receiver.Log).Count
            $Clients.Remove('viewer')
            Stop-ProductClient $Viewer
            $null = Wait-Workspace 'receiver idle after closing the previous release' {
                Read-ProductLog $Receiver.Log | Select-Object -Skip $ReceiverFromLine |
                    Where-Object { $_ -match '\bphase=0 host=0\b' } | Select-Object -First 1
            } 15
            Move-Item -LiteralPath $LegacyLog -Destination (Join-Path $Directory 'viewer-before-upgrade.stats.log')
            $Viewer = Start-ProductClient $Candidate.peerDirectory $Profile $Directory
            $Clients['viewer'] = $Viewer
            $null = Set-ProductWindowSize $Viewer
            $null = Wait-FlutterAction $Viewer 'Connect'
            foreach ($Name in $BeforeUpgrade.Keys) {
                if ((Get-FileHash -LiteralPath (Join-Path $Config $Name)).Hash -ne $BeforeUpgrade[$Name]) {
                    throw "The candidate changed $Name while opening the previous release's profile."
                }
            }
            Write-PairEvent 'viewer.upgraded' @{
                from=$UpgradeFrom.productVersion; to=$Candidate.productVersion; files=@($BeforeUpgrade.Keys)
                reusedDeviceRow=$true; pid=$Viewer.Process.Id
            }
        }
        Write-PairEvent 'viewer.pairedWindow' (Save-StableProductWindow $Viewer $Directory 'flutter-paired')

        $ConnectLine = @(Get-Content -LiteralPath $Viewer.Log).Count
        $ConnectMs = Invoke-FlutterAction $Viewer 'Connect' -Event 'dispatch.connect'
        $ControlMs = Confirm-FlutterRequest $Receiver 'ApproveControl' $Hub.viewerId
        $AppProcess = $Viewer.Process
        $Frame = Wait-Workspace 'first native viewer sink sample after Connect' {
            Find-ProductFrame @(Get-Content -LiteralPath $Viewer.Log) $ConnectLine
        } 55
        $Frame['connectToObservationMs'] = $PairClock.Elapsed.TotalMilliseconds - $ConnectMs
        $Frame['approvalToObservationMs'] = $PairClock.Elapsed.TotalMilliseconds - $ControlMs
        Write-PairEvent 'firstFrame' $Frame
        $Session = Wait-Workspace 'one owned, visible native session and video surface' {
            $Windows = @([LanRemoteWorkspace.Window]::VisibleWindows($AppProcess.Id) | Where-Object {
                [LanRemoteWorkspace.Window]::ClassName($_) -ceq 'LanRemote.Session'
            })
            if ($Windows.Count -eq 1) {
                $Surface = [LanRemoteWorkspace.Window]::VideoSurface($Windows[0])
                if ([LanRemoteWorkspace.Window]::Owned($Surface, $AppProcess.Id) -and [LanRemoteWorkspace.Window]::IsWindowVisible($Surface)) {
                    return $Windows[0]
                }
            }
        }
        $Live = Wait-Workspace 'positive viewer receive FPS after Connect' {
            Find-ProductFrame @(Get-Content -LiteralPath $Viewer.Log) $ConnectLine -Live
        } 30
        $Live['sessionHwnd'] = $Session.ToInt64()
        Write-PairEvent 'liveVideo' $Live
        $InlineRates = $false
        if ($Panel = Open-ProductSessionPanel $Session $AppProcess.Id) {
            $Evidence = $Directory
            if ($InteractiveOwner) {
                $FrameRect = New-Object LanRemoteWorkspace.Window+Rect
                $SurfaceRect = New-Object LanRemoteWorkspace.Window+Rect
                $Video = [LanRemoteWorkspace.Window]::VideoSurface($Session)
                if ([LanRemoteWorkspace.Window]::GetWindowRect($Session, [ref]$FrameRect) -and
                    [LanRemoteWorkspace.Window]::GetWindowRect($Video, [ref]$SurfaceRect) -and $SurfaceRect.Top -gt $FrameRect.Top) {
                    Write-PairEvent 'session.caption' (Save-WorkspaceImage $Session 'session-caption' '' ($SurfaceRect.Top - $FrameRect.Top))
                }
            }
            Write-PairEvent 'session.picture' (Save-WorkspaceImage $Panel 'session-picture' '')
            [LanRemoteWorkspace.Window]::ClickButton(
                [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 118), $AppProcess.Id)
            if ($InteractiveOwner) {
                $DisplayTool = Wait-ProductQualityWindow $Session $AppProcess.Id
                $DisplayClient = [pscustomobject]@{ Process = $AppProcess; Window = $DisplayTool }
                $null = Wait-FlutterAction $DisplayClient 'CloseDisplays'
                Write-PairEvent 'session.display' (Save-StableProductWindow $DisplayClient $Directory 'session-display')
                Invoke-FlutterAction $DisplayClient 'CloseDisplays'
                $null = Wait-Workspace 'closed display window' { ![LanRemoteWorkspace.Window]::IsWindowVisible($DisplayTool) }
                $Panel = Open-ProductSessionPanel $Session $AppProcess.Id
            } else {
                Write-PairEvent 'session.display' (Save-WorkspaceImage $Panel 'session-display' '')
                [LanRemoteWorkspace.Window]::ClickButton(
                    [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 128), $AppProcess.Id)
            }
            $Tools = [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 117)
            $OpenedTools = [LanRemoteWorkspace.Window]::IsWindowVisible($Tools)
            if ($OpenedTools) {
                [LanRemoteWorkspace.Window]::ClickButton($Tools, $AppProcess.Id)
            }
            Write-PairEvent 'session.tools' (Save-WorkspaceImage $Panel 'session-tools' '')
            $Picture = [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 116)
            $Back = [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 128)
            if ([LanRemoteWorkspace.Window]::IsWindowVisible($Picture)) {
                [LanRemoteWorkspace.Window]::ClickButton($Picture, $AppProcess.Id)
            } elseif ($OpenedTools -and [LanRemoteWorkspace.Window]::IsWindowVisible($Back)) {
                [LanRemoteWorkspace.Window]::ClickButton($Back, $AppProcess.Id)
            }
            $AppProcess.Refresh()
            $BeforeToolBytes = $AppProcess.PrivateMemorySize64
            $QualityClock = [Diagnostics.Stopwatch]::StartNew()
            [LanRemoteWorkspace.Window]::ClickButton(
                [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 101), $AppProcess.Id)
            $Slider = [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 169)
            $InlineRates = [LanRemoteWorkspace.Window]::IsWindowVisible($Slider) -and
                [LanRemoteWorkspace.Window]::ClassName($Slider) -eq 'msctls_trackbar32'
            if ($InlineRates) {
                Write-PairEvent 'session.qualityReady' @{ separateWindow = $false
                    elapsedMs = $QualityClock.Elapsed.TotalMilliseconds; bitrateSlider = $true }
                Write-PairEvent 'session.qualityMenu' (Save-WorkspaceImage $Panel 'session-quality-menu' '')
                if ($FixedQuality) {
                    $StartLine = @(Read-ProductLog $Viewer.Log).Count
                    $Thirty = [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 158)
                    [LanRemoteWorkspace.Window]::ClickButton($Thirty, $AppProcess.Id)
                    $Adjusted = Wait-Workspace 'native 30 FPS choice applied' {
                        $New = @(Read-ProductLog $Viewer.Log | Select-Object -Skip $StartLine |
                            Where-Object { $_ -match '\bfps_limit=30\b' })
                        Find-ProductFrame $New 0 -Live
                    } 24
                    Write-PairEvent 'session.qualityApplied' @{ requestedFps=30; generation=$Adjusted.generation; raw=$Adjusted.raw }
                }
                if ([LanRemoteWorkspace.Window]::IsWindowVisible($Panel)) {
                    [LanRemoteWorkspace.Window]::ClickButton(
                        [LanRemoteWorkspace.Window]::GetDlgItem($Session, 103), $AppProcess.Id)
                }
            } else {
                if ([LanRemoteWorkspace.Window]::IsWindowVisible([LanRemoteWorkspace.Window]::GetDlgItem($Panel, 145))) {
                    Write-PairEvent 'session.qualityMenu' (Save-WorkspaceImage $Panel 'session-quality-menu' '')
                }
                $QualityClient = $Viewer
                if ($UsesQualityWindow) {
                    $Tool = Wait-ProductQualityWindow $Session $AppProcess.Id
                    $Inline = [LanRemoteWorkspace.Window]::IsChild($Session, $Tool)
                    if ([LanRemoteWorkspace.Window]::IsWindowEnabled($Session) -ne $InteractiveOwner -or
                        ![LanRemoteWorkspace.Window]::IsWindowEnabled($Viewer.Window)) {
                        throw 'The session quality window did not isolate focus from the remote video.'
                    }
                    $QualityClient = [pscustomobject]@{ Process = $AppProcess; Window = $Tool }
                }
                $null = Wait-FlutterAction $QualityClient 'ApplyQuality'
                $AppProcess.Refresh()
                Write-PairEvent 'session.qualityReady' @{ separateWindow = $UsesQualityWindow -and !$Inline; elapsedMs=$QualityClock.Elapsed.TotalMilliseconds
                    privateBytesWhileOpen = $AppProcess.PrivateMemorySize64; privateBytesBefore = $BeforeToolBytes }
                Write-PairEvent 'session.quality' (Save-StableProductWindow $QualityClient $Directory 'session-quality')
                if ($UsesQualityWindow -and $FixedQuality) {
                    $Settings = Join-Path $Viewer.ProfileRoot 'LanRemote\video-settings.txt'
                    $BeforeSettings = (Get-FileHash -LiteralPath $Settings).Hash
                    $StartLine = @(Get-Content -LiteralPath $Viewer.Log).Count
                    if ($UsesLiveVideo) { Invoke-FlutterAction $QualityClient 'LowerResolution' }
                    if (Find-FlutterAction $QualityClient 'ThirtyFps') {
                        Invoke-FlutterAction $QualityClient 'ThirtyFps'
                    } elseif (!(Find-FlutterAction $QualityClient 'ThirtyFpsMenu' @(43,34,37,44,45,46,33))) {
                        Open-ProductFrameRateMenu $QualityClient
                        Invoke-FlutterAction $QualityClient 'ThirtyFpsMenu' @(43,34,37,44,45,46,33)
                    }
                    Invoke-FlutterAction $QualityClient 'ApplyQuality'
                    $null = Wait-Workspace 'closed quality window and enabled session' {
                        ![LanRemoteWorkspace.Window]::IsWindowVisible($Tool) -and
                            [LanRemoteWorkspace.Window]::IsWindowEnabled($Session)
                    } 12
                    $Adjusted = Wait-Workspace 'new video after applying session quality' {
                        $New = @(Read-ProductLog $Viewer.Log | Select-Object -Skip $StartLine)
                        if ($UsesLiveVideo) {
                            if ($New | Where-Object { $_ -match '\bphase=[0-35] host=0\b' }) {
                                throw 'Changing the video format interrupted the session.'
                            }
                            $Smaller = @($New | Where-Object { $_ -match '\bheight=(\d+)\b' -and [int]$Matches[1] -le 720 })
                            Find-ProductFrame $Smaller 0 -Generation $Live.generation -Live
                        } else {
                            $Reconnected = @($New | Where-Object { $_ -match '\bphase=4 host=0 generation=(\d+)\b' -and [long]$Matches[1] -gt $Live.generation })
                            Find-ProductFrame $Reconnected 0 -Live
                        }
                    } 50
                    if ((Get-FileHash -LiteralPath $Settings).Hash -ne $BeforeSettings) {
                        throw 'Changing the current session modified the saved defaults.'
                    }
                    $AppProcess.Refresh()
                    Write-PairEvent 'session.qualityApplied' @{ requestedFps=30; generation=$Adjusted.generation
                        live=$UsesLiveVideo; raw=$Adjusted.raw
                        defaultSha256=$BeforeSettings; privateBytesAfterClose=$AppProcess.PrivateMemorySize64 }
                } else {
                    Invoke-FlutterAction $QualityClient 'CancelPanel'
                    if ($UsesQualityWindow) {
                        $null = Wait-Workspace 'restored native session input' {
                            ![LanRemoteWorkspace.Window]::IsWindowVisible($Tool) -and
                                [LanRemoteWorkspace.Window]::IsWindowEnabled($Session)
                        } 12
                    }
                }
            }
        }
        if ($SessionMatrix -and $InteractiveOwner -and $FixedQuality) {
            Test-ProductQualityMatrix $Viewer $Session $Live.generation $Directory ($ProductVersion -ge [version]'0.6.8')
        }
        if ($UsesQualityWindow -and !$InlineRates) {
            for ($Attempt = 1; $Attempt -le 3; $Attempt++) {
                $Panel = Open-ProductSessionPanel $Session $AppProcess.Id
                [LanRemoteWorkspace.Window]::ClickButton(
                    [LanRemoteWorkspace.Window]::GetDlgItem($Panel, 101), $AppProcess.Id)
                $Tool = Wait-ProductQualityWindow $Session $AppProcess.Id
                $QualityClient = [pscustomobject]@{ Process = $AppProcess; Window = $Tool }
                $null = Wait-FlutterAction $QualityClient 'CancelPanel'
                if ([LanRemoteWorkspace.Window]::IsChild($Session, $Tool)) {
                    [LanRemoteWorkspace.Window]::Activate($Session, $AppProcess.Id)
                } else {
                    [LanRemoteWorkspace.Window]::Activate($Tool, $AppProcess.Id)
                }
                $Foreground = [LanRemoteWorkspace.Window]::GetForegroundWindow()
                $PreviousFocus = [LanRemoteWorkspace.Window]::FocusInThread($Tool)
                $VerifyFocus = $Foreground -eq $Tool -or $PreviousFocus -eq $Tool -or
                    [LanRemoteWorkspace.Window]::IsChild($Tool, $PreviousFocus)
                Invoke-FlutterAction $QualityClient 'CancelPanel'
                try {
                    $FocusResult = Wait-Workspace 'enabled session after reopening and cancelling the quality tool' {
                        if ([LanRemoteWorkspace.Window]::IsWindowVisible($Tool) -or
                            ![LanRemoteWorkspace.Window]::IsWindowEnabled($Session)) { return }
                        $ActiveWindow = [LanRemoteWorkspace.Window]::GetForegroundWindow()
                        if ($ActiveWindow -ne [IntPtr]::Zero -and
                            ![LanRemoteWorkspace.Window]::Owned($ActiveWindow, $AppProcess.Id)) {
                            return 'EXTERNAL_FOREGROUND'
                        }
                        if ([LanRemoteWorkspace.Window]::FocusInThread($Session) -eq
                            [LanRemoteWorkspace.Window]::VideoSurface($Session)) { return 'PASS' }
                        if (!$VerifyFocus) { return 'NOT_OBSERVED_IN_TOOL' }
                    } 10
                    if ($FocusResult -eq 'EXTERNAL_FOREGROUND') {
                        Write-PairEvent 'session.foregroundInterrupted' @{
                            foreground = [LanRemoteWorkspace.Window]::ClassName([LanRemoteWorkspace.Window]::GetForegroundWindow())
                        }
                    }
                } catch {
                    $Foreground = [LanRemoteWorkspace.Window]::GetForegroundWindow()
                    $Focus = [LanRemoteWorkspace.Window]::FocusInThread($Session)
                    Write-PairEvent 'session.qualityFocus' @{
                        toolVisible = [LanRemoteWorkspace.Window]::IsWindowVisible($Tool)
                        sessionEnabled = [LanRemoteWorkspace.Window]::IsWindowEnabled($Session)
                        foreground = [LanRemoteWorkspace.Window]::ClassName($Foreground)
                        focus = [LanRemoteWorkspace.Window]::ClassName($Focus)
                    }
                    throw
                }
                $AppProcess.Refresh()
                $Observation = @{ attempt = $Attempt; sessionEnabled = $true
                    videoFocus = $FocusResult
                    foregroundTool = $Foreground -eq $Tool
                    privateBytesAfterClose = $AppProcess.PrivateMemorySize64 }
                $FocusChecks.Add($Observation)
                Write-PairEvent 'session.qualityCancelled' $Observation
            }
        }
        if ($SupportsRelayOnly) {
            $Panel = Open-ProductSessionPanel $Session $AppProcess.Id
            $Native = [LanRemoteWorkspace.Window]
            $Tools = $Native::GetDlgItem($Panel, $(if ($InlineRates) { 150 } else { 117 }))
            if ($Native::IsWindowVisible($Tools)) { $Native::ClickButton($Tools, $AppProcess.Id) }
            $Native::ClickButton($Native::GetDlgItem($Panel, 135), $AppProcess.Id)
            $Touchpad = $Native::GetDlgItem($Panel, 137)
            $null = Wait-Workspace 'touch modes in the native session panel' {
                $Native::IsWindowVisible($Touchpad) -and $Native::IsWindowEnabled($Touchpad)
            }
            Write-PairEvent 'session.touch' (Save-WorkspaceImage $Panel 'session-touch' '')
            $Native::ClickButton($Touchpad, $AppProcess.Id)
            $null = Wait-Workspace 'touch mode selection returned to the live session' {
                !$Native::IsWindowVisible($Panel) -and $Native::IsWindowEnabled($Session)
            }
        }
        if ($RoundTripFiles) { Test-ProductFileRoundTrip $Receiver $Viewer $Directory $Session }
        if ($SessionMatrix -and $InteractiveOwner) { Test-ProductAuthorizedReconnect $Receiver $Viewer $Session }

        Invoke-FlutterAction $Receiver 'Devices'
        Invoke-FlutterAction $Receiver 'Manage'
        Invoke-FlutterAction $Receiver 'RevokeTrust' @(43,12)
        $null = Wait-FlutterAction $Receiver 'Revoke'
        $VBefore = @(Get-Content -LiteralPath $Viewer.Log)
        $HBefore = @(Get-Content -LiteralPath $Receiver.Log)
        if ($VBefore[-1] -notmatch '\bphase=4 host=0 generation=[1-9]\d*\b' -or $HBefore[-1] -notmatch '\bphase=4 host=1\b') {
            throw 'The authenticated session is no longer streaming before revocation.'
        }
        $RevokeMs = Invoke-FlutterAction $Receiver 'Revoke' -Event 'dispatch.revoke'
        $Stopped = Wait-Workspace 'both TEST processes idle and receiver trust row removed' {
            $VAfter = @(Get-Content -LiteralPath $Viewer.Log | Select-Object -Skip $VBefore.Count)
            $HAfter = @(Get-Content -LiteralPath $Receiver.Log | Select-Object -Skip $HBefore.Count)
            if ($VAfter.Count -and $HAfter.Count -and $VAfter[-1] -match '\bphase=0 host=0\b' -and
                $HAfter[-1] -match '\bphase=0 host=0\b' -and (Find-FlutterAction $Receiver 'Add') -and
                !(Find-FlutterAction $Receiver 'Manage' 43 $false)) {
                return @{ viewer = $VAfter[-1].PSObject.BaseObject; host = $HAfter[-1].PSObject.BaseObject; trustRowRemoved = $true }
            }
        } 30
        $Stopped['revokeToObservationMs'] = $PairClock.Elapsed.TotalMilliseconds - $RevokeMs
        Write-PairEvent 'revoked' $Stopped
        Write-PairEvent 'receiver.afterRevoke' (Save-StableProductWindow $Receiver $Directory 'flutter-revoked')
    } catch {
        $Failure = $_
        Write-PairEvent 'failed' @{ error = $_.Exception.Message }
        foreach ($Role in $Clients.Keys) {
            try {
                # Only action names. Editable values may contain the one-time code.
                $Names = @(Get-FlutterNodes $Clients[$Role] | Where-Object { $_.Role -in 12,37,42,43,44,45 } | ForEach-Object {
                    "[$($_.Role)] " + ($_.Name -replace 'LR[12]:\S+', '[redacted]')
                } | Sort-Object -Unique)
                Write-PairEvent "$Role.visibleActions" $Names
            } catch { Write-Verbose $_.Exception.Message }
        }
        throw
    } finally {
        foreach ($Role in $Clients.Keys) {
            if (Test-Path -LiteralPath $Clients[$Role].Log -PathType Leaf) {
                Copy-Item -LiteralPath $Clients[$Role].Log -Destination (Join-Path $Directory "$Role.stats.log")
            }
        }
        $CloseErrors = @(
            foreach ($Role in 'viewer','host') {
                if ($Clients.ContainsKey($Role)) {
                    try { Stop-ProductClient $Clients[$Role] } catch { $_.Exception.Message }
                }
            }
        )
        if ($CloseErrors.Count) {
            Write-PairEvent 'cleanupFailed' $CloseErrors
            if (!$Failure) { throw ($CloseErrors -join '. ') }
        }
    }
    Write-PairEvent 'complete' @{ closedTestClients = 2 }
}

$Measure = $Mode -in 'Benchmark','All'
$Pair = $Mode -in 'Pair','All'
if ($PairingOnly -and ($Mode -ne 'Pair' -or $RoundTripFiles -or $VerifyUpgrade -or $SessionMatrix -or $QualitySamples)) {
    throw 'Supply -PairingOnly with -Mode Pair for enrollment and pairing without a streaming session.'
}
if ($Measure -and !$LegacyArchive) { throw 'Supply -LegacyArchive for the GUI comparison.' }
if ($VerifyUpgrade -and (!$Pair -or !$LegacyArchive -or !$FixedQuality)) {
    throw 'Supply -Mode Pair, -LegacyArchive and -FixedQuality for the profile upgrade check.'
}
if ($QualitySamples -and (!$Pair -or !$FixedQuality -or !$SessionMatrix -or $InitialAv1)) {
    throw 'Supply -Mode Pair, -FixedQuality and -SessionMatrix with -QualitySamples.'
}
if ($QualityMotion -and !$QualitySamples) { throw 'Supply -QualitySamples with -QualityMotion.' }
if ($Pair -and !$LoopbackServerArchive -and (!$HubConfigDirectory -or !$HubFixtureDirectory)) {
    throw 'Supply -LoopbackServerArchive, or -HubConfigDirectory and -HubFixtureDirectory for a running local relay.'
}
Add-Type -AssemblyName System.IO.Compression,System.IO.Compression.FileSystem
$Base = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($EvidenceRoot)
$null = [IO.Directory]::CreateDirectory($Base)
$Run = (New-Item -ItemType Directory -Path (Join-Path $Base ('run-' + [guid]::NewGuid().ToString('N')))).FullName
$ReportPath = Join-Path $Run 'result.json'
$Report = [ordered]@{
    status = 'RUNNING'; mode = $Mode; startUtc = [datetime]::UtcNow.ToString('o'); evidence = $Run
    pairingOnly = [bool]$PairingOnly
    os = [Environment]::OSVersion.VersionString; powershell = $PSVersionTable.PSVersion.ToString()
    stopwatchFrequency = [Diagnostics.Stopwatch]::Frequency
    stages = [ordered]@{ integrity = 'NOT_RUN'; benchmark = 'NOT_RUN'; prepareHubFixture = 'NOT_RUN'; pair = 'NOT_RUN'; appearance = 'NOT_RUN' }
}
Write-Host "Flutter product evidence: $Run"
$Report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $ReportPath -Encoding UTF8
$OldDpi = [IntPtr]::Zero
$RelayWorkers = [Collections.Generic.List[Diagnostics.Process]]::new()
$Stage = 'integrity'
try {
    $Report.stages[$Stage] = 'RUNNING'
    $Report.candidate = Expand-ProductArchive $Archive (Join-Path $Run 'candidate') -Flutter
    if ($LegacyArchive) { $Report.legacy = Expand-ProductArchive $LegacyArchive (Join-Path $Run 'legacy') }
    $Report.stages[$Stage] = 'PASS'
    $Stage = 'setup'
    if ($Mode -ne 'Integrity') {
        . (Join-Path $PSScriptRoot 'Test-WindowsWorkspace.ps1') -LoadOnly
        . (Join-Path $PSScriptRoot 'Measure-WindowsWorkspace.ps1')
    }
    if ($Measure -or $Mode -in 'Appearance','PrepareHubFixture' -or ($Pair -and $LoopbackServerArchive)) {
        $ToolDir = [IO.Directory]::CreateDirectory((Join-Path $Run 'TEST-tools')).FullName
        $Tool = Join-Path $ToolDir 'lr_remote_tests.exe'
        Copy-Item -LiteralPath $Probe -Destination $Tool
        $Report.seedToolSha256 = (Get-FileHash -LiteralPath $Tool).Hash
    }
    if ($Measure -or $Pair -or $Mode -eq 'Appearance') {
        Initialize-WorkspaceUI
        Add-Type -AssemblyName System.Windows.Forms
        $OldDpi = [LanRemoteWorkspace.Window]::SetThreadDpiAwarenessContext([IntPtr](-4))
        if ($OldDpi -eq [IntPtr]::Zero) { throw 'Could not enter per-monitor v2 DPI awareness.' }
    }
    if ($Mode -eq 'PrepareHubFixture') {
        $Stage = 'prepareHubFixture'
        $Report.stages[$Stage] = 'RUNNING'
        $Report.hubFixtureDirectory = New-ProductHubFixture $Tool $Report.candidate.directory $Run
        $Report.stages[$Stage] = 'PASS'
        Write-Host "TEST admission list: $($Report.hubFixtureDirectory)\devices.allow"
    }
    if ($Measure) {
        $Stage = 'benchmark'
        $Report.stages[$Stage] = 'RUNNING'
        $Report.benchmark = Join-Path $Run 'benchmark.json'
        $Report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $ReportPath -Encoding UTF8
        if ($Report.candidate.exeSha256 -eq $Report.legacy.exeSha256) { throw 'Candidate and legacy GUI executables are identical.' }
        Measure-ProductComparison $Report.candidate $Report.legacy $Tool $Run $Runs $SettleSeconds $IdleSeconds
        $Report.stages[$Stage] = 'COMPLETE'
    }
    if ($Mode -eq 'Appearance') {
        $Stage = 'appearance'
        $Report.stages[$Stage] = 'RUNNING'
        . (Get-Item -LiteralPath $MsaaScript).FullName
        $Report.appearance = Test-ProductAppearance $Report.candidate $Run $Tool
        $Report.stages[$Stage] = 'PASS'
    }
    if ($Pair) {
        $Stage = 'pair'
        $Report.stages[$Stage] = 'RUNNING'
        $Report.pairJournal = Join-Path $Run 'pair.jsonl'
        $Report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $ReportPath -Encoding UTF8
        $PeerPayload = Expand-ProductArchive $Archive (Join-Path $Run 'candidate-peer') -Flutter
        if ($PeerPayload.zipSha256 -ne $Report.candidate.zipSha256) { throw 'The archive changed between extractions.' }
        $Report.candidate.peerDirectory = $PeerPayload.directory
        if ($LoopbackServerArchive) {
            if ([version](($Report.candidate.productVersion -split '\+')[0]) -lt [version]'0.6.5') {
                throw 'The disposable relay run requires a client with the relay-only preference.'
            }
            $Fixture = New-ProductHubFixture $Tool $Report.candidate.directory $Run
            $HubSettings = Start-ProductLoopbackRelay $LoopbackServerArchive $Fixture $Run $RelayWorkers
            $Report.loopbackRelay = @{ address = $HubSettings.address; port = $HubSettings.port; processes = @($RelayWorkers.Id) }
        } else {
            $HubSettings = Get-ProductHub $HubConfigDirectory $HubFixtureDirectory
        }
        $Accessibility = (Get-Item -LiteralPath $MsaaScript).FullName
        $Report.msaaSha256 = (Get-FileHash -LiteralPath $Accessibility).Hash
        . $Accessibility
        $UpgradeFrom = if ($VerifyUpgrade) { $Report.legacy }
        $Report.pairFocus = [Collections.Generic.List[object]]::new()
        Invoke-ProductPair $Report.candidate $HubSettings $Run $Labels $UpgradeFrom $Report.pairFocus
        $Report.stages[$Stage] = 'PASS'
    }
    $Report.status = 'PASS'
} catch {
    $Report.status = 'FAIL'
    $Report.stages[$Stage] = 'FAIL'
    $Report.error = $_.Exception.Message
    $Report.location = $_.ScriptStackTrace
    throw
} finally {
    if ($OldDpi -ne [IntPtr]::Zero) { $null = [LanRemoteWorkspace.Window]::SetThreadDpiAwarenessContext($OldDpi) }
    $RelayClosed = $true
    foreach ($Worker in $RelayWorkers) {
        try {
            if (!$Worker.HasExited) { $Worker.Kill() }
            if (!$Worker.WaitForExit(5000)) { throw 'The disposable relay did not close.' }
        } catch {
            $RelayClosed = $false
            Write-Warning $_.Exception.Message
        } finally {
            $Worker.Dispose()
        }
    }
    if ($Report.Contains('loopbackRelay')) { $Report.loopbackRelay.exited = $RelayClosed }
    if ($KeepWorkFiles) {
        $Report.cleanup = [ordered]@{ status = 'RETAINED' }
    } else {
        try {
            $Report.cleanup = Clear-ProductWorkFiles $Run ($Report.stages.prepareHubFixture -eq 'PASS')
            foreach ($Variant in 'candidate','legacy') {
                if ($Report.Contains($Variant) -and $Variant -in $Report.cleanup.removed) {
                    $Report[$Variant].directory = $null
                }
            }
            if ('candidate-peer' -in $Report.cleanup.removed) { $Report.candidate.peerDirectory = $null }
        } catch {
            $Report.cleanup = [ordered]@{ status = 'FAIL'; errors = @($_.Exception.Message) }
        }
        if ($Report.cleanup.status -eq 'FAIL') {
            $Report.status = 'FAIL'
            Write-Warning ($Report.cleanup.errors -join [Environment]::NewLine)
        }
    }
    if (!$RelayClosed) {
        $Report.status = 'FAIL'
        $Report.cleanup.status = 'FAIL'
    }
    $Report.endUtc = [datetime]::UtcNow.ToString('o')
    $Report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $ReportPath -Encoding UTF8
}
if ($Report.cleanup.status -eq 'FAIL') { throw "Temporary work files could not be removed. See $ReportPath." }
Write-Host "$Mode passed. Results: $ReportPath"
