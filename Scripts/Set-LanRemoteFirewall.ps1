[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('Allow','Remove')]
    [string]$Action,
    [Parameter(Mandatory = $true)]
    [string]$InterfaceAlias,
    [Parameter(Mandatory = $true)]
    [ipaddress]$LocalAddress,
    [string]$ApplicationPath = (Join-Path $PSScriptRoot 'LanRemote.exe'),
    [switch]$Internet,
    [switch]$PublicPairing,
    [string[]]$RemoteAddress = @('Internet4')
)

$ErrorActionPreference = 'Stop'
if ($LocalAddress.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetwork -or
    [Net.IPAddress]::IsLoopback($LocalAddress)) {
    throw 'Choose the IPv4 address used to receive remote desktop connections.'
}
$Exe = [IO.Path]::GetFullPath($ApplicationPath)
$Names = [Security.Cryptography.SHA256]::Create()
try {
    $Identity = $Exe.ToUpperInvariant() + '|' + $InterfaceAlias.ToUpperInvariant() + '|' + $LocalAddress.ToString()
    $Hash = [BitConverter]::ToString($Names.ComputeHash([Text.Encoding]::UTF8.GetBytes($Identity))).Replace('-','')
} finally { $Names.Dispose() }

$Suffix = if ($Internet) { '-Internet' } else { '' }
if ($Action -eq 'Remove') {
    foreach ($Protocol in 'TCP','UDP') {
        $Rule = Get-NetFirewallRule -Name "LanRemote-$Hash-$Protocol$Suffix" -ErrorAction SilentlyContinue
        if ($Rule -and $PSCmdlet.ShouldProcess($Rule.Name, 'Remove firewall rule')) {
            $Rule | Remove-NetFirewallRule -Confirm:$false
        }
    }
    return
}

if (!(Test-Path -LiteralPath $Exe -PathType Leaf)) { throw "LanRemote.exe was not found at $Exe." }
$NetworkProfile = Get-NetConnectionProfile -InterfaceAlias $InterfaceAlias
$Address = Get-NetIPAddress -InterfaceIndex $NetworkProfile.InterfaceIndex -IPAddress $LocalAddress.ToString() -AddressFamily IPv4
if ($Address.PrefixLength -lt 1 -or $Address.PrefixLength -gt 31) {
    throw 'The selected IPv4 interface must have a directly connected subnet.'
}
$Bytes = $LocalAddress.GetAddressBytes()
for ($Index = 0; $Index -lt $Bytes.Length; $Index++) {
    $Bits = [Math]::Min(8, [Math]::Max(0, $Address.PrefixLength - 8 * $Index))
    $Mask = (0xFF -shl (8 - $Bits)) -band 0xFF
    $Bytes[$Index] = $Bytes[$Index] -band $Mask
}
$Subnet = ([Net.IPAddress]::new($Bytes)).ToString() + '/' + $Address.PrefixLength
$Sources = if ($Internet) { $RemoteAddress } else { @($Subnet) }

foreach ($Protocol in 'TCP','UDP') {
    $Ports = if ($Protocol -eq 'UDP') {
        if ($Internet) { @('45900-45931') } else { @('45863','45900-45931') }
    } elseif (!$Internet) { @('45861','45862','45900-45931') } elseif ($PublicPairing) { @('45861','45862') } else { @('45861') }
    $Name = "LanRemote-$Hash-$Protocol$Suffix"
    $Rule = @{
        Name = $Name
        Profile = 'Any'
        Direction = 'Inbound'
        Action = 'Allow'
        Enabled = 'True'
        InterfaceAlias = $InterfaceAlias
        Program = $Exe
        LocalAddress = $LocalAddress.ToString()
        RemoteAddress = $Sources
        Protocol = $Protocol
        LocalPort = $Ports
        EdgeTraversalPolicy = 'Block'
    }
    if ($PSCmdlet.ShouldProcess("$Exe $InterfaceAlias $($Sources -join ',') $Protocol $($Ports -join ',')", 'Allow LanRemote traffic')) {
        if (Get-NetFirewallRule -Name $Name -ErrorAction SilentlyContinue) {
            Set-NetFirewallRule @Rule -Confirm:$false | Out-Null
        } else {
            New-NetFirewallRule @Rule -DisplayName "LanRemote ($Protocol$Suffix $InterfaceAlias $LocalAddress)" -Confirm:$false | Out-Null
        }
    }
}
