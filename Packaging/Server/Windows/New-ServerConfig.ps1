[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Directory,
    [Parameter(Mandatory)][string]$CertificateName,
    [ipaddress]$ListenIP = '127.0.0.1',
    [ipaddress]$PublicIP = '127.0.0.1',
    [ipaddress]$HubListenIP = $ListenIP,
    [ValidateRange(1,65535)][int]$HubPort = 443,
    [ValidateRange(1,65535)][int]$UdpPort = 3478,
    [ValidateRange(1,65535)][int]$TurnTcpPort = 3479,
    [ValidateRange(1024,65535)][int]$MinPort = 49160,
    [ValidateRange(1024,65535)][int]$MaxPort = 49259,
    [ValidateRange(0,100000)][int]$MaxMbps = 100,
    [ValidateRange(1,4096)][int]$MaxConnections = 64,
    [ValidateRange(1,4096)][int]$UserQuota = 4,
    [ValidateRange(1,3600)][int]$CredentialTTL = 600,
    [ValidateRange(1,120)][int]$TicketTTL = 30,
    [switch]$Accounts,
    [switch]$DeviceEnrollment,
    [ValidateSet('off','invite','open')][string]$GuestAdmission = 'off',
    [string[]]$Devices = @(),
    [string]$TurnExecutable
)
$ErrorActionPreference = 'Stop'
if (!$TurnExecutable) { $TurnExecutable = Join-Path $PSScriptRoot 'bin\lanremote-turn.exe' }
$Turn = (Get-Item -LiteralPath $TurnExecutable).FullName
foreach ($Addr in $ListenIP,$PublicIP,$HubListenIP) {
    if ($Addr.AddressFamily -ne 'InterNetwork') { throw 'Supply IPv4 addresses.' }
}
if ($HubPort -eq $TurnTcpPort -or $MinPort -gt $MaxPort -or $MaxPort-$MinPort -ge 16384 -or
    ($UdpPort -ge $MinPort -and $UdpPort -le $MaxPort) -or $UserQuota -gt $MaxConnections) { throw 'Invalid listener, relay range or quota.' }
foreach ($Id in $Devices) { if ($Id -notmatch '^[a-fA-F0-9]{64}$') { throw 'Invalid certificate SHA-256 in -Devices.' } }
# New-Item without -Force reserves a fresh directory before any keys are generated.
$Root = (New-Item -ItemType Directory -Path $Directory).FullName
$Acl = Get-Acl -LiteralPath $Root
$Acl.SetAccessRuleProtection($true,$false)
$Rights = [Security.AccessControl.FileSystemRights]
$Inherit = [Security.AccessControl.InheritanceFlags]'ContainerInherit,ObjectInherit'
function Grant-DirectoryRight($AclObject,$Sid,$Access) {
    $Rule = [Security.AccessControl.FileSystemAccessRule]::new($Sid,$Access,$Inherit,'None','Allow')
    $AclObject.AddAccessRule($Rule)
}
$UserSid = [Security.Principal.WindowsIdentity]::GetCurrent().User
$Admins = [Security.Principal.SecurityIdentifier]::new('S-1-5-32-544')
$System = [Security.Principal.SecurityIdentifier]::new('S-1-5-18')
$LocalService = [Security.Principal.SecurityIdentifier]::new('S-1-5-19')
foreach ($Sid in $UserSid,$Admins,$System) { Grant-DirectoryRight $Acl $Sid $Rights::FullControl }
Grant-DirectoryRight $Acl $LocalService $Rights::ReadAndExecute
Set-Acl -LiteralPath $Root -AclObject $Acl
$Identity = (New-Item -ItemType Directory -Path (Join-Path $Root 'identity')).FullName
$Logs = (New-Item -ItemType Directory -Path (Join-Path $Root 'logs')).FullName
$LogAcl = Get-Acl -LiteralPath $Logs
Grant-DirectoryRight $LogAcl $LocalService $Rights::Modify
Set-Acl -LiteralPath $Logs -AclObject $LogAcl
& $Turn --init-identity $Identity --name $CertificateName
if ($LASTEXITCODE) { throw 'TLS identity generation failed.' }
$Utf8 = [Text.UTF8Encoding]::new($false)
[IO.File]::WriteAllLines((Join-Path $Identity 'devices.allow'),[string[]]@($Devices | ForEach-Object {$_.ToLowerInvariant()} | Sort-Object -Unique),$Utf8)
$Shared = @("turn_tcp_port=$TurnTcpPort","max_mbps=$MaxMbps","max_connections=$MaxConnections",
            'turn_secret_file=identity/turn.secret')
$AccountSettings = @()
$TurnDevices = 'devices=identity/devices.allow'
if ($Accounts -or $DeviceEnrollment -or $GuestAdmission -ne 'off') {
    $State = (New-Item -ItemType Directory -Path (Join-Path $Root 'state')).FullName
    $StateAcl = Get-Acl -LiteralPath $State
    Grant-DirectoryRight $StateAcl $LocalService $Rights::Modify
    Set-Acl -LiteralPath $State -AclObject $StateAcl
    Copy-Item -LiteralPath (Join-Path $Identity 'devices.allow') -Destination (Join-Path $State 'turn.allow')
    $AccountSettings = @('account_db=state/accounts.sqlite','turn_admission_file=state/turn.allow',"guest_admission=$GuestAdmission")
    if ($DeviceEnrollment) { $AccountSettings += 'device_enrollment=on' }
    $TurnDevices = 'devices=state/turn.allow'
}
[IO.File]::WriteAllLines((Join-Path $Root 'hub.conf'),[string[]]($Shared + $AccountSettings + @('devices=identity/devices.allow',
    "listen_address=$HubListenIP","listen_port=$HubPort","turn_udp_port=$UdpPort",'cert=identity/server.pem','key=identity/server.key',
    "credentials_ttl_seconds=$CredentialTTL","ticket_ttl_seconds=$TicketTTL")),$Utf8)
$TurnConfig = Join-Path $Root 'turn.conf'
[IO.File]::WriteAllLines($TurnConfig,[string[]]($Shared + @($TurnDevices,
    "listen_ip=$ListenIP","public_ip=$PublicIP","udp_port=$UdpPort","min_port=$MinPort","max_port=$MaxPort",
    "user_quota=$UserQuota","credential_ttl=$CredentialTTL")),$Utf8)
& $Turn --check --config $TurnConfig
if ($LASTEXITCODE) { throw 'TURN configuration validation failed.' }
Write-Output "Configuration directory $Root"
$ServerPin = [IO.File]::ReadAllText((Join-Path $Identity 'server-pin.sha256')).Trim()
if ($DeviceEnrollment) {
    Write-Output 'Create one connection code per device with New-RelayConnectionCode.ps1.'
} else {
    Write-Output "Service connection code LRH1:$($PublicIP):$($HubPort):$ServerPin"
}

