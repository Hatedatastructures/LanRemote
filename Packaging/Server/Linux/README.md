# LanRemote Server · Linux amd64

在拥有可达公网 IPv4 的 Linux 服务器上解压本包。准备 Docker Engine、Compose v2、Python 3 和 OpenSSL CLI。在普通管理员账户下创建配置。`--device` 填写两端桌面应用显示的设备证书 SHA-256。`--public-ip` 填写从互联网实际可达的服务器地址。

```sh
python3 configure.py --directory ./config --name remote.example.net --public-ip "$PUBLIC_IPV4" --device "$HOST_FINGERPRINT" --device "$VIEWER_FINGERPRINT"
docker load -i images.tar.gz
docker compose --env-file ./config/compose.env up -d --no-build --pull never
docker compose --env-file ./config/compose.env ps
docker compose --env-file ./config/compose.env logs --tail=50 hub
```

两种服务器可共用同一份部署 JSON。复制 `deployment.example.json`，填写实际公网地址、监听地址和两个设备的指纹，在 Linux 运行 `python3 configure.py --directory ./config --settings ./deployment.json`。两个 TURN 监听各占一半带宽预算，默认 100 Mbps 时每个分配可用到 25 Mbps，支持同一线路上的两个端点同时中继。

发行包的 `compose.yaml`、`dependencies.json` 和离线归档使用同一 Hub 源码版本作为镜像标签。制作发行包时会校验归档内的两个标签。源码构建使用包内的 `docker compose --env-file ./config/compose.env build`，Dockerfile 固定 Debian 基础镜像、软件仓库快照与 Boost 源码校验值。服务端安全组及防火墙需允许 TCP 443、UDP 3478 和配置中的 UDP 中继端口范围，默认 49160–49259。UDP 和 TCP 两个 coturn 实例使用分开的中继端口区间。内部 TURN TCP 入口仅供同一网络命名空间内的 Hub 使用。

两端桌面应用配置服务器地址、端口和 `config/identity/server-pin.sha256`。被控机开启接收并生成公网添加码。配对完成后可在会话详情核对信令路径和媒体路径。正常局域网连接可独立使用。

## 账号与邀请式协助

生成配置时加入 `--accounts --guest-admission invite`，或使用包含 `"accounts": true` 和 `"guest_admission": "invite"` 的部署 JSON。管理员从相同配置生成一次性注册和协助邀请码。

```sh
docker compose --env-file ./config/compose.env exec -T hub /usr/local/bin/lanremote-hub --config /etc/lanremote/hub.conf --admin invite-account
docker compose --env-file ./config/compose.env exec -T hub /usr/local/bin/lanremote-hub --config /etc/lanremote/hub.conf --admin invite-guest
```

管理员也可以在兼容的 amd64 Linux 环境运行包内原生 `bin/lanremote-hub`，传入同一个本地 `hub.conf`。确保命令由配置文件和数据库的所有者运行。通过可信渠道分发邀请码，备份 `config/state` 和 `config/identity`。0.6.0 客户端使用相同账号查看在线设备，也可免登录使用协助密钥，每次由被控方本机同意。

设备准入名单为 `config/identity/devices.allow`，每行一份证书指纹。设备端的配对授权和撤销在桌面应用管理。`config/identity` 及包含 TURN 密钥的配置仅限服务所有者读取，备份时保留目录权限。升级时保留配置，加载同版本两张新镜像并重新创建容器。停止使用 `docker compose --env-file ./config/compose.env down`。发行包内的清单和镜像中的版权文件提供依赖信息。[coturn](https://github.com/coturn/coturn)

## 制作离线镜像

在 Debian 或 Ubuntu amd64 源码工作区准备 C++20 编译器、CMake、Boost.Asio、OpenSSL 3 与 SQLite 的开发文件，以及 Python 3、coturn、`file`、`ldd`、binutils 和 dpkg 软件包版权文件。OpenSSL 低于 3.2 的构建还需 libargon2 开发文件。

`bash Scripts/Build-LinuxServer.sh /path/to/stage` 生成 `lanremote-hub`、`images.tar.gz` 和 `licenses/`。阶段目录后的参数传给 CMake，可指定从本地包提取的头文件和库。使用解包的 coturn 和依赖时设置 `LR_LINUX_TURNSERVER`、`LR_LINUX_DEBS` 和 `LR_LINUX_SYSROOT`，并通过 `LD_LIBRARY_PATH` 让动态链接器找到解包的运行库。制作归档的环境只需普通用户权限。

在 Windows 用 `Package-Server.ps1 -Platform Linux -LinuxHub <ELF> -LinuxImages <归档> -LinuxNotices <版权目录>` 生成发行包。可加 `-OutputDirectory` 输出到独立验证目录。避免混用不同版本的阶段产物。
