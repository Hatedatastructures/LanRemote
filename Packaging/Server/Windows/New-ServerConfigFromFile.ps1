[CmdletBinding()]
param([Parameter(Mandatory)][string]$Directory,[Parameter(Mandatory)][string]$SettingsFile)
$ErrorActionPreference = 'Stop'
$File = Get-Item -LiteralPath $SettingsFile
if ($File.Length -gt 65536) { throw 'Deployment configuration exceeds 64 KiB.' }
$Settings = Get-Content -LiteralPath $File.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
$Names = @{
    certificate_name='CertificateName'; public_ipv4='PublicIP'; listen_ipv4='ListenIP'
    hub_port='HubPort'; udp_port='UdpPort'; turn_tcp_port='TurnTcpPort'; min_port='MinPort'; max_port='MaxPort'
    max_mbps='MaxMbps'; max_connections='MaxConnections'; user_quota='UserQuota'
    credential_ttl_seconds='CredentialTTL'; ticket_ttl_seconds='TicketTTL'; devices='Devices'
    accounts='Accounts'; guest_admission='GuestAdmission'; device_enrollment='DeviceEnrollment'
}
foreach ($Required in 'certificate_name','public_ipv4','devices') {
    if ($null -eq $Settings.PSObject.Properties[$Required]) { throw "Missing deployment setting $Required" }
}
if ($Settings.devices -isnot [array]) { throw 'devices must be an array of SHA-256 fingerprints.' }
if ($Settings.PSObject.Properties['accounts'] -and $Settings.accounts -isnot [bool]) { throw 'accounts must be a boolean.' }
if ($Settings.PSObject.Properties['device_enrollment'] -and $Settings.device_enrollment -isnot [bool]) { throw 'device_enrollment must be a boolean.' }
$Arguments = @{Directory=$Directory; ListenIP='0.0.0.0'}
foreach ($Property in $Settings.PSObject.Properties) {
    if (!$Names.ContainsKey($Property.Name)) { throw "Unknown deployment setting $($Property.Name)" }
    $Arguments[$Names[$Property.Name]] = $Property.Value
}
& (Join-Path $PSScriptRoot 'New-ServerConfig.ps1') @Arguments
