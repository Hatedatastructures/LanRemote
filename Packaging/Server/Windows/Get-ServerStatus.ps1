[CmdletBinding()]
param([Parameter(Mandatory)][string]$ConfigDirectory,[ValidateRange(1,500)][int]$Tail=30)
$ErrorActionPreference='Stop'
foreach ($Name in 'LanRemoteHub','LanRemoteTurn') {
    $Svc=Get-CimInstance Win32_Service -Filter "Name='$Name'"
    if (!$Svc) { Write-Output "$Name unregistered"; continue }
    $Svc | Select-Object Name,State,StartMode,ProcessId,ExitCode
    if ($Svc.ProcessId) {
        Get-NetTCPConnection -OwningProcess $Svc.ProcessId -State Listen -ErrorAction SilentlyContinue | Select-Object LocalAddress,LocalPort
        Get-NetUDPEndpoint -OwningProcess $Svc.ProcessId -ErrorAction SilentlyContinue | Select-Object LocalAddress,LocalPort
    }
}
foreach ($File in 'logs\turn.log','logs\hub.log','hub.log') {
    $Path=Join-Path $ConfigDirectory $File
    if (Test-Path -LiteralPath $Path -PathType Leaf) { Get-Content -LiteralPath $Path -Tail $Tail }
}
Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Service Control Manager'; StartTime=(Get-Date).AddDays(-3)} -ErrorAction SilentlyContinue |
    Where-Object {$_.Properties.Value -match 'LanRemote(Hub|Turn)'} | Select-Object -First $Tail TimeCreated,Id,LevelDisplayName

