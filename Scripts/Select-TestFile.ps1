# Helper for Test-PairedWindowsApps.ps1. Operates only on the named test process and fixture directory.
[CmdletBinding()]
param([Parameter(Mandatory)][int]$OwnerId,[Parameter(Mandatory)][string]$Fixture,
      [Parameter(Mandatory)][string]$File,[switch]$Overwrite)
$ErrorActionPreference = 'Stop'
$Target = [IO.Path]::GetFullPath($File)
$Parent = (Get-Item -LiteralPath $Fixture).FullName
if ([IO.Path]::GetDirectoryName($Target) -ine $Parent) { throw 'File must be inside this run fixture.' }
. (Join-Path $PSScriptRoot 'Test-WindowsWorkspace.ps1') -LoadOnly
Initialize-WorkspaceUI
function Dialogs {
    foreach ($Hwnd in [LanRemoteWorkspace.Window]::DialogWindows($OwnerId)) {
        if ([LanRemoteWorkspace.Window]::ClassName($Hwnd) -eq '#32770') { $Hwnd }
    }
}
try {
    $Dialog = Wait-Workspace 'owned file name field' {
        foreach ($Handle in Dialogs) {
            $Edit = [LanRemoteWorkspace.Window]::FileNameEdit($Handle)
            $Submit = [LanRemoteWorkspace.Window]::GetDlgItem($Handle,1)
            if ($Edit -ne [IntPtr]::Zero -and [LanRemoteWorkspace.Window]::IsWindowEnabled($Submit)) {
                return @{ window=$Handle; edit=$Edit; submit=$Submit; process=[LanRemoteWorkspace.Window]::ProcessId($Handle) }
            }
        }
    } 20
    [LanRemoteWorkspace.Window]::TypeFileName($Dialog.window,$Dialog.edit,$Dialog.process,$Target)
    $null = Wait-Workspace 'file name to match the fixture' { [LanRemoteWorkspace.Window]::Text($Dialog.edit,$Dialog.process) -ceq $Target } 5
    Write-Output "Entered $([IO.Path]::GetFileName($Target)) in native file name control"
    [LanRemoteWorkspace.Window]::PostClick($Dialog.submit,$Dialog.process)
    if ($Overwrite) {
        if (!(Test-Path -LiteralPath $Target -PathType Leaf)) { throw 'Expected an existing test file for overwrite.' }
        $Confirm = Wait-Workspace 'owned overwrite prompt for the selected fixture' {
            foreach ($Handle in Dialogs) {
                if ([LanRemoteWorkspace.Window]::IsSaveConfirmation($Handle,$Dialog.window,$Dialog.process) -and
                    [LanRemoteWorkspace.Window]::Text($Dialog.edit,$Dialog.process) -ceq $Target) { return $Handle }
            }
        }
        $Yes = [LanRemoteWorkspace.Window]::GetDlgItem($Confirm,6)
        if ([LanRemoteWorkspace.Window]::IsWindowVisible($Yes)) { [LanRemoteWorkspace.Window]::PostClick($Yes,$Dialog.process) }
        else { [LanRemoteWorkspace.Window]::ConfirmOverwrite($Confirm,$Dialog.process) }
        Write-Output 'Confirmed replacement of the existing fixture'
    }
    $null = Wait-Workspace 'accepted file dialog to close' { ![LanRemoteWorkspace.Window]::IsWindowVisible($Dialog.window) } 12
    Write-Output 'File dialog closed'
} catch {
    foreach ($Hwnd in Dialogs) {
        Write-Output "Closing test dialog $Hwnd after selector failure."
        [LanRemoteWorkspace.Window]::Close($Hwnd,[LanRemoteWorkspace.Window]::ProcessId($Hwnd))
    }
    throw
}
