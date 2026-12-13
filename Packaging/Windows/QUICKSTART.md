# Windows 局域网防火墙

客户端安装、配对和会话操作见 [Flutter 客户端快速开始](../../Apps/CrossPlatform/QuickStart.md)。

Windows MSI 会添加专用网络内的本地子网接收规则。使用便携包时，如果防火墙拦截局域网直连，可在允许入站的设备上为指定专用网卡配置规则。管理员 PowerShell 使用实际网卡名和本机 IPv4。

~~~powershell
Get-NetConnectionProfile
.\Set-LanRemoteFirewall.ps1 -Action Allow -InterfaceAlias 'Ethernet' -LocalAddress '192.168.1.20'
~~~

相同参数配合 `-Action Remove` 可撤销规则。规则绑定应用路径。移动应用后，用 `-ApplicationPath` 指定旧路径撤销原规则，再为新路径添加。
