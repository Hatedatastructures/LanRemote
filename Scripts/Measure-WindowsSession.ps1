[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Baseline,
    [Parameter(Mandatory)][string]$Candidate,
    [Parameter(Mandatory)][string]$EvidenceDirectory,
    [string]$GStreamerRoot = $env:LR_GST_ROOT,
    [string]$OpenSSLRoot = $env:OPENSSL_ROOT_DIR,
    [string]$ApplicationDirectory,
    [ValidateRange(1,100)][int]$Pairs = 20
)
$ErrorActionPreference = 'Stop'
$Directory = [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($EvidenceDirectory)).FullName
$Bins = @{ before = (Resolve-Path -LiteralPath $Baseline).Path; after = (Resolve-Path -LiteralPath $Candidate).Path }
if ($ApplicationDirectory) {
    $Runtime = (Resolve-Path -LiteralPath $ApplicationDirectory).Path
    $RuntimePath = $Runtime
    $Plugins = Join-Path $Runtime 'gstreamer\lib\gstreamer-1.0'
    $Crypto = Join-Path $Runtime 'libcrypto-3-x64.dll'
} else {
    $Gst = (Resolve-Path -LiteralPath $GStreamerRoot).Path
    $Ssl = (Resolve-Path -LiteralPath $OpenSSLRoot).Path
    $RuntimePath = "$Ssl\bin;$Gst\bin"
    $Plugins = "$Gst\lib\gstreamer-1.0"
    $Crypto = "$Ssl\bin\libcrypto-3-x64.dll"
}
[ordered]@{ pluginDirectory=$Plugins; cryptoSha256=(Get-FileHash -LiteralPath $Crypto).Hash; path=$RuntimePath } |
    ConvertTo-Json | Set-Content -LiteralPath "$Directory\runtime.json" -Encoding UTF8
$Culture = [Globalization.CultureInfo]::InvariantCulture
$Sessions = [Collections.Generic.List[object]]::new()
$Motions = [Collections.Generic.List[object]]::new()
if (!('LanRemoteBench.ProcessTimes' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
namespace LanRemoteBench {
    public static class ProcessTimes {
        [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
        private struct Entry {
            public uint size, usage, pid;
            public UIntPtr heap;
            public uint module, threads, parent;
            public int priority;
            public uint flags;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst=260)] public string exe;
        }
        [DllImport("kernel32.dll", SetLastError=true)] private static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint id);
        [DllImport("kernel32.dll", CharSet=CharSet.Unicode)] private static extern bool Process32FirstW(IntPtr snapshot, ref Entry e);
        [DllImport("kernel32.dll", CharSet=CharSet.Unicode)] private static extern bool Process32NextW(IntPtr snapshot, ref Entry e);
        [DllImport("kernel32.dll")] private static extern bool CloseHandle(IntPtr handle);
        [DllImport("kernel32.dll", SetLastError=true)] private static extern bool GetProcessTimes(IntPtr p, out long start, out long end, out long kernel, out long user);
        public static int FindChild(int parent, string exe) {
            var snap = CreateToolhelp32Snapshot(2,0);
            if (snap == new IntPtr(-1)) throw new Win32Exception();
            try {
                var e = new Entry(); e.size = (uint)Marshal.SizeOf(typeof(Entry));
                if (Process32FirstW(snap, ref e)) do {
                    if (e.parent == parent && String.Equals(e.exe,exe,StringComparison.OrdinalIgnoreCase)) return (int)e.pid;
                } while (Process32NextW(snap, ref e));
                return 0;
            } finally { CloseHandle(snap); }
        }
        public static double CpuSeconds(IntPtr handle) {
            long start, end, kernel, user;
            if (!GetProcessTimes(handle, out start, out end, out kernel, out user)) throw new Win32Exception();
            return (kernel + user) / 1e7;
        }
    }
}
'@
}
function Invoke-Run([string]$Variant, [int]$Pair) {
    $Start = [Diagnostics.ProcessStartInfo]::new()
    $Start.FileName = $Bins[$Variant]
    $Start.Arguments = '--feature performance'
    $Start.UseShellExecute = $false
    $Start.WorkingDirectory = $Directory
    $Start.CreateNoWindow = $true
    $Start.RedirectStandardOutput = $true
    $Start.RedirectStandardError = $true
    $Start.EnvironmentVariables['PATH'] = "$RuntimePath;$env:SystemRoot\System32;$env:SystemRoot"
    $Start.EnvironmentVariables['GST_PLUGIN_PATH'] = ''
    $Start.EnvironmentVariables['GST_PLUGIN_PATH_1_0'] = ''
    $Start.EnvironmentVariables['GST_PLUGIN_SYSTEM_PATH_1_0'] = $Plugins
    $Start.EnvironmentVariables['GST_REGISTRY'] = "$Directory\gst-registry.bin"
    $Start.EnvironmentVariables['GST_REGISTRY_FORK'] = 'no'
    $P = [Diagnostics.Process]::Start($Start)
    $Sender = $null
    try {
        $Stdout = $P.StandardOutput.ReadToEndAsync(); $Stderr = $P.StandardError.ReadToEndAsync()
        # Hold both process handles through exit. Each fresh executable launches its own host.
        $ViewerHandle = $P.Handle
        $Discovery = [Diagnostics.Stopwatch]::StartNew()
        do {
            $ChildId = [LanRemoteBench.ProcessTimes]::FindChild($P.Id,[IO.Path]::GetFileName($Start.FileName))
            if ($ChildId) { $Sender = [Diagnostics.Process]::GetProcessById($ChildId); $HostHandle = $Sender.Handle; break }
            Start-Sleep -Milliseconds 60
        } while (!$P.HasExited -and $Discovery.Elapsed.TotalSeconds -lt 8)
        if (!$P.WaitForExit(80000)) { throw "$Variant timed out in pair $Pair" }
        $Result = $Stdout.GetAwaiter().GetResult()
        $Result + $Stderr.GetAwaiter().GetResult() | Set-Content -Encoding utf8 -LiteralPath "$Directory\$Pair-$Variant.log"
        if ($P.ExitCode) { throw "$Variant failed in pair $Pair. See $Pair-$Variant.log" }
        if (!$Sender) { throw 'The host process was unavailable for CPU measurement.' }
        $HostCpu = [LanRemoteBench.ProcessTimes]::CpuSeconds($HostHandle)
        $ViewerCpu = [LanRemoteBench.ProcessTimes]::CpuSeconds($ViewerHandle)
    } finally {
        if (!$P.HasExited) { $P.Kill(); $P.WaitForExit() }
        if ($Sender) { $Sender.Dispose() }
        $P.Dispose()
    }
    if (!$Pair) { return }
    $Recorded = $false
    foreach ($Line in $Result -split '\r?\n') {
        $V = $Line.Split(',')
        if ($V[0] -eq 'motion') {
            $Motions.Add([pscustomobject]@{ pair=$Pair; variant=$Variant; point=$V[1]; uiMs=([int64]$V[3]-[int64]$V[2])*1000./[int64]$V[5]; observerMs=([int64]$V[4]-[int64]$V[2])*1000./[int64]$V[5] })
        } elseif ($V[0] -eq 'session') {
            $Sessions.Add([pscustomobject]@{ pair=$Pair; variant=$Variant; firstFrameMs=[int]$V[1]; seconds=[double]::Parse($V[2],$Culture); sinkFps=[double]::Parse($V[3],$Culture); cpuCores=[double]::Parse($V[4],$Culture); hostLifetimeCpuSeconds=$HostCpu; viewerLifetimeCpuSeconds=$ViewerCpu; dropped=[int]$V[5]; matched=[int]$V[6]; sent=[int]$V[7] })
            $Recorded = $true
        }
    }
    if (!$Recorded) { throw 'Missing session statistics' }
    $Sessions | Export-Csv -NoTypeInformation -Encoding utf8 -LiteralPath "$Directory\sessions.csv"
    $Motions | Export-Csv -NoTypeInformation -Encoding utf8 -LiteralPath "$Directory\motion.csv"
}
function Percentile([object[]]$Values, [double]$Fraction) {
    $Ordered = @($Values | Sort-Object)
    $Ordered[[int][math]::Ceiling($Fraction * $Ordered.Count) - 1]
}
@('before','after') | ForEach-Object { Get-FileHash -LiteralPath $Bins[$_] } | Select-Object Path,Hash | Export-Csv -NoTypeInformation -LiteralPath "$Directory\binaries.csv"
Invoke-Run before 0
Invoke-Run after 0
for ($Pair = 1; $Pair -le $Pairs; $Pair++) {
    $Order = if ($Pair % 2) { 'before','after' } else { 'after','before' }
    foreach ($Variant in $Order) { Invoke-Run $Variant $Pair }
    Write-Host "Completed pair $Pair/$Pairs"
}
$Summary = foreach ($Variant in 'before','after') {
    $S = @($Sessions | Where-Object variant -eq $Variant); $M = @($Motions | Where-Object variant -eq $Variant)
    [pscustomobject]@{ variant=$Variant; pairs=$Pairs; firstFrameP50ms=(Percentile $S.firstFrameMs .50); firstFrameP95ms=(Percentile $S.firstFrameMs .95);
        observerP50ms=(Percentile $M.observerMs .50); observerP95ms=(Percentile $M.observerMs .95); uiP95ms=(Percentile $M.uiMs .95);
        meanSinkFps=($S.sinkFps | Measure-Object -Average).Average; meanCpuCores=($S.cpuCores | Measure-Object -Average).Average;
        meanHostLifetimeCpuSeconds=($S.hostLifetimeCpuSeconds | Measure-Object -Average).Average; meanViewerLifetimeCpuSeconds=($S.viewerLifetimeCpuSeconds | Measure-Object -Average).Average;
        dropped=($S.dropped | Measure-Object -Sum).Sum; matched=$M.Count; sent=($S.sent | Measure-Object -Sum).Sum }
}
$Summary | ConvertTo-Json | Set-Content -Encoding utf8 -LiteralPath "$Directory\summary.json"
$Summary | Format-List
