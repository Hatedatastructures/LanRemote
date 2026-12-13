#Requires -RunAsAdministrator
[CmdletBinding(SupportsShouldProcess)]
param()
$ErrorActionPreference = 'Stop'
foreach ($Name in 'LanRemoteHub','LanRemoteTurn') {
    $Service = Get-Service -Name $Name -ErrorAction SilentlyContinue
    if (!$Service -or !$PSCmdlet.ShouldProcess($Name,'Stop and remove service registration')) { continue }
    if ($Service.Status -ne 'Stopped') {
        Stop-Service -Name $Name
        $Service.WaitForStatus('Stopped',[TimeSpan]::FromSeconds(20))
    }
    $Service.Dispose()
    $Result = Get-CimInstance Win32_Service -Filter "Name='$Name'" | Invoke-CimMethod -MethodName Delete
    if ($Result.ReturnValue) { throw "SCM removal failed for $Name, code $($Result.ReturnValue)." }
}

