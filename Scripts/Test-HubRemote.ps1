[CmdletBinding()]
param([Parameter(Mandatory)][string]$ApplicationDirectory,[Parameter(Mandatory)][string]$ServerDirectory,
      [Parameter(Mandatory)][string]$DesktopProbe,[Parameter(Mandatory)][string]$EvidenceDirectory,
      [ValidateRange(1,65535)][int]$HubPort=443,
      [switch]$CaptureDesktop,
      [ValidateSet('hub-pin','hub-unknown','hub-direct','hub-udp','hub-tls','hub-fallback','hub-restart')]
      [string[]]$Cases=@('hub-pin','hub-unknown','hub-direct','hub-udp','hub-tls','hub-fallback','hub-restart'))
$ErrorActionPreference='Stop'
$App=(Get-Item -LiteralPath $ApplicationDirectory).FullName
$Server=(Get-Item -LiteralPath $ServerDirectory).FullName
$Probe=(Get-Item -LiteralPath $DesktopProbe).FullName
$Root=(New-Item -ItemType Directory -Path $EvidenceDirectory).FullName
$State=Join-Path $Root 'service-config'
$Identities=Join-Path $Root 'devices'
$TestAddress=[Net.IPAddress]::Loopback
function Free-TcpPort {
    $Tcp=[Net.Sockets.TcpListener]::new($TestAddress,0); $Tcp.Start()
    try { $Tcp.LocalEndpoint.Port } finally { $Tcp.Stop() }
}
function New-Child([string]$File,[string[]]$Values) {
    $I=[Diagnostics.ProcessStartInfo]::new(); $I.FileName=$File; $I.UseShellExecute=$false; $I.CreateNoWindow=$true
    $I.WorkingDirectory=$Root; $I.RedirectStandardOutput=$true; $I.RedirectStandardError=$true
    $I.Arguments=($Values | ForEach-Object { '"'+$_+'"' }) -join ' '
    $I.EnvironmentVariables['PATH']="$App;$env:SystemRoot\System32;$env:SystemRoot"
    $I.EnvironmentVariables['GST_PLUGIN_SYSTEM_PATH_1_0']=Join-Path $App 'gstreamer\lib\gstreamer-1.0'
    $I.EnvironmentVariables['GST_PLUGIN_PATH_1_0']=''; $I.EnvironmentVariables['GST_PLUGIN_PATH']=''
    $I.EnvironmentVariables['GST_REGISTRY']=Join-Path $Root 'registry.bin'; $I.EnvironmentVariables['GST_REGISTRY_FORK']='no'
    $I.EnvironmentVariables['LOCALAPPDATA']=Join-Path $Root 'profile'
    $P=[Diagnostics.Process]::Start($I)
    return @{ process=$P; stdout=$P.StandardOutput.ReadToEndAsync(); stderr=$P.StandardError.ReadToEndAsync() }
}
function Finish-Child($Child,[string]$Label,[switch]$Stop) {
    if (!$Child) { return }
    $P=$Child.process
    try {
        if (!$P.HasExited -and $Stop) { $P.Kill() }
        if (!$P.WaitForExit(4000)) { $P.Kill(); throw "$Label did not exit" }
        ($Child.stdout.GetAwaiter().GetResult()+$Child.stderr.GetAwaiter().GetResult()) | Set-Content -Encoding utf8 -LiteralPath "$Root\$Label.log"
        if (!$Stop -and $P.ExitCode) { throw "$Label failed ($($P.ExitCode)); see $Root\$Label.log" }
    } finally { $P.Dispose() }
}
function Start-Hub {
    $Child=New-Child "$Server\bin\lanremote-hub.exe" @('--config',"$State\hub.conf")
    try {
        for($Try=0;$Try -lt 60;$Try++) {
            if($Child.process.HasExited){throw 'Hub exited during startup'}
            $Tcp=[Net.Sockets.TcpClient]::new()
            try { $Tcp.Connect($TestAddress,$HubPort); return $Child } catch { Start-Sleep -Milliseconds 75 } finally { $Tcp.Dispose() }
        }
        throw 'Hub listener timed out'
    } catch { Finish-Child $Child 'hub-startup' -Stop; throw }
}
$Seed=New-Child $Probe @('--seed-hub',$Identities)
Finish-Child $Seed 'seed'
$Ports=@(Free-TcpPort)
$Reservation=[Net.Sockets.UdpClient]::new([Net.IPEndPoint]::new($TestAddress,0))
$UdpPort=$Reservation.Client.LocalEndPoint.Port
$Reservation.Dispose()
$Blackhole=[Net.Sockets.UdpClient]::new([Net.IPEndPoint]::new($TestAddress,0))
$Turn=$null; $Hub=$null; $CaseProcess=$null
try {
    $Admitted=@(Get-Content -LiteralPath "$Identities\devices.allow")
    & "$Server\New-ServerConfig.ps1" -Directory $State -CertificateName localhost -HubPort $HubPort -UdpPort $UdpPort -TurnTcpPort $Ports[0] -Devices $Admitted -MaxMbps 250
    $Pin=(Get-Content -LiteralPath "$State\identity\server-pin.sha256" -Raw).Trim()
    $Turn=New-Child "$Server\bin\lanremote-turn.exe" @('--config',"$State\turn.conf")
    $Hub=Start-Hub
    foreach($Case in $Cases) {
        $Port=if($Case -eq 'hub-fallback'){$Blackhole.Client.LocalEndPoint.Port}else{$UdpPort}
        $Options=@('--feature',$Case,"$Port","$HubPort",$Pin,$Identities)
        if($CaptureDesktop){$Options+='--desktop'}
        $CaseProcess=New-Child $Probe $Options
        $Watch=[Diagnostics.Stopwatch]::StartNew(); $Restarted=$false
        while(!$CaseProcess.process.WaitForExit(100)) {
            if($Watch.Elapsed.TotalSeconds -gt 130){throw "$Case timed out"}
            if($Case -eq 'hub-restart' -and !$Restarted -and (Test-Path -LiteralPath "$Identities\restart-request")) {
                Finish-Child $Hub 'hub-before-restart' -Stop; $Hub=$null
                Start-Sleep -Milliseconds 800; $Hub=Start-Hub; $Restarted=$true
            }
        }
        $Completed=$CaseProcess; $CaseProcess=$null; Finish-Child $Completed $Case
        if($Case -eq 'hub-restart' -and !$Restarted){throw 'Restart did not exercise the hub process'}
        Write-Host "PASS $Case"
    }
} finally {
    if($CaseProcess){Finish-Child $CaseProcess 'interrupted' -Stop}; if($Hub){Finish-Child $Hub 'hub' -Stop}; if($Turn){Finish-Child $Turn 'turn' -Stop}
    $Blackhole.Dispose()
}
