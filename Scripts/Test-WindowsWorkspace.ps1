# Run against extracted release directories. Test-WindowsPackage.ps1 verifies the ZIPs first.
[CmdletBinding(DefaultParameterSetName = 'Run')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Run')][string]$PackageDirectory,
    [Parameter(Mandatory, ParameterSetName = 'Run')][Alias('WorkspaceProbe')][string]$SeedTool,
    [Parameter(ParameterSetName = 'Run')][string]$EvidenceDirectory,
    [Parameter(ParameterSetName = 'Run')][string]$LegacyPackageDirectory,
    [Parameter(ParameterSetName = 'Run')][ValidatePattern('^[a-fA-F0-9]{64}$')][string]$CandidateZipHash,
    [Parameter(ParameterSetName = 'Run')][ValidatePattern('^[a-fA-F0-9]{64}$')][string]$LegacyZipHash,
    [Parameter(Mandatory, ParameterSetName = 'Library')][switch]$LoadOnly
)

# Only child processes receive this environment. DPAPI uses their Windows logon token.
function New-IsolatedStartInfo([string]$Executable, [string]$PrivateRoot, [string]$WorkDirectory, [string]$RuntimeDirectory) {
    $Start = [Diagnostics.ProcessStartInfo]::new()
    $Start.FileName = (Get-Item -LiteralPath $Executable -ErrorAction Stop).FullName
    $Start.WorkingDirectory = $WorkDirectory
    $Start.UseShellExecute = $false
    $Start.CreateNoWindow = $true
    $Child = $Start.EnvironmentVariables
    $Child.Clear()
    foreach ($Key in 'SystemRoot','SystemDrive','WINDIR','ComSpec','OS','PROCESSOR_ARCHITECTURE','NUMBER_OF_PROCESSORS',
                     'ProgramData','ProgramFiles','ProgramFiles(x86)','ProgramW6432','CommonProgramFiles','CommonProgramFiles(x86)') {
        $Value = [Environment]::GetEnvironmentVariable($Key)
        if ($Value) { $Child[$Key] = $Value }
    }
    $Child['PATH'] = "$env:SystemRoot\System32;$env:SystemRoot"
    if ($env:LANREMOTE_STARTUP_TRACE) { $Child['LANREMOTE_STARTUP_TRACE'] = $env:LANREMOTE_STARTUP_TRACE }
    if ($RuntimeDirectory) { $Child['PATH'] = "$RuntimeDirectory;$($Child['PATH'])" }
    $Child['LOCALAPPDATA'] = $PrivateRoot
    $Child['USERPROFILE'] = Join-Path $PrivateRoot 'user'
    $Child['APPDATA'] = Join-Path $PrivateRoot 'roaming'
    $Child['TEMP'] = Join-Path $PrivateRoot 'temp'
    $Child['TMP'] = $Child['TEMP']
    $Child['HOME'] = $Child['USERPROFILE']
    $Child['XDG_CACHE_HOME'] = Join-Path $PrivateRoot 'cache'
    foreach ($Key in 'LOCALAPPDATA','USERPROFILE','APPDATA','TEMP','XDG_CACHE_HOME') {
        $null = [IO.Directory]::CreateDirectory($Child[$Key])
    }
    # The common file dialogs resolve these standard shell folders on first use.
    foreach ($Folder in 'Desktop','Documents','Downloads') {
        $null = [IO.Directory]::CreateDirectory((Join-Path $Child['USERPROFILE'] $Folder))
    }
    $Child['GST_REGISTRY'] = Join-Path $PrivateRoot 'gst-probe-registry.bin'
    $Child['GST_REGISTRY_1_0'] = $Child['GST_REGISTRY']
    $Child['GST_REGISTRY_FORK'] = 'no'
    return $Start
}

function Wait-Workspace([string]$Description, [scriptblock]$Check, [int]$Seconds = 15) {
    $Clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        if ($AppProcess -and $AppProcess.HasExited) {
            throw "Application exited ($($AppProcess.ExitCode)) while waiting for $Description."
        }
        try {
            $Result = & $Check
            if ($Result) { return $Result }
        } catch [System.Windows.Automation.ElementNotAvailableException] {
            # WinUI recreates rows and popup peers when selection or layout changes.
        }
        Start-Sleep -Milliseconds 90
    } while ($Clock.Elapsed.TotalSeconds -lt $Seconds)
    throw "Timed out waiting for $Description."
}

function Initialize-WorkspaceUI {
    Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,System.Drawing
    if ('LanRemoteWorkspace.Window' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;

namespace LanRemoteWorkspace {
    public static class Window {
        [StructLayout(LayoutKind.Sequential)]
        public struct Rect { public int Left, Top, Right, Bottom; }
        [StructLayout(LayoutKind.Sequential)]
        private struct GuiThread {
            public uint Size, Flags;
            public IntPtr Active, Focus, Capture, Menu, MoveSize, Caret;
            public Rect CaretBounds;
        }
        private delegate bool Callback(IntPtr hwnd, IntPtr parameter);
        [DllImport("user32.dll")] private static extern bool EnumWindows(Callback callback, IntPtr parameter);
        [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint process);
        [DllImport("user32.dll")] private static extern bool GetGUIThreadInfo(uint thread, ref GuiThread info);
        [DllImport("user32.dll")] private static extern IntPtr GetWindow(IntPtr hwnd, uint command);
        [DllImport("user32.dll")] private static extern bool EnumChildWindows(IntPtr parent, Callback callback, IntPtr parameter);
        [DllImport("user32.dll")] private static extern IntPtr GetParent(IntPtr hwnd);
        [DllImport("user32.dll")] private static extern int GetDlgCtrlID(IntPtr hwnd);
        [DllImport("user32.dll",CharSet=CharSet.Unicode)] private static extern int GetClassNameW(IntPtr hwnd, System.Text.StringBuilder name, int size);
        [DllImport("user32.dll",CharSet=CharSet.Unicode)] private static extern int GetWindowTextW(IntPtr hwnd, System.Text.StringBuilder text, int size);
        [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
        [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hwnd);
        [DllImport("user32.dll")] public static extern bool IsChild(IntPtr parent, IntPtr child);
        [DllImport("user32.dll")] private static extern bool SetForegroundWindow(IntPtr hwnd);
        [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr hwnd, int id);
        [DllImport("user32.dll",CharSet=CharSet.Unicode)] private static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, string className, string title);
        public static IntPtr VideoSurface(IntPtr session) { return FindWindowExW(session,IntPtr.Zero,"LanRemote.Video",null); }
        [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hwnd);
        [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr hwnd);
        [DllImport("user32.dll")] public static extern bool IsZoomed(IntPtr hwnd);
        [DllImport("user32.dll")] private static extern int GetWindowLongW(IntPtr hwnd, int index);
        public static bool FixedWorkspace(IntPtr hwnd, int pid) {
            if (!Owned(hwnd,pid)) throw new InvalidOperationException("Unexpected window owner.");
            int style = GetWindowLongW(hwnd, -16);
            return (style & 0x00050000) == 0 && (style & 0x00020000) != 0;
        }
        public static int WorkspaceMessage(IntPtr hwnd, int pid, uint message, int parameter, int data) {
            if (!Owned(hwnd,pid)) throw new InvalidOperationException("Unexpected window owner.");
            IntPtr result;
            if (SendMessageTimeoutW(hwnd, message, new IntPtr(parameter), new IntPtr(data), 2, 3000, out result) == IntPtr.Zero)
                throw new Win32Exception(Marshal.GetLastWin32Error());
            return result.ToInt32();
        }
        [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
        [DllImport("user32.dll", SetLastError=true)] public static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
        [DllImport("user32.dll", SetLastError=true)] public static extern bool PrintWindow(IntPtr hwnd, IntPtr dc, uint flags);
        [DllImport("user32.dll", SetLastError=true)] public static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int w, int h, uint flags);
        [DllImport("user32.dll", SetLastError=true)] private static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr wp, IntPtr lp);
        [DllImport("user32.dll", SetLastError=true)] private static extern IntPtr SendMessageTimeoutW(IntPtr hwnd, uint msg, IntPtr wp, IntPtr lp, uint flags, uint timeout, out IntPtr result);
        [DllImport("user32.dll", EntryPoint="SendMessageTimeoutW", CharSet=CharSet.Unicode, SetLastError=true)]
        private static extern IntPtr ReadText(IntPtr window, uint message, IntPtr size, System.Text.StringBuilder buffer, uint flags, uint timeout, out IntPtr result);
        public static string ClassName(IntPtr hwnd) {
            var s=new System.Text.StringBuilder(80); GetClassNameW(hwnd,s,s.Capacity); return s.ToString();
        }
        public static IntPtr Owner(IntPtr hwnd) { return GetWindow(hwnd, 4); }
        public static IntPtr FocusInThread(IntPtr hwnd) {
            uint process;
            uint thread = GetWindowThreadProcessId(hwnd, out process);
            var info = new GuiThread { Size = (uint)Marshal.SizeOf(typeof(GuiThread)) };
            return thread != 0 && GetGUIThreadInfo(thread, ref info) ? info.Focus : IntPtr.Zero;
        }
        public static int ProcessId(IntPtr hwnd) { uint id; GetWindowThreadProcessId(hwnd,out id); return (int)id; }
        public static IntPtr FileNameEdit(IntPtr dialog) {
            IntPtr edit = IntPtr.Zero;
            EnumChildWindows(dialog, delegate(IntPtr child, IntPtr unused) {
                var name = new System.Text.StringBuilder(64);
                GetClassNameW(child,name,name.Capacity);
                if (!String.Equals(name.ToString(),"Edit",StringComparison.OrdinalIgnoreCase) || !IsWindowVisible(child)) return true;
                // The Windows 11 Explorer save dialog hosts its file name under
                // FloatNotifySink/ComboBox/Edit(1001). The address bar and item view are separate.
                var combo = GetParent(child);
                if (GetDlgCtrlID(child)==1001 && ClassName(combo)=="ComboBox" &&
                    ClassName(GetParent(combo))=="FloatNotifySink") { edit=child; return false; }
                for (var parent=child; parent!=dialog && parent!=IntPtr.Zero; parent=GetParent(parent)) {
                    int id=GetDlgCtrlID(parent);
                    if (id==1148 || id==1152) { edit=child; return false; }
                }
                return true;
            },IntPtr.Zero);
            return edit;
        }
        public static void TypeFileName(IntPtr dialog, IntPtr edit, int pid, string path) {
            IntPtr result;
            if (!Owned(dialog,pid) || !Owned(edit,pid) || FileNameEdit(dialog)!=edit) throw new InvalidOperationException("Unexpected file name control.");
            SetForegroundWindow(dialog);
            if (SendMessageTimeoutW(dialog,0x0028,edit,new IntPtr(1),2,2000,out result)==IntPtr.Zero ||
                SendMessageTimeoutW(edit,0x00B1,IntPtr.Zero,new IntPtr(-1),2,2000,out result)==IntPtr.Zero) throw new Win32Exception();
            // WM_SETTEXT can update this edit's paint without updating the Shell's file selection.
            foreach (char ch in path) if (!PostMessageW(edit,0x0102,(IntPtr)(int)ch,new IntPtr(1))) throw new Win32Exception();
        }
        public static string Text(IntPtr hwnd, int pid) {
            if (!Owned(hwnd, pid)) throw new InvalidOperationException("Unexpected window owner.");
            var buffer = new System.Text.StringBuilder(8192);
            IntPtr result;
            if (ReadText(hwnd, 0x000D, (IntPtr)buffer.Capacity, buffer, 2, 2000, out result) == IntPtr.Zero)
                throw new Win32Exception(Marshal.GetLastWin32Error());
            return buffer.ToString();
        }
        public static bool Owned(IntPtr hwnd, int pid) {
            uint owner;
            return hwnd != IntPtr.Zero && GetWindowThreadProcessId(hwnd, out owner) != 0 && owner == pid;
        }
        public static void Activate(IntPtr hwnd, int pid) {
            if (!Owned(hwnd,pid)) throw new InvalidOperationException("Unexpected window owner.");
            SetForegroundWindow(hwnd);
        }
        public static IntPtr[] VisibleWindows(int pid) {
            var found = new List<IntPtr>();
            EnumWindows(delegate(IntPtr hwnd, IntPtr arg) {
                if (Owned(hwnd, pid) && IsWindowVisible(hwnd)) found.Add(hwnd);
                return true;
            }, IntPtr.Zero);
            return found.ToArray();
        }
        public static IntPtr[] DialogWindows(int pid) {
            var found = new List<IntPtr>();
            EnumWindows(delegate(IntPtr hwnd, IntPtr arg) {
                if (!IsWindowVisible(hwnd)) return true;
                var current = hwnd;
                for (int depth=0; current!=IntPtr.Zero && depth<10; ++depth) {
                    if (Owned(current,pid)) { found.Add(hwnd); break; }
                    current = GetWindow(current,4);
                }
                return true;
            }, IntPtr.Zero);
            return found.ToArray();
        }
        public static void Close(IntPtr hwnd, int pid) {
            if (!Owned(hwnd, pid) || !PostMessageW(hwnd, 0x0010, IntPtr.Zero, IntPtr.Zero))
                throw new InvalidOperationException("Could not close the owned window.");
        }
        public static void ExitWorkspace(IntPtr hwnd, int pid) {
            Close(hwnd, pid);
            // Older builds exit on WM_CLOSE. Tray-enabled builds handle their Exit menu command.
            if (Owned(hwnd, pid)) PostMessageW(hwnd, 0x0111, new IntPtr(0x4e81), IntPtr.Zero);
        }
        public static void PostClick(IntPtr hwnd, int pid) {
            if (!Owned(hwnd,pid) || !IsWindowVisible(hwnd) || !IsWindowEnabled(hwnd) ||
                !PostMessageW(hwnd,0x00F5,IntPtr.Zero,IntPtr.Zero)) throw new InvalidOperationException("Native dialog button unavailable.");
        }
        public static void ConfirmOverwrite(IntPtr dialog, int pid) {
            if (!Owned(dialog,pid) || !IsWindowVisible(dialog) || ClassName(dialog)!="#32770" ||
                !PostMessageW(dialog,0x0466,new IntPtr(6),IntPtr.Zero)) throw new InvalidOperationException("Overwrite dialog unavailable.");
        }
        public static bool IsSaveConfirmation(IntPtr candidate, IntPtr picker, int pid) {
            if (candidate==picker || !Owned(candidate,pid) || !Owned(picker,pid) || IsWindowEnabled(picker) ||
                ClassName(candidate)!="#32770") return false;
            var caption=new System.Text.StringBuilder(128);
            GetWindowTextW(candidate,caption,caption.Capacity);
            if (caption.ToString()!="确认另存为" && !String.Equals(caption.ToString(),"Confirm Save As",StringComparison.OrdinalIgnoreCase)) return false;
            for (var owner=GetWindow(candidate,4); owner!=IntPtr.Zero; owner=GetWindow(owner,4)) if (owner==picker) return true;
            uint a,b;
            return GetWindowThreadProcessId(candidate,out a)==GetWindowThreadProcessId(picker,out b);
        }
        public static void ClickButton(IntPtr hwnd, int pid) {
            IntPtr result;
            if (!Owned(hwnd, pid) || !IsWindowVisible(hwnd) || !IsWindowEnabled(hwnd))
                throw new InvalidOperationException("The owned retry button is unavailable.");
            if (SendMessageTimeoutW(hwnd, 0x00F5, IntPtr.Zero, IntPtr.Zero, 2, 2000, out result) == IntPtr.Zero)
                throw new Win32Exception(Marshal.GetLastWin32Error());
        }
    }
}
'@
}

function Find-WorkspaceControl($Root, [string]$Id) {
    $Condition = [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::AutomationIdProperty, $Id)
    $Root.FindFirst([Windows.Automation.TreeScope]::Descendants, $Condition)
}

function Get-WorkspaceControl([string]$Id) {
    Wait-Workspace "control $Id" { Find-WorkspaceControl $AppRoot $Id }
}

function Invoke-WorkspaceControl($Control) {
    if (!$Control.Current.IsEnabled) { throw "Disabled control $($Control.Current.AutomationId)." }
    $Control.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
}

function Show-WorkspacePage([string]$Tab) {
    $Item = Find-WorkspaceControl $AppRoot $Tab
    if (!$Item) { return }
    $Item.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    $ContentId = if ($Tab -eq 'ReceivingTab') { 'ReceiveSwitch' } else { 'DeviceSearch' }
    $null = Wait-Workspace "visible $ContentId on $Tab" {
        $Content = Find-WorkspaceControl $AppRoot $ContentId
        $Content -and !$Content.Current.IsOffscreen
    }
}

function Set-WorkspaceText([string]$Id, [string]$Value) {
    $Field = (Get-WorkspaceControl $Id).GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern)
    $Field.SetValue($Value)
    if ($Field.Current.Value -cne $Value) { throw "The $Id field rejected its value." }
}

function Find-WorkspacePopup($Condition,[switch]$IncludeOffscreen) {
    $Item = $AppRoot.FindFirst([Windows.Automation.TreeScope]::Descendants, $Condition)
    if ($Item -and ($IncludeOffscreen -or !$Item.Current.IsOffscreen)) { return $Item }
    foreach ($Hwnd in [LanRemoteWorkspace.Window]::VisibleWindows($AppProcess.Id)) {
        if ($Hwnd -eq $MainWindow) { continue }
        $Popup = [Windows.Automation.AutomationElement]::FromHandle($Hwnd)
        $Item = $Popup.FindFirst([Windows.Automation.TreeScope]::Descendants, $Condition)
        if ($Item -and ($IncludeOffscreen -or !$Item.Current.IsOffscreen)) { return $Item }
    }
}

function Select-WorkspaceChoice([string]$Id, [string]$Name, [switch]$Contains) {
    $Combo = Get-WorkspaceControl $Id
    [LanRemoteWorkspace.Window]::Activate($MainWindow,$AppProcess.Id)
    $Combo.SetFocus()
    $Expand = $Combo.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
    $Type = [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty, [Windows.Automation.ControlType]::ListItem)
    $Label = [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty, $Name)
    $Condition = [Windows.Automation.AndCondition]::new($Type,$Label)
    $Item = Wait-Workspace "choice '$Name'" {
        if ($Expand.Current.ExpandCollapseState -eq [Windows.Automation.ExpandCollapseState]::Collapsed) { $Expand.Expand() }
        $Match = $Combo.FindAll([Windows.Automation.TreeScope]::Descendants,$Type) |
            Where-Object { $_.Current.Name -ceq $Name -or ($Contains -and $_.Current.Name.Contains($Name)) } | Select-Object -First 1
        if ($Match) { return $Match }
        if (!$Contains) { Find-WorkspacePopup $Condition -IncludeOffscreen }
    }
    $Scroll = $null
    if ($Item.Current.IsOffscreen -and $Item.TryGetCurrentPattern([Windows.Automation.ScrollItemPattern]::Pattern,[ref]$Scroll)) { $Scroll.ScrollIntoView() }
    $SelectedName = $Item.Current.Name
    $Item.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    if ($Expand.Current.ExpandCollapseState -ne [Windows.Automation.ExpandCollapseState]::Collapsed) { $Expand.Collapse() }
    $null = Wait-Workspace "selected '$SelectedName' in $Id" {
        $Selection = $Combo.GetCurrentPattern([Windows.Automation.SelectionPattern]::Pattern).Current.GetSelection()
        $Selection.Count -eq 1 -and $Selection[0].Current.Name -ceq $SelectedName
    }
}

function Get-WorkspaceRows {
    $List = Get-WorkspaceControl 'Devices'
    $Buttons = [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty, [Windows.Automation.ControlType]::Button)
    foreach ($Button in $List.FindAll([Windows.Automation.TreeScope]::Descendants, $Buttons)) {
        if ($Button.Current.AutomationId -cmatch '^Connect-([0-9a-f]{64})$') {
            [pscustomobject]@{ Fingerprint = $Matches[1]; Name = $Button.Current.Name; Bounds = $Button.Current.BoundingRectangle; Top = $Button.Current.BoundingRectangle.Top }
        }
    }
}

function Assert-WorkspaceRows([int[]]$Expected, [string]$Description) {
    $Wanted = @($Expected | Where-Object { $_ } | ForEach-Object { $Fingerprints[$_ - 1] } | Sort-Object) -join ','
    $null = Wait-Workspace $Description {
        $Actual = @((Get-WorkspaceRows) | ForEach-Object Fingerprint | Sort-Object) -join ','
        $Actual -ceq $Wanted
    }
    Add-WorkspaceEvidence $Description @{ matchingFingerprints = $Wanted }
}

function Invoke-DeviceMenu([int]$Peer, [string]$Action, [string]$ExpectedName) {
    Invoke-WorkspaceControl (Get-WorkspaceControl ("Manage-" + $Fingerprints[$Peer - 1]))
    $Id = [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::AutomationIdProperty, $Action)
    $Item = Wait-Workspace "open menu item $Action" { Find-WorkspacePopup $Id }
    if ($ExpectedName -and $Item.Current.Name -cne $ExpectedName) { throw "Unexpected $Action label '$($Item.Current.Name)'." }
    Invoke-WorkspaceControl $Item
}

function Get-WorkspaceBounds([string]$Id) {
    $Control = Find-WorkspaceControl $AppRoot $Id
    if (!$Control) { return }
    $R = $Control.Current.BoundingRectangle
    if (!$R.IsEmpty -and $R.Width -gt 0 -and $R.Height -gt 0) {
        return [ordered]@{ left = $R.Left; top = $R.Top; right = $R.Right; bottom = $R.Bottom }
    }
}

function Get-WorkspaceLayout([string]$Size) {
    $Devices = Get-WorkspaceBounds 'Devices'
    $Search = Get-WorkspaceBounds 'DeviceSearch'
    $Filter = Get-WorkspaceBounds 'DeviceFilter'
    $HostSwitch = Get-WorkspaceBounds 'ReceiveSwitch'
    if (!$Devices -or !$Search -or !$Filter) { return }
    if ($Search.right -gt $Filter.left + 1 -or $Search.bottom -le $Filter.top -or $Filter.bottom -le $Search.top) { return }
    $Tab = Get-WorkspaceBounds 'ReceivingTab'
    if ($Tab) {
        $Status = Get-WorkspaceBounds 'ReceiveStatusButton'
        if ($HostSwitch -or !$Status -or $Status.bottom -gt $Search.top -or $Tab.bottom -gt $Search.top) { return }
        $Rect = New-Object LanRemoteWorkspace.Window+Rect
        if (![LanRemoteWorkspace.Window]::GetWindowRect($MainWindow,[ref]$Rect)) { return }
        foreach ($Bounds in @($Devices, $Search, $Filter, $Tab, $Status)) {
            if ($Bounds.left -lt $Rect.Left -or $Bounds.right -gt $Rect.Right) { return }
        }
        $Rows = @(Get-WorkspaceRows)
        foreach ($Row in $Rows) {
            if ($Row.Bounds.IsEmpty -or $Row.Bounds.Width -le 0 -or $Row.Bounds.Left -lt $Rect.Left -or
                $Row.Bounds.Right -gt $Rect.Right) { return }
        }
        return [ordered]@{ devices = $Devices; search = $Search; filter = $Filter; receivingTab = $Tab; status = $Status; visibleConnectButtons = $Rows.Count }
    }
    if (!$HostSwitch) { return }
    # Borders need not have automation peers. Their interactive contents give a repeatable footprint.
    $Device = Get-WorkspaceBounds 'DeviceCard'
    if (!$Device) {
        $Device = @{ left = [math]::Min($Search.left,$Devices.left); right = [math]::Max($Filter.right,$Devices.right)
                     top = $Search.top; bottom = $Devices.bottom }
    }
    $HostCard = Get-WorkspaceBounds 'HostCard'
    if (!$HostCard) {
        $Pair = Get-WorkspaceBounds 'PairButton'
        $HostCard = @{ left = $HostSwitch.left; right = $HostSwitch.right; top = $HostSwitch.top; bottom = $HostSwitch.bottom }
        if ($Pair) { $HostCard.bottom = [math]::Max($Pair.bottom, $HostSwitch.bottom) }
    }
    $OverlapX = [math]::Min($Device.right,$HostCard.right) - [math]::Max($Device.left,$HostCard.left)
    $OverlapY = [math]::Min($Device.bottom,$HostCard.bottom) - [math]::Max($Device.top,$HostCard.top)
    $Horizontal = $OverlapX -le 1 -and $OverlapY -gt 1
    $Vertical = $OverlapY -le 1 -and $OverlapX -gt 1
    if (($Size -eq 'wide' -and $Horizontal) -or ($Size -eq 'narrow' -and $Vertical)) {
        return [ordered]@{ device = $Device; host = $HostCard; search = $Search; filter = $Filter; overlapX = $OverlapX; overlapY = $OverlapY }
    }
}

function Measure-WorkspaceImage([Drawing.Bitmap]$Bitmap) {
    # Exclude the frame/title bar. Reject flat captures even when PrintWindow reports success.
    $Luma = [int[]]::new(256)
    $Colors = [Collections.Generic.HashSet[int]]::new()
    $Count = 0
    for ($Y = [int]($Bitmap.Height * 0.10); $Y -lt $Bitmap.Height * 0.94; $Y += 7) {
        for ($X = [int]($Bitmap.Width * 0.035); $X -lt $Bitmap.Width * 0.965; $X += 7) {
            $C = $Bitmap.GetPixel($X,$Y)
            $Bin = [int](0.2126*$C.R + 0.7152*$C.G + 0.0722*$C.B)
            $Luma[$Bin]++
            $null = $Colors.Add($C.ToArgb())
            $Count++
        }
    }
    $Sum = 0
    $Low = $Median = $High = -1
    for ($I = 0; $I -lt 256; $I++) {
        $Sum += $Luma[$I]
        if ($Low -lt 0 -and $Sum -ge $Count * 0.002) { $Low = $I }
        if ($Median -lt 0 -and $Sum -ge $Count * 0.5) { $Median = $I }
        if ($Sum -ge $Count * 0.998) { $High = $I; break }
    }
    return [ordered]@{ medianLuma = $Median; lumaSpan = $High - $Low; sampledColors = $Colors.Count; samples = $Count }
}

function Save-WorkspaceImage([IntPtr]$Window, [string]$Name, [string]$Theme, [int]$TopPixels = 0) {
    $Path = Join-Path $Evidence "$Name.png"
    $Stats = Wait-Workspace "$Name window rendering" {
        if (![LanRemoteWorkspace.Window]::Owned($Window, $AppProcess.Id)) { throw 'Capture window ownership changed.' }
        $Rect = New-Object LanRemoteWorkspace.Window+Rect
        if (![LanRemoteWorkspace.Window]::GetWindowRect($Window,[ref]$Rect)) { throw 'Could not measure the owned window.' }
        $Bitmap = [Drawing.Bitmap]::new($Rect.Right - $Rect.Left,$Rect.Bottom - $Rect.Top)
        try {
            $G = [Drawing.Graphics]::FromImage($Bitmap)
            try {
                $Dc = $G.GetHdc()
                try {
                    if (![LanRemoteWorkspace.Window]::PrintWindow($Window,$Dc,2)) { throw 'PrintWindow failed.' }
                } finally { $G.ReleaseHdc($Dc) }
            } finally { $G.Dispose() }
            $Image = if ($TopPixels -gt 0 -and $TopPixels -lt $Bitmap.Height) {
                $Bitmap.Clone([Drawing.Rectangle]::new(0, 0, $Bitmap.Width, $TopPixels), $Bitmap.PixelFormat)
            } else { $Bitmap }
            try {
                $Pixels = Measure-WorkspaceImage $Image
                if ($Pixels.sampledColors -lt 8 -or $Pixels.lumaSpan -lt 30) { return }
                if (($Theme -eq 'light' -and $Pixels.medianLuma -lt 155) -or ($Theme -eq 'dark' -and $Pixels.medianLuma -gt 105)) { return }
                $Image.Save($Path,[Drawing.Imaging.ImageFormat]::Png)
                $Pixels['widthPx'] = $Image.Width
                $Pixels['heightPx'] = $Image.Height
                return $Pixels
            } finally { if ($Image -ne $Bitmap) { $Image.Dispose() } }
        } finally { $Bitmap.Dispose() }
    }
    $Stats['file'] = "$Name.png"
    $Stats['sha256'] = (Get-FileHash -LiteralPath $Path).Hash
    return $Stats
}

function Save-WorkspaceLayout([string]$ProfileName, [string]$Size, [string]$Theme) {
    [LanRemoteWorkspace.Window]::Activate($MainWindow,$AppProcess.Id)
    $Dpi = [LanRemoteWorkspace.Window]::GetDpiForWindow($MainWindow)
    if (!$Dpi) { throw 'Could not read the application DPI.' }
    $PageLayout = $null -ne (Find-WorkspaceControl $AppRoot 'ReceivingTab')
    $WidthDip = if ($Size -eq 'wide') { 1120 } elseif ($PageLayout) { 500 } else { 660 }
    $HeightDip = if ($Size -eq 'wide') { 780 } elseif ($PageLayout) { 640 } else { 980 }
    $Width = [int]($WidthDip * $Dpi / 96)
    $Height = [int]($HeightDip * $Dpi / 96)
    if (![LanRemoteWorkspace.Window]::SetWindowPos($MainWindow,[IntPtr]::Zero,0,0,$Width,$Height,0x16)) { throw "Could not resize $Size." }
    $Layout = Wait-Workspace "$ProfileName $Size card geometry" { Get-WorkspaceLayout $Size }
    $Name = "$ProfileName-$Size-$Theme"
    $Png = Save-WorkspaceImage $MainWindow $Name $Theme
    if ([math]::Abs($Png.widthPx - $Width) -gt 2 -or [math]::Abs($Png.heightPx - $Height) -gt 2) {
        throw "$Name requested $Width x $Height pixels but captured $($Png.widthPx) x $($Png.heightPx)."
    }
    Add-WorkspaceEvidence $Name @{ dpi = $Dpi; widthDip = $WidthDip; heightDip = $HeightDip; geometry = $Layout; image = $Png }
}

function Test-WorkspaceLayouts([string]$ProfileName) {
    Save-WorkspaceLayout $ProfileName wide light
    Save-WorkspaceLayout $ProfileName narrow light
    if ($ProfileName -eq 'fresh' -and (Find-WorkspaceControl $AppRoot 'ReceivingTab')) {
        Invoke-WorkspaceControl (Get-WorkspaceControl 'ReceiveStatusButton')
        $Geometry = Wait-Workspace 'receiving controls on the first screen in a narrow window' {
            $Toggle = Get-WorkspaceBounds 'ReceiveSwitch'
            $Pair = Get-WorkspaceBounds 'PairButton'
            $Rect = New-Object LanRemoteWorkspace.Window+Rect
            if ($Toggle -and $Pair -and [LanRemoteWorkspace.Window]::GetWindowRect($MainWindow,[ref]$Rect) -and
                $Pair.top -ge $Toggle.bottom - 1 -and $Pair.bottom -le $Rect.Bottom -and !(Get-WorkspaceBounds 'DeviceSearch')) {
                return @{ receiving = $Toggle; pair = $Pair; windowBottom = $Rect.Bottom }
            }
        }
        $Image = Save-WorkspaceImage $MainWindow 'receiving-narrow-light' 'light'
        Add-WorkspaceEvidence 'narrow receiving page' @{ geometry = $Geometry; image = $Image }
        Show-WorkspacePage 'DevicesTab'
    }
    Invoke-WorkspaceControl (Get-WorkspaceControl 'ThemeButton')
    Save-WorkspaceLayout $ProfileName narrow dark
    Save-WorkspaceLayout $ProfileName wide dark
}

function Write-WorkspaceReport {
    $Report | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $Evidence 'workspace.json') -Encoding UTF8
}

function Add-WorkspaceEvidence([string]$Name, $Details) {
    $Report.steps.Add([ordered]@{ name = $Name; utc = [DateTime]::UtcNow.ToString('o'); observed = $Details })
    Write-WorkspaceReport
    Write-Host "Verified $Name"
}

function New-WorkspaceSeed([string]$ProbePath, [string]$PackageRoot, [string]$PrivateRoot, [string]$WorkDirectory) {
    $Target = Join-Path $PrivateRoot 'LanRemote'
    if (Test-Path -LiteralPath $Target) { throw 'The seed target must be a new application profile.' }
    # Older integration EXEs interpret unknown arguments as a media run.
    if (![Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($ProbePath)).Contains('--seed-workspace')) {
        throw 'This integration EXE does not contain --seed-workspace. Rebuild lr_remote_tests.'
    }
    $Start = New-IsolatedStartInfo $ProbePath $PrivateRoot $WorkDirectory $PackageRoot
    $Start.Arguments = '--seed-workspace "' + $Target + '"'
    $Start.RedirectStandardError = $true
    $Start.RedirectStandardOutput = $true
    $SeedProcess = [Diagnostics.Process]::Start($Start)
    try {
        $Stderr = $SeedProcess.StandardError.ReadToEndAsync()
        $Stdout = $SeedProcess.StandardOutput.ReadToEndAsync()
        if (!$SeedProcess.WaitForExit(15000)) { throw 'Workspace seed timed out.' }
        if ($SeedProcess.ExitCode) { throw "Workspace seed exited $($SeedProcess.ExitCode). $($Stderr.GetAwaiter().GetResult())" }
        $null = $Stdout.GetAwaiter().GetResult()
    } finally {
        if (!$SeedProcess.HasExited) { $SeedProcess.Kill(); $SeedProcess.WaitForExit() }
        $SeedProcess.Dispose()
    }
    foreach ($File in 'trust.bin','device-preferences.bin') {
        if (!(Get-Item -LiteralPath (Join-Path $Target $File) -ErrorAction Stop).Length) { throw "Empty seed file $File." }
    }
    return $Target
}

function Invoke-WorkspaceApp([string]$Label, [string]$PackageRoot, [string]$PrivateRoot, [scriptblock]$Scenario) {
    $Executable = Join-Path $PackageRoot 'LanRemote.exe'
    $Start = New-IsolatedStartInfo $Executable $PrivateRoot $RunArea
    $ProfileDirectory = Join-Path $PrivateRoot 'LanRemote'
    $AppProcess = [Diagnostics.Process]::Start($Start)
    $MainWindow = [IntPtr]::Zero
    try {
        $MainWindow = Wait-Workspace "$Label main window" {
            $AppProcess.Refresh()
            $Hwnd = $AppProcess.MainWindowHandle
            if ($AppProcess.MainWindowTitle -ceq 'LanRemote' -and [LanRemoteWorkspace.Window]::Owned($Hwnd, $AppProcess.Id)) { $Hwnd }
        } 30
        $AppRoot = [Windows.Automation.AutomationElement]::FromHandle($MainWindow)
        $null = Get-WorkspaceControl 'Devices'
        $AppProcess.Refresh()
        if ($AppProcess.MainModule.FileName -ine $Executable) { throw 'Unexpected application executable.' }
        $Modules = @{}
        foreach ($Module in $AppProcess.Modules) { $Modules[$Module.ModuleName] = $Module.FileName }
        $Required = @('Microsoft.UI.Xaml.dll','Microsoft.WindowsAppRuntime.dll','msvcp140.dll','libcrypto-3-x64.dll','gstreamer-1.0-0.dll')
        foreach ($Name in $Required) {
            if (!$Modules[$Name] -or !$Modules[$Name].StartsWith($PackageRoot + '\',[StringComparison]::OrdinalIgnoreCase)) {
                throw "$Label did not load $Name from the extracted release."
            }
        }
        Add-WorkspaceEvidence "$Label launched" @{ pid = $AppProcess.Id; exe = $Executable; bundledModules = $Required }
        & $Scenario
        [LanRemoteWorkspace.Window]::Close($MainWindow,$AppProcess.Id)
        if (!$AppProcess.WaitForExit(15000)) { throw "$Label did not exit after WM_CLOSE." }
        if ($AppProcess.ExitCode -ne 0) { throw "$Label exited with code $($AppProcess.ExitCode)." }
        $Lock = [IO.File]::Open((Join-Path $ProfileDirectory 'running.lock'),[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
        $Lock.Dispose()
        Add-WorkspaceEvidence "$Label closed" @{ exitCode = $AppProcess.ExitCode; profileLockReleased = $true }
    } finally {
        if (!$AppProcess.HasExited) {
            if ([LanRemoteWorkspace.Window]::Owned($MainWindow,$AppProcess.Id)) {
                try { [LanRemoteWorkspace.Window]::Close($MainWindow,$AppProcess.Id) } catch { Write-Verbose $_ }
            }
            if (!$AppProcess.WaitForExit(3000)) { $AppProcess.Kill(); $AppProcess.WaitForExit() }
        }
        $AppProcess.Dispose()
    }
}

function Assert-WorkspaceReceivingOff {
    Show-WorkspacePage 'ReceivingTab'
    $Toggle = (Get-WorkspaceControl 'ReceiveSwitch').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
    if ($Toggle.Current.ToggleState -ne [Windows.Automation.ToggleState]::Off -or (Get-WorkspaceControl 'PairButton').Current.IsEnabled) {
        throw 'Receiving or pairing was unexpectedly enabled.'
    }
    Show-WorkspacePage 'DevicesTab'
}

function Test-WorkspaceSearch {
    Select-WorkspaceChoice 'DeviceFilter' '已配对'
    Assert-WorkspaceRows @(1,2,3) 'paired filter shows three fixture certificates'
    Set-WorkspaceText 'DeviceSearch' '书房'
    Assert-WorkspaceRows @(1) 'partial device name search'
    Set-WorkspaceText 'DeviceSearch' '192.0.2.12'
    Assert-WorkspaceRows @(2) 'device address search'
    Set-WorkspaceText 'DeviceSearch' 'workspace-absent-994'
    Assert-WorkspaceRows @() 'unmatched search has no paired rows'
    $null = Wait-Workspace 'visible no-match message' {
        $Title = Find-WorkspaceControl $AppRoot 'EmptyTitle'
        $Title -and !$Title.Current.IsOffscreen -and $Title.Current.Name -ceq '没有匹配的设备'
    }
    Set-WorkspaceText 'DeviceSearch' ''
    Select-WorkspaceChoice 'DeviceFilter' '最近连接'
    Assert-WorkspaceRows @(1) 'recent filter shows only the previously connected device'
    Select-WorkspaceChoice 'DeviceFilter' '附近'
    Assert-WorkspaceRows @() 'nearby filter excludes the three offline fixtures'
    Select-WorkspaceChoice 'DeviceFilter' '全部'
    Assert-WorkspaceRows @(1,2,3) 'all filter restores three fixture certificates'
}

function Assert-WorkspacePinned {
    $null = Wait-Workspace 'renamed device at top of paired results' {
        $Rows = @(Get-WorkspaceRows | Sort-Object Top)
        $Rows.Count -eq 3 -and $Rows[0].Fingerprint -ceq $Fingerprints[1] -and
            $Rows[0].Name.Contains($AliasName) -and $Rows[0].Top -lt $Rows[1].Top
    }
    Set-WorkspaceText 'DeviceSearch' $AliasName
    Assert-WorkspaceRows @(2) 'alias search returns the renamed certificate'
    Set-WorkspaceText 'DeviceSearch' ''
    Assert-WorkspaceRows @(1,2,3) 'clearing the alias search restores paired rows'
}

function Test-WorkspaceRetry {
    Invoke-WorkspaceControl (Get-WorkspaceControl ("Connect-" + $Fingerprints[1]))
    $Session = Wait-Workspace 'owned Win32 session for the renamed device' {
        foreach ($Hwnd in [LanRemoteWorkspace.Window]::VisibleWindows($AppProcess.Id)) {
            if ($Hwnd -eq $MainWindow) { continue }
            $Window = [Windows.Automation.AutomationElement]::FromHandle($Hwnd)
            if ($Window.Current.ClassName -ceq 'LanRemote.Session' -and $Window.Current.Name.Contains($AliasName)) { return $Hwnd }
        }
    }
    # Native controls of LanRemote.Session (desktop.cpp). A visible -> hidden -> visible
    # transition on the same HWND distinguishes a new attempt from a stale error screen.
    $Retry = [LanRemoteWorkspace.Window]::GetDlgItem($Session,110)
    $Notice = [LanRemoteWorkspace.Window]::GetDlgItem($Session,111)
    $Failure = {
        if ([LanRemoteWorkspace.Window]::IsWindowVisible($Retry) -and [LanRemoteWorkspace.Window]::IsWindowVisible($Notice)) {
            $Reason = [Windows.Automation.AutomationElement]::FromHandle($Notice).Current.Name
            if ($Reason -and $Reason -notmatch '正在验证|正在远控|已结束$') { return $Reason }
        }
    }
    $First = Wait-Workspace 'connection failure with a reason and a retry button' $Failure 35
    $Png = Save-WorkspaceImage $Session 'paired-failed-connection' ''
    [LanRemoteWorkspace.Window]::ClickButton($Retry, $AppProcess.Id)
    $null = Wait-Workspace 'retry button to hide during the second attempt' { ![LanRemoteWorkspace.Window]::IsWindowVisible($Retry) } 3
    $Second = Wait-Workspace 'second failure on the same session window' $Failure 35
    [LanRemoteWorkspace.Window]::Close($Session,$AppProcess.Id)
    $null = Wait-Workspace 'session window to close' { ![LanRemoteWorkspace.Window]::Owned($Session,$AppProcess.Id) }
    $null = Wait-Workspace 'device to become connectable again' { (Get-WorkspaceControl ("Connect-" + $Fingerprints[1])).Current.IsEnabled }
    Assert-WorkspaceReceivingOff
    Add-WorkspaceEvidence 'failed connection, retry, repeated failure and session close' @{
        address = '192.0.2.12'; firstReason = $First; secondReason = $Second; sameWindow = $true; image = $Png
    }
}

function Select-FixtureRow([string]$FixtureName) {
    $List = Get-WorkspaceControl 'Devices'
    $Items = [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty, [Windows.Automation.ControlType]::ListItem)
    $Row = Wait-Workspace "list item for $FixtureName" {
        foreach ($Item in $List.FindAll([Windows.Automation.TreeScope]::Descendants,$Items)) {
            if ($Item.Current.Name.Contains($FixtureName)) { return $Item }
            foreach ($Label in $Item.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)) {
                if ($Label.Current.Name.Contains($FixtureName)) { return $Item }
            }
        }
    }
    $Row.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
}

function Test-LegacyWorkspace([string]$LegacyRoot, [string]$CandidateRoot, [string]$FixtureTrust) {
    $OldExe = Join-Path $LegacyRoot 'LanRemote.exe'
    $OldHash = (Get-FileHash -LiteralPath $OldExe).Hash
    $Version = (Get-Content -LiteralPath (Join-Path $LegacyRoot 'runtime-manifest.json') -Raw -Encoding UTF8 | ConvertFrom-Json).version
    if ($Version -ne '0.3.0' -or $OldHash -ne '5b15b04902ebe36bd9364731a5cace6cb9b2cda76fb197e13cfa7652b9f17cb2' -or $OldHash -eq $Report.candidateExeSha256) {
        throw 'Expected the archived 0.3.0 executable and a different candidate executable.'
    }
    $OldProfile = Join-Path $RunArea 'upgrade-profile'
    $OldData = [IO.Directory]::CreateDirectory((Join-Path $OldProfile 'LanRemote')).FullName
    $Trust = Join-Path $OldData 'trust.bin'
    Copy-Item -LiteralPath $FixtureTrust -Destination $Trust
    $SeedHash = (Get-FileHash -LiteralPath $Trust).Hash
    $Video = Join-Path $OldData 'video-settings.txt'
    $ExpectedVideo = 'LR3 1920 1080 60 12000 35 0 0 1000000 0 0'
    Invoke-WorkspaceApp '0.3.0 writer' $LegacyRoot $OldProfile {
        Assert-WorkspaceReceivingOff
        Select-FixtureRow '书房工作站'
        $Direct = (Get-WorkspaceControl 'DirectSwitch').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
        if ($Direct.Current.ToggleState -ne [Windows.Automation.ToggleState]::Off) { throw 'Unexpected initial fixture permission.' }
        $Direct.Toggle()
        $null = Wait-Workspace '0.3.0 rewrite of the selected fixture trust' {
            $Direct.Current.ToggleState -eq [Windows.Automation.ToggleState]::On -and (Get-FileHash -LiteralPath $Trust).Hash -ne $SeedHash
        }
        Invoke-WorkspaceControl (Get-WorkspaceControl 'SettingsButton')
        Select-WorkspaceChoice 'QualityPreset' '自动码率 · 上限 1000 Mbps'
        Invoke-WorkspaceControl (Get-WorkspaceControl 'PrimaryButton')
        $null = Wait-Workspace '0.3.0 non-default saved video settings' {
            (Test-Path -LiteralPath $Video) -and (Get-Content -LiteralPath $Video -Raw).Trim() -ceq $ExpectedVideo
        }
    }
    $Identity = Join-Path $OldData 'identity.bin'
    $OldIdentity = (Get-FileHash -LiteralPath $Identity).Hash
    $OldTrust = (Get-FileHash -LiteralPath $Trust).Hash
    $OldWrite = [IO.File]::GetLastWriteTimeUtc($Video)
    Invoke-WorkspaceApp 'candidate upgrade reader' $CandidateRoot $OldProfile {
        Assert-WorkspaceReceivingOff
        Select-WorkspaceChoice 'DeviceFilter' '已配对'
        Assert-WorkspaceRows @(1,2,3) 'candidate reads 0.3.0-written fixture trust'
        Select-FixtureRow '书房工作站'
        $Direct = (Get-WorkspaceControl 'DirectSwitch').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
        if ($Direct.Current.ToggleState -ne [Windows.Automation.ToggleState]::On) { throw 'The permission written by 0.3.0 was lost.' }
        Invoke-WorkspaceControl (Get-WorkspaceControl 'SettingsButton')
        $null = Get-WorkspaceControl 'QualityPreset'
        Invoke-WorkspaceControl (Get-WorkspaceControl 'PrimaryButton')
        $null = Wait-Workspace 'candidate re-save of 0.3.0 settings without choosing a preset' {
            [IO.File]::GetLastWriteTimeUtc($Video) -gt $OldWrite -and (Get-Content -LiteralPath $Video -Raw).Trim() -ceq $ExpectedVideo
        }
    }
    if ((Get-FileHash -LiteralPath $Identity).Hash -ne $OldIdentity -or (Get-FileHash -LiteralPath $Trust).Hash -ne $OldTrust) {
        throw 'The candidate replaced the identity or modified the 0.3.0-written trust.'
    }
    Add-WorkspaceEvidence '0.3.0 persisted profile upgrade' @{
        oldExeSha256 = $OldHash; identitySha256 = $OldIdentity; seedTrustSha256 = $SeedHash; oldWrittenTrustSha256 = $OldTrust
        legacyVideo = $ExpectedVideo; oldGrantedDirectPermission = $true; source = 'New synthetic peers; actual 0.3.0 GUI wrote trust, identity and video settings'
    }
}

function Invoke-WindowsWorkspaceAcceptance([string]$Directory, [string]$Probe, [string]$EvidenceRoot, [string]$LegacyDirectory, [string]$ZipHash, [string]$LegacyZipHash) {
    $ErrorActionPreference = 'Stop'
    $Candidate = (Get-Item -LiteralPath $Directory).FullName.TrimEnd('\')
    $ProbeSource = (Get-Item -LiteralPath $Probe).FullName
    if (!$EvidenceRoot) { $EvidenceRoot = Join-Path (Split-Path -Parent $PSScriptRoot) 'out/workspace-acceptance' }
    $Base = [IO.Directory]::CreateDirectory($EvidenceRoot).FullName
    $Evidence = (New-Item -ItemType Directory -Path (Join-Path $Base ('workspace-' + [guid]::NewGuid().ToString('N')))).FullName
    $RunArea = Join-Path $Evidence 'private'
    $ToolsDir = [IO.Directory]::CreateDirectory((Join-Path $RunArea 'tools')).FullName
    $Tool = Join-Path $ToolsDir 'lr_remote_tests.exe'
    Copy-Item -LiteralPath $ProbeSource -Destination $Tool
    $Fingerprints = @(1..3 | ForEach-Object { ('0' * 63) + $_ })
    $AliasName = 'Workspace QA 影音'
    $Report = [ordered]@{
        result = 'RUNNING'; candidateVersion = (Get-Content -LiteralPath (Join-Path $Candidate 'runtime-manifest.json') -Raw -Encoding UTF8 | ConvertFrom-Json).version
        candidateExeSha256 = (Get-FileHash -LiteralPath (Join-Path $Candidate 'LanRemote.exe')).Hash
        candidateZipSha256 = $ZipHash; legacyZipSha256 = $LegacyZipHash; seedToolSha256 = (Get-FileHash -LiteralPath $Tool).Hash
        legacyProfile = 'NOT_RUN'; crossVersionMedia = 'NOT_RUN'; steps = [Collections.Generic.List[object]]::new()
    }
    Write-Host "Workspace evidence: $Evidence"
    Write-WorkspaceReport
    $PreviousDpi = [IntPtr]::Zero
    try {
        $PairedProfile = Join-Path $RunArea 'paired'
        $PairedData = New-WorkspaceSeed $Tool $Candidate $PairedProfile $RunArea
        Add-WorkspaceEvidence 'external seed created a new DPAPI fixture' @{ peerCountExpected = 3; trustSha256 = (Get-FileHash -LiteralPath (Join-Path $PairedData 'trust.bin')).Hash }
        Initialize-WorkspaceUI
        $PreviousDpi = [LanRemoteWorkspace.Window]::SetThreadDpiAwarenessContext([IntPtr](-4))
        if ($PreviousDpi -eq [IntPtr]::Zero) { throw 'Could not enter per-monitor v2 DPI awareness.' }
        Invoke-WorkspaceApp 'fresh' $Candidate (Join-Path $RunArea 'fresh') {
            Assert-WorkspaceReceivingOff
            Assert-WorkspaceRows @() 'fresh workspace has no trusted devices'
            $Counts = (Get-WorkspaceControl 'DeviceCounts').Current.Name
            if ($Counts -notmatch '^0\s*台已配对') { throw "Unexpected fresh device count '$Counts'." }
            if ($Counts -match '·\s*0\s*台附近') {
                $Title = Get-WorkspaceControl 'EmptyTitle'
                if ($Title.Current.Name -notin @('添加一台电脑','还没有设备') -or $Title.Current.IsOffscreen) {
                    throw 'Fresh workspace did not show its empty-state action.'
                }
            } else { Select-WorkspaceChoice 'DeviceFilter' '已配对' }
            Test-WorkspaceLayouts 'fresh'
        }
        Invoke-WorkspaceApp 'paired' $Candidate $PairedProfile {
            Assert-WorkspaceReceivingOff
            Select-WorkspaceChoice 'DeviceFilter' '已配对'
            Assert-WorkspaceRows @(1,2,3) 'paired workspace loads fixture certificates'
            Test-WorkspaceLayouts 'paired'
            Test-WorkspaceSearch
            Select-WorkspaceChoice 'DeviceFilter' '已配对'
            Invoke-DeviceMenu 2 'RenameDevice' '重命名'
            Set-WorkspaceText 'DeviceAlias' $AliasName
            Invoke-WorkspaceControl (Get-WorkspaceControl 'PrimaryButton')
            $null = Wait-Workspace 'alias on the renamed device button' { (Get-WorkspaceControl ("Connect-" + $Fingerprints[1])).Current.Name.Contains($AliasName) }
            Invoke-DeviceMenu 2 'PinDevice' '固定到顶部'
            Assert-WorkspacePinned
            Add-WorkspaceEvidence 'second device renamed and pinned' @{ alias = $AliasName; fingerprint = $Fingerprints[1] }
        }
        Invoke-WorkspaceApp 'paired restart' $Candidate $PairedProfile {
            Assert-WorkspaceReceivingOff
            Select-WorkspaceChoice 'DeviceFilter' '已配对'
            Assert-WorkspacePinned
            Save-WorkspaceLayout 'paired-restarted' wide dark
            # The persisted menu state and the resulting change of order prove the pin independently of the alias.
            Invoke-DeviceMenu 2 'PinDevice' '取消固定'
            $null = Wait-Workspace 'recent device becomes first after unpin' {
                $Rows = @(Get-WorkspaceRows | Sort-Object Top)
                $Rows.Count -eq 3 -and $Rows[0].Fingerprint -eq $Fingerprints[0]
            }
            Test-WorkspaceRetry
        }
        if ($LegacyDirectory) {
            $Report.legacyProfile = 'RUNNING'
            Test-LegacyWorkspace (Get-Item -LiteralPath $LegacyDirectory).FullName.TrimEnd('\') $Candidate (Join-Path $PairedData 'trust.bin')
            $Report.legacyProfile = 'PASS'
        }
        $Report.result = 'PASS'
    } catch {
        $Report.result = 'FAIL'
        if ($Report.legacyProfile -eq 'RUNNING') { $Report.legacyProfile = 'FAIL' }
        $Report['error'] = $_.Exception.Message
        $Report['location'] = $_.ScriptStackTrace
        throw
    } finally {
        if ($PreviousDpi -ne [IntPtr]::Zero) { $null = [LanRemoteWorkspace.Window]::SetThreadDpiAwarenessContext($PreviousDpi) }
        Write-WorkspaceReport
    }
    Write-Host "Workspace checks passed. Evidence: $Evidence\workspace.json"
}

if (!$LoadOnly) {
    Invoke-WindowsWorkspaceAcceptance $PackageDirectory $SeedTool $EvidenceDirectory $LegacyPackageDirectory $CandidateZipHash $LegacyZipHash
}
