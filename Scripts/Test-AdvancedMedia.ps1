[CmdletBinding()]
param(
    [string]$GStreamerRoot = $env:LR_GST_ROOT,
    [string]$OutputDirectory,
    [ValidateRange(1,5)]
    [int]$SampleSeconds = 3,
    [ValidateRange(1,1000)]
    [int]$EncoderCapMbps = 1000,
    [switch]$EightK,
    [switch]$EncodeOnly
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
if (!$GStreamerRoot) { throw 'Set LR_GST_ROOT to the GStreamer MSVC x64 SDK.' }
$Gst = (Resolve-Path -LiteralPath $GStreamerRoot).Path
if (!$OutputDirectory) { $OutputDirectory = Join-Path $Repo 'out\advanced-media-probes' }
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$Output = (Resolve-Path -LiteralPath $OutputDirectory).Path
$Launch = Join-Path $Gst 'bin\gst-launch-1.0.exe'

$Modes = @(
    @{ Name='1080p240-hevc'; Width=1920; Height=1080; Rate=240; Format='NV12'; Codec='h265'; Bitrate=90000 },
    @{ Name='portrait-1600x2560-120-hevc'; Width=1600; Height=2560; Rate=120; Format='NV12'; Codec='h265'; Bitrate=90000 },
    @{ Name='4k120-hevc-main10'; Width=3840; Height=2160; Rate=120; Format='P010_10LE'; Codec='h265'; Bitrate=180000 },
    @{ Name='8k30-av1-10bit'; Width=7680; Height=4320; Rate=30; Format='P010_10LE'; Codec='av1'; Bitrate=200000 }
)
if ($EightK) {
    $Modes = foreach ($Fps in 30,60,120,240) {
        @{ Name="8k$Fps-av1-10bit"; Width=7680; Height=4320; Rate=$Fps; Format='P010_10LE'; Codec='av1'; Bitrate=200000 }
    }
}

$OldPath = $env:PATH
$OldPlugins = $env:GST_PLUGIN_SYSTEM_PATH_1_0
$OldRegistry = $env:GST_REGISTRY
try {
    $env:PATH = (Join-Path $Gst 'bin') + ';' + $env:PATH
    $env:GST_PLUGIN_SYSTEM_PATH_1_0 = Join-Path $Gst 'lib\gstreamer-1.0'
    $env:GST_REGISTRY = Join-Path $Output 'registry.bin'

    $Results = foreach ($Mode in $Modes) {
        $Count = $Mode.Rate * $SampleSeconds
        $Raw = "video/x-raw(memory:D3D11Memory),width=$($Mode.Width),height=$($Mode.Height),framerate=$($Mode.Rate)/1"
        $Encoder = "nvd3d11$($Mode.Codec)enc"
        $Decoder = "d3d11$($Mode.Codec)dec"
        $CeilingKbps = 1000 * $EncoderCapMbps
        $TargetKbps = [Math]::Min($Mode.Bitrate, $CeilingKbps)
        $Task = @(
            '-v','-m','d3d11testsrc',"num-buffers=$Count",'is-live=true','pattern=ball','!',$Raw,
            '!','d3d11convert','!',"video/x-raw(memory:D3D11Memory),format=$($Mode.Format)",
            '!',$Encoder,'preset=p1','tune=low-latency','rc-mode=vbr',"bitrate=$TargetKbps",
            "max-bitrate=$CeilingKbps",'zerolatency=true','bframes=0',"gop-size=$($Mode.Rate)",
            '!',"$($Mode.Codec)parse"
        )
        if (!$EncodeOnly) {
            $Task += @('!','queue','max-size-buffers=4','max-size-bytes=0','max-size-time=0','!',$Decoder)
        }
        $Task += @('!','fpsdisplaysink','video-sink=fakesink','text-overlay=false','sync=false')
        $Stdout = Join-Path $Output "$($Mode.Name).log"
        $Stderr = Join-Path $Output "$($Mode.Name).stderr.log"
        $Start = @{
            FilePath = $Launch
            ArgumentList = $Task
            WindowStyle = 'Hidden'
            PassThru = $true
            RedirectStandardOutput = $Stdout
            RedirectStandardError = $Stderr
        }
        $Process = Start-Process @Start
        try {
            $Exited = $Process.WaitForExit(25000)
            if (!$Exited) {
                $Process.Kill()
                $Process.WaitForExit()
            }
            $LogText = [string](Get-Content -LiteralPath $Stdout -Raw)
            $Last = [regex]::Matches($LogText, 'rendered: (\d+), dropped: (\d+), current: [\d.]+, average: ([\d.]+)') |
                Select-Object -Last 1
            $MeasuredFps = if ($Last) { [double]$Last.Groups[3].Value } else { $null }
            $Caps = ($LogText -split '\r?\n' | Where-Object {
                $_ -like '*GstPad:src: caps = video/x-raw(memory:D3D11Memory)*' -and $_ -match 'H265Dec|AV1Dec'
            } | Select-Object -Last 1)
            $EndOfStream = $LogText -match 'Got EOS'
            $Succeeded = $Exited -and $Process.ExitCode -eq 0 -and $EndOfStream -and $null -ne $MeasuredFps
            [pscustomobject]@{
                mode = $Mode.Name
                requestedFrames = $Count
                encoderCapMbps = $EncoderCapMbps
                targetKbps = $TargetKbps
                exitCode = $Process.ExitCode
                timedOut = !$Exited
                endOfStream = $EndOfStream
                measuredStage = if ($EncodeOnly) { 'encoded-output' } else { 'decoded-output' }
                measuredFps = $MeasuredFps
                framesAtLastSample = if ($Last) { [int]$Last.Groups[1].Value } else { $null }
                dropsAtLastSample = if ($Last) { [int]$Last.Groups[2].Value } else { $null }
                result = if ($Succeeded -and $MeasuredFps -ge 0.95 * $Mode.Rate) { 'short-run-rate-met' }
                    elseif ($Succeeded) { 'pipeline-ran-below-target' } else { 'pipeline-failed' }
                decoderCaps = $Caps
                log = [IO.Path]::GetFileName($Stdout)
            }
        } finally { $Process.Dispose() }
    }
    $Results | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $Output 'summary.json') -Encoding utf8
    $Results | Format-Table mode,measuredStage,measuredFps,framesAtLastSample,dropsAtLastSample,result -AutoSize
} finally {
    $env:PATH = $OldPath
    $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $OldPlugins
    $env:GST_REGISTRY = $OldRegistry
}
