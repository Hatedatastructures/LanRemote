#Requires -RunAsAdministrator
[CmdletBinding(SupportsShouldProcess)]
param([Parameter(Mandatory)][string]$ConfigDirectory)
$ErrorActionPreference = 'Stop'
$Root = (Get-Item -LiteralPath $ConfigDirectory).FullName
$Definitions = @(
    @{ Name='LanRemoteTurn'; Exe='lanremote-turn.exe'; Conf='turn.conf'; Depends=@() },
    @{ Name='LanRemoteHub'; Exe='lanremote-hub.exe'; Conf='hub.conf'; Depends=@('LanRemoteTurn') }
)
foreach ($Def in $Definitions) {
    if (Get-Service -Name $Def.Name -ErrorAction SilentlyContinue) { throw "Service $($Def.Name) already exists." }
    $Def.Path = (Get-Item -LiteralPath (Join-Path $PSScriptRoot ("bin\"+$Def.Exe))).FullName
    $Def.Config = (Get-Item -LiteralPath (Join-Path $Root $Def.Conf)).FullName
}
& $Definitions[0].Path --check --config $Definitions[0].Config
if ($LASTEXITCODE) { throw 'TURN configuration validation failed.' }
if (!$PSCmdlet.ShouldProcess($Root,'Register and start both LanRemote services')) { return }
$Created = [Collections.Generic.List[string]]::new()
try {
    foreach ($Def in $Definitions) {
        $ArgsForService = @{
            Name=$Def.Name; DisplayName=$Def.Name; PathName=('"'+$Def.Path+'" --service --config "'+$Def.Config+'"')
            ServiceType=[byte]16; StartMode='Automatic'; ErrorControl=[byte]1; StartName='NT AUTHORITY\LocalService'
        }
        if ($Def.Depends.Count) { $ArgsForService.ServiceDependencies = [string[]]$Def.Depends }
        $Result = Invoke-CimMethod -ClassName Win32_Service -MethodName Create -Arguments $ArgsForService
        if ($Result.ReturnValue) { throw "SCM registration failed for $($Def.Name), code $($Result.ReturnValue)." }
        $Created.Add($Def.Name)
        Start-Service -Name $Def.Name
        (Get-Service -Name $Def.Name).WaitForStatus('Running',[TimeSpan]::FromSeconds(20))
    }
} catch {
    for ($I=$Created.Count-1; $I -ge 0; $I--) {
        $SvcName=$Created[$I]
        Stop-Service -Name $SvcName -ErrorAction SilentlyContinue
        Get-CimInstance Win32_Service -Filter "Name='$SvcName'" | Invoke-CimMethod -MethodName Delete | Out-Null
    }
    throw
}

