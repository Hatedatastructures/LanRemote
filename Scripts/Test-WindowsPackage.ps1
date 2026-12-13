[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Archive,
    [string]$DesktopProbe,
    [ValidateRange(1,20)]
    [int]$DesktopProbeRuns = 1,
    [ValidateSet(30,60,120)]
    [int[]]$Av1Rates,
    [switch]$UpgradeProbes,
    [string]$TurnFixture,
    [switch]$UseVirtualDisplay,
    [switch]$WorkspaceOnly,
    [Alias('SeedTool')][string]$WorkspaceProbe,
    [string]$LegacyArchive,
    [string]$EvidenceDirectory
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$Repo = Split-Path -Parent $PSScriptRoot
$Out = Join-Path $Repo 'out'
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Work = New-Item -ItemType Directory -Path (Join-Path $Out ('package-test-' + [guid]::NewGuid().ToString('N').Substring(0, 8)))
function Expand-VerifiedRelease([string]$Zip, [string]$Destination) {
    $ZipPath = (Get-Item -LiteralPath $Zip).FullName
    $Hash = (Get-FileHash -LiteralPath $ZipPath -Algorithm SHA256).Hash
    if ((Test-Path -LiteralPath "$ZipPath.sha256") -and
        ((Get-Content -LiteralPath "$ZipPath.sha256" -Raw).Trim() -split '\s+')[0] -ne $Hash) {
        throw "SHA-256 sidecar mismatch for $ZipPath."
    }
    [IO.Compression.ZipFile]::ExtractToDirectory($ZipPath, $Destination)
    $Root = Join-Path $Destination 'LanRemote'
    $Inventory = Get-Content -LiteralPath (Join-Path $Root 'sha256.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $Pending = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($File in Get-ChildItem -LiteralPath $Root -Recurse -File -Force) { $null = $Pending.Add($File.FullName) }
    $null = $Pending.Remove((Join-Path $Root 'sha256.json'))
    foreach ($Item in $Inventory) {
        $Path = [IO.Path]::GetFullPath((Join-Path $Root $Item.path))
        if (!$Pending.Remove($Path) -or $Item.sha256 -notmatch '^[0-9a-fA-F]{64}$' -or
            (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $Item.sha256) {
            throw "Invalid inventory entry in $ZipPath ($($Item.path))."
        }
    }
    if ($Pending.Count) { throw "Unlisted files in $ZipPath." }
    Write-Host "Verified $($Inventory.Count) payload files in $ZipPath. SHA-256 $Hash"
    [pscustomobject]@{ Directory = $Root; Hash = $Hash }
}

$WorkspaceRequested = $WorkspaceOnly -or $WorkspaceProbe -or $LegacyArchive -or $EvidenceDirectory
if ($WorkspaceRequested -and !($WorkspaceProbe -or $DesktopProbe)) { throw 'Supply -WorkspaceProbe with the lr_remote_tests seed executable.' }
if ($WorkspaceOnly -and ($UpgradeProbes -or $Av1Rates -or $UseVirtualDisplay -or $PSBoundParameters.ContainsKey('DesktopProbeRuns'))) {
    throw 'Run media or virtual display checks in a separate invocation from -WorkspaceOnly.'
}
$CandidateRelease = Expand-VerifiedRelease $Archive (Join-Path $Work.FullName ("$([char]0x6D4B)$([char]0x8BD5) launch"))
$Package = $CandidateRelease.Directory
if ($WorkspaceRequested) {
    if (!$WorkspaceProbe) { $WorkspaceProbe = $DesktopProbe }
    if (!$LegacyArchive) { $LegacyArchive = Join-Path $Repo 'dist/windows/LanRemote-0.3.0-win11-x64.zip' }
    if (!$EvidenceDirectory) { $EvidenceDirectory = $Work.FullName }
    $LegacyRelease = Expand-VerifiedRelease $LegacyArchive (Join-Path $Work.FullName 'legacy 0.3')
    & (Join-Path $PSScriptRoot 'Test-WindowsWorkspace.ps1') -PackageDirectory $Package -SeedTool $WorkspaceProbe `
        -EvidenceDirectory $EvidenceDirectory -LegacyPackageDirectory $LegacyRelease.Directory `
        -CandidateZipHash $CandidateRelease.Hash -LegacyZipHash $LegacyRelease.Hash
    if ($WorkspaceOnly) { return }
}

function New-LaunchInfo([string]$Executable) {
    $Start = [Diagnostics.ProcessStartInfo]::new()
    $Start.FileName = $Executable
    $Start.WorkingDirectory = $Work.FullName
    $Start.UseShellExecute = $false
    $Start.CreateNoWindow = $true
    $Start.EnvironmentVariables['PATH'] = "$env:SystemRoot\System32;$env:SystemRoot"
    $Start.EnvironmentVariables['LOCALAPPDATA'] = Join-Path $Work.FullName 'profile'
    foreach ($Key in @($Start.EnvironmentVariables.Keys | Where-Object { $_ -match '^(GST_|OPENSSL_|LR_|VCTools|NUGET_)' })) {
        $Start.EnvironmentVariables.Remove($Key)
    }
    return $Start
}

function Wait-Result([scriptblock]$Find, [string]$Failure, [int]$Seconds = 12) {
    $Time = [Diagnostics.Stopwatch]::StartNew()
    do {
        $Result = & $Find
        if ($Result) { return $Result }
        Start-Sleep -Milliseconds 100
    } while ($Time.Elapsed.TotalSeconds -lt $Seconds)
    throw $Failure
}

function Find-Control([Windows.Automation.AutomationElement]$Root, [string]$Id) {
    $Condition = [Windows.Automation.PropertyCondition]::new(
        [Windows.Automation.AutomationElement]::AutomationIdProperty, $Id)
    return $Root.FindFirst([Windows.Automation.TreeScope]::Descendants, $Condition)
}

function Confirm-VideoPreset([Windows.Automation.AutomationElement]$Root, [string]$Pattern, [string]$Saved) {
    $Settings = Wait-Result { Find-Control $Root 'SettingsButton' } 'The settings button was not available.'
    $Settings.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    $Preset = Wait-Result { Find-Control $Root 'QualityPreset' } 'The settings dialog did not open.'
    $Preset.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern).Expand()
    $ItemType = [Windows.Automation.PropertyCondition]::new(
        [Windows.Automation.AutomationElement]::ControlTypeProperty, [Windows.Automation.ControlType]::ListItem)
    $Choice = Wait-Result {
        $Root.FindAll([Windows.Automation.TreeScope]::Descendants, $ItemType) |
            Where-Object { $_.Current.Name -like $Pattern } | Select-Object -First 1
    } "The quality preset $Pattern was not available."
    $Choice.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    $Preset.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern).Collapse()
    $Apply = Wait-Result { Find-Control $Root 'PrimaryButton' } 'The settings apply button was not available.'
    $Apply.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    $SettingsFile = Join-Path $Work.FullName 'profile\LanRemote\video-settings.txt'
    $null = Wait-Result {
        (Test-Path -LiteralPath $SettingsFile) -and (Get-Content -LiteralPath $SettingsFile -Raw).Trim() -eq $Saved
    } "The settings dialog did not save the expected profile $Saved."
    Write-Host "WinUI selected and saved $Saved."
}

$Av1Targets = @{ 30 = 65000; 60 = 110000; 120 = 180000 }
if ($Av1Rates -and !$DesktopProbe) { throw '-Av1Rates requires the integration executable in -DesktopProbe.' }
if ($UpgradeProbes -and (!$DesktopProbe -or !$TurnFixture)) { throw '-UpgradeProbes requires -DesktopProbe and -TurnFixture.' }
$Process = [Diagnostics.Process]::Start((New-LaunchInfo (Join-Path $Package 'LanRemote.exe')))
try {
    $Root = Wait-Result {
        $Process.Refresh()
        if ($Process.HasExited) { throw ('Application exited with 0x{0:X8}' -f $Process.ExitCode) }
        if ($Process.MainWindowHandle -ne [IntPtr]::Zero -and $Process.MainWindowTitle -eq 'LanRemote') {
            return [Windows.Automation.AutomationElement]::FromHandle($Process.MainWindowHandle)
        }
    } 'LanRemote did not open its device window.'
    $ReceivePage = Find-Control $Root 'ReceiveStatusButton'
    if ($ReceivePage) { $ReceivePage.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke() }
    $Toggle = Wait-Result { Find-Control $Root 'ReceiveSwitch' } 'The WinUI receive switch was not available.'
    $Pair = Wait-Result { Find-Control $Root 'PairButton' } 'The WinUI pairing button was not available.'
    $ReceiveToggle = $Toggle.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
    if ($ReceiveToggle.Current.ToggleState -ne [Windows.Automation.ToggleState]::Off -or $Pair.Current.IsEnabled) {
        throw 'A fresh profile did not start with receiving and pairing disabled.'
    }

    foreach ($Name in 'Microsoft.UI.Xaml.dll','Microsoft.WindowsAppRuntime.dll','msvcp140.dll','libcrypto-3-x64.dll','gstreamer-1.0-0.dll') {
        $Module = $Process.Modules | Where-Object ModuleName -eq $Name
        if (!$Module -or !$Module.FileName.StartsWith($Package + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw "$Name was not loaded from the extracted package."
        }
    }
    Write-Host 'WinUI device page opened with the bundled runtimes and receiving disabled.'

    Confirm-VideoPreset $Root '*45 Mbps*' 'LR1 1920 1080 60 45000 35 0'
    foreach ($Rate in $Av1Rates) {
        Confirm-VideoPreset $Root "*8K AV1*$Rate *" "LR2 7680 4320 $Rate $($Av1Targets[$Rate]) 50 0"
    }
    if ($UpgradeProbes) {
        Confirm-VideoPreset $Root '*1000 Mbps*' 'LR3 1920 1080 60 12000 35 0 0 1000000 0 0'
        foreach ($Id in 'NetworkButton','VirtualDisplayButton') {
            if ($Id -eq 'VirtualDisplayButton') {
                $Options = Find-Control $Root 'ReceivingOptions'
                if ($Options) { $Options.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern).Expand() }
            }
            $Button = Wait-Result { Find-Control $Root $Id } "The $Id button was not available."
            $Button.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
            $Cancel = Wait-Result { Find-Control $Root 'CloseButton' } "The $Id dialog did not open."
            $Cancel.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
            $null = Wait-Result { !(Find-Control $Root 'CloseButton') } "The $Id dialog did not close."
            Start-Sleep -Milliseconds 350
        }
        Write-Host 'WinUI network and virtual display permission dialogs opened and closed.'
    }

    $ReceiveToggle.Toggle()
    $null = Wait-Result { $Pair.Current.IsEnabled } 'The receive listener did not enable the pairing button.'
    $Listeners = Get-NetTCPConnection -OwningProcess $Process.Id -State Listen -LocalPort 45861 -ErrorAction SilentlyContinue
    if (!$Listeners) { throw 'The host TCP listener was not bound.' }
    $Pair.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    $PairText = Wait-Result { Find-Control $Root 'PairText' } 'The addition code field did not appear.'
    $null = Wait-Result {
        $Value = $PairText.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).Current.Value
        $Value.StartsWith('LR1:') -and $Value.Length -gt 80
    } 'The addition code field did not contain a complete code.'
    $TemporaryListener = Get-NetTCPConnection -OwningProcess $Process.Id -State Listen -LocalPort 45862 -ErrorAction SilentlyContinue
    if (!$TemporaryListener) { throw 'The temporary pairing listener was not bound.' }
    $ReceiveToggle.Toggle()
    $null = Wait-Result {
        !$Pair.Current.IsEnabled -and !(Get-NetTCPConnection -OwningProcess $Process.Id -State Listen -LocalPort 45861,45862 -ErrorAction SilentlyContinue)
    } 'The receive switch did not close both TCP listeners.'
    Write-Host 'WinUI enabled receiving, generated an addition code, and closed both listeners.'

    if (!$Process.CloseMainWindow() -or !$Process.WaitForExit(12000)) { throw 'The window did not close gracefully.' }
    if ($Process.ExitCode) { throw ('Application exited with 0x{0:X8}' -f $Process.ExitCode) }
    Write-Host 'WinUI exited with code 0.'
} finally {
    if (!$Process.HasExited) {
        $null = $Process.CloseMainWindow()
        if (!$Process.WaitForExit(3000)) { $Process.Kill(); $Process.WaitForExit() }
    }
    $Process.Dispose()
}

if ($DesktopProbe) {
    $Probe = Join-Path $Package 'lr_remote_tests.exe'
    Copy-Item -LiteralPath (Resolve-Path -LiteralPath $DesktopProbe).Path -Destination $Probe
    $Start = New-LaunchInfo $Probe
    $Start.EnvironmentVariables['GST_PLUGIN_SYSTEM_PATH_1_0'] = Join-Path $Package 'gstreamer\lib\gstreamer-1.0'
    $Start.EnvironmentVariables['GST_REGISTRY'] = Join-Path $Work.FullName 'probe-registry.bin'
    $Start.EnvironmentVariables['GST_REGISTRY_FORK'] = 'no'
    $Start.RedirectStandardOutput = $true
    $Start.RedirectStandardError = $true
    function Invoke-MediaProbe([string]$Arguments) {
        $Start.Arguments = $Arguments
        Write-Host "Packaged media run $Arguments"
        $Process = [Diagnostics.Process]::Start($Start)
        try {
            $Stdout = $Process.StandardOutput.ReadToEndAsync()
            $Stderr = $Process.StandardError.ReadToEndAsync()
            if (!$Process.WaitForExit(75000)) { throw 'The packaged media probe timed out.' }
            $Stdout.GetAwaiter().GetResult()
            $Stderr.GetAwaiter().GetResult()
            if ($Process.ExitCode) { throw "The packaged media probe failed with exit code $($Process.ExitCode)." }
        } finally {
            if (!$Process.HasExited) { $Process.Kill(); $Process.WaitForExit() }
            $Process.Dispose()
        }
    }
    function Invoke-RelayProbes([bool]$DropUdp, [string[]]$Cases) {
        $Fixture = New-LaunchInfo ((Resolve-Path -LiteralPath $TurnFixture).Path)
        $Fixture.RedirectStandardOutput = $true
        $Fixture.RedirectStandardError = $true
        if ($DropUdp) { $Fixture.Arguments = '-drop-udp' }
        $Service = [Diagnostics.Process]::Start($Fixture)
        try {
            $FixtureError = $Service.StandardError.ReadToEndAsync()
            $Line = $Service.StandardOutput.ReadLineAsync()
            if (!$Line.Wait(6000) -or $Line.Result -notmatch '^\d+ \d+ [0-9a-f]{64}$') {
                throw 'The isolated TURN fixture did not start.'
            }
            foreach ($Case in $Cases) { Invoke-MediaProbe "--feature $Case $($Line.Result)" }
        } finally {
            if (!$Service.HasExited) { $Service.Kill(); $Service.WaitForExit() }
            if ($FixtureError -and $FixtureError.Status -eq 'RanToCompletion') { $FixtureError.Result }
            $Service.Dispose()
        }
    }
    try {
        $Cases = @('--desktop') * $DesktopProbeRuns
        foreach ($Rate in $Av1Rates) { $Cases += "--8k-av1 $Rate --present" }
        foreach ($Test in $Cases) { Invoke-MediaProbe $Test }
        if ($UpgradeProbes) {
            foreach ($Test in 'adaptive','hdr10','hdr-to-sdr','session-ui','workspace','system-audio','display','files') { Invoke-MediaProbe "--feature $Test" }
            if ($UseVirtualDisplay) { Invoke-MediaProbe '--feature virtual' }
            else { Invoke-MediaProbe '--feature virtual-missing' }
            Invoke-RelayProbes $false @('internet-direct','turn-udp','turn-tls','turn-pin')
            Invoke-RelayProbes $true @('turn-fallback')
        }
    } finally {
        Remove-Item -LiteralPath $Probe
    }
}
Write-Host "Test files are in $($Work.FullName)"
