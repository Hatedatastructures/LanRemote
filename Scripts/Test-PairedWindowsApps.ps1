[CmdletBinding()]
param([Parameter(Mandatory)][string]$ApplicationDirectory,
      [Parameter(Mandatory)][string]$ServerDirectory,
      [Parameter(Mandatory)][string]$EvidenceDirectory,[switch]$InterruptUdp,[switch]$FileDialogs)
$ErrorActionPreference = 'Stop'
$RequestedEvidence = $EvidenceDirectory
. (Join-Path $PSScriptRoot 'Test-WindowsWorkspace.ps1') -LoadOnly
Initialize-WorkspaceUI
if ($FileDialogs -and !('LanRemotePicker.Invoke' -as [type])) {
    Add-Type -AssemblyName WindowsBase
    $References = @([Windows.Automation.AutomationElement].Assembly.Location,
        [Windows.Automation.AutomationPattern].Assembly.Location,[System.Windows.Rect].Assembly.Location)
    Add-Type -ReferencedAssemblies $References -TypeDefinition @'
using System;
using System.Threading.Tasks;
using System.Windows.Automation;
namespace LanRemotePicker {
    public static class Invoke {
        public static Task Button(AutomationElement element, int owner) {
            return Task.Run(delegate {
                if (element.Current.ProcessId != owner) throw new InvalidOperationException("Unexpected button owner.");
                ((InvokePattern)element.GetCurrentPattern(InvokePattern.Pattern)).Invoke();
            });
        }
    }
}
'@
}
$OldDpi = [LanRemoteWorkspace.Window]::SetThreadDpiAwarenessContext([IntPtr](-4))
$App = (Get-Item -LiteralPath $ApplicationDirectory).FullName
$Server = (Get-Item -LiteralPath $ServerDirectory).FullName
$Run = (New-Item -ItemType Directory -Path $RequestedEvidence).FullName
$Devices = @{}
$Services = @()
$SilentUdp = $null
$Results = [Collections.Generic.List[object]]::new()
function Record([string]$Step,$Value) {
    $Results.Add([ordered]@{ step=$Step; observed=$Value; utc=[DateTime]::UtcNow.ToString('o') })
    ConvertTo-Json -InputObject $Results.ToArray() -Depth 5 | Set-Content -Encoding UTF8 "$Run\ui-session.json"
    Write-Host "PASS $Step"
}
function Start-Peer([string]$Role) {
    $Dir = Join-Path $Run $Role
    $Info = New-IsolatedStartInfo "$App\LanRemote.exe" $Dir $Run
    $AppProcess = [Diagnostics.Process]::Start($Info)
    $Devices[$Role] = @{ process=$AppProcess; profile=$Dir }
    $Hwnd = Wait-Workspace "$Role device page" {
        $AppProcess.Refresh()
        $Handle = $AppProcess.MainWindowHandle
        if ($AppProcess.MainWindowTitle -ceq 'LanRemote' -and [LanRemoteWorkspace.Window]::Owned($Handle,$AppProcess.Id)) { $Handle }
    } 30
    $Devices[$Role].hwnd = $Hwnd
    $Devices[$Role].root = [Windows.Automation.AutomationElement]::FromHandle($Hwnd)
    if ($AppProcess.MainModule.FileName -ine "$App\LanRemote.exe") { throw 'Unexpected executable.' }
}
function At-Peer([string]$Role,[scriptblock]$Action) {
    $Peer = $Devices[$Role]
    $AppProcess = $Peer.process
    $MainWindow = $Peer.hwnd
    $AppRoot = $Peer.root
    & $Action
}
function Click-Control([string]$Id) {
    $Item = Wait-Workspace "enabled $Id" {
        $Control = Find-WorkspaceControl $AppRoot $Id
        if ($Control -and $Control.Current.IsEnabled) { $Control }
    }
    Invoke-WorkspaceControl $Item
}
function Stop-Peer([string]$Role) {
    $P = $Devices[$Role]
    if (!$P) { return }
    try {
        if (!$P.process.HasExited -and $P.hwnd -and [LanRemoteWorkspace.Window]::Owned($P.hwnd,$P.process.Id)) {
            [LanRemoteWorkspace.Window]::Close($P.hwnd,$P.process.Id)
        }
        if (!$P.process.WaitForExit(9000)) { throw "Application $Role did not exit." }
        if ($P.process.ExitCode -ne 0) { throw "Application $Role exited with $($P.process.ExitCode)." }
    } finally {
        if (!$P.process.HasExited) { $P.process.Kill(); $P.process.WaitForExit() }
        $P.process.Dispose()
        $Devices.Remove($Role)
    }
}
function Enable-Host {
    At-Peer host {
        Show-WorkspacePage 'ReceivingTab'
        $Toggle = (Get-WorkspaceControl 'ReceiveSwitch').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
        if ($Toggle.Current.ToggleState -eq [Windows.Automation.ToggleState]::Off) { $Toggle.Toggle() }
        $null = Wait-Workspace 'outbound registration' {
            $Button = Find-WorkspaceControl $AppRoot 'PublicPairButton'
            $Button -and $Button.Current.IsEnabled
        } 25
    }
}
function Pick-File([string]$Role,[string]$Control,[string]$Path,[bool]$Overwrite) {
    $Helper = Join-Path $PSScriptRoot 'Select-TestFile.ps1'
    $Call = @{}
    At-Peer $Role {
        [LanRemoteWorkspace.Window]::Activate($MainWindow,$AppProcess.Id)
        $Button = Wait-Workspace "available $Control" {
            $B=Find-WorkspaceControl $AppRoot $Control
            if ($B -and $B.Current.IsEnabled) { $B }
        }
        $Button.SetFocus()
        # A synchronous shell save dialog can keep UIA Invoke blocked until the choice is made.
        $Call.task = [LanRemotePicker.Invoke]::Button($Button,$AppProcess.Id)
    }
    & $Helper -OwnerId $Devices[$Role].process.Id -Fixture $FileFixture -File $Path -Overwrite:$Overwrite *>"$Run\picker-$Role-$Control.log"
    try { $null = $Call.task.Wait(2500) }
    catch {
        if ($_.Exception.ToString() -notmatch '0x80131505|timed out|超时') { throw }
    }
}
function Wait-Video([int]$StartLine, [bool]$Approve) {
    $Log = "$Run\viewer\LanRemote\diagnostics.log"
    $Approvals = 0
    $Timer = [Diagnostics.Stopwatch]::StartNew()
    while ($Timer.Elapsed.TotalSeconds -lt 85) {
        $Prompt = Find-WorkspaceControl $Devices.host.root 'ApproveButton'
        if ($Prompt -and !$Prompt.Current.IsOffscreen -and $Prompt.Current.IsEnabled) {
            if (!$Approve) { throw 'Reconnect unexpectedly requested local confirmation.' }
            $Identity = Find-WorkspaceControl $Devices.host.root 'ApprovalFingerprint'
            if ($Identity -and $Identity.Current.Name -and $Identity.Current.Name -cne $ViewerId) { throw 'Approval fingerprint changed.' }
            Invoke-WorkspaceControl $Prompt
            $Approvals++
            Start-Sleep -Milliseconds 400
        }
        $Sample = @(Get-Content -LiteralPath $Log | Select-Object -Skip $StartLine | Where-Object {
            $_ -match 'width=[1-9]\d*' -and $_ -match 'first_sink_ms=[1-9]\d*' -and $_ -match 'receive_fps=[1-9]'
        } | Select-Object -Last 1)
        if ($Sample.Count) {
            if ($Approve -and !$Approvals) { throw 'First connection skipped host authorization.' }
            return @{ diagnostic=[string]$Sample[0]; localApprovals=$Approvals }
        }
        Start-Sleep -Milliseconds 250
    }
    throw 'No rendered desktop frame with live receiving statistics in the viewer.'
}
function Open-SessionConnectionDetails([IntPtr]$Session, [int]$Owner) {
    $Native = [LanRemoteWorkspace.Window]
    $Panel = $Native::GetDlgItem($Session,115)
    if ($Native::Owned($Panel,$Owner) -and $Native::ClassName($Panel) -ceq 'LanRemote.SessionPanel') {
        $Native::Activate($Session,$Owner)
        if (!$Native::IsWindowVisible($Panel)) {
            $Native::ClickButton($Native::GetDlgItem($Session,103),$Owner)
        }
        $Parent = $Panel
    } else {
        $Parent = $Session
    }
    $Native::ClickButton($Native::GetDlgItem($Parent,102),$Owner)
    $Report = $Native::GetDlgItem($Parent,109)
    $null = Wait-Workspace 'session performance panel' { $Native::IsWindowVisible($Report) }
    $Mode = $Native::GetDlgItem($Parent,113)
    if ($Native::IsWindowVisible($Mode) -and $Native::Text($Mode,$Owner) -eq '连接详情') {
        $Native::ClickButton($Mode,$Owner)
    }
    $Report
}

function Save-SessionToolbar([IntPtr]$Window,[int]$Owner) {
    if (![LanRemoteWorkspace.Window]::Owned($Window,$Owner)) { throw 'Unexpected session window owner.' }
    $Surface = [LanRemoteWorkspace.Window]::VideoSurface($Window)
    $Bounds = New-Object LanRemoteWorkspace.Window+Rect
    $Video = New-Object LanRemoteWorkspace.Window+Rect
    if (!$Surface -or ![LanRemoteWorkspace.Window]::GetWindowRect($Window,[ref]$Bounds) -or
        ![LanRemoteWorkspace.Window]::GetWindowRect($Surface,[ref]$Video)) { throw 'Could not locate the video boundary.' }
    $Height = $Video.Top - $Bounds.Top
    if ($Height -lt 24 -or $Height -gt 240) { throw 'Unexpected toolbar geometry.' }
    $Bitmap = [Drawing.Bitmap]::new($Bounds.Right-$Bounds.Left,$Height)
    try {
        $Graphics = [Drawing.Graphics]::FromImage($Bitmap)
        try {
            $Dc = $Graphics.GetHdc()
            try {
                if (![LanRemoteWorkspace.Window]::PrintWindow($Window,$Dc,2)) { throw 'Toolbar capture failed.' }
            } finally { $Graphics.ReleaseHdc($Dc) }
        } finally { $Graphics.Dispose() }
        $Bitmap.Save("$Run\session-toolbar.png",[Drawing.Imaging.ImageFormat]::Png)
    } finally { $Bitmap.Dispose() }
}
try {
    foreach ($Role in 'host','viewer') {
        Start-Peer $Role
        $Devices[$Role].identity = At-Peer $Role {
            Click-Control 'NetworkButton'
            (Get-WorkspaceControl 'NetworkLocalFingerprint').GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).Current.Value
        }
    }
    $HostId = $Devices.host.identity
    $ViewerId = $Devices.viewer.identity
    if ($HostId -ceq $ViewerId -or $HostId -notmatch '^[0-9a-f]{64}$' -or $ViewerId -notmatch '^[0-9a-f]{64}$') { throw 'Expected independent device identities.' }
    $Config = Join-Path $Run 'service'
    $Deployment = Get-Content -LiteralPath "$Server\deployment.example.json" -Raw | ConvertFrom-Json
    $Deployment.certificate_name = 'localhost'
    $Deployment.public_ipv4 = $Deployment.listen_ipv4 = '127.0.0.1'
    $Deployment.devices = @($HostId,$ViewerId)
    $Deployment.credential_ttl_seconds = if ($InterruptUdp) { 600 } elseif ($FileDialogs) { 60 } else { 30 }
    $Deployment | ConvertTo-Json | Set-Content -LiteralPath "$Run\deployment.json" -Encoding UTF8
    & "$Server\New-ServerConfigFromFile.ps1" -Directory $Config -SettingsFile "$Run\deployment.json" | Out-Null
    $Pin = (Get-Content -LiteralPath "$Config\identity\server-pin.sha256" -Raw).Trim()
    foreach ($Name in 'turn','hub') {
        $Info = [Diagnostics.ProcessStartInfo]::new()
        $Info.FileName = "$Server\bin\lanremote-$Name.exe"
        $Info.Arguments = '--config "' + $Config + '\' + $Name + '.conf"'
        $Info.UseShellExecute = $false
        $Info.CreateNoWindow = $true
        $Services += [Diagnostics.Process]::Start($Info)
    }
    foreach ($Role in 'host','viewer') {
        At-Peer $Role {
            $Enable = (Get-WorkspaceControl 'InternetEnabled').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
            if ($Enable.Current.ToggleState -eq [Windows.Automation.ToggleState]::Off) { $Enable.Toggle() }
            Select-WorkspaceChoice 'InternetMode' '自建服务'
            Set-WorkspaceText 'HubAddress' '127.0.0.1'
            Set-WorkspaceText 'HubCertificate' $Pin
            Click-Control 'PrimaryButton'
            $null = Wait-Workspace 'saved server settings' { Test-Path -LiteralPath "$($Peer.profile)\LanRemote\internet.bin" }
        }
    }
    Record 'fresh identities and pinned service configured via WinUI' @{ appSha256=(Get-FileHash "$App\LanRemote.exe").Hash }
    Enable-Host
    $Code = At-Peer host {
        Click-Control 'PublicPairButton'
        Wait-Workspace 'single-use LR2 code' {
            $Field = Find-WorkspaceControl $AppRoot 'PairText'
            if ($Field) {
                $Value = $Field.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).Current.Value
                if ($Value.StartsWith('LR2:')) { $Value }
            }
        }
    }
    At-Peer viewer {
        Click-Control 'AddButton'
        Set-WorkspaceText 'PairCodeInput' $Code
        Click-Control 'PrimaryButton'
    }
    At-Peer viewer {
        $null = Wait-Workspace 'pinned identity and authenticated host name before approval' {
            $Label = Find-WorkspaceControl $AppRoot 'StatusText'
            $Label -and $Label.Current.Name.Contains("已核验「$([Environment]::MachineName)」")
        }
    }
    At-Peer host { Click-Control 'ApproveButton' }
    At-Peer viewer { $null = Get-WorkspaceControl "Connect-$HostId" }
    Record 'LR2 pair and local approval' $true
    At-Peer viewer {
        Click-Control 'AddButton'
        Set-WorkspaceText 'PairCodeInput' $Code
        Click-Control 'PrimaryButton'
        $null = Wait-Workspace 'specific used-code guidance' {
            $Label = Find-WorkspaceControl $AppRoot 'StatusText'
            $Label -and $Label.Current.Name.StartsWith('此码已经使用过')
        }
    }
    $Code = $null
    Record 'used code has its own recovery message' $true
    $Log = "$Run\viewer\LanRemote\diagnostics.log"
    $StartLine = @(Get-Content $Log).Count
    At-Peer viewer { Click-Control "Connect-$HostId" }
    $Sample = Wait-Video $StartLine $true
    $Session = At-Peer viewer {
        Wait-Workspace 'Win32 rendering window' {
            foreach ($Hwnd in [LanRemoteWorkspace.Window]::VisibleWindows($AppProcess.Id)) {
                if ([Windows.Automation.AutomationElement]::FromHandle($Hwnd).Current.ClassName -ceq 'LanRemote.Session') { return $Hwnd }
            }
        }
    }
    $Report = Open-SessionConnectionDetails $Session $Devices.viewer.process.Id
    $Paths = Wait-Workspace 'signaling and TURN paths in connection details' {
        $Text = [LanRemoteWorkspace.Window]::Text($Report,$Devices.viewer.process.Id)
        if ($Text -match '自建服务' -and $Text -match 'TURN (UDP|TLS)') { return $Matches[0] }
    }
    $Sample.mediaPath = $Paths
    if ($FileDialogs) {
        At-Peer viewer {
            $Evidence = $Run
            try { $Sample.connectionDetailsImage = Save-WorkspaceImage $Report 'connection-details' '' }
            catch { $Sample.connectionDetailsCapture = $_.Exception.Message }
            try { Save-SessionToolbar $Session $AppProcess.Id }
            catch { $Sample.toolbarCapture = $_.Exception.Message }
        }
    }
    Record 'first live desktop and native performance panel' $Sample
    if ($FileDialogs) {
        $FileFixture = (New-Item -ItemType Directory -Path "$Run\picker-fixture").FullName
        foreach ($Sender in 'host','viewer') {
            $Receiver = if ($Sender -eq 'host') { 'viewer' } else { 'host' }
            $Source = Join-Path $FileFixture "$Sender-文档.txt"
            $Destination = Join-Path $FileFixture "$Receiver-接收.txt"
            [IO.File]::WriteAllText($Source,("LanRemote $Sender · 中文内容`n" * 4000))
            $Replace = $Sender -eq 'viewer'
            if ($Replace) { [IO.File]::WriteAllText($Destination,'existing test fixture') }
            $Hash = (Get-FileHash -LiteralPath $Source).Hash
            Pick-File $Sender 'FileSendButton' $Source $false
            Pick-File $Receiver 'FileSaveButton' $Destination $Replace
            $null = Wait-Workspace 'same selected file contents on receiver' {
                (Test-Path -LiteralPath $Destination) -and (Get-FileHash -LiteralPath $Destination).Hash -ceq $Hash
            }
            Record "native file pickers $Sender to $Receiver" @{ bytes=(Get-Item $Destination).Length; sha256=$Hash; overwriteConfirmed=$Replace }
        }
    }
    At-Peer host { Click-Control 'DisconnectButton' }
    At-Peer host {
        $null = Wait-Workspace 'host idle' {
            $Control = Find-WorkspaceControl $AppRoot 'DisconnectButton'
            !$Control -or !$Control.Current.IsEnabled
        }
    }
    Stop-Peer viewer
    Stop-Peer host
    foreach ($Role in 'host','viewer') { Start-Peer $Role }
    At-Peer viewer { $null = Get-WorkspaceControl "Connect-$HostId" }
    At-Peer host {
        $Button = Get-WorkspaceControl "Manage-$ViewerId"
        $Walker = [Windows.Automation.TreeWalker]::ControlViewWalker
        $Row = $Button
        while ($Row -and $Row.Current.ControlType -ne [Windows.Automation.ControlType]::ListItem) { $Row = $Walker.GetParent($Row) }
        if (!$Row) { throw 'Missing paired device row.' }
        $Row.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
        $Toggle = (Get-WorkspaceControl 'DirectSwitch').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
        if ($Toggle.Current.ToggleState -eq [Windows.Automation.ToggleState]::Off) {
            $Toggle.Toggle()
            Click-Control 'PrimaryButton'
            $null = Wait-Workspace 'persistent direct permission' { $Toggle.Current.ToggleState -eq [Windows.Automation.ToggleState]::On }
        }
    }
    Enable-Host
    $StartLine = @(Get-Content $Log).Count
    At-Peer viewer { Click-Control "Connect-$HostId" }
    $Resumed = Wait-Video $StartLine $false
    Record 'persisted trust and one-click direct authorization after restart' $Resumed
    if ($Resumed.diagnostic -notmatch ' generation=(\d+) ') { throw 'Missing connected session generation.' }
    $Generation = [int]$Matches[1]
    $Clock = [Diagnostics.Stopwatch]::StartNew()
    if ($InterruptUdp) {
        # Only this run's Pion process is replaced. The public UDP listener now discards
        # datagrams, while the original hub and its TURN/TLS backend port stay available.
        $Turn = $Services[0]
        $Turn.Kill()
        $Turn.WaitForExit()
        $SilentUdp = [Net.Sockets.UdpClient]::new([Net.IPEndPoint]::new([Net.IPAddress]::Loopback,3478))
        $Reservation = [Net.Sockets.UdpClient]::new([Net.IPEndPoint]::new([Net.IPAddress]::Loopback,0))
        $Port = $Reservation.Client.LocalEndPoint.Port
        $Reservation.Dispose()
        $NextFile = Join-Path $Config 'alternate-turn.conf'
        $Content = [IO.File]::ReadAllText("$Config\turn.conf") -replace '(?m)^udp_port=3478\r?$',"udp_port=$Port"
        [IO.File]::WriteAllText($NextFile,$Content,[Text.UTF8Encoding]::new($false))
        $Info = [Diagnostics.ProcessStartInfo]::new()
        $Info.FileName = "$Server\bin\lanremote-turn.exe"
        $Info.Arguments = '--config "' + $NextFile + '"'
        $Info.UseShellExecute = $false
        $Info.CreateNoWindow = $true
        $Services += [Diagnostics.Process]::Start($Info)
    }
    $Renewed = Wait-Workspace 'new media generation with receiving frames' {
        $Prompt = Find-WorkspaceControl $Devices.host.root 'ApproveButton'
        if ($Prompt -and !$Prompt.Current.IsOffscreen -and $Prompt.Current.IsEnabled) { throw 'Credential renewal requested local approval.' }
        $Line = Get-Content $Log | Select-Object -Skip $StartLine | Where-Object {
            $_ -match 'width=[1-9]' -and $_ -match 'receive_fps=[1-9]' -and $_ -match ' generation=(\d+) ' -and [int]$Matches[1] -gt $Generation
        } | Select-Object -Last 1
        if ($Line) { return [string]$Line }
    } 105
    if ($InterruptUdp) {
        $Recovered = $Clock.ElapsedMilliseconds
        $Session = At-Peer viewer {
            foreach ($Hwnd in [LanRemoteWorkspace.Window]::VisibleWindows($AppProcess.Id)) {
                if ([Windows.Automation.AutomationElement]::FromHandle($Hwnd).Current.ClassName -ceq 'LanRemote.Session') { return $Hwnd }
            }
        }
        $Native = [LanRemoteWorkspace.Window]
        $Report = Open-SessionConnectionDetails $Session $Devices.viewer.process.Id
        $null = Wait-Workspace 'fallback to TURN TLS after loss of live UDP allocation' {
            $Native::Text($Report,$Devices.viewer.process.Id).Contains('TURN TLS')
        }
        Record 'live UDP path lost and desktop resumed through TURN TLS' @{ elapsedToStatsMs=$Recovered; before=$Resumed.diagnostic; after=[string]$Renewed }
    } else {
        Record 'short-lived relay credential renewed during active desktop' @{ lifetimeSeconds=$Deployment.credential_ttl_seconds; before=$Resumed.diagnostic; after=[string]$Renewed }
    }
    $BeforeRevoke = @(Get-Content $Log).Count
    At-Peer host {
        Show-WorkspacePage 'DevicesTab'
        Click-Control "Manage-$ViewerId"
        $Condition = [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::AutomationIdProperty,'RevokeDevice')
        Invoke-WorkspaceControl (Wait-Workspace 'revoke menu' { Find-WorkspacePopup $Condition })
        Click-Control 'PrimaryButton'
        $null = Wait-Workspace 'revoked trust and stopped hosting' {
            $Disconnect = Find-WorkspaceControl $AppRoot 'DisconnectButton'
            !(Find-WorkspaceControl $AppRoot "Manage-$ViewerId") -and (!$Disconnect -or !$Disconnect.Current.IsEnabled)
        }
    }
    $null = Wait-Workspace 'viewer left streaming after revocation' {
        @(Get-Content $Log | Select-Object -Skip $BeforeRevoke | Where-Object { $_ -match ' phase=0 ' }).Count -gt 0
    }
    Record 'revocation while streaming' $true
} finally {
    try {
        $CloseError = $null
        foreach ($Role in @($Devices.Keys)) {
            try { Stop-Peer $Role } catch { $CloseError = $_ }
        }
        if ($CloseError) { throw $CloseError }
    }
    finally {
        if ($SilentUdp) { $SilentUdp.Dispose() }
        foreach ($P in $Services) {
            if (!$P.HasExited) { $P.Kill(); $P.WaitForExit() }
            $P.Dispose()
        }
        if ($OldDpi -ne [IntPtr]::Zero) { $null = [LanRemoteWorkspace.Window]::SetThreadDpiAwarenessContext($OldDpi) }
    }
}
