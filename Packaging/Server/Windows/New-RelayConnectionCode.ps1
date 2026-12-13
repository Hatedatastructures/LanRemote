[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ConfigDirectory,
    [Parameter(Mandatory)][ipaddress]$Address,
    [Parameter(Mandatory)][ValidatePattern('^[a-z0-9][a-z0-9_.-]{2,63}$')][string]$Name,
    [string]$HubExecutable = (Join-Path $PSScriptRoot 'bin\lanremote-hub.exe'),
    [switch]$Copy
)
$ErrorActionPreference = 'Stop'
if ($Address.AddressFamily -ne 'InterNetwork') { throw 'Supply the IPv4 address clients use to reach the service.' }
$Root = (Get-Item -LiteralPath $ConfigDirectory).FullName
$Config = Join-Path $Root 'hub.conf'
$PortLine = Select-String -LiteralPath $Config -Pattern '^\s*listen_port\s*=\s*([0-9]{1,5})\s*$'
$Port = if ($PortLine) { [int]$PortLine.Matches[0].Groups[1].Value } else { 443 }
$Pin = [IO.File]::ReadAllText((Join-Path $Root 'identity\server-pin.sha256')).Trim()
if ($Port -lt 1 -or $Port -gt 65535 -or $Pin -cnotmatch '^[0-9a-f]{64}$') { throw 'Invalid server identity or port.' }
$Token = & $HubExecutable --config $Config --admin invite-device $Name
if ($LASTEXITCODE -or $Token -isnot [string] -or $Token -cnotmatch '^[0-9a-f]{64}$') { throw 'Could not issue a device invitation.' }
$Code = "LRH2:$($Address):$($Port):$($Pin):$Token"
if ($Copy) { Set-Clipboard -Value $Code } else { Write-Output $Code }
