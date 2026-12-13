# LanRemote Server · Windows x64

两端通过服务器地址登记和连接。公网部署需要可达的公网 IPv4，两台远控电脑都可以位于家用路由器或运营商 NAT 后。服务器需要开放 TCP 443、UDP 3478 和配置中的 UDP 中继端口范围，默认 49160–49259。TURN 内部 TCP 端口 3479 仅绑定回环。TCP 443 使用 TLS ALPN 同时提供信令和 TURN TLS。

1. 从服务目录生成配置。`PublicIP` 填写两台电脑都能访问的 IPv4。`-DeviceEnrollment` 开启一次性连接码和设备目录所需的数据库。

   ```powershell
   $ConfigDirectory = Join-Path $env:LOCALAPPDATA 'LanRemoteServerData'
   .\New-ServerConfig.ps1 -Directory $ConfigDirectory -CertificateName 'remote.example.net' -ListenIP '0.0.0.0' -PublicIP $PublicIPv4 -DeviceEnrollment
   ```

   配置目录包含服务私钥和账号数据库。由服务提供者保管。已有部署仍可使用原配置和 `devices.allow`。

2. 在普通 PowerShell 前台启动中继，按 Ctrl+C 停止。日常启动使用下方命令，无需管理员权限。把两项服务程序保留在已获得入站授权的固定解包目录。首台部署需要由管理员为该路径及所用端口允许入站访问。

   ```powershell
   .\Run-Server.ps1 -ConfigDirectory $ConfigDirectory
   ```

3. 为每台电脑生成一个限时连接码，并通过可信渠道发给使用者。客户端在「自建服务」粘贴后点「验证并连接」。Windows 0.6.37 及以上客户端会自动验证服务和登记当前设备。连接码有效 15 分钟，只能登记一台电脑。

   ```powershell
   .\New-RelayConnectionCode.ps1 -ConfigDirectory $ConfigDirectory -Address $PublicIPv4 -Name 'study-pc' -Copy
   .\New-RelayConnectionCode.ps1 -ConfigDirectory $ConfigDirectory -Address $PublicIPv4 -Name 'laptop' -Copy
   ```

   每条命令结束后，将剪贴板中的码发给对应电脑，再为下台生成。服务提供者可以用 Hub 的 `--admin list-devices` 查看登记名称，用 `--admin revoke-device 设备名` 撤销登记或未领取的连接码。登记与远控授权独立。同账号电脑自动出现在设备列表，或用公网添加码配对，首次远控由被控机确认。

如需开机随 Windows 服务启动，可在管理员 PowerShell 一次性注册 `LanRemoteTurn` 和 `LanRemoteHub`。

```powershell
.\Install-Server.ps1 -ConfigDirectory C:\LanRemoteData
.\Get-ServerStatus.ps1 -ConfigDirectory C:\LanRemoteData
```

## 局域网内的中继

Windows 服务支持同一局域网中继。生成配置时，把 `ListenIP`、`HubListenIP` 和 `PublicIP` 设为两端都能连通的同一个服务器 LAN IPv4，为两台电脑分别生成连接码。需要强制经中转时，两端可在「网络偏好」选「仅中继」。

Windows 服务 0.6.3 会把所配置的 TURN UDP 端口发给支持此功能的客户端。升级已有自定义端口的配置时，可在 `hub.conf` 增加 `turn_udp_port`，取值与 `turn.conf` 中的 `udp_port` 相同。客户端填写的 TCP 端口仍用于信令和 TURN TLS。

Windows 服务 0.6.4 支持不限速。生成配置时加 `-MaxMbps 0`，或在 Windows 部署 JSON 中设定 `"max_mbps": 0`。已有部署可停止服务，再把 `hub.conf` 和 `turn.conf` 中的 `max_mbps` 都改为 `0` 后重启。默认生成的公网配置使用 100 Mbps 的服务带宽配额。

自动化启动时，可给 `Run-Server.ps1` 传入一个尚不存在的 `-StopFile` 路径。测试完成后创建该文件，监督器会结束本次启动的 Hub 和 TURN。服务日志在配置目录的 `logs` 下。入站授权遵循 Windows 防火墙的程序路径和网络配置。[Windows 防火墙规则](https://learn.microsoft.com/en-us/windows/security/operating-system-security/network-security/windows-firewall/rules)

## 账号和远程协助

新部署时给 `New-ServerConfig.ps1` 加上 `-Accounts -GuestAdmission invite`，或在部署 JSON 中设置 `"accounts": true` 和 `"guest_admission": "invite"`。管理员在服务器生成注册邀请码和协助邀请码，并通过可信渠道交给需要的用户。

```powershell
.\bin\lanremote-hub.exe --config C:\LanRemoteData\hub.conf --admin invite-account
.\bin\lanremote-hub.exe --config C:\LanRemoteData\hub.conf --admin invite-guest
```

注册邀请码一次有效。两台电脑登录同一内置账号，接收端启用接收后即可在设备页看到并请求远控。协助邀请码用于开启一次接收，协助者使用设备 ID 和协助密钥发请求。临时密钥批准一次后失效，固定密钥可轮换，每个新请求都由接收端本机确认。受限的自用网络也可由管理员选择 `-GuestAdmission open`。

升级备份包含 `state` 内的账号数据库及原有证书。原有 `devices.allow` 与 LR2 流程继续可用。账号和协助使用 0.6.0 客户端及服务端。

普通用户也可在两个终端分别运行 `bin\lanremote-turn.exe --config C:\LanRemoteData\turn.conf` 和 `bin\lanremote-hub.exe --config C:\LanRemoteData\hub.conf`。首次配置的 `devices.allow` 每行一个设备证书指纹；新设备仍需本地配对。短期 TURN 凭据由服务签发，`turn.secret`、`server.key` 和配置备份只交给管理员。带宽、准入数和端口范围可在配置中调整。服务证书按生成时的有效期续签，两端通过可信渠道更新指纹。

升级时备份配置和 identity，停止两个服务并更换程序，先启动 TURN 再启动 Hub。卸载服务注册用管理员 PowerShell 运行 `Uninstall-Server.ps1`。`dependencies.json`、`licenses` 和 `sha256.json` 记录运行时和随包文件。VC++ CRT 按微软运行时再分发条款随包部署。[VC++ 运行时](https://learn.microsoft.com/en-us/cpp/windows/redistributing-visual-cpp-files)
