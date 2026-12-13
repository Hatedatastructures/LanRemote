<#
.SYNOPSIS
    安装、校验或卸载 LanRemote 所需的 SudoVDA 0.2 虚拟屏幕驱动（IddCx UMDF2）。
.DESCRIPTION
    需要管理员权限。兼容 Windows 内置 PowerShell 5.1 与 PowerShell 7+，零第三方工具依赖：
    1. 导入驱动证书（如有）至 LocalMachine\TrustedPublisher 与 LocalMachine\Root；
    2. 通过 pnputil 注册驱动包至 DriverStore；
    3. 如尚未创建根枚举设备节点，则通过 Win32 SetupAPI + NewDev 创建
       ROOT\SUDOMAKER\SUDOVDA 设备并绑定驱动，实现即装即用、无需重启。
#>
[CmdletBinding()]
param(
    [string]$DriverDir,
    [switch]$CheckOnly,
    [switch]$Uninstall
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$HardwareId = 'Root\SudoMaker\SudoVDA'
$DisplayClassGuid = [Guid]'4D36E968-E325-11CE-BFC1-08002BE10318'

function Find-SudoVdaDevice {
    Get-PnpDevice -Class Display -ErrorAction SilentlyContinue | Where-Object {
        $_.InstanceId -like '*SUDOVDA*' -or
        $_.FriendlyName -like '*SudoMaker*' -or
        (($_.HardwareID -join ';') -like '*SUDOVDA*')
    }
}

function Resolve-DriverDirectory([string]$Explicit) {
    $Candidates = @()
    if ($Explicit) { $Candidates += $Explicit }
    $Candidates += @(
        (Join-Path $PSScriptRoot 'drivers\SudoVDA'),
        (Join-Path $PSScriptRoot 'drivers\sudovda'),
        (Join-Path $PSScriptRoot '..\drivers\SudoVDA'),
        (Join-Path $PSScriptRoot '..\out\driver-review\apollo-0.4.6\drivers\sudovda')
    )
    foreach ($Path in $Candidates) {
        if ($Path -and (Test-Path -LiteralPath (Join-Path $Path 'SudoVDA.inf') -PathType Leaf)) {
            return (Resolve-Path -LiteralPath $Path).Path
        }
    }
    throw '未找到 SudoVDA 驱动目录（缺少 SudoVDA.inf）。请传入 -DriverDir 参数或确认 drivers\SudoVDA 目录完整。'
}

function Ensure-Admin {
    $Identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $Principal = New-Object Security.Principal.WindowsPrincipal($Identity)
    if (-not $Principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw '安装或卸载虚拟屏幕驱动需要管理员权限。请以管理员身份运行此脚本。'
    }
}

function Import-CertIfNeeded([string]$CerPath, [string]$StoreLocation) {
    $Cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($CerPath)
    $Thumb = $Cert.Thumbprint
    $Existing = Get-ChildItem -Path $StoreLocation -ErrorAction SilentlyContinue |
        Where-Object { $_.Thumbprint -eq $Thumb }
    if (-not $Existing) {
        Import-Certificate -FilePath $CerPath -CertStoreLocation $StoreLocation | Out-Null
    }
}

if ($CheckOnly) {
    $Existing = @(Find-SudoVdaDevice)
    $Healthy = @($Existing | Where-Object { $_.Status -eq 'OK' })
    if ($Healthy.Count -gt 0) {
        Write-Host "[OK] SudoVDA 虚拟屏幕驱动已就绪: $($Healthy[0].FriendlyName) ($($Healthy[0].InstanceId))"
        exit 0
    }
    if ($Existing.Count -gt 0) {
        Write-Host "[WARN] 检测到 SudoVDA 设备但状态异常: $($Existing[0].Status) ($($Existing[0].InstanceId))"
        exit 2
    }
    Write-Host '[MISSING] 未检测到 SudoVDA 虚拟屏幕驱动。'
    exit 1
}

Ensure-Admin

if ($Uninstall) {
    $Existing = @(Find-SudoVdaDevice)
    foreach ($Dev in $Existing) {
        Write-Host "移除虚拟显示器设备节点: $($Dev.InstanceId)"
        & pnputil.exe /remove-device $Dev.InstanceId | Out-Host
    }
    $OemDrivers = & pnputil.exe /enum-drivers 2>&1 | Out-String
    $Blocks = $OemDrivers -split '(\r?\n){2,}'
    foreach ($Block in $Blocks) {
        if ($Block -match 'sudovda\.inf' -and $Block -match 'oem\d+\.inf') {
            $OemName = $Matches[0]
            Write-Host "删除 DriverStore 驱动包: $OemName"
            & pnputil.exe /delete-driver $OemName /uninstall /force | Out-Host
        }
    }
    Write-Host '[OK] SudoVDA 虚拟屏幕驱动已卸载。'
    exit 0
}

$ExistingHealthy = @(Find-SudoVdaDevice | Where-Object { $_.Status -eq 'OK' })
if ($ExistingHealthy.Count -gt 0) {
    Write-Host "[OK] SudoVDA 虚拟屏幕驱动已就绪，跳过重复安装: $($ExistingHealthy[0].FriendlyName) ($($ExistingHealthy[0].InstanceId))"
    exit 0
}

$ResolvedDir = Resolve-DriverDirectory $DriverDir
$InfPath = Join-Path $ResolvedDir 'SudoVDA.inf'
$CerPath = Join-Path $ResolvedDir 'sudovda.cer'

if (Test-Path -LiteralPath $CerPath -PathType Leaf) {
    Write-Host '导入 SudoVDA 驱动签名证书至 TrustedPublisher 与 Root...'
    Import-CertIfNeeded $CerPath 'Cert:\LocalMachine\TrustedPublisher'
    Import-CertIfNeeded $CerPath 'Cert:\LocalMachine\Root'
}

Write-Host "注册 SudoVDA 驱动包: $InfPath"
& pnputil.exe /add-driver $InfPath /install | Out-Host
if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 259 -and $LASTEXITCODE -ne 3010) {
    throw "pnputil 注册 SudoVDA 驱动包失败，退出码: $LASTEXITCODE"
}

$Existing = @(Find-SudoVdaDevice)
$Healthy = @($Existing | Where-Object { $_.Status -eq 'OK' })
if ($Healthy.Count -eq 0) {
    Write-Host "创建并绑定根枚举虚拟显示器节点 ($HardwareId)..."
    if (-not ('LanRemote.SudoVdaInstaller' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

namespace LanRemote {
    public static class SudoVdaInstaller {
        private const uint DICD_GENERATE_ID = 0x00000001;
        private const uint SPDRP_HARDWAREID = 0x00000001;
        private const uint DIF_REGISTERDEVICE = 0x00000019;
        private const uint INSTALLFLAG_FORCE = 0x00000001;

        [StructLayout(LayoutKind.Sequential)]
        private struct SP_DEVINFO_DATA {
            public uint cbSize;
            public Guid ClassGuid;
            public uint DevInst;
            public IntPtr Reserved;
        }

        [DllImport("setupapi.dll", SetLastError = true)]
        private static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid ClassGuid, IntPtr hwndParent);

        [DllImport("setupapi.dll", SetLastError = true)]
        private static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);

        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetupDiCreateDeviceInfoW(
            IntPtr DeviceInfoSet,
            string DeviceName,
            ref Guid ClassGuid,
            string DeviceDescription,
            IntPtr hwndParent,
            uint CreationFlags,
            ref SP_DEVINFO_DATA DeviceInfoData);

        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetupDiSetDeviceRegistryPropertyW(
            IntPtr DeviceInfoSet,
            ref SP_DEVINFO_DATA DeviceInfoData,
            uint Property,
            byte[] PropertyBuffer,
            uint PropertyBufferSize);

        [DllImport("setupapi.dll", SetLastError = true)]
        private static extern bool SetupDiCallClassInstaller(
            uint InstallFunction,
            IntPtr DeviceInfoSet,
            ref SP_DEVINFO_DATA DeviceInfoData);

        [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool UpdateDriverForPlugAndPlayDevicesW(
            IntPtr hwndParent,
            string HardwareId,
            string FullInfPath,
            uint InstallFlags,
            out bool bRebootRequired);

        public static bool InstallRootDevice(Guid classGuid, string hardwareId, string fullInfPath, bool createNode) {
            if (createNode) {
                IntPtr infoSet = SetupDiCreateDeviceInfoList(ref classGuid, IntPtr.Zero);
                if (infoSet == new IntPtr(-1)) {
                    throw new Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCreateDeviceInfoList failed");
                }
                try {
                    var devInfo = new SP_DEVINFO_DATA();
                    devInfo.cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
                    if (!SetupDiCreateDeviceInfoW(infoSet, "Display", ref classGuid, null, IntPtr.Zero, DICD_GENERATE_ID, ref devInfo)) {
                        throw new Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCreateDeviceInfoW failed");
                    }
                    // REG_MULTI_SZ requires double null terminator.
                    byte[] hwIdBytes = Encoding.Unicode.GetBytes(hardwareId + "\0\0");
                    if (!SetupDiSetDeviceRegistryPropertyW(infoSet, ref devInfo, SPDRP_HARDWAREID, hwIdBytes, (uint)hwIdBytes.Length)) {
                        throw new Win32Exception(Marshal.GetLastWin32Error(), "SetupDiSetDeviceRegistryPropertyW failed");
                    }
                    if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, infoSet, ref devInfo)) {
                        throw new Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCallClassInstaller(DIF_REGISTERDEVICE) failed");
                    }
                } finally {
                    SetupDiDestroyDeviceInfoList(infoSet);
                }
            }
            bool reboot = false;
            if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hardwareId, fullInfPath, INSTALLFLAG_FORCE, out reboot)) {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "UpdateDriverForPlugAndPlayDevicesW failed");
            }
            return reboot;
        }
    }
}
'@
    }
    $NeedCreate = ($Existing.Count -eq 0)
    $Reboot = [LanRemote.SudoVdaInstaller]::InstallRootDevice($DisplayClassGuid, $HardwareId, $InfPath, $NeedCreate)
    if ($Reboot) {
        Write-Host '[INFO] 驱动绑定完成，系统提示重启后完全生效（当前通常已可立即使用）。'
    }
}

Start-Sleep -Milliseconds 800
$Verify = @(Find-SudoVdaDevice | Where-Object { $_.Status -eq 'OK' })
if ($Verify.Count -gt 0) {
    Write-Host "[OK] SudoVDA 虚拟屏幕驱动已激活: $($Verify[0].FriendlyName) ($($Verify[0].InstanceId))"
    exit 0
}
throw 'SudoVDA 设备节点已创建但尚未进入 OK 状态，请查看设备管理器 -> 显示适配器。'
