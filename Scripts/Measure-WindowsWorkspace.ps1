# Shared by Test-FlutterProduct.ps1 after loading Test-WindowsWorkspace.ps1 -LoadOnly.
# The public entry point verifies both ZIPs before it calls these functions.

function Stop-ProductClient($Client) {
    $Process = $Client.Process
    try {
        if ($Process.HasExited) { throw "Test GUI $($Process.Id) exited early ($($Process.ExitCode))." }
        if ([LanRemoteWorkspace.Window]::Owned($Client.Window, $Process.Id)) {
            [LanRemoteWorkspace.Window]::ExitWorkspace($Client.Window, $Process.Id)
        }
        if (!$Process.WaitForExit(8000)) { throw "Test GUI $($Process.Id) did not close gracefully." }
        if ($Process.ExitCode -ne 0) { throw "Test GUI $($Process.Id) exited with $($Process.ExitCode)." }
    } finally {
        try {
            if (!$Process.HasExited) { $Process.Kill(); $Process.WaitForExit() }
        } finally { $Process.Dispose() }
    }
}

function Read-ProductLog([string]$Path, [switch]$LastLine) {
    $Share = [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
    $Reader = [IO.StreamReader]::new([IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, $Share))
    try {
        $Text = $Reader.ReadToEnd()
        $End = $Text.LastIndexOf([char]10)
        if ($End -lt 0) { return }
        if ($LastLine) {
            $Start = if ($End) { $Text.LastIndexOf([char]10, $End - 1) + 1 } else { 0 }
            return $Text.Substring($Start, $End - $Start).TrimEnd([char]13)
        }
        $Text.Substring(0, $End).TrimEnd([char]13) -split '\r?\n'
    } finally {
        $Reader.Dispose()
    }
}

function Start-ProductClient([string]$PackageRoot, [string]$ProfileRoot, [string]$WorkDirectory) {
    $Exe = Join-Path $PackageRoot 'LanRemote.exe'
    $Info = New-IsolatedStartInfo $Exe $ProfileRoot $WorkDirectory
    $Client = [pscustomobject]@{
        Process = $null; Window = [IntPtr]::Zero; ProfileRoot = $ProfileRoot
        Log = Join-Path $ProfileRoot 'LanRemote\diagnostics.log'
        StartUtc = $null; VisibleMs = $null; ReadyMs = $null; ReadyLine = $null
    }
    if (Test-Path -LiteralPath $Client.Log) { throw "Expected a new TEST profile at $ProfileRoot." }
    # Portable clients default to receiving. Seed only the isolated test profile before first launch.
    if ((Split-Path -Leaf $ProfileRoot) -notlike 'TEST-*' -or
        (Split-Path -Parent ([IO.Path]::GetFullPath($ProfileRoot))) -ne [IO.Path]::GetFullPath($WorkDirectory)) {
        throw "Expected an isolated TEST profile under $WorkDirectory."
    }
    $Data = [IO.Directory]::CreateDirectory((Join-Path $ProfileRoot 'LanRemote')).FullName
    $Reception = Join-Path $Data 'receiving-enabled.bin'
    if (!(Test-Path -LiteralPath $Reception)) {
        Add-Type -AssemblyName System.Security
        $Disabled = [Security.Cryptography.ProtectedData]::Protect([Text.Encoding]::UTF8.GetBytes('disabled'),
            $null, [Security.Cryptography.DataProtectionScope]::CurrentUser)
        [IO.File]::WriteAllBytes($Reception, $Disabled)
    }
    $Client.StartUtc = [datetime]::UtcNow.ToString('o')
    $Clock = [Diagnostics.Stopwatch]::StartNew()
    $AppProcess = [Diagnostics.Process]::Start($Info)
    $Client.Process = $AppProcess
    try {
        $Client.Window = Wait-Workspace 'owned, visible LanRemote main window' {
            $AppProcess.Refresh()
            $Hwnd = $AppProcess.MainWindowHandle
            if ($AppProcess.MainWindowTitle -ceq 'LanRemote' -and
                [LanRemoteWorkspace.Window]::Owned($Hwnd, $AppProcess.Id) -and
                [LanRemoteWorkspace.Window]::IsWindowVisible($Hwnd)) { $Hwnd }
        } 45
        $Client.VisibleMs = $Clock.Elapsed.TotalMilliseconds
        $Client.ReadyLine = Wait-Workspace 'enabled window and initial idle diagnostic in this profile' {
            if ([LanRemoteWorkspace.Window]::IsWindowEnabled($Client.Window) -and
                (Test-Path -LiteralPath $Client.Log -PathType Leaf)) {
                # Read plain strings so the journal cannot serialize PowerShell provider metadata.
                $Line = Read-ProductLog $Client.Log -LastLine
                if ($Line -match '\breceiving=0 phase=0 host=0\b') { $Line }
            }
        } 45
        $Client.ReadyMs = $Clock.Elapsed.TotalMilliseconds
        if ($AppProcess.MainModule.FileName -ine $Exe) { throw "Unexpected image for PID $($AppProcess.Id)." }
        return $Client
    } catch {
        $Failure = $_
        try { Stop-ProductClient $Client } catch { Write-Warning $_.Exception.Message }
        throw $Failure
    }
}

function Set-ProductWindowSize($Client, [int]$WidthDip = 1100, [int]$HeightDip = 685, $MatchFrame = $null) {
    $AppProcess = $Client.Process
    $Hwnd = $Client.Window
    if (![LanRemoteWorkspace.Window]::Owned($Hwnd, $AppProcess.Id)) { throw 'Lost the TEST window.' }
    $Area = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
    # Fixed workspaces choose their own size. Keep the legacy resize path for older comparison packages.
    if ([LanRemoteWorkspace.Window]::FixedWorkspace($Hwnd, $AppProcess.Id)) {
        $Dpi = [LanRemoteWorkspace.Window]::GetDpiForWindow($Hwnd)
        if (!$Dpi) { throw 'Could not read TEST window DPI.' }
        $Scale = [math]::Min($Dpi / 96.0, [math]::Min($Area.Width / 848.0, $Area.Height / 584.0))
        $Width = [int][math]::Floor(848 * $Scale + 0.5)
        $Height = [int][math]::Floor(584 * $Scale + 0.5)
        $R = New-Object LanRemoteWorkspace.Window+Rect
        if (![LanRemoteWorkspace.Window]::GetWindowRect($Hwnd, [ref]$R) -or
            $R.Right - $R.Left -ne $Width -or $R.Bottom - $R.Top -ne $Height -or
            $R.Left -lt $Area.Left -or $R.Top -lt $Area.Top -or $R.Right -gt $Area.Right -or $R.Bottom -gt $Area.Bottom) {
            throw "Expected fixed ${Width}x${Height} workspace inside the working area at DPI $Dpi, found $($R.Right-$R.Left)x$($R.Bottom-$R.Top)."
        }
        if ($Mode -eq 'Appearance') {
            # PrintWindow and MSAA can capture and navigate the owned client behind the user's work.
            $null = [LanRemoteWorkspace.Window]::SetWindowPos($Hwnd, [IntPtr]1, 0, 0, 0, 0, 0x13)
        } else {
            [LanRemoteWorkspace.Window]::Activate($Hwnd, $AppProcess.Id)
        }
        return [ordered]@{ dpi = $Dpi; widthPx = $Width; heightPx = $Height; left = $R.Left; top = $R.Top; fixed = $true }
    }
    # Move onto the common monitor first, so GetDpiForWindow describes the target monitor.
    if (![LanRemoteWorkspace.Window]::SetWindowPos($Hwnd, [IntPtr]::Zero, $Area.X, $Area.Y, 0, 0, 0x15)) {
        throw 'Could not position the TEST window.'
    }
    $Dpi = [LanRemoteWorkspace.Window]::GetDpiForWindow($Hwnd)
    if (!$Dpi) { throw 'Could not read TEST window DPI.' }
    $Width = [int][math]::Min($Area.Width, [math]::Round($WidthDip * $Dpi / 96))
    $Height = [int][math]::Min($Area.Height, [math]::Round($HeightDip * $Dpi / 96))
    $Left = $Area.X
    $Top = $Area.Y
    if ($MatchFrame) {
        $Width = $MatchFrame.widthPx
        $Height = $MatchFrame.heightPx
        $Left = $MatchFrame.left
        $Top = $MatchFrame.top
    }
    if (![LanRemoteWorkspace.Window]::SetWindowPos($Hwnd, [IntPtr]::Zero, $Left, $Top, $Width, $Height, 0x14)) {
        throw 'Could not size the TEST window.'
    }
    [LanRemoteWorkspace.Window]::Activate($Hwnd, $AppProcess.Id)
    Wait-Workspace 'TEST window at the requested size and DPI' {
        $R = New-Object LanRemoteWorkspace.Window+Rect
        if ([LanRemoteWorkspace.Window]::GetWindowRect($Hwnd, [ref]$R) -and
            $R.Right - $R.Left -eq $Width -and $R.Bottom - $R.Top -eq $Height -and
            [LanRemoteWorkspace.Window]::GetDpiForWindow($Hwnd) -eq $Dpi) {
            [ordered]@{ dpi = $Dpi; widthPx = $Width; heightPx = $Height; left = $R.Left; top = $R.Top }
        }
    }
}

function Save-StableProductWindow($Client, [string]$Directory, [string]$Name) {
    # Save-WorkspaceImage takes its PID and output directory from the calling scope.
    $AppProcess = $Client.Process
    $Evidence = $Directory
    if ($Mode -ne 'Appearance') { [LanRemoteWorkspace.Window]::Activate($Client.Window, $AppProcess.Id) }
    $Clock = [Diagnostics.Stopwatch]::StartNew()
    $Previous = $null
    $Captures = 0
    do {
        $Image = Save-WorkspaceImage $Client.Window $Name ''
        $Captures++
        if ($Previous -eq $Image.sha256) {
            $Image['identicalCaptures'] = 2
            $Image['attempts'] = $Captures
            $Image['captureUtc'] = [datetime]::UtcNow.ToString('o')
            return $Image
        }
        $Previous = $Image.sha256
        Start-Sleep -Milliseconds 300
    } while ($Clock.Elapsed.TotalSeconds -lt 15 -or $Captures -lt 4)
    throw "Window $Name did not produce two consecutive identical, nonblank captures in $Captures attempts."
}

function Get-MatchedIdleTrials($Trials) {
    # Explicit property expressions keep ordered dictionaries working on Windows PowerShell 5.1.
    $Trials | Group-Object { $_.round } | Where-Object {
        $_.Count -eq 2 -and $_.Group[0].variant -ne $_.Group[1].variant -and
            $_.Group[0].foreground -ne 'mixed' -and $_.Group[0].foreground -eq $_.Group[1].foreground
    } | ForEach-Object { $_.Group }
}

function Get-ProductMedian([double[]]$Values) {
    $Sorted = @($Values | Sort-Object)
    $Middle = [int][math]::Floor($Sorted.Count / 2)
    if ($Sorted.Count % 2) { return $Sorted[$Middle] }
    return ($Sorted[$Middle - 1] + $Sorted[$Middle]) / 2
}

function Measure-ProductIdle($Client, [int]$Seconds, $Samples) {
    $Process = $Client.Process
    $Clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        $Process.Refresh()
        if ($Process.HasExited -or ![LanRemoteWorkspace.Window]::Owned($Client.Window, $Process.Id) -or
            ![LanRemoteWorkspace.Window]::IsWindowVisible($Client.Window) -or [FlutterProduct.WindowState]::IsIconic($Client.Window)) {
            throw 'The measured TEST GUI exited, lost its main window or was minimized.'
        }
        $Row = [pscustomobject]@{
            utc = [datetime]::UtcNow.ToString('o'); elapsedMs = $Clock.Elapsed.TotalMilliseconds
            cpuMs = $Process.TotalProcessorTime.TotalMilliseconds
            workingSetBytes = $Process.WorkingSet64; privateBytes = $Process.PrivateMemorySize64
            handles = $Process.HandleCount; threads = $Process.Threads.Count
            foreground = [FlutterProduct.WindowState]::GetForegroundWindow() -eq $Client.Window
        }
        $Samples.Add($Row)
        if ($Row.elapsedMs -ge $Seconds * 1000) { break }
        Start-Sleep -Milliseconds ([int][math]::Min(1000, [math]::Ceiling($Seconds * 1000 - $Row.elapsedMs)))
    } while ($true)

    $First = $Samples[0]
    $Last = $Samples[$Samples.Count - 1]
    $WallMs = $Last.elapsedMs - $First.elapsedMs
    $CpuMs = $Last.cpuMs - $First.cpuMs
    $OneCore = 100 * $CpuMs / $WallMs
    [ordered]@{
        measuredWallMs = $WallMs; cpuDeltaMs = $CpuMs; cpuPercentOneCore = $OneCore
        cpuPercentMachine = $OneCore / [Environment]::ProcessorCount
        medianWorkingSetBytes = Get-ProductMedian $Samples.workingSetBytes
        medianPrivateBytes = Get-ProductMedian $Samples.privateBytes
    }
}

function Measure-ProductComparison($Candidate, $Legacy, [string]$Probe, [string]$Directory,
                                   [int]$Runs, [int]$SettleSeconds, [int]$IdleSeconds) {
    if (!('FlutterProduct.WindowState' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
namespace FlutterProduct {
    public static class WindowState {
        [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr window);
    }
}
'@
    }
    $Seed = New-WorkspaceSeed $Probe $Candidate.directory (Join-Path $Directory 'TEST-seed') $Directory
    $SeedHashes = [ordered]@{}
    foreach ($Name in 'trust.bin','device-preferences.bin') {
        $SeedHashes[$Name] = (Get-FileHash -LiteralPath (Join-Path $Seed $Name)).Hash
    }
    $Trials = [Collections.Generic.List[object]]::new()
    $Benchmark = [ordered]@{
        status = 'RUNNING'; runsPerRelease = $Runs; settleSeconds = $SettleSeconds; idleSeconds = $IdleSeconds
        sampleIntervalMs = 1000; windowPollMs = 90; logicalProcessors = [Environment]::ProcessorCount
        startBoundary = 'Immediately before Process.Start'
        visibleBoundary = 'First observed visible, PID-owned LanRemote main window'
        readyBoundary = 'Enabled main window plus initial receiving=0 phase=0 host=0 in private diagnostics'
        coldCondition = 'New process and fresh copy of identical seed files on each launch. OS file cache retained.'
        seedSha256 = $SeedHashes; candidateExeSha256 = $Candidate.exeSha256; legacyExeSha256 = $Legacy.exeSha256
        trials = $Trials; medians = [ordered]@{}
    }
    $Path = Join-Path $Directory 'benchmark.json'
    $Packages = @{ candidate = $Candidate; legacy = $Legacy }
    $Geometry = $null
    try {
        for ($Round = 1; $Round -le $Runs; $Round++) {
            $Order = if ($Round % 2) { 'candidate','legacy' } else { 'legacy','candidate' }
            foreach ($Variant in $Order) {
                $ProfileRoot = Join-Path $Directory ('TEST-{0:D2}-{1}' -f $Round, $Variant)
                $Data = [IO.Directory]::CreateDirectory((Join-Path $ProfileRoot 'LanRemote')).FullName
                foreach ($Name in $SeedHashes.Keys) {
                    Copy-Item -LiteralPath (Join-Path $Seed $Name) -Destination (Join-Path $Data $Name)
                }
                $Trial = [ordered]@{
                    round = $Round; sequence = $Trials.Count + 1; variant = $Variant; profile = $ProfileRoot
                    samples = [Collections.Generic.List[object]]::new(); status = 'RUNNING'
                }
                $Trials.Add($Trial)
                $Client = Start-ProductClient $Packages[$Variant].directory $ProfileRoot $Directory
                try {
                    $Trial.pid = $Client.Process.Id
                    $Trial.startUtc = $Client.StartUtc
                    $Trial.visibleMs = $Client.VisibleMs
                    $Trial.readyMs = $Client.ReadyMs
                    $Trial.readyLine = $Client.ReadyLine
                    # The first candidate defines the frame. Fit a resizable legacy build to the same pixels.
                    $Trial.window = Set-ProductWindowSize $Client -MatchFrame $Geometry
                    if (!$Geometry) { $Geometry = $Trial.window }
                    foreach ($Key in 'dpi','widthPx','heightPx','left','top') {
                        if ($Geometry[$Key] -ne $Trial.window[$Key]) { throw "Idle window geometry changed for $Key." }
                    }
                    Start-Sleep -Seconds $SettleSeconds
                    $Trial.idle = Measure-ProductIdle $Client $IdleSeconds $Trial.samples
                    $States = @($Trial.samples | ForEach-Object { $_.foreground } | Select-Object -Unique)
                    $Trial.foreground = if ($States.Count -ne 1) { 'mixed' } elseif ($States[0]) { 'foreground' } else { 'background' }
                    if (Get-Content -LiteralPath $Client.Log -Encoding UTF8 | Where-Object { $_ -notmatch '\breceiving=0 phase=0 host=0\b' }) {
                        throw 'A non-idle state occurred during a baseline launch.'
                    }
                    # Keep the sampling interval free of screenshots and accessibility traversal.
                    if ($Round -eq 1) {
                        $Trial.image = Save-StableProductWindow $Client $Directory "$Variant-devices"
                    }
                } finally { Stop-ProductClient $Client }
                $Trial.status = 'COMPLETE'
                $Benchmark | ConvertTo-Json -Depth 9 | Set-Content -LiteralPath $Path -Encoding UTF8
            }
        }
        $Matched = @(Get-MatchedIdleTrials $Trials)
        $Benchmark.matchedIdlePairs = $Matched.Count / 2
        foreach ($Variant in 'candidate','legacy') {
            $Group = @($Trials | Where-Object { $_.variant -eq $Variant })
            $Idle = @($Matched | Where-Object { $_.variant -eq $Variant })
            $Benchmark.medians[$Variant] = [ordered]@{
                visibleMs = Get-ProductMedian $Group.visibleMs
                readyMs = Get-ProductMedian $Group.readyMs
            }
            if ($Idle.Count) {
                $Benchmark.medians[$Variant].cpuPercentOneCore = Get-ProductMedian $Idle.idle.cpuPercentOneCore
                $Benchmark.medians[$Variant].workingSetBytes = Get-ProductMedian $Idle.idle.medianWorkingSetBytes
                $Benchmark.medians[$Variant].privateBytes = Get-ProductMedian $Idle.idle.medianPrivateBytes
            }
        }
        $Benchmark.status = 'COMPLETE'
    } catch {
        $Benchmark.status = 'FAIL'
        $Benchmark.error = $_.Exception.Message
        if ($Trials.Count -and $Trials[$Trials.Count-1].status -eq 'RUNNING') { $Trials[$Trials.Count-1].status = 'FAIL' }
        throw
    } finally { $Benchmark | ConvertTo-Json -Depth 9 | Set-Content -LiteralPath $Path -Encoding UTF8 }
}
