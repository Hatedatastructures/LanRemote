#Requires -Version 5.1
<#
.SYNOPSIS
    一次授权安装/卸载 LanRemote 后台系统服务（对齐 UU 远程 GameViewerService 架构）。
.DESCRIPTION
    将当前目录的 LanRemote 客户端与后台服务安装到 C:\Program Files\LanRemote，
    注册 LocalSystem 自动启动服务 LanRemoteReceiver（无界面常驻后台处理高权限点击/触控/虚拟屏），
    之后日常启动 LanRemote.exe 仅需普通用户权限，不再弹出 UAC。
#>
[CmdletBinding()]
param(
    [string]$SourceDir = '',
    [switch]$Uninstall
)

$ErrorActionPreference = 'Stop'

function Test-IsAdmin {
    $Identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $Principal = [Security.Principal.WindowsPrincipal]::new($Identity)
    return $Principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if (-not (Test-IsAdmin)) {
    $ArgList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"")
    if ($SourceDir) { $ArgList += @('-SourceDir', "`"$SourceDir`"") }
    if ($Uninstall) { $ArgList += '-Uninstall' }
    Write-Host '正在请求一次管理员授权以配置 LanRemote 后台服务（配置完成后日常启动无需再点 UAC）...' -ForegroundColor Cyan
    $Proc = Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList $ArgList -PassThru -Wait
    exit $Proc.ExitCode
}

$ServiceName = 'LanRemoteReceiver'
$InstallDir = Join-Path $env:ProgramFiles 'LanRemote'
$DataDir = Join-Path $InstallDir 'ReceiverData'
$RegPath = 'HKLM:\SOFTWARE\LanRemote\Receiver'

function Stop-LanRemoteAll {
    $Svc = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue
    if ($Svc -and $Svc.Status -ne 'Stopped') {
        Stop-Service -Name $ServiceName -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 800
    }
    Get-Process -Name 'LanRemote','LanRemoteReceiverService','LanRemoteReceiverAgent' -ErrorAction SilentlyContinue |
        Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 400
}

if ($Uninstall) {
    Write-Host '正在停止并卸载 LanRemote 后台服务...' -ForegroundColor Yellow
    Stop-LanRemoteAll
    if (Get-Service -Name $ServiceName -ErrorAction SilentlyContinue) {
        & sc.exe delete $ServiceName | Out-Null
    }
    Get-NetFirewallRule -DisplayName 'LanRemote*' -ErrorAction SilentlyContinue | Remove-NetFirewallRule -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $RegPath) {
        Remove-Item -LiteralPath $RegPath -Recurse -Force -ErrorAction SilentlyContinue
    }
    Write-Host 'LanRemote 后台服务已卸载。' -ForegroundColor Green
    exit 0
}

if (-not $SourceDir) {
    $Candidates = @(
        $PSScriptRoot,
        (Join-Path (Split-Path -Parent $PSScriptRoot) 'out\flutter-winui3-v11\app\LanRemote'),
        (Join-Path (Split-Path -Parent $PSScriptRoot) 'out\FlutterBundle')
    )
    foreach ($Dir in $Candidates) {
        if ($Dir -and (Test-Path -LiteralPath (Join-Path $Dir 'LanRemote.exe')) -and
            (Test-Path -LiteralPath (Join-Path $Dir 'LanRemoteReceiverService.exe')) -and
            (Test-Path -LiteralPath (Join-Path $Dir 'LanRemoteReceiverAgent.exe'))) {
            $SourceDir = $Dir
            break
        }
    }
}
if (-not $SourceDir -or -not (Test-Path -LiteralPath (Join-Path $SourceDir 'LanRemoteReceiverService.exe'))) {
    throw "未找到包含 LanRemote.exe / LanRemoteReceiverService.exe / LanRemoteReceiverAgent.exe 的源目录（SourceDir='$SourceDir'）。"
}

Write-Host "[1/5] 停止旧进程并同步文件到 $InstallDir ..." -ForegroundColor Cyan
Stop-LanRemoteAll
New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
New-Item -ItemType Directory -Path $DataDir -Force | Out-Null

# 使用 robocopy 同步客户端与后台服务文件（保留 ReceiverData 配置）
& robocopy $SourceDir $InstallDir /E /XD ReceiverData /NFL /NDL /NJH /NJS /NC /NS | Out-Null
if ($LASTEXITCODE -gt 7) {
    throw "同步程序文件失败（robocopy 退出码 $LASTEXITCODE）。"
}

Write-Host '[2/5] 配置目录安全权限（仅 SYSTEM/Administrators 可写，普通用户只读执行）...' -ForegroundColor Cyan
& icacls $InstallDir /setowner 'NT AUTHORITY\SYSTEM' /T /C /Q | Out-Null
& icacls $InstallDir /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-32-545:(OI)(CI)RX' /T /C /Q | Out-Null
& icacls $DataDir /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' /T /C /Q | Out-Null

Write-Host '[3/5] 写入控制台所有者自动授权项（普通用户启动 LanRemote.exe 免 UAC 管理服务）...' -ForegroundColor Cyan
New-Item -Path $RegPath -Force | Out-Null
New-ItemProperty -Path $RegPath -Name 'ProvisionConsoleOwner' -PropertyType DWord -Value 1 -Force | Out-Null

Write-Host '[4/5] 放行局域网控制/发现/媒体防火墙端口（专用 + 公用网络）...' -ForegroundColor Cyan
$Rules = @(
    @{ Name = 'LanRemote Control TCP'; Proto = 'TCP'; Port = '45861-45862'; Prog = (Join-Path $InstallDir 'LanRemoteReceiverAgent.exe') },
    @{ Name = 'LanRemote Discovery UDP'; Proto = 'UDP'; Port = '45863'; Prog = (Join-Path $InstallDir 'LanRemoteReceiverAgent.exe') },
    @{ Name = 'LanRemote Media UDP'; Proto = 'UDP'; Port = '45900-45931'; Prog = (Join-Path $InstallDir 'LanRemoteReceiverAgent.exe') },
    @{ Name = 'LanRemote Direct TCP'; Proto = 'TCP'; Port = 'Any'; Prog = (Join-Path $InstallDir 'LanRemoteReceiverAgent.exe') },
    @{ Name = 'LanRemote App Inbound'; Proto = 'Any'; Port = 'Any'; Prog = (Join-Path $InstallDir 'LanRemote.exe') }
)
foreach ($Rule in $Rules) {
    Get-NetFirewallRule -DisplayName $Rule.Name -ErrorAction SilentlyContinue | Remove-NetFirewallRule -ErrorAction SilentlyContinue
    $Params = @{
        DisplayName = $Rule.Name
        Direction   = 'Inbound'
        Action      = 'Allow'
        Profile     = 'Any'
        Program     = $Rule.Prog
    }
    if ($Rule.Proto -ne 'Any') { $Params['Protocol'] = $Rule.Proto }
    if ($Rule.Port -ne 'Any') { $Params['LocalPort'] = $Rule.Port }
    New-NetFirewallRule @Params | Out-Null
}

Write-Host '[5/5] 注册并启动 LocalSystem 后台服务 LanRemoteReceiver ...' -ForegroundColor Cyan
$ServiceBin = "`"$(Join-Path $InstallDir 'LanRemoteReceiverService.exe')`""
if (Get-Service -Name $ServiceName -ErrorAction SilentlyContinue) {
    & sc.exe config $ServiceName binPath= $ServiceBin start= auto obj= LocalSystem DisplayName= 'LanRemote Receiver' | Out-Null
} else {
    & sc.exe create $ServiceName binPath= $ServiceBin start= auto obj= LocalSystem DisplayName= 'LanRemote Receiver' | Out-Null
}
& sc.exe description $ServiceName 'LanRemote 后台系统服务（LocalSystem 常驻，无需每次启动 UAC，支持管理员窗口与锁屏远控）' | Out-Null
& sc.exe failure $ServiceName reset= 86400 actions= restart/1000/restart/5000/restart/15000 | Out-Null
Start-Service -Name $ServiceName

$Status = (Get-Service -Name $ServiceName).Status
Write-Host "完成！服务 $ServiceName 状态：$Status。此后双击 $InstallDir\LanRemote.exe 无需再点 UAC。" -ForegroundColor Green
