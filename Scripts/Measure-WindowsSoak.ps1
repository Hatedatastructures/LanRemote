[CmdletBinding()]
param([Parameter(Mandatory)][string]$ApplicationDirectory,
      [Parameter(Mandatory)][string]$DesktopProbe,[Parameter(Mandatory)][string]$EvidenceDirectory)
$ErrorActionPreference='Stop'
$Runtime=(Get-Item -LiteralPath $ApplicationDirectory).FullName
$Exe=(Get-Item -LiteralPath $DesktopProbe).FullName
$Destination=(New-Item -ItemType Directory -Path $EvidenceDirectory).FullName
$Private=(New-Item -ItemType Directory -Path "$Destination\profile").FullName
$Info=[Diagnostics.ProcessStartInfo]::new()
$Info.FileName=$Exe
$Info.Arguments='--feature soak'
$Info.WorkingDirectory=$Destination
$Info.UseShellExecute=$false
$Info.CreateNoWindow=$true
$Info.RedirectStandardOutput=$true
$Info.RedirectStandardError=$true
$Info.EnvironmentVariables['PATH']="$Runtime;$env:SystemRoot\System32;$env:SystemRoot"
$Info.EnvironmentVariables['LOCALAPPDATA']=$Private
$Info.EnvironmentVariables['TEMP']=$Private
$Info.EnvironmentVariables['TMP']=$Private
$Info.EnvironmentVariables['GST_REGISTRY']="$Private\gst-registry.bin"
$Info.EnvironmentVariables['GST_REGISTRY_FORK']='no'
$Info.EnvironmentVariables['GST_PLUGIN_PATH']=''
$Info.EnvironmentVariables['GST_PLUGIN_PATH_1_0']=''
$Info.EnvironmentVariables['GST_PLUGIN_SYSTEM_PATH_1_0']="$Runtime\gstreamer\lib\gstreamer-1.0"
$Stdout=[IO.FileStream]::new("$Destination\session.log",'CreateNew','Write','Read',1,$true)
$Stderr=[IO.FileStream]::new("$Destination\stderr.log",'CreateNew','Write','Read',1,$true)
try {
    $P=[Diagnostics.Process]::Start($Info)
    try {
        $OutTask=$P.StandardOutput.BaseStream.CopyToAsync($Stdout)
        $ErrTask=$P.StandardError.BaseStream.CopyToAsync($Stderr)
        $Elapsed=[Diagnostics.Stopwatch]::StartNew()
        while (!$P.WaitForExit(1000)) {
            if ($Elapsed.Elapsed.TotalSeconds -gt 1890) { throw 'The 30 minute soak failed to exit.' }
        }
        $OutTask.GetAwaiter().GetResult()
        $ErrTask.GetAwaiter().GetResult()
        if ($P.ExitCode) { throw "The soak probe failed with exit code $($P.ExitCode)." }
    } finally {
        if (!$P.HasExited) { $P.Kill(); $P.WaitForExit() }
        $P.Dispose()
    }
} finally { $Stdout.Dispose(); $Stderr.Dispose() }
$Lines=@(Get-Content -LiteralPath "$Destination\session.log")
$Csv=@($Lines | Where-Object { $_ -match '^elapsed_s,|^\d+(\.\d+)?,\d+,' })
$Samples=@($Csv | ConvertFrom-Csv)
if ($Samples.Count -lt 350 -or [double]$Samples[-1].elapsed_s -lt 1800) { throw 'Incomplete soak statistics.' }
for ($I=1; $I -lt $Samples.Count; $I++) {
    if ([long]$Samples[$I].sink_frames -le [long]$Samples[$I-1].sink_frames) { throw 'The video frame counter stopped.' }
}
$Csv | Set-Content -Encoding ASCII "$Destination\samples.csv"
$First=$Samples[0]
$Last=$Samples[-1]
[ordered]@{
    probeSha256=(Get-FileHash $Exe).Hash; applicationSha256=(Get-FileHash "$Runtime\LanRemote.exe").Hash;
    firstFrame=([string]($Lines | Where-Object { $_ -match '^first frame ' } | Select-Object -First 1));
    sampleCount=$Samples.Count; elapsedSeconds=[double]$Last.elapsed_s; frames=[long]$Last.sink_frames;
    meanMeasuredFps=([long]$Last.sink_frames-[long]$First.sink_frames)/([double]$Last.elapsed_s-[double]$First.elapsed_s);
    sinkDrops=[long]$Last.sink_drops; hostPrivateAtFirstAndLast=@([long]$First.host_private_B,[long]$Last.host_private_B);
    viewerPrivateAtFirstAndLast=@([long]$First.viewer_private_B,[long]$Last.viewer_private_B);
    hostHandlesAtFirstAndLast=@([int]$First.host_handles,[int]$Last.host_handles);
    viewerHandlesAtFirstAndLast=@([int]$First.viewer_handles,[int]$Last.viewer_handles)
} | ConvertTo-Json | Set-Content -Encoding UTF8 "$Destination\summary.json"
Get-Content -LiteralPath "$Destination\summary.json"
