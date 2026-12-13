# LanRemote 发布验收记录

## 2026-12-11 客户端 0.6.47 与中继 0.6.7

- Flutter 静态检查通过，35 个用例通过，覆盖虚拟屏状态、附近设备配对与中继在线时显式生成局域网 LR1。Windows 原生 CTest 9/9，包括并发首次创建设备身份、空 DPAPI 设置与损坏凭据处理。使用新旧 Hub 回环验证账号与协助单次批准、凭据读取失败后的恢复、轮换凭据补写和登出重启。 [Windows 原生日志](../out/windows-x64-nmake/Testing/Temporary/LastTest.log) · [新 Hub 客户端回环](../out/native-mid-20261211/workspace-hub-0.6.7.log) · [旧 Hub 客户端回环](../out/native-mid-20261211/workspace-hub-0.6.6.log)
- 两份隔离的 Windows 便携发布包和本机中继完成登记、八位码配对和串流，测试进程与临时配置已回收。MSI 校验了版本、接收服务登记和 SHA-256。真实 MSI 安装、锁屏解锁与 DHCP 换址待单机验收。 [包级回环](../out/Release-0.6.47/run-ca9387e1a7ef45b39634e392ce1048a4/result.json)
- Windows 与 Linux Hub CTest 各 4/4。Windows 正式中继 ZIP 解包复测现有协议、八位码和 v2 账号流程，通过 34 项包内哈希核验。Linux 正式中继 ZIP 通过 71 项包内哈希核验，Compose 标签与两张离线镜像一致，镜像内 Hub 与包内 ELF 相同。Go TURN 在 Windows 和 Linux 各通过 3 项测试。 [Linux Compose 验证](../out/ServerReleaseQA-20261211/linux-package-runtime.log)
- Ubuntu 24.04 amd64 隔离环境使用 Flutter 3.50.1 和 Clang 18 构建 Linux 主控 DEB。静态检查与 Flutter 35 项测试通过，Linux 原生 CTest 2/2。核验 DEB 版本、包内入口和动态依赖。Linux 与 Windows 实体机的局域网配对待验收。 [Linux 原生日志](../out/Release-0.6.47/linux-native.log)

## 2026-12-10 安装式被控端候选

- x64 MSI 构建完成。只读检查确认机器范围安装、LocalSystem 自动启动服务、专用网络同子网防火墙规则，以及系统和管理员可写的接收目录。 [安装数据库检查](../out/installed-receiver-20261210/msi-inspection.json)
- 回环实测确认已有免确认信任的设备仍须获得新会话的本地批准。便携 ZIP 的两份隔离客户端完成配对、出画、会话菜单操作和撤销。 [便携双客户端回执](../out/installed-receiver-20261210/portable-final/run-1632fd3253ad406c9fff15a249750bbc/result.json)
- WKAANIG 实机已通过 Windows Installer 安装 0.6.44。`LanRemoteReceiver` 以 `LocalSystem` 自动启动，接收进程已进入当前登录用户的桌面会话。该机处于公用网络，主控连接局域网配对端口超时。任务管理器点击、拖动和卸载清理仍待实机验收。

## 2026-12-10 Windows 码率与输入候选

- 两台 Windows 实机通过局域网内 TURN UDP 显示 2560×1600、约 60 帧的画面。12 次连续点击和一次按住拖动共收到 13 次按下、13 次抬起。拖动中收到 24 次移动，测试文本框成功提交两个中文字符。点击至主控看见应用颜色变化的中位数为 56.9 ms，最慢为 114.7 ms。 [真机输入记录](../out/responsive-controls-20261210/final-physical-input.json)
- 画质菜单提供码率滑条及 8、14、24 Mbps 快捷值。自动切固定 14 Mbps 在这轮耗时 474 ms。之后通过滑条调为 15 Mbps，沿用同一媒体会话，记录的变更耗时为 6 ms。 [画质记录](../out/responsive-controls-20261210/physical-quality.json) · [界面实拍](../out/responsive-controls-20261210/quality.png)
- 回环链路对主控到被控的部分 UDP 数据报引入 4–11 ms 延时，并丢弃约 2%。80 个按下和抬起事件全部到达，落点全部正确。从发送到被控输入回调的 P95 为 32.3 ms，最大为 109.6 ms。该测量覆盖控制传输。 [无丢包样本](../out/responsive-controls-20261210/pointer-clean.txt) · [丢包样本](../out/responsive-controls-20261210/pointer-loss.txt)
- WKAANIG 重启后，Windows 防火墙询问曾盖住桌面，现场取消后恢复普通窗口输入。任务管理器进程使用高完整性令牌，普通接收端使用中完整性令牌。用户已授权独立提权实测，远端工具策略在执行前拒绝了管理员启动命令，管理员路径等待实机验证。 [Windows 输入权限说明](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput)

## 2026-12-10 Windows 会话菜单候选

Windows x64 候选 ZIP 在同机两份独立解包实例上连续通过两轮实测。配对、显示器与画质右展菜单、会话内将画质调至 720p30、关闭详细画质后恢复视频焦点、撤销信任均完成。深浅色及窄窗外观通过。另以原生会话窗口在 150% 缩放和 500 DIP 窄窗下确认斜向移动保留当前子菜单、纵向移动切项、全屏和断开后恢复。 [实机解包记录](../out/session-flow-20261210/cascade-pair-2/run-c47a06c913564b9fb37cc146d147379e/result.json) · [会话实拍](../out/session-flow-20261210/cascade-pair-2/run-c47a06c913564b9fb37cc146d147379e/session-quality-menu.png)

此前的双实体机候选通过自建 TURN UDP 收到 2560×1600 画面。直连配对 TCP 握手超时，受控窗口的点击与拖动缺少可关联的双机通过记录。原屏隐私屏保和虚拟屏接管物理屏仍在开发清单。 [双机主控记录](../out/session-flow-20261210/physical-viewer/viewer-events.jsonl) · [原屏与虚拟屏需求](Roadmap.md#2026-12-10-windows-日用远控需求)

## Windows 客户端 0.6.44 候选

新设备证书的生效时间提前 60 秒。两机时钟有轻微偏差时，新生成的设备身份仍可立即开始登记。对端仍严格校验证书时间、签名和设备指纹，旧设备身份继续按原文件读取。本次回归用落后 5 秒的验证时间检查新证书，并复测了双向 TLS、错误对端拒绝及 Windows DPAPI 身份持久化。 [身份生成](../Src/LanRemote/Signaling/Identity.cpp) · [原生回归](Evidence/0.6.44/build/native-tests.log)

Flutter 静态分析、28 项 Flutter 测试、8 项原生回归和 Windows x64 包内清单校验通过。 [Flutter](Evidence/0.6.44/build/build-flutter.log) · [包校验](Evidence/0.6.44/build/archive.json)

### 0.6.44 两台实体 Windows 机器

主控 `192.168.3.75` 与被控 WKAANIG `192.168.3.91` 使用 0.6.44 同源探针和 Windows x64 ZIP 的运行时。两端在成功连接的该轮均首次登记通过，经过主控的 TURN UDP 中继，发起连接到首帧为 900 毫秒。被控物理屏为 2560×1600、165 Hz，实际采集为 2560×1600，主控在 1080p、30 fps 测试上限下解码 1728×1080。 [主控实测](Evidence/0.6.44/physical-link/attempt-2-viewer-diagnostics.log) · [被控回执](Evidence/0.6.44/physical-link/attempt-2-receiver.json)

被控端报告 `input_covered=1`，普通测试窗未通过可点击性预检，鼠标用例未发送输入。随后的独立分辨率和帧率变更用例，接收端下载并启动测试程序的命令被自动审批审查拦截，未执行。两台机器均复查无本轮测试目录和进程，主控临时中继监听已回收。 [后续轮次](Evidence/0.6.44/physical-link/attempt-3-receiver.json) · [清理回执](Evidence/0.6.44/physical-link/cleanup.json)

### WKAANIG 的 SSH 和 SFTP 验收状态

管理员已运行配置脚本。Windows 添加 OpenSSH Server 可选功能时返回系统存在待处理操作。被控端复查 CBS `RebootPending` 与 Windows Update `RebootRequired` 均存在，sshd 服务、TCP 22 监听和临时保护规则均未留下。主控探测 TCP 22 超时。密钥登录和 SFTP 双向传输等待第二台机器完成 Windows 维护。保留了待用的专用密钥与管理员配置脚本。 [安装复查](Evidence/0.6.44/physical-link/ssh-setup-status.json)

## Windows 客户端 0.6.43 候选的虚拟屏验收

- **驱动级创建与回收通过。** 在 Windows 11 Enterprise LTSC 24H2（26100）客体内安装 SudoVDA 0.2 接口兼容驱动 1.10.9.289。普通用户使用生产显示模块创建了 1920×1080、2560×1440、3840×2160 和 1080×1920，均为 60 Hz。Windows 枚举确认每次新增一块扩展屏，原 1280×800 主屏的位置、尺寸及刷新率保持原值。手动删除通过。强退原生租约探针后 2637 ms 观测到看门狗收回扩展屏。根据 devnode 的 SudoVDA 硬件 ID 识别新屏。 [客体驱动](Evidence/0.6.40/vda-vm/guest-driver.log) · [四档与看门狗](Evidence/0.6.40/vda-vm/preflight-v0640.log)
- **客户端创建和原屏恢复通过。** 两份便携客户端在同一客体通过 TURN TLS 连接。0.6.40 创建时旧主屏句柄变为无效，原屏仍然是 1280×800，输入桌面保持 Default。0.6.41 重新识别主屏后，DXGI 采集仍会在拓扑变动中退出。0.6.43 在两端协商后，先停采集和远端输入，再提交虚拟屏变动，用原已授权连接恢复主屏。单次记录中从创建按钮到扩展屏出现且原屏恢复为 930 ms。采集恢复耗时 817 ms，认证控制连接计数保持为 1。 [句柄时间线](Evidence/0.6.40/vda-vm/product-0640-v4.log) · [DXGI 退出](Evidence/0.6.41/vda-vm/product-0641-v1.log) · [0.6.43 包级事件](Evidence/0.6.43/vda-vm/product-0643-v1.log)
- **切到虚拟屏仍待通过。** 包级用例选择刚创建的扩展屏后，45 秒观察窗口内没有收到新代次的画面。此轮没有进入虚拟屏点按、拖动、切回后手动删除和撤销用例。该轮连接结束后，Windows 枚举恢复到一块主屏，隔离的客体测试进程和测试目录已回收。随后按用户要求关闭客体，注销测试发行版并回收虚拟磁盘、安装介质和临时目录。 [包级事件](Evidence/0.6.43/vda-vm/product-0643-v1.log) · [清理复查](Evidence/0.6.43/vda-vm/cleanup.json)
- **构建与包校验通过。** Flutter 静态分析和 28 项测试、原生 8 项回归通过。扩展屏合成用例检查拓扑变动后使用同一条认证连接恢复，无法替代 Windows 实际采集与操作验收。Windows x64 ZIP 和 119 项包内清单验证通过。 [Flutter](Evidence/0.6.43/vda-vm/build-flutter.log) · [原生回归](Evidence/0.6.43/vda-vm/native-tests.log) · [包校验](Evidence/0.6.43/vda-vm/archive.json)

### 192.168.3.75 与 WKAANIG 真机连通

按用户要求改在两台实体 Windows 电脑上验证。主控和临时中继在 192.168.3.75，被控 WKAANIG 为 192.168.3.91。两端用 0.6.43 同源无界面探针及便携包的运行时。被控端使用实际桌面采集，主控记录解码统计，测试未发送键鼠。中继沿用此前可用的 0.6.5 程序路径和本轮独立配置，使用限时连接码登记和一次性测试账号。

首轮探针等待了仅被控端才置位的在线标志。复测移除了这个等待条件。后续一次全新身份的登记失败，另一次复测用同一身份重试后登记成功。被控机相对中继 HTTP 时间约快 2 秒，现有证据只定位到首次登记报连接失败。成功轮自动找到已认证的设备，经 192.168.3.75 的 TURN UDP 出画。被控实际源和实际采集均为 2560×1600，主控在 720p 测试上限下解码 1152×720。发起连接到首帧为 766 ms，首条流式诊断已收 6 帧。两端正常断开并返回 0。

WKAANIG 普通用户核对到无 `sshd` 服务或可执行命令，无 TCP 22 监听。主控对 TCP 22 探测超时，部署与回执经现有 Codex 会话完成。WKAANIG 已回收四轮隔离根并确认无残留进程。 [主控帧统计](Evidence/0.6.43/physical-link/attempt-4-viewer-diagnostics.log) · [被控回执](Evidence/0.6.43/physical-link/attempt-4-receiver.json) · [主控回执](Evidence/0.6.43/physical-link/attempt-4-viewer.json) · [回收复查](Evidence/0.6.43/physical-link/cleanup.json)

## Windows 客户端 0.6.39 与中转 0.6.6 候选

- **鼠标和触控回归通过。** DataChannel 背压时保留点击前的位置和按键顺序。相邻移动可合并，相对移动换向时保留顺序。短时背压重试，持续约 120 ms 则进入现有的输入释放与恢复流程。鼠标拖过黑边时继续映射到画面边缘。直接触控使用抬起位置判定短拖动，过滤触控生成的额外鼠标消息，触点取消或丢失时释放输入。测试覆盖双指抬起，以及负坐标副屏上的按下、拖动、滚动与遮罩恢复。原生 8 项和 Flutter 28 项通过。被控端普通应用与 LanRemote 自身窗口的真实点拖、实体触屏及直接触控的光标观感仍需在无遮挡桌面验收。[C++ 回归](Evidence/0.6.39/build/native-regression.log) · [Windows 输入回放](../Test/LanRemote/Integration/WindowsInput.cpp) · [输入队列](../Src/LanRemote/Platform/Windows/Runtime.cpp)
- **扩展屏代码和租约回归通过。** SudoVDA 上报本会话的目标后，可为尚未启用的目标选择空闲桌面源。提交前比对现有路径、源位置和显示模式。Windows 验证后临时应用，随后以实际枚举和模式确认创建。合成画面用例覆盖拒绝所选模式、创建与切换、切回后删除、传输中断和撤销回收。缺兼容驱动的端到端拒绝用例通过，媒体启动被拦截。当前缺可访问的独立 Windows 客体及已安装的兼容驱动，真实显示器创建、切换、应用操作和异常退出回收仍是展示条件。[扩展激活](../Src/LanRemote/Platform/Windows/Display.cpp) · [缺驱动探针](Evidence/0.6.39/build/virtual-missing.log)
- **中转回环性能。** 在 Windows、服务上限 100 Mbps、每向 2 MiB 的三组交替 A/B 下，两个 TLS 客户端经 Hub 转发的有效速率为 8.46 → 80.44 Mbps，TURN TLS 隧道到本机 TCP 后端为 8.42 → 79.72 Mbps。不限速的 TURN UDP 跳过每包的限速器时钟和锁。真实 UDP 的隔离复测仍在测量波动内。公网和并发公平性待测。普通 PowerShell 前台可启动服务。每台设备用一次连接码核验证书并登记，登录同一账号后设备自动出现，首次远控由被控端确认。[性能和复现](Evidence/relay-20261201/README.md) · [服务使用说明](../Packaging/Server/Windows/README.md)
- **包与回收。** Windows x64 客户端的 `asInvoker`、入包 119 个文件、中转入包 34 个文件，以及两包的 CRC 与 SHA-256 校验通过。使用最终 ZIP 的依赖和中转可执行文件跑了隔离原生端点测试，验证账号设备目录、代理 TURN TLS、会话恢复、剪贴板与文件通道授权撤销。包级探针使用测试画面。测试实例、临时服务和本轮临时解包均已回收。[归档校验](Evidence/0.6.39/build/archive.json) · [包级回归](Evidence/0.6.39/build/packaged-relay.log) · [清理复查](Evidence/0.6.39/build/cleanup.json)

### 独立 Windows 验收条件

在可交互的 Windows 11 客体准备已被系统接受的兼容 SudoVDA 0.2 IddCx 驱动，保留看门狗。用两份解包客户端通过本机中转连接。先记录 Windows 活动屏幕的尺寸、刷新率、主屏和位置。分别试创建 1080p、QHD、4K 及竖屏，按 Windows 实际枚举记录每个档位结果。把普通测试应用拖到新屏，切换后验证采集尺寸、鼠标点拖、滚动，以及实体触控和光标隐藏。切回原屏后现场删除，再分别从断开、撤销和结束隔离被控进程复核回收。每次复查原显示器及配置，再清理测试实例与目录。

## 0.6.38 Windows x64 候选与 Windows 中转 0.6.5

- **中转登记通过。** 两份真实设备身份从空准入开始。用户界面只输入一次限时连接码，客户端先验证服务证书，Hub 再将邀请码和实际 TLS 设备证书绑定，随后持久保存设置。改动服务身份的码被拦截，配置未写入。服务测试覆盖过期、换发、另一台机器重放、撤销和 TURN 准入回收。旧版本仍可读原配置。[错误服务身份测试](Evidence/0.6.37/relay-dual/wrong-pin.txt) · [150% DPI 实拍](Evidence/0.6.38/relay-account-dual/relay-connection-code.png)
- **账号设备自动出现通过。** 主控和 WKAANIG 登录同一测试账号，由被控端确认控制。主控未点刷新，也未提交设备添加码。该轮媒体为本机 TURN UDP。应用新增把局域网广播与账号/已配对设备按设备身份合并的逻辑，设备间仍以 TLS 验证。该轮没有独立确认 mDNS 的「在附近」命中或账号首次连接的局域网直连。[账号设备结果](Evidence/0.6.38/relay-account-dual/account-device.json)
- **原尺寸首帧通过。** 主控和中转在同一台 Windows 11 x64 电脑，被控是第二台实体电脑 WKAANIG。尺寸在首帧前经会话协商，首帧即 2560×1600，点击至首次送显入口 7273 ms，初始帧率上限 60。默认样本在 UDP 丢包期间自动降到 15 帧上限，尺寸维持 2560×1600。随后同一认证连接调为 165 帧上限；选取的一段接收样本最高 164.4 fps，呈现队列丢帧计数为 0。该短样本不代表链路长测。[首帧](Evidence/0.6.38/relay-account-dual/first-frame.log) · [会话记录](Evidence/0.6.38/relay-account-dual/viewer.log)
- **真实鼠标与虚拟屏仍待验收。** 代码修复了触控序列中断后实体鼠标可能被持续过滤的路径，也把本地确认暂停和 Windows 拒绝输入显示给主控。该轮在被控机前台确认到 `PickerHost / Shell_SystemDialog`，鼠标命中 `Shell_SystemDim`。测试夹具停止，不发送系统提示点击。被控机现有 GameViewer 虚拟适配器不能代替兼容的 SudoVDA 0.2 接口。新版分别提示缺兼容驱动、驱动占用、接口不兼容和当前不可访问。真实创建、拖入、捕获与回收仍需要独立的驱动验收环境。[鼠标测试结果](Evidence/0.6.38/relay-account-dual/pointer.json)
- **构建与回收。** Flutter 分析和 28 项测试、C++ 核心测试、Windows 原生集成目标编译与中转协议测试通过。最终包的客户端可执行文件、Flutter 代码和中转程序与实测版一致，ZIP 与包内校验通过。真机窗口按请求打开，结束后本机复查无 LanRemote 测试进程和监听。临时账号登录凭据已作废，设备准入已撤销。被控端清理了本轮和旧的隔离测试根。本机目录的递归删除由自动审批拒绝。[包校验](Evidence/0.6.38/relay-account-dual/archive.json) · [进程和监听](Evidence/0.6.38/relay-account-dual/after-preview-processes.json) · [剩余路径](Evidence/0.6.38/relay-account-dual/cleanup-dirs.json)

## 工作区改动（2026-12-01，未发布）

被控会话中的设备详情和设备备注对话框允许远端输入；撤销信任等其余对话框仍通过 `localDialog` 暂停远端输入。Flutter 回归检查了普通对话框与撤销信任确认的区别。移除 TURN TLS 自动档固定 30 帧的限制，实际帧率仍受源、编码、网络和自适应策略影响。新安装默认画质策略保留分辨率，旧设置按保存值读取。

Flutter analyze 和 27 项测试通过，C++ 核心测试通过，原生远控集成测试目标编译通过。尚未用真实双机验证上述输入和帧率改动；未验证 AV1 切换退出、实际清晰度、触控及虚拟屏，不作为发布验收通过。本轮未启动客户端或中继。

## 0.6.36 Windows x64 候选

主控端现在单独识别 D3D11 呈现失败。切换画质或显示源时若新画面在主控端失败，沿原路尝试恢复上一档，并优先沿用认证控制连接。已出画的会话遇到本地呈现失败，可自动重建一次。新呈现链启动即失败时，结束该次恢复，并在会话窗显示主控端的 D3D11 错误。媒体日志记录报错组件、错误域及数字代码。[呈现错误分类](../Src/LanRemote/Media/Endpoint.cpp) · [回退路径](../Src/LanRemote/Platform/Windows/Runtime.cpp) · [界面提示](../Src/LanRemote/Platform/Windows/WorkspaceText.cpp)

Flutter 静态分析和 24 项测试、C++ 核心测试、原生集成目标编译均已通过。Windows x64 ZIP 通过 CRC、外部 SHA-256、119 项包内哈希、`asInvoker` 和零 Qt DLL 核验。指定的两个旧测试夹具和 A37 至 A40 本轮进程、目录与监听均已复核清空。[Flutter 验证](Evidence/0.6.36/build/build-flutter.log) · [C++ 核心测试](Evidence/0.6.36/build/core-unit.log) · [原生集成编译](Evidence/0.6.36/build/build-native.log) · [包校验](Evidence/0.6.36/build/archive.json) · [回收复核](Evidence/0.6.36/build/residual-check.json)

本版的真实双机回退复验等待主控端图形设备恢复。被控端的 Windows 遮罩仍覆盖唯一活动屏，普通应用点击、拖动及实体触控等待无遮挡桌面与触屏。签名 IddCx 扩展屏的真实创建、应用拖入、采集和回收，以及原生 4K、HDR、125%／200% 系统 DPI 和跨屏拖动，仍需要相应设备或独立验收授权。

## 0.6.35 Windows x64 候选

被控机有已识别的 Windows 安全窗口时，状态在首个鼠标事件之前就能通过现有认证连接送达。窄窗与全屏的提示改用高对比度文字，保留视频区的点击命中和键盘焦点。原生输入回放覆盖无鼠标事件时的提示、失焦释放及遮罩关闭后的点击恢复。Flutter 分析与 24 项测试、C++ 核心测试和原生集成目标编译通过。ZIP 核对了 SHA-256、CRC、119 项包内哈希、x64、`asInvoker` 和零 Qt DLL。[输入回放](Evidence/0.6.35/build/input-order.log) · [Flutter 构建](Evidence/0.6.35/build/build-flutter.log) · [原生编译](Evidence/0.6.35/build/build-native.log) · [ZIP 校验](Evidence/0.6.35/build/archive.json)

A38 通过主控机 TURN UDP 连接 WKAANIG。被控输入桌面为 `Default`，前台命中 `PickerHost` 的 `Shell_SystemDialog`，另两点命中覆盖 2880×1800 的 `Shell_SystemDim`。主控点击连接至首次送显入口为 1298 ms。连接后两端主动报告遮罩，夹具没有向被控桌面发送点击、拖动或触控。175% DPI 下，浅色和深色的宽窗、窄窗、全屏和 Esc 恢复均有记录。窄窗和全屏的提示中央命中 `LanRemote.Video`。亮度采样跨度在浅色为 162、深色为 152，前一版浅色样本为 95。[被控命中预检](Evidence/0.6.35/attempt-1/host-input-preflight.json) · [浅色窄窗实拍](Evidence/0.6.35/attempt-1/session-input-notice-light-narrow.png) · [深色全屏实拍](Evidence/0.6.35/attempt-1/session-input-notice-dark-fullscreen.png) · [原始事件](Evidence/0.6.35/attempt-1/viewer.jsonl)

A38 在画质草稿选择跟随远端屏幕后遇到主控进程以 `0xC0000005` 退出。当时没有提交 AV1 切换，待获取调用栈。轮次脚本还把该入口的「使用 AV1 跟随更高尺寸」当成了「切换到 AV1」，因此原始超时本身无法解释崩溃。两端隔离进程、路径和测试监听均已回收，主控端归档脚本漏放了一份记录方法文件后补做收尾。[异常退出事件](Evidence/0.6.35/attempt-1/viewer.jsonl) · [主控回收](Evidence/0.6.35/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.35/attempt-1/host-cleanup.json)

A39 在同一个客户端 ZIP 挂调试器，首次送显入口为 1524 ms。按正确入口提交 AV1 原始尺寸后，主控的新管线报告 `GstD3D11VideoSink:4`。应用未产生第二次访问冲突。其后在约 25 秒内尝试了 30 个新媒体代次，经历 TURN UDP 和 TURN TLS，均未恢复出画。首个 D3D11 错误同一秒有 WHEA PCIe 纠错事件。后续 `nvidia-smi` 查询主控 RTX 5070 Ti 返回 `GPU is lost`。这些记录把 A39 的失败定位到主控呈现阶段。PCIe 事件的硬件根因及 A38 访问冲突的调用栈仍待确认。[A39 画质事件](Evidence/0.6.35/attempt-2/viewer.jsonl) · [媒体代次与错误](Evidence/0.6.35/attempt-2/viewer.stats.log) · [调试事件](Evidence/0.6.35/attempt-2/debugger-events.json) · [Windows 与 NVIDIA 诊断](Evidence/0.6.35/attempt-2/controller-graphics.json) · [主控回收](Evidence/0.6.35/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.35/attempt-2/host-cleanup.json)

A40 仍使用同一 ZIP。主控在 Flutter 视图初始化阶段以退出码 1 退出，中继未启动。被控端没有启动客户端，并清理了下载失败的目录。A38 至 A40 均无本版双向文件或普通应用点拖通过证据。最近一次双机文件完整性结果见 0.6.29，最近一次双向剪贴板结果见 0.6.27。[A40 主控启动追踪](Evidence/0.6.35/attempt-3/viewer-picker-trace.log) · [主控回收](Evidence/0.6.35/attempt-3/controller-cleanup.json) · [被控回收](Evidence/0.6.35/attempt-3/host-cleanup.json) · [双向文件](Evidence/0.6.29/attempt-2/viewer.jsonl) · [双向剪贴板](Evidence/0.6.27/attempt-1/measurements.json)

## 0.6.34 Windows x64 候选

被控端的 Windows 安全提示在宽窗沿用标题状态。在全屏或标题容纳不下完整提示时，文字移到画面下方，收起控制条后仍可见。浮动提示不参与点击与键盘焦点。Flutter 静态分析、24 项 Flutter 测试、C++ 核心测试和原生集成目标编译通过。[Flutter 验证](Evidence/0.6.34/build/build-flutter.log) · [核心测试](Evidence/0.6.34/build/core-unit.log) · [原生编译](Evidence/0.6.34/build/build-native.log)

两份相同便携包在两台 Windows 真机上经 TURN UDP 连接。主控 175% DPI，被控源为 2880×1800、144 Hz。画质框提示远端仅 144 Hz，提交自定义 240 fps 后画质框仍打开，媒体代次 1、认证连接 1 及 60 fps 上限均保留。将同一草稿改为 30 fps 后，原媒体代次完成调整，运行时确认用时 5 ms，后续样本实收 30.5 fps。界面测试另核对 240 fps 档为禁用，改为 120 fps 后可在当前页面切到 AV1 并提交。[双机记录](Evidence/0.6.34/attempt-1/viewer.jsonl) · [界面回归](Evidence/0.6.34/build/refresh-test.log)

首轮确认宽窗状态出现在标题内。窄窗已通过通知内容、焦点和点击命中检查，直接对静态子控件截图超时。两端测试资源均已回收。[首轮记录](Evidence/0.6.34/attempt-1/viewer.jsonl) · [主控回收](Evidence/0.6.34/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.34/attempt-1/host-cleanup.json)

第二轮改为截取完整会话窗后裁剪通知区域。宽窗标题、窄窗提示和全屏收起控制条后的底部提示均有记录。窄窗与全屏中，提示中央的输入命中仍是 `LanRemote.Video`，键盘焦点也留在画面。按 Esc 恢复窗口。主控实测点击至首次送显入口 1015 ms，夹具观察约 1058 ms。遮罩仍存在，普通应用点击与拖动未通过实机验收。浅色提示文字的对比度偏低。[窄窗实拍](Evidence/0.6.34/attempt-2/session-input-notice-narrow.png) · [全屏实拍](Evidence/0.6.34/attempt-2/session-input-notice-fullscreen.png) · [双机事件](Evidence/0.6.34/attempt-2/viewer.jsonl) · [主控回收](Evidence/0.6.34/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.34/attempt-2/host-cleanup.json)

## 0.6.33 Windows x64 候选

双机诊断记录了点击发生时的目标。主控发出按下和抬起，被控客户端收到了两条事件，映射结果准确指向 `2197,1329`，Windows 命中该点的 `Shell_SystemDim` 安全遮罩。WKAANIG 只读桌面采样显示同类遮罩曾覆盖唯一活动屏幕的 2880×1800 像素。该样本说明系统遮罩在点按时确实可拦住普通应用。[主控发送记录](Evidence/0.6.32/diagnostic-6/viewer-picker-trace.log) · [被控命中记录](Evidence/0.6.32/diagnostic-6/host-picker-trace.log)

候选版避开已识别的系统安全提示窗口。目标点被遮挡时，会话标题和连接详情显示原因。撤除遮罩后，接收端从实际命中重新读取状态，无需重连。两端协商后通过现有认证心跳回报该状态。原生回放验证点击顺序、遮罩出现、受保护窗口、指针裁剪和自动恢复。C++ 核心与 23 项 Flutter 测试通过，Windows ZIP 通过 CRC、SHA-256、包内文件、x64、`asInvoker` 及零 Qt DLL 校验。[输入回放](Evidence/0.6.33/build/input-order.log) · [原生测试](Evidence/0.6.33/build/core-unit.log) · [Flutter 构建与测试](Evidence/0.6.33/build/build-flutter.log) · [归档校验](Evidence/0.6.33/build/archive.json)

首轮的 WKAANIG Codex 调度返回 `Transport closed`，且该机 SSH 端口未连通。主控交接服务未收到被控请求，启动本机的实例和中继已回收。[首轮部署记录](Evidence/0.6.33/attempt-1/dispatch-blocker.json) · [首轮回收](Evidence/0.6.33/attempt-1/controller-cleanup.json)

调度恢复后，用两份相同 SHA-256 的普通权限便携包，经主控机的 TURN UDP 建立会话。主控端为 175% DPI，被控源为 2880×1800、144 Hz。首次送显耗时 1102 ms。在主控自有视频 HWND 投递移动消息后，标题实拍显示被控端的 Windows 安全提示说明。被控夹具的两个位置在 180 秒内一直命中安全遮罩，本轮没有向应用发送真实按下或拖动。H.264 1728×1080 切到 AV1 2880×1800 的确认耗时 535 ms，旧帧及认证连接得以保留。F11 全屏和 Esc 恢复通过。获准回连的首帧送显为 491 ms，撤销后两端会话结束。两端进程、监听和暂存已回收。[提示实拍](Evidence/0.6.33/attempt-2/session-input-notice.png) · [提示验证](Evidence/0.6.33/attempt-2/status-probe.log) · [双机事件](Evidence/0.6.33/attempt-2/viewer.jsonl) · [主控回收](Evidence/0.6.33/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.33/attempt-2/host-cleanup.json)

混版本轮次使用 0.6.32 主控和 0.6.33 被控。首帧送显耗时 1186 ms，后续两条采样保持同一媒体代次和认证连接，采集统计正常。两端回收完成。[混版本记录](Evidence/0.6.33/mixed-032-viewer/viewer.jsonl) · [主控回收](Evidence/0.6.33/mixed-032-viewer/controller-cleanup.json) · [被控回收](Evidence/0.6.33/mixed-032-viewer/host-cleanup.json)

收尾的只读复核中，WKAANIG 的两个测试点仍命中覆盖 2880×1800 全屏的 `Shell_SystemDim`，主控取样点也命中本机的系统安全窗口。解除遮罩后的实际应用点击、拖动，以及实体触屏手势，仍缺实机通过证据。

## 0.6.32 Windows x64 候选

被控端以最新映射的屏幕像素检查点击目标，并在一次 Win32 调用里顺序提交定位与按下。这样可避免 Windows 尚未处理上一条移动时，旧光标仍停在接收面板上而丢掉首击。输入只在已登录的接收端普通桌面执行。回放使用原生库和替代的 Win32 输入函数，验证旧光标位置、按钮顺序、释放、接收窗口保护、指针裁剪和部分插入未留下按键状态。[输入代码](../Src/LanRemote/Platform/Windows/Desktop.cpp) · [回放方法](Evidence/0.6.32/build/input-order.cpp) · [回放结果](Evidence/0.6.32/build/input-order.log) · [SendInput 行为](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput)

两台 Windows 真机通过主控本机 TURN UDP 进行输入诊断。主控向自有画面发送鼠标点按、拖动及 Windows 合成触控，被控客户端记录顺序的按下、移动、抬起。随后用同一双机流测试实际移动，Windows 接受 23 次移动，光标从 `1268,1118` 移至测试目标 `2197,1329`。该轮的系统安全窗口覆盖唯一活动屏幕，实际向应用发送点击的步骤未执行。合成触控覆盖 Windows 指针消息与链路收发，实体触屏手势待实测。[主控事件](Evidence/0.6.32/diagnostic-5/viewer.jsonl) · [主控输入追踪](Evidence/0.6.32/diagnostic-5/viewer-input-trace.log) · [被控输入追踪](Evidence/0.6.32/diagnostic-5/host-input-trace.log)

候选包由正式构建生成。Flutter 静态分析与 23 项测试通过，原生集成目标编译，核心测试 1/1。[Flutter 构建与测试](Evidence/0.6.32/build/build-flutter.log) · [原生构建](Evidence/0.6.32/build/build-native.log) · [核心测试](Evidence/0.6.32/build/core-unit.log)

用最终归档的两份解包客户端复验。两个被控测试点曾从系统遮罩恢复为夹具。主控面板关闭后画面拿回焦点，随后被控夹具仍未记录鼠标按下和抬起。本轮端到端点击与拖动未通过。普通 H.264 切换到 AV1 原生尺寸仍保留窗口、旧帧和认证控制连接，605 ms 确认新帧。两端随后回收全部本轮进程、测试路径及监听。[双机事件](Evidence/0.6.32/attempt-1/viewer.jsonl) · [被控记录](Evidence/0.6.32/attempt-1/host-session.jsonl) · [主控回收](Evidence/0.6.32/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.32/attempt-1/host-cleanup.json)

## 0.6.31 Windows x64 候选

Win32 会话把接收鼠标、触控和键盘的窗口与 D3D11 渲染窗口分开。渲染子树从创建起处于禁用输入状态，GStreamer 可在其内重建交换链。主控端在真实会话验证画面两个测试点均命中已获得焦点的 `LanRemote.Video`，同时确认独立的渲染窗口内存在实际交换链子窗口。[主控命中记录](Evidence/0.6.31/attempt-1/viewer.jsonl)

首轮使用两份普通权限解包客户端，经主控机的 0.6.4 TURN UDP。被控是 2880×1800、144 Hz 的既有 GameViewer 显示源，主控为 175% DPI。点击连接至首帧送显 1143 ms，夹具观察 1242 ms。H.264 1728×1080 切到 AV1 2880×1800 时保留上一帧、会话窗和认证控制连接，812 ms 确认新帧。局域网码率建议将编码目标调到 50 Mbps，实收样本约 7.2 Mbps。[画质与连接记录](Evidence/0.6.31/attempt-1/viewer.jsonl) · [画质实拍](Evidence/0.6.31/attempt-1/session-quality.png)

提交新尺寸时短暂停止本轮 TURN 进程 6.27 秒。主控保持上一帧，沿同一条认证连接重新协商原档，提交后 7.54 秒观测到原尺寸的新帧。随后同一媒体代次完成 720p、1080p、2K QHD、4K 档、1600×1000 自定义和跟随远端屏幕的切换。4K 档实际受源尺寸约束为 2880×1800。720p、1080p、QHD、4K 档和自定义的新尺寸确认分别耗时 77、41、114、77、77 ms。原生尺寸的帧率上限从 60 降到 30 后实收 30.5 fps，再升到 60 后实收 59.7 fps。240 fps 不可用选项的自动化断言本轮超时。[回退与调档原始记录](Evidence/0.6.31/attempt-1/viewer.jsonl)

首轮验证 F11 全屏、Esc 恢复、窗体三键和获准回连。回连首帧送显 1475 ms，撤销后两端退出会话。被控机的 Windows Security 临时遮罩覆盖夹具点时，首轮跳过输入。两端已回收进程、测试目录及中继监听。[会话面板实拍](Evidence/0.6.31/attempt-1/session-controls.png) · [主控回收](Evidence/0.6.31/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.31/attempt-1/host-cleanup.json)

第二轮在被控桌面的起点和终点均命中自有夹具后操作。第一次鼠标点击收起主控面板并还焦点给画面，被控端保持零按下和抬起。第二次点击未使被控夹具记录到按下或抬起，点击与拖动验收失败。再次验证全屏恢复、窗体三键、获准回连及撤销，随后回收两端暂存。[输入复现](Evidence/0.6.31/attempt-2/viewer.jsonl) · [被控计数和操作](Evidence/0.6.31/attempt-2/host-session.jsonl) · [清理](Evidence/0.6.31/attempt-2/controller-cleanup.json)

Flutter 静态分析与 23 项测试通过，原生集成目标编译，C++ 核心测试通过。Windows ZIP 通过 CRC、SHA-256、119 项包内文件、x64、`asInvoker` 和零 Qt DLL 检查。[构建与测试](Evidence/0.6.31/attempt-1/build-0.6.31.log) · [核心测试](Evidence/0.6.31/attempt-1/core-unit.log) · [归档校验](Evidence/0.6.31/attempt-1/archive.json)

## 0.6.30 Windows x64 候选

Windows 接收端在同一份采样中读取已送入呈现的尺寸和收帧计数。同编码调档超时后，回退确认要求上一档的参数回执和回退请求之后的新帧。两者未齐时，沿用现有授权重新协商旧档，准备期间尽可能保留上一帧。兼容 SudoVDA 0.2 的驱动看门狗覆盖共享驱动宿主中的显示器。该版本只在检测到唯一接口并能独占空闲设备时创建扩展屏。

Windows x64 构建、23 项 Flutter 测试和 C++ 核心测试通过。候选 ZIP 核对 CRC、SHA-256、119 项包内校验、`asInvoker` 和零 Qt DLL。实际调档与回退结果另记于下方。

## 0.6.29 Windows x64 便携候选

主控与中继使用同一局域网 IP 时，独立画质窗也采用局域网码率建议。本轮用两台 Windows 真机、普通权限、独立配置及主控机的 0.6.4 TURN UDP 验证。主控为 175% DPI，被控为 2880×1800、144 Hz 的既有 GameViewer 显示源。点击到首次送显为 1020 ms，夹具观察值为 1088 ms。从 H.264 1728×1080 切到 AV1 原生 2880×1800、60 帧/秒上限，确认时间为 902 ms。保留了上一帧、原窗体和同一条认证控制连接。[原始事件](Evidence/0.6.29/attempt-1/viewer.jsonl) · [画质页实拍](Evidence/0.6.29/attempt-1/session-quality.png)

在 AV1 原生尺寸下应用「局域网建议 50 Mbps」，编码目标由 12 调到 50 Mbps，同媒体代次确认用时 7 ms。两条新目标样本为 62.4 和 59.8 fps，RTP 实收 3.51 和 6.57 Mbps，呈现队列丢帧和 RTP 丢包均为 0。画面内容及采样时段有变化，这组结果验证设定生效，无法用于画质或最大吞吐的同源对照。获准回连的首帧送显为 594 ms，夹具观察值为 761 ms。撤销权限后会话结束。此轮没有未处理的访问冲突，客户端及两端临时目录、测试监听均已回收。[视频统计](Evidence/0.6.29/attempt-1/viewer.stats.log) · [主控回收](Evidence/0.6.29/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.29/attempt-1/host-cleanup.json)

候选 ZIP 通过 SHA-256、CRC、119 项包内校验、x64、`asInvoker` 和零 Qt DLL 检查。当前画质与触控改动通过 23 项 Flutter 测试和 C++ 核心测试。双机半小时证据来自 0.6.25，新版完成针对性双机回归。真实点按与手势仍需两台桌面无系统遮罩并接入主控触屏。签名 IddCx 扩展屏新增、采集、拖入应用、回收，原生 4K 与 HDR，125%／200% DPI 和多屏拖动仍缺对应实机条件或授权。公网码率建议有对应界面逻辑，实网吞吐待测。源码 ZIP 已提供，项目开源许可证待选定。[包校验](Evidence/0.6.29/attempt-1/archive.json) · [构建](Evidence/0.6.29/attempt-1/build-0.6.29.log)

第二轮以 AV1 2880×1800、60 fps 上限、50 Mbps 目标经同一个 TURN UDP 中继运行 1803.3 秒。341 条采样覆盖三次定时中继续期，认证控制连接计数保持为 1，被控端无重复确认。四个媒体代次分别为 59.55、59.10、55.86 和 59.83 fps，实收分别为 5.86、6.82、12.17 和 7.04 Mbps，已报告的呈现队列丢帧和 RTP 丢包增量均为 0。期间主控编译了后续版本。这轮用合成桌面图案维持画面变化，帧率与码率按各代次的计数差计算。[长测统计](Evidence/0.6.29/attempt-2/soak-statistics.json) · [原始记录](Evidence/0.6.29/attempt-2/viewer.stats.log)

长测后的双向文件分别校验 125,000 和 138,000 字节的 SHA-256，主控发往被控覆盖了同名测试文件。触控夹具发现主控目标点被另一窗口覆盖，停止点击。手动回连没有取得首帧，且日志中未出现新的会话验证阶段。本轮两端的测试进程、监听及目录已回收。[操作记录](Evidence/0.6.29/attempt-2/viewer.jsonl) · [主控回收](Evidence/0.6.29/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.29/attempt-2/host-cleanup.json)

## 0.6.28 Windows x64 渲染输入复验

在两份普通权限解包客户端上，通过主控本机 TURN UDP 检查 Win32 会话窗。实际 `GSTD3D11` 子窗的 `WM_NCHITTEST` 返回 `HTTRANSPARENT`，命中交给会话输入层。切到直接触控后，被控日志确认 `capture_cursor=0`，切回触控板确认 `capture_cursor=1`。被控测试点被 `Shell_SystemDim` 遮罩覆盖，未发送任何测试触控点击。[触控和命中事件](Evidence/0.6.28/attempt-1/measurements.json) · [触控菜单实拍](Evidence/0.6.28/attempt-1/session-touch.png)

画质窗已接收连接局域网分类，主控与中继同一 IP 时仍需要将本机网卡地址纳入该分类。常规对端路由查询排除本机地址，这是 0.6.29 修正的边界。该轮两端临时进程、监听及目录均已核清。[原始记录](Evidence/0.6.28/attempt-1/viewer.jsonl) · [主控回收](Evidence/0.6.28/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.28/attempt-1/host-cleanup.json)

## 0.6.27 Windows x64 触控与画质复验

会话窗接收由 D3D11 渲染子窗让出的输入命中，过滤由触摸提升的鼠标消息。直接触控在主控窗隐藏本地指针，并经现有媒体输入通道控制被控端的采集光标。鼠标与触控板可恢复被控指针。建立 NVENC 管线时，不超过 4K60 的常规帧率规格选 P3 低延迟 VBR，高刷规格选 P1。码率建议按预计解码尺寸和帧率计算，以 1080p60 的局域网 20 Mbps、公网 12 Mbps 为参考。

两台 Windows 真机以普通权限解包，主控 175% DPI，经本机 0.6.4 TURN UDP。首帧送显入口 1087 ms。H.264 的 1728×1080 切到 AV1 2880×1800@60 后于 1594 ms 确认新帧，保留上一帧、会话窗和同一认证连接。12 Mbps 目标下两条运动采样的接收帧率为 59.8 和 59.7 fps，RTP 实收约 7.0 和 3.0 Mbps，两条记录的呈现队列丢帧和 RTP 丢包均为 0。局域网码率建议未进入本版的独立 Flutter 画质窗快照，该连接按公网基值显示建议。0.6.28 修正快照。[原始事件](Evidence/0.6.27/attempt-1/viewer.jsonl) · [连接详情实拍](Evidence/0.6.27/attempt-1/session-connection-details.png)

直接触控后，被控采集日志确认 `capture_cursor=0`。主控测试点及被控夹具点都检测到 Windows 的 `Shell_SystemDim` 遮罩，夹具停止注入点击。实体触控和实际点按仍待验证。双向文本剪贴板在切换编码前后均收到客户端确认，切换后沿用此前的授权，新会话授权为关闭。主控此前文本两次均恢复。另验证窗体三键、全屏恢复、直接访问回连、撤销和两端退出。被控端显示器页列出当前源和兼容驱动不可用的提示。两端临时测试资源已回收。[双向剪贴板及操作](Evidence/0.6.27/attempt-1/measurements.json) · [主控回收](Evidence/0.6.27/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.27/attempt-1/host-cleanup.json)

## 0.6.26 Windows x64 候选

计划内更新中继凭据时，SDR 会话也会保留上一帧并在新媒体就绪后恢复输入。被控端授予的文本剪贴板权限随同一条已认证控制连接保留，关闭会话后重新连接需要再次授权。本轮 Windows x64 ZIP 通过 CRC、119 项包内校验、`asInvoker` 和零 Qt DLL 检查。Flutter 分析、22 项界面与模型测试及 C++ 核心单测通过。

两台 Windows 真机以普通权限解包，采用主控机 0.6.4 TURN UDP。实际尺寸固定为 1728×1080，帧率上限 60，目标 12 Mbps。H.264 与 AV1 连续往返三次，六次都观测到保留帧和新帧替换，同一窗体保留，认证控制连接计数为 1。运行时确认耗时为 640、874、2769、1238、961、717 ms。切换仍有可见停顿。将测试中继的凭据期限设为 120 秒，实测续期后原窗体继续出画，期间观测到保留帧约 2.18 秒，认证控制连接计数仍为 1。[原始日志](Evidence/0.6.26/attempt-1/viewer.jsonl) · [连接详情实拍](Evidence/0.6.26/attempt-1/session-connection-details.png)

本轮通过远端文本复制到主控并收到客户端成功反馈。反向发送时夹具遇到剪贴板面板隐藏，跨媒体重建保留剪贴板授权待复验。主控夹具恢复此前剪贴板数据对象失败，复查时未发现该轮测试标记。新的夹具仅在能安全保存和恢复已知文本格式时执行。独立新会话的剪贴板授权为关闭。触控前的主控命中检查发现视频区命中 `GSTD3D11` 子窗。被控端的指针探针未确认命中自有窗口，该轮未向被控端注入触控点击。窗体三键、F11、触控模式菜单和授权撤销通过。两端以零进程和零测试路径回收。[事件](Evidence/0.6.26/attempt-1/measurements.json) · [主控回收](Evidence/0.6.26/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.26/attempt-1/host-cleanup.json)

## 0.6.25 Windows x64 候选

计划内的视频切换收到对端确认后，沿用认证控制连接立即启动新媒体协商。切换 SDR 串流时，从当前 GStreamer 呈现端复制上一帧，Win32 会话窗在新媒体准备期间保留该帧。收齐新画面和输入通道状态后移走静帧并恢复会话输入。编解码仍由各自的硬件管线完成。

与 0.6.24 一样，两端普通用户解包，经主控机的 Windows 0.6.4 TURN UDP 中继。被控显示源为 2880×1800、144 Hz，比较操作为 1080p 档由 H.264 60 fps 切换到 AV1 144 fps，实际解码均为 1728×1080。WKAANIG 双机当前样本的提交到新帧确认为 682 ms，测试脚本观察为 779 ms。切换前一帧在窗口中可见，收到新帧后移走，原会话窗保持，认证控制连接计数为 1。144 帧上限的一条运动样本接收 132.4 fps，RTP 4.26 Mbps，呈现队列丢帧为 0。0.6.24 的交互样本确认用时 1980 ms，彼时 AV1 编码目标 240 Mbps，0.6.25 的脚本样本目标为 12 Mbps。两个样本的码率条件不同。[0.6.24 对照日志](Evidence/0.6.24/attempt-5/viewer.stats.log)

随后的连续观察在约 3 分 50 秒时结束，主控记录为 `phase=0 status=ok`。42 个可配对的统计间隔共 221.365 秒，平均接收 129.59 fps，RTP 平均 5.52 Mbps，丢包与呈现队列丢帧计数增量均为 0。期间编码目标由 12 调到 240 Mbps，调节确认 5 ms，控制连接计数为 1。半小时验收未完成。被控端已上传回收回执，恢复任务后回收主控剩余的交接进程及工作目录，核实测试监听为零。[切换和结束事件](Evidence/0.6.25/attempt-1/measurements.json) · [分段统计](Evidence/0.6.25/attempt-1/soak-statistics.json) · [主控回收](Evidence/0.6.25/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.25/attempt-1/host-cleanup.json)

第二轮同一 ZIP 与中继运行 1803.39 秒，过程中切换码率、分辨率及自动码率。各媒体代次内可配对的统计区间共 1785.89 秒，五个媒体代次中的呈现队列丢帧增量均为 0。原生 2880×1800、144 帧上限、240 Mbps 目标的两个区段分别平均接收约 113.1 和 112.9 fps，RTP 均值约 30.2 和 32.1 Mbps。启用自动码率的区段报告 7484 个 RTP 丢包，RTP 均值 12.9 Mbps。样本期间主控重叠执行一次构建，用户也在调整画质。该轮经过计划续期继续出画、未新增授权提示，随后撤销权限并退出。归档后因目录句柄残留补做本机回收，最终两端测试目录、进程和监听均已核清。[原始事件](Evidence/0.6.25/attempt-2/viewer.jsonl) · [分段统计](Evidence/0.6.25/attempt-2/soak-statistics.json) · [主控回收](Evidence/0.6.25/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.25/attempt-2/host-cleanup.json) · [构建区间](Evidence/0.6.25/attempt-2/controller-build-overlap.json)

## 0.6.24 Windows x64 候选

窗口打开原生文件选择器时关闭工作区，优先让同一线程的文件对话框处理关闭消息。工作区等待选择器返回后退出。0.6.24 保留 0.6.23 的码率设置，Flutter 分析与 22 项测试通过。ZIP 检查文件哈希、CRC、x64 和 `asInvoker`，随包 Qt DLL 数为 0。[构建记录](Evidence/0.6.24/attempt-2/build-0.6.24.log) · [包校验](Evidence/0.6.24/attempt-2/archive.json)

两台真机从相同 ZIP 解包，通过主控机的 0.6.4 TURN UDP 中继完成文件回归。被控发往主控 125,000 字节，主控发往被控 138,000 字节，两份文件 SHA-256 均匹配。反向用现有测试文件作为目标，确认覆盖后重新核对哈希。第一轮接收夹具在文件对话面板打开时尝试切换导航。第二轮留在原面板等待文件到达，两个方向均通过。文件传输后的退出夹具没有成功打开新的选择器，该次退出项无有效结果。[第一轮日志](Evidence/0.6.24/attempt-1/viewer.jsonl) · [双向文件哈希](Evidence/0.6.24/attempt-2/measurements.json) · [主控回收](Evidence/0.6.24/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.24/attempt-2/host-cleanup.json)

第三轮单独在已出画的新会话打开原生文件选择器。测试确认选择器属于主控进程后关闭主窗口。Win32 追踪记录关闭消息已投递，随后选择器返回。应用在 1.036 秒内以退出码 0 结束。该轮的长测因主控夹具要求日志不存在而停在重启前。第四轮在配对前碰到交接文件的 Windows 共享冲突，修正状态读取和替换后重跑。[退出事件](Evidence/0.6.24/attempt-3/measurements.json) · [Win32 退出追踪](Evidence/0.6.24/attempt-3/viewer-before-picker.trace.log) · [交接夹具失败记录](Evidence/0.6.24/attempt-4/measurements.json)

第五轮再次验证选择器打开时退出，耗时 1.022 秒，退出码 0。使用原隔离配置重启并重新连接，主控观测 2.017 秒、运行时 1.931 秒出画。随后交互切到 AV1 144 fps，新媒体帧已到达，控制连接计数仍为 1。旧长测夹具因只接受 60 fps 主动结束了该会话。新夹具将用户调档写入记录，连续出画计时保留。[退出、回连和夹具终止事件](Evidence/0.6.24/attempt-5/measurements.json) · [切换到 AV1 记录](Evidence/0.6.24/attempt-5/viewer.stats.log)

## 0.6.23 Windows x64 候选

Windows 画质页接受 0.5 至 1000 Mbps 的用户目标，并将默认网络上限设为不限速。旧配置中明确保存的数值可以继续读取。窗口显示所选目标，连接详情同时显示协商目标、编码上限和实收 RTP。H.264 与 AV1 的当前协商上限分别为 50 和 240 Mbps。不限速模式保留用户选择的自动码率调节。此版移除了 Windows 客户端按直连或 TURN 路径写死的媒体码率预算。Windows 0.6.4 中继以 `max_mbps=0` 启用不限速。

码率对照采用各项目的配置口径。Moonlight Qt 的 60 fps 默认请求为 720p 10、1080p 20、QHD 40、4K 80 Mbps，2880×1800 按像素数插值得 53 Mbps。Sunshine 默认使用客户端请求值。RustDesk 的 720p、1080p、QHD、4K 基础值为 1、2.073、3、5 Mbps，默认平衡档乘 0.67，并允许随后按排队延迟调整。这些是各自的码率配置与计算结果，实收看对应会话的 RTP 记录。[Moonlight 默认值](https://github.com/moonlight-stream/moonlight-qt/blob/master/app/settings/streamingpreferences.cpp#L367-L420) · [Sunshine 配置](https://docs.lizardbyte.dev/projects/sunshine/master/md_docs_2configuration.html#max_bitrate) · [RustDesk 档位](https://github.com/rustdesk/rustdesk/blob/master/libs/scrap/src/common/codec.rs#L893-L970) · [RustDesk 调节](https://github.com/rustdesk/rustdesk/blob/master/src/server/video_qos.rs)

Flutter 分析通过，22 项 Flutter 测试通过，其中覆盖 Windows 输入 1000 Mbps、拒绝 1000.001 Mbps 及清除已有网限。C++ 核心和 Windows TURN 的针对性测试通过。便携包检查覆盖 ZIP CRC、文件哈希、x64 和 `asInvoker` 清单，随包 Qt DLL 为 0。[Flutter 构建与测试](Evidence/0.6.23/attempt-1/build-0.6.23.log) · [核心测试](Evidence/0.6.23/attempt-1/core-unit.log) · [TURN 测试](Evidence/0.6.23/attempt-1/turn-unit.log) · [包校验](Evidence/0.6.23/attempt-1/archive.json)

第一轮在双机配对前退出。主控的可访问性测试夹具等待「添加设备」超时，被控端等候配对请求结束。两份中继配置均验得 `max_mbps=0`，两端用普通用户启动，临时资源均回收。[主控事件](Evidence/0.6.23/attempt-1/viewer.jsonl) · [中继配置值](Evidence/0.6.23/attempt-1/relay-bandwidth.json) · [主控回收](Evidence/0.6.23/attempt-1/controller-cleanup.json) · [被控回收](Evidence/0.6.23/attempt-1/host-cleanup.json)

第二轮双机走 Windows 0.6.4 的不限速 TURN UDP。被控源为 2880×1800、144 Hz 的既有虚拟主屏。主控观测点击后 2.472 秒出画，运行时记录首帧送显入口 2.290 秒。主控 DPI 为 175%。原生窗验证了最小化、最大化、恢复、F11 全屏、Esc 恢复，以及选中触控板模式和焦点回到视频区。显示器页在兼容 IddCx 不可用时仍列出当前显示源。[主控原始记录](Evidence/0.6.23/attempt-2/viewer.jsonl) · [会话面板](Evidence/0.6.23/attempt-2/session-controls.png)

| 画质操作 | 实际解码与结果 |
| --- | --- |
| H.264 固定 1080p60，目标从 12 调到 24 再回 12 Mbps | 保持 1728×1080、同一媒体代次和认证控制连接 |
| H.264 切到 AV1 QHD | 2304×1440，切换确认 1460 ms，认证控制连接计数保持 1 |
| AV1 切到 1080p | 1728×1080，收到新尺寸帧后于 41 ms 确认 |
| AV1 跟随屏幕 | 2880×1800，收到新尺寸帧后于 186 ms 确认，采样接收 59.7 fps、5.87 Mbps，呈现队列丢帧为 0 |

四张裁剪来自主控会话窗的真实视频。固定 AV1、12 Mbps 和本地显示区域时，跟随屏幕保留了更多细线和小字。固定 H.264 与解码尺寸时，12 和 24 Mbps 的这组图样差异较小。24 Mbps 截图紧随参数调节，记录的上一条统计仍为 12 Mbps，未作稳态带宽比较。[画质实拍对照](Evidence/0.6.23/attempt-2/clarity-comparison.png) · [主控统计](Evidence/0.6.23/attempt-2/viewer.stats.log)

被控发往主控的 125,000 字节文件哈希一致。主控发往被控时夹具等待文件名字段超时。关闭文件选择器期间的退出测试超过 10 秒，追踪记录中出现关闭请求和取消调用，选择器未返回。已授权回连首帧送显入口 779 ms，被控主动关闭后手动重连 1182 ms，均沿用授权。撤销信任结束会话。两端本轮已清理。[文件与授权事件](Evidence/0.6.23/attempt-2/measurements.json) · [选择器追踪](Evidence/0.6.23/attempt-2/viewer-picker-trace.log) · [主控回收](Evidence/0.6.23/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.23/attempt-2/host-cleanup.json)

第四轮在两台真机的画质页分别给 H.264 和 AV1 填入 1000 Mbps。H.264 1080p 协商目标 50 Mbps，AV1 QHD 协商目标 240 Mbps，两次修改均在本编码的原媒体代次完成，`video_change_ms` 均为 5 ms，认证控制连接计数为 1。连接详情均显示用户网络上限为不限速，中继的 Hub 和 TURN 也均设为 0。记录点实际接收约 3.17 和 5.59 Mbps、59.5 和 59.6 fps，呈现队列丢帧均为 0。这组结果验证可选目标、编解码协商和现有中继限速设置。两端保持普通权限并完成清理。[双机码率事件](Evidence/0.6.23/attempt-4/measurements.json) · [中继限速配置](Evidence/0.6.23/attempt-4/relay-bandwidth.json) · [主控回收](Evidence/0.6.23/attempt-4/controller-cleanup.json) · [被控回收](Evidence/0.6.23/attempt-4/host-cleanup.json)

## 0.6.22 Windows x64 对照

两台真机解包后使用主控机的 0.6.3 TURN UDP 中继。第一轮在配对前结束，被控端的图表夹具创建 D3D11 纹理未成功。修正纹理描述后第二轮完成配对和出画。该轮实际采集源为 3168×1440，1080p 档实际解码 1920×872，点击至首帧送显入口 1.496 秒。后续比较脚本仍要求上一轮的 2880×1800，主动结束会话。主控和被控两轮均有回收回执。[夹具失败记录](Evidence/0.6.22/attempt-1/measurements.json) · [双机视频记录](Evidence/0.6.22/attempt-2/viewer.stats.log) · [主控回收](Evidence/0.6.22/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.22/attempt-2/host-cleanup.json)

## 0.6.20 Windows x64

同一 Windows x64 ZIP 在两台真机解包，使用普通用户和主控机 0.6.3 中继。主控 150% DPI，实际采集源为 WKAANIG 的 2880×1800、144 Hz GameViewer 虚拟主屏。[包校验](Evidence/0.6.20/attempt-4/archive.json) · [连接和操作事件](Evidence/0.6.20/attempt-4/viewer.jsonl)

| 静止桌面操作 | 运行时确认 | 观察到的结果 |
| --- | ---: | --- |
| 60 改 30 帧/秒 | 9 ms | 实际解码保持 1728×1080 |
| 1080p 改 720p | 89 ms | 解码端收到 1152×720 |
| 720p 改回 1080p | 81 ms | 解码端收到 1728×1080 |
| 30 改回 60 帧/秒 | 10 ms | 60 帧/秒上限恢复 |

静止基线采集样本为 0 fps。四次操作保持同一媒体代次和同一条控制连接。表中的时间来自运行时记录，测试脚本按五秒日志间隔观察。144 Hz 源拒绝 240 fps 草稿，串流继续。帧率调整以被控端确认的上限为准。分辨率改变时，原生 WGC 可补送一次缓存画面，并在主控收到新尺寸后确认。[主控统计](Evidence/0.6.20/attempt-4/viewer.stats.log) · [画质](Evidence/0.6.20/attempt-4/session-quality.png) · [帧率菜单](Evidence/0.6.20/attempt-4/session-frame-rate.png)

将测试凭据期限设为 130 秒，定时续期后同一路径恢复出画，认证控制连接数保持 1。已授权设备从关闭远控窗到重新连接的首帧送显入口为 726 ms。被控端主动结束显示为明确的远端关闭，手动重连首帧为 709 ms。撤销信任结束活跃会话。被控发往主控的 125,000 字节文件哈希一致。反向传输遇到主控文件选择器定位超时，关闭已打开选择器的客户端也未在期限内自然退出，作为待修复项记录。[恢复、文件及退出事件](Evidence/0.6.20/attempt-4/viewer.jsonl) · [主控回收](Evidence/0.6.20/attempt-4/controller-cleanup.json) · [被控回收](Evidence/0.6.20/attempt-4/host-cleanup.json)

另用同一 ZIP 在两台真机跑 30 分钟长测，1080p 档的实际解码尺寸为 1728×1080，串流经本机 TURN UDP。点击到首帧送显入口为 1.244 秒。首个 10.589 秒连续运动样本中实际接收 57.51 fps，平均 RTP 2.42 Mbps，呈现队列丢帧计数增量为 0。长测中途续期后出画，认证控制连接计数保持 1。计时到 11 分 26 秒时主控进程以 `0xC0000005` 退出，30 分钟验收未通过。该次仅取得进程退出码，崩溃调用栈待复现。带低优先级的构建与末段重叠，起止时刻随证据保存。[长测事件](Evidence/0.6.20/attempt-5/viewer.jsonl) · [测量窗口](Evidence/0.6.20/attempt-5/measurements.json) · [构建时间段](Evidence/0.6.20/attempt-5/a6-build-interval.json) · [主控回收](Evidence/0.6.20/attempt-5/controller-cleanup.json) · [被控回收](Evidence/0.6.20/attempt-5/host-cleanup.json)

## 0.6.19 Windows x64 对照

双机实拍验证了 150% DPI、420 DIP 窄窗中的深色会话面板和视频焦点恢复。静止画面修改帧率得到 11 ms 的运行时确认。该轮采用要求瞬时接收帧率大于零的夹具，因此错过了已完成的修改。其余步骤因主控进程在恢复浅色后退出而中断，本轮没有取得可归因的 Windows 崩溃记录。[深色窄窗实拍](Evidence/0.6.19/attempt-3/session-dark-narrow.png) · [调档原始日志](Evidence/0.6.19/attempt-3/viewer.stats.log)

0.6.18 文件选择器尚未退出时关闭应用的一轮，Windows 记录了 LanRemote.exe 的访问冲突。故障指令位于 DesktopService::SetLocalInteraction 的对象读取处。源码检查发现，Shell 选择器的消息循环可先销毁工作区及其服务，原文件回调还会继续访问服务。0.6.20 起在播放会话关闭或主窗口退出时先关闭选择器。0.6.21 将选择器启动移到工作区的窗口消息，文件命令先返回，主窗口实际销毁等到选择器返回后执行。[Windows 事件](Evidence/0.6.19/attempt-3/viewer-0618-appcrash.txt) · [链接符号和反汇编](Evidence/0.6.19/attempt-3/close-crash-symbol.txt)

## 0.6.18 Windows x64 双机对照

主控和被控机 WKAANIG 分别解包，使用普通用户和隔离资料，经主控机的 0.6.3 TURN UDP 中继连接。被控采集源为 GameViewer 的 2880×1800、144 Hz 虚拟主屏，实测使用原生 WGC、NVENC 硬编和主控 D3D11 硬解。点击连接至首帧送显入口为 1.42 和 1.46 秒。[包校验](Evidence/0.6.18/attempt-2/archive.json) · [主控原始事件](Evidence/0.6.18/attempt-2/viewer.jsonl) · [被控原始事件](Evidence/0.6.18/attempt-2/host-session.jsonl)

### 固定 1080p60 的内容对照

关闭自适应分辨率、帧率和码率，使用同一会话和 1728×1080 实际解码尺寸。被控机用临时无边框测试窗控制采集内容。持续运动阶段该窗每秒 Present 约 137 次。三段各约 10.6 秒，按收帧累计值与单调计时差计算。静止阶段偶有系统重绘，运动阶段没有观察到呈现队列丢帧。功耗未测。

| 被控画面 | 实际采集 fps | 实际接收 fps | 平均 RTP Mbps |
| --- | ---: | ---: | ---: |
| 静止 | 0.38 | 0.38 | 约 0.001 |
| 连续运动 | 59.93 | 60.02 | 8.491 |
| 回到静止 | 0.38 | 0.38 | 约 0.001 |

网易官方会话图把「控制中心」放在窗体三键左侧，示例的静止画面显示 1 fps。官方帮助说明自动档会按设备与网络条件选择画质。LanRemote 在右上角保留一个会话入口，画质与显示器分开。[UU 官方会话图](https://uuyc.163.com/help/virtualscreen.html) · [UU 官方画质说明](https://uuyc.163.com/games/) · [主控计数器](Evidence/0.6.18/attempt-2/viewer.stats.log) · [Present 记录](Evidence/0.6.18/attempt-2/motion.csv)

### 分辨率、帧率与恢复

720p、1080p、2K QHD、4K、自定义、跟随远端屏幕依次确认。实际解码为 1152×720、1728×1080、2304×1440、2880×1800、1600×1000、2880×1800。4K 档到达这块 2880×1800 源的上限。2K QHD 换到 AV1 时重新协商媒体，控制连接计数保持 1。同编码尺寸确认在运行时记录为 83–160 ms，QHD 跨编码为 1360 ms。日志轮询观察值单独保留。

固定 1080p 分别选 30、60、120、144 帧/秒上限，实际接收 29.71、60.03、110.52、123.35 fps。144 档实际采集 127.90 fps。以同一 TURN 进程模拟 1.55 秒暂停时原媒体代次和控制连接均保留。暂停 7.40 秒触发媒体停收检测，由 TURN UDP 回退到 TURN TLS，沿用会话授权，进程恢复后约 0.48 秒观察到新代次出画。[尺寸与帧率样本](Evidence/0.6.18/attempt-2/measurements.json) · [恢复事件](Evidence/0.6.18/attempt-2/viewer.jsonl)

150% DPI 下验证单个会话按钮、最小化、最大化、还原、F11、全屏顶部唤回、Esc 复原和触控模式焦点。被控端指针移动到测试标记坐标，但窗口命中系统 PickerHost，测试停止向目标发送点击和触控。主控双向文件流程遇到夹具脚本路径错误。[标题栏](Evidence/0.6.18/attempt-2/session-caption.png) · [会话面板](Evidence/0.6.18/attempt-2/session-controls.png) · [触控模式](Evidence/0.6.18/attempt-2/session-touch.png) · [被控环境](Evidence/0.6.18/attempt-2/environment.json) · [主控回收](Evidence/0.6.18/attempt-2/controller-cleanup.json) · [被控回收](Evidence/0.6.18/attempt-2/host-cleanup.json)

## 0.6.17 Windows x64

SDR 虚拟显示器优先使用 LanRemote 的原生 WGC 采集。Windows 提供会话最小更新间隔接口时，采集会话请求 0 间隔，LanRemote 按当前约定帧率取帧。像素从 WGC 纹理复制到 D3D11 缓冲池，之后由已有的缩放和编码管线处理。原生采集启动失败可回退到 GStreamer WGC。采集器在改帧率时更新源 caps，同编码的画质调整保留媒体和控制连接。[采集实现](../Src/LanRemote/Media/HdrCapture.cpp) · [被控端选路](../Src/LanRemote/Platform/Windows/Runtime.cpp)

从同一便携 ZIP 在主控与 WKAANIG 解包，以普通权限经本机 0.6.3 中继运行。被控源为 GameViewer 2880×1800 @144 Hz 虚拟主屏，主控连接详情确认原生 WGC、NVENC H.264 与 D3D11/DXVA 硬解。点击到观测首帧 1,190 ms，应用内首个视频 sink 缓冲为 1,127 ms。首轮 1080p60 连续样本 10.63 秒，主控以 1728×1080 实收 59.26 fps，平均 RTP 码率为 2.49 Mbps。[连接详情与画质实测](Evidence/0.6.17/attempt-1/measurements.json)

| 固定 30 fps 的分辨率档位 | 解码尺寸 | 实收帧率 |
| --- | ---: | ---: |
| 720p | 1152×720 | 29.99 fps |
| 1080p | 1728×1080 | 29.79 fps |
| 2K QHD | 2304×1440 | 28.88 fps |
| 4K | 2880×1800 | 27.56 fps |
| 自定义 | 1600×1000 | 29.74 fps |
| 跟随远端屏幕 | 2880×1800 | 27.42 fps |

固定 1080p 档调整帧率上限，30、60、120、144 分别实收 28.98、58.75、106.05、119.89 fps，返回 30 档时实收 29.67 fps。240 档显示超出屏幕刷新率。QHD 切换到 AV1，约 1,209 ms 确认，控制连接仍为 1。其他同编码调整在应用内 48–194 ms 确认并保持媒体代次。各稳态样本的视频 sink 丢弃与已报告 RTP 丢包增量为 0。动态窗平均每秒提交 137.48 次 Present。原生 3840×2160 尚缺显示源，4K 档受当前 2880×1800 虚拟桌面限制。[档位事件与测量](Evidence/0.6.17/attempt-1/measurements.json)

主控 150% DPI 下以远端源尺寸等比适配至 2678×1674 视频区。标题栏可直接打开触控模式，应用触控板后焦点回到视频区。首轮验证了 F11、顶部唤回、Esc 恢复、最小化、最大化、还原及标题栏关闭。被控端启用直接访问，首轮脚本关闭会话后未通过主控的连接按钮等待检查。该轮文件面板与端到端触控输入也未通过自动化检查。[标题栏](Evidence/0.6.17/attempt-1/session-caption.png) · [触控模式](Evidence/0.6.17/attempt-1/session-touch.png) · [窗口与流程事件](Evidence/0.6.17/attempt-1/viewer.jsonl)

### 半小时串流与中继续期

同一 ZIP 和主控机 0.6.3 中继，固定 1080p60 请求，实际 1728×1080。连续运行 1,803.46 秒，累计收到 85,876 帧，基于跨代次诊断窗口平均 47.66 fps，336 个相邻同代次窗口的中位数为 57.83 fps。视频 sink 累计报告丢弃 0，已报告 RTP 丢包增量 0。三次凭据续期均恢复出帧，原窗口保留，无额外授权提示。测量结束后被控撤销，主控断开。[长测聚合](Evidence/0.6.17/attempt-2/measurements.json) · [长测原始事件](Evidence/0.6.17/attempt-2/viewer.jsonl)

被控端在第三次续期前、长测约第 25 分钟已经出现 3.9 fps 采集样本，末段保持约 3–4 fps。连接详情确认仍走原生 WGC。最后五分钟动态测试窗平均每秒提交 135.62 次 Present。低帧率已出现在编码之前，具体的 Windows 或虚拟显示驱动限速条件待确认。因此这轮会话持续与授权续期通过，半小时稳定 60 fps 判定未通过。[被控分段诊断](Evidence/0.6.17/attempt-2/host.stats.log) · [末段连接详情](Evidence/0.6.17/attempt-2/late-connection-details.json) · [动态窗记录](Evidence/0.6.17/attempt-2/motion.csv)

扩展虚拟屏的创建、拖入应用、正确采集和异常退出回收仍需独立签名 IddCx 环境。原生 3840×2160、HDR、125%／200% DPI、多屏拖动、实体手势和双机剪贴板待对应设备与隔离桌面。便携包使用 NVENC H.264 或 OpenH264 兼容路径，其他 GPU 的日用性能需另测。项目许可证待选定。

## 0.6.16 Windows x64 候选版

被控端对 SDR 虚拟显示器优先使用 WGC。物理屏沿用 DXGI，首选后端未出帧时按现有会话准备流程尝试备选。此改动来自 WKAANIG 同一块 GameViewer 2880×1800 @144 Hz 虚拟主屏的对照。Win32 桌面像素为 RGB `(134,11,25)`，两次 DXGI 各收到 16 帧且标记始终为黑色。两次 WGC 主屏采集各收到 16 帧且标记颜色与 Win32 一致，WGC 对标记窗口也抓到了红色。首次对照的脚本因输出路径解析未读到原始文件，第二次改用工作目录相对路径并核对了每组 16,384 字节。[采集对照](Evidence/0.6.15/capture-paths/capture-pixels-verified.json) · [采集实现](../Src/LanRemote/Platform/Windows/Runtime.cpp) · [GStreamer 采集实现](https://github.com/GStreamer/gstreamer/blob/1.28.9/subprojects/gst-plugins-bad/sys/d3d11/gstd3d11screencapturesrc.cpp)

WKAANIG 一度离线，原有 SSH 端口探测超时。恢复后从同一候选 ZIP 在两台 Windows 真机独立解包，主控以普通权限运行 0.6.3 中继。首次连接经 TURN UDP，点击至观测首个解码帧 1,345 ms。用 WGC 抓取主控 LanRemote 会话窗口的标记区，取到与被控机接近的红色 RGB `(133,11,25)`。首次用 GDI 取主控像素漏掉了该 D3D11 视频层。[候选核验](Evidence/0.6.16/archive.json) · [主控标记区像素](Evidence/0.6.16/attempt-1/rendered-marker.json) · [远端状态](Evidence/0.6.16/environment.json)

720p、1080p、QHD、4K 档、自定义、跟随远端源的画面尺寸确认通过。QHD 由 H.264 换到 AV1，控制连接计数为 1。4K 档受显示源限制为 2880×1800。档位测试实收 3.50–3.79 fps，测试窗平均每秒提交约 64 次 Present。后续 1080p60 补测曾从约 3.9 变为 47–49 fps，触发原因未确认。分档速度在该虚拟主屏上仍未达到目标。[质量分档和原始诊断](Evidence/0.6.16/attempt-1/measurements.json) · [第二轮被控帧率](Evidence/0.6.16/attempt-2/host.stats.log)

独立的 Windows 原生 WGC 采样，按默认 16 ms 最小间隔，监视器与标记窗分别回调 47.47 和 47.43 fps。设为 0 后分别回调 75.54 和 64.85 fps。请求 8.333 ms 的监视器样本为 70.74 fps。探针统计来自 WGC 回调，产品端实际串流另行测量。[原生采样](Evidence/0.6.16/wgc-cadence/native-api.json)

双机验证了标题栏触控入口、触控板切换后的焦点恢复、面板内输入暂停、全屏唤回与退出、最小化、最大化及还原。已授权回连观测用时 770 ms，无二次确认。撤销至两端退出用时约 2.94 秒。触控手势与点击到画面变化没有取得本版本通过样本，文件接收和反向落盘也需补测。[回连和撤销](Evidence/0.6.16/attempt-1/viewer.jsonl) · [触控与窗体实拍](Evidence/0.6.16/attempt-2/session-touch.png)

验收仍待签名 IddCx 扩展屏创建与回收、原生 3840×2160/HDR、实体触屏及独立双机剪贴板环境。项目许可证待选定。

## 0.6.15 Windows x64 对照候选

0.6.14 启动卡在 GStreamer 1.28.9 注册 `gstmediafoundation.dll`，移到 COM MTA 和启用独立插件扫描器均超过 45 秒。0.6.15 的便携清单移出这一插件，使用独立的新缓存文件。支持的 NVIDIA 设备可使用 NVENC H.264 和 AV1。缺少可用 NVENC H.264 时，便携包可用 OpenH264 软件编码，非 NVIDIA 机器的长期编码性能仍需实测。WKAANIG 普通用户六次全新解包和独立配置首次启动均通过，窗口消息响应耗时 2.20–2.47 秒，六次均得到 Flutter 首帧、媒体就绪诊断和正常退出。[0.6.14 扫描器证据](Evidence/0.6.14/cold-start/startup-scanner.json) · [六次冷启动](Evidence/0.6.15/cold-start/wkaanig-six-fresh-starts.json) · [Media Foundation 注册流程](https://github.com/GStreamer/gstreamer/blob/1.28.9/subprojects/gst-plugins-bad/sys/mediafoundation/plugin.cpp)

标题栏增加「触控模式」，与「会话控制」和窗体三键并列。两台真机的会话实测点选触控板后焦点返回视频区，F11 全屏能从顶部唤回入口，Esc 恢复原矩形，面板打开时可最小化，之后可最大化和还原。主控 150% DPI 下，2880×1800 的源对应 2678×1674 的视频区。该轮因标记区域黑屏，未执行触控按下与端到端响应测量。[标题栏](Evidence/0.6.15/attempt-1/session-caption.png) · [触控模式](Evidence/0.6.15/attempt-1/session-touch.png) · [窗体事件](Evidence/0.6.15/attempt-1/viewer.jsonl)

主控机上的 0.6.3 中继由普通权限启动，双机经 TURN UDP 首次收到解码帧用时 1,054 ms。720p、1080p、QHD、4K 档、自定义和跟随远端源均得到请求对应的解码尺寸。分档的 30/60/120/144 fps 上限分别收到约 29.7–29.9/59.8–59.9/119.9/143.7 个缓冲每秒。4K 档受源限制解码为 2880×1800。标记区实测黑屏，动态画面与输入响应判定未通过。[档位、帧率与错误](Evidence/0.6.15/attempt-1/measurements.json) · [主控清理](Evidence/0.6.15/attempt-1/controller-stream-cleanup.json) · [WKAANIG 清理](Evidence/0.6.15/attempt-1/host-cleanup.json)

## 0.6.14 Windows 便携版

从最终 Windows x64 ZIP 在两台机器分别解包，使用普通用户、独立配置和本机 0.6.3 中继。LR2 配对及首连通过，点击至主控观测首帧 1,181 ms，应用内首帧 1,072 ms。两端诊断均报告 TURN UDP 45177 和被控 DXGI。1080p60 在 10.56 秒短样本中实际接收 59.78 fps，呈现队列及 RTP 丢包增量为 0。完整分档与半小时样本见 0.6.13 小节。[发布包校验](Evidence/0.6.14/attempt-1/archive.json) · [诊断与测量](Evidence/0.6.14/attempt-1/measurements.json)

显示器列表把当前 GameViewer 适配器的活动主屏标为「虚拟主显示器」。该机当前可采集源是 2880×1800 @144 Hz，主控 150% DPI 下实际视频区为 2678×1674。复验了触控板与直接触控入口、收起后焦点回视频区、F11 全屏和 Esc 恢复，以及标题栏最小化、最大化和还原。[显示器实拍](Evidence/0.6.14/attempt-1/session-displays.png) · [触控模式实拍](Evidence/0.6.14/attempt-1/session-touch.png) · [窗体事件](Evidence/0.6.14/attempt-1/viewer.jsonl)

主窗现在先显示，再等待 Flutter 首帧。WKAANIG 的首次自动冷启动仍发生可见窗口超时，复跑用 2.57 秒达到测试就绪。当前机器只验证了兼容 IddCx 驱动不可用时的回退界面。原生 3840×2160、扩展虚拟屏生命周期、独立的多屏 DPI 和实际 HID 触控验收还需对应设备与明确授权。双向剪贴板的隔离用例见 0.6.8，当前两台交互桌面未重放。[被控端日志](Evidence/0.6.14/attempt-1/host-session.jsonl)

普通 PowerShell 从已授权固定路径启动中继，两端无人点击 Windows 权限。清理后，两端本轮实例、临时配置、解包目录与本机测试监听均已退出或移除。主控的测试目录移入回收站。0.6.5 对照 ZIP 继续保留。[中继启动说明](../Packaging/Server/Windows/README.md) · [主控清理](Evidence/0.6.14/attempt-1/controller-cleanup.json) · [被控清理](Evidence/0.6.14/attempt-1/host-cleanup.json)

## 0.6.13 Windows 便携版

### WKAANIG 真双机采集与串流

两台 Windows 电脑从同一 ZIP 分别解包，使用普通用户及隔离配置。被控 WKAANIG 的活动源为 GameViewer 2880×1800 @144 Hz，主控经同一 LAN 上的 0.6.3 Windows 中继连接。两端确认媒体路径为 TURN UDP 45177。主控点击至观测首帧 1,203 ms，应用内首个视频 sink 帧为 1,070 ms。已解码画面出现后才开始各档统计。采集端在普通 SDR 优先使用 DXGI。插件可在不支持的输出上回退 WGC，起流未产生视频时应用也可尝试一次 WGC。此轮实测采集后端为 DXGI。[归档校验](Evidence/0.6.13/attempt-1/archive.json) · [主控事件](Evidence/0.6.13/attempt-1/viewer.jsonl) · [被控诊断](Evidence/0.6.13/attempt-1/host.stats.log) · [GStreamer 捕获后端](https://gstreamer.freedesktop.org/documentation/d3d11/d3d11screencapturesrc.html)

固定 1080p 档、1728×1080 解码尺寸及 TURN UDP 路径。0.6.12 的 WGC H.264 60 fps 上限样本为 47.97 fps。0.6.13 相同请求在 10.55 秒内为 59.83 fps。被控捕获、编码入帧及编码输出均接近 60 fps。随后在同一个 AV1 媒体代次下分别改变帧率。每档统计约 10 秒。动态测试窗有 222 个一秒样本，平均 141.92 次 Present/秒。[WGC 对照](Evidence/0.6.12/attempt-2/measurements.json) · [DXGI 测量](Evidence/0.6.13/attempt-1/measurements.json) · [动态窗 Present](Evidence/0.6.13/attempt-1/motion.csv)

| 1080p 档帧率上限 | 实际接收 | 应用内确认时间 |
| ---: | ---: | ---: |
| 30 | 29.78 fps | 148 ms |
| 60 | 59.75 fps | 75 ms |
| 120 | 119.07 fps | 76 ms |
| 144 | 143.98 fps | 40 ms |
| 返回 30 | 29.87 fps | 40 ms |

144 Hz 源的 240 档显示「超出屏幕刷新率」并禁用。阶段统计所记录的呈现队列和 RTP 丢包增量均为 0。这些计数衡量捕获、编码、解码和送入呈现的缓冲区，独立的画面更新率与输入至屏幕延时未测。

| 固定 30 帧上限的档位 | 解码尺寸 | 实际接收 | 应用内提交到新画面 |
| --- | --- | ---: | ---: |
| 720p | 1152×720 | 29.59 fps | 76 ms |
| 1080p | 1728×1080 | 29.67 fps | 112 ms |
| 2K QHD | 2304×1440 | 29.87 fps | 1,127 ms |
| 4K | 2880×1800 | 29.88 fps | 147 ms |
| 自定义 | 1600×1000 | 29.87 fps | 80 ms |
| 跟随远端屏幕 | 2880×1800 | 29.79 fps | 147 ms |

QHD 从 H.264 切 AV1，控制连接计数全程为 1。其他尺寸和帧率变化保留媒体代次。4K 档以被控源的像素为上限。原生 3840×2160 和签名 IddCx 扩展屏创建、采集及回收需独立获授权的显示环境。

### 会话控件、权限与清理

150% DPI 下，2880×1800 被控活动源按主控工作区等比得到 2678×1674 视频区。标题栏含会话控制和窗口三键。会话控制首屏可以打开「触控模式」，选中触控板后测得焦点回到视频 HWND，随后切回直接触控。实体触屏手势待有触屏设备。首轮显示器复验脚本把「完成」误填为「关闭」，全屏步骤随该断言跳过。[顶栏实拍](Evidence/0.6.13/attempt-1/session-caption.png) · [会话控制实拍](Evidence/0.6.13/attempt-1/session-controls.png) · [触控模式实拍](Evidence/0.6.13/attempt-1/session-touch.png)

同一 ZIP 补测通过 F11 全屏、Esc 恢复原窗口矩形、控制面板打开时的最小化，以及标题栏最大化和还原。显示器面板列出当前显示源及兼容驱动不可用的说明。被控机发送 125,000 字节文件，主控反向发送 138,000 字节文件并在被控端覆盖先前测试文件。两端落盘文件的 SHA-256 与发送端一致。第二轮未进入长测，原因是自动化 shell 缺少 `COMPUTERNAME`，脚本定位了错误的管理按钮。[双向文件与窗体原始事件](Evidence/0.6.13/attempt-2/viewer.jsonl) · [显示器实拍](Evidence/0.6.13/attempt-2/session-displays.png) · [被控端清理](Evidence/0.6.13/attempt-2/host-cleanup.json)

按 Windows 实际机器名定位设备后，标题栏关闭键结束当前会话。开启直接访问后的回连耗时 487 ms，应用内首帧 414 ms，被控端未再次要求确认。该轮在默认 600 秒凭据的提前续期时建立新代次，日志记录 08:15:15Z 重建、08:15:16Z 恢复 1728×1080。原长测脚本将换代视为停止条件，约 9 分钟结束测量。随后撤销使主控回到信任失效状态，被控端移除测试设备。[授权、撤销和提前结束事件](Evidence/0.6.13/attempt-3/viewer.jsonl) · [续期原始诊断](Evidence/0.6.13/attempt-3/viewer.stats.log) · [主控清理](Evidence/0.6.13/attempt-3/controller-cleanup.json)

### 30 分钟 1080p60 与中继续期

同一 0.6.13 ZIP、0.6.3 Windows 中继及 WKAANIG 环境。自动保持原会话窗 1,803.03 秒，1728×1080 @60 上限，经 TURN UDP 45177。接收 107,299 帧，平均 59.51 fps，340 个同代次窗口中位 59.76 fps。平均 RTP 码率 1.83 Mbps，收到帧的呈现队列丢弃与 RTP 丢包记录均为 0。动态窗前四个五分钟区间约 142 次 Present/秒，最后约五分钟降至 3.80 次/秒，因此该轮验证了半小时会话和送帧连续性，整段高变化画面的持续压力需另测。[长测聚合](Evidence/0.6.13/attempt-4/measurements.json) · [动态窗时序](Evidence/0.6.13/attempt-4/motion.csv)

凭据续期在约第 541、1,082、1,623 秒建立新媒体代次与控制连接。每次重建和恢复出帧分别位于相邻的 UTC 秒级日志，无需重新确认，原窗口句柄保持有效。末段核验被控端未进入授权确认，随后撤销并清除本轮信任。主控从发出撤销步骤到观测两端退出用时 981 ms。两端的临时程序、配置与监听已回收。[长测事件](Evidence/0.6.13/attempt-4/viewer.jsonl) · [主控原始诊断](Evidence/0.6.13/attempt-4/viewer.stats.log) · [被控端原始诊断](Evidence/0.6.13/attempt-4/host.stats.log) · [主控清理](Evidence/0.6.13/attempt-4/controller-cleanup.json) · [被控清理](Evidence/0.6.13/attempt-4/host-cleanup.json)

用 `Run-Server.ps1` 和已授权的固定路径启动，无需管理员 PowerShell。配对授权由脚本核验两端隔离证书后点击，Windows Security 窗口只观察。被控端首次启动未出现可见窗，自动重试后继续。两台测试机的本轮进程、解包、配置及临时监听都已回收。主控临时目录移入回收站。[被控事件](Evidence/0.6.13/attempt-1/host-session.jsonl) · [两端权限观测](Evidence/0.6.13/attempt-1/environment.json) · [主控清理](Evidence/0.6.13/attempt-1/controller-cleanup.json) · [被控清理](Evidence/0.6.13/attempt-1/host-cleanup.json)

源代码补查修正 Hub 的系统 Argon2 条件分支在符号改名后遗留的旧名字，并统一 Hub 缓冲长度辅助函数的命名。系统 Argon2 和 OpenSSL 两个分支分别通过 C++20 语法编译，Windows Hub Release 完成链接。源代码包含该修正，保留双机实测的 0.6.3 Windows 中继 ZIP 供复查。[Windows Hub 构建](Evidence/0.6.13/hub-pascalcase-build.log)

## 0.6.12 Windows 便携版

### WKAANIG 真双机经 TURN UDP

两台电脑分别解包，使用普通用户及隔离配置。主控有线接入，被控 WKAANIG 走 WLAN，活动源为 GameViewer 的 2880×1800 @144 Hz。0.6.3 Windows 中继监听自定义 UDP 45177，两端诊断确认媒体走该端口。点击至主控观测首帧 1,261 ms，应用内首个视频 sink 帧为 1,172 ms。只有一次认证控制连接。0.6.11 的 TURN TLS 样本含一次自动重试，点击至观测首帧为 4,841 ms。两轮配置有差异，各为单次样本。[主控事件](Evidence/0.6.12/attempt-2/viewer.jsonl) · [被控事件](Evidence/0.6.12/attempt-2/host-session.jsonl)

| 档位与上限 | 解码尺寸 | 实际接收 | 应用内提交到新画面 |
| --- | --- | ---: | ---: |
| 1080p · 60 | 1728×1080 | 47.97 fps | 首帧 |
| 2K QHD · 30 | 2304×1440 | 30.06 fps | 1,052 ms |
| 4K · 30 | 2880×1800 | 29.96 fps | 146 ms |
| 自定义 · 30 | 1600×1000 | 29.96 fps | 148 ms |
| 跟随远端屏幕 · 30 | 2880×1800 | 样本窗口不足 | 111 ms |

QHD 从 H.264 切到 AV1。4K、自定义、跟随屏幕保持同一 AV1 媒体代次。每次确认后仍为一条控制连接。有效稳态样本的主控呈现队列丢帧增量均为 0。1080p60 的被控采集、编码器入帧和编码输出同为约 47.96 fps。同期动态测试窗平均约 142.64 次 Present/秒，采集是这段链路首先低于目标的阶段。4K 档由源尺寸限制，原生 3840×2160 需相应显示源。跟随屏幕的早期自动化样本混入上一轮 4K 记录，表中仅保留新画面确认时间。[分阶段统计](Evidence/0.6.12/attempt-2/measurements.json) · [被控原始帧计数](Evidence/0.6.12/attempt-2/host.stats.log) · [动态窗 Present](Evidence/0.6.12/attempt-2/motion.csv)

首轮因被控配对确认超时结束。另做的独立采集探针中，WGC 三档超时，DXGI 在 30、60、120 档约送出 30、60、121 个缓冲/秒。探针运行时动态测试窗尚未启动，不能由此确认每个缓冲的画面都在变化。第二轮脚本在核对隔离证书后自动确认，被控客户端首次窗口可见性等待超时，原参数第二次启动成功。[首轮现场](Evidence/0.6.12/attempt-1/measurements.json) · [第二轮启动事件](Evidence/0.6.12/attempt-2/host-session.jsonl)

### 中继与归档

`Run-Server.ps1` 在已授权路径启动两项服务并在退出信号后回收。被控端正在串流时无 TCP 监听，有一个绑定到 LAN 地址的 ICE UDP 端口。桌面同时存在 Windows Security 窗口，未取得可归因到该 UDP 端口的弹窗内容。整轮无人点击 Windows 授权。客户端和服务端 ZIP 已比对校验值及 CRC，实测的中继二进制与启动脚本和 ZIP 一致。两端本轮测试进程和端口余额为零，主控的两处临时目录移入回收站，早期两处 0.6.5 夹具原路径继续为空。[被控 socket 与窗口观测](Evidence/0.6.12/attempt-2/environment.json) · [包校验](Evidence/0.6.12/attempt-2/archive.json) · [被控清理](Evidence/0.6.12/attempt-2/host-cleanup.json) · [主控清理](Evidence/0.6.12/attempt-2/controller-cleanup.json)

## 0.6.11 Windows 便携版

### WKAANIG 实机复验

两台电脑用最终 0.6.11 ZIP 的独立解包客户端，经本机 TURN TLS 完成 LR2 配对和首次控制。主控观测首帧用时 4,841 ms，客户端首帧计时 4,686 ms，包含一次自动重试。两端继续使用原有 UU/GameViewer 显示环境。被控端以活动的 2880×1800 显示源采集。主控视频区按 2880×1728 工作区缩为 2678×1674。[主控事件](Evidence/0.6.11/viewer.jsonl) · [被控环境](Evidence/0.6.11/environment.json)

TURN TLS 的自动档以 30 fps 上限开始。复验中的 10.673 秒窗口采集和接收均为 29.98 fps，呈现队列丢帧增量为零。解码从初始 1728×1080 下调到 1152×720，再到 864×540。画质随网络调整时窗口尺寸保持不变。0.6.10 双机的 4K 档和 60 fps 以上结果仍低于目标。本轮自动档使用短样本验收，原生 60 fps 长测仍需合适的实际显示源。[主控诊断](Evidence/0.6.11/viewer.stats.log) · [被控诊断](Evidence/0.6.11/host.stats.log) · [被控动态窗 Present](Evidence/0.6.11/motion.csv)

「会话控制」首屏可直接打开触控模式。实测点选触控板、回到首屏核对当前模式，再切回直接触控。实体触屏的点按、拖动和双指手势还需触屏设备。[首屏实拍](Evidence/0.6.11/controls-first-page.png) · [触控模式](Evidence/0.6.11/touch-mode.png) · [触控板已启用](Evidence/0.6.11/controls-trackpad.png)

### 中继启动与清理

Windows 0.6.2 中继包新增 `Run-Server.ps1`，普通用户可同时运行 Hub 和 TURN。复验使用已授权的同一路径，已有的四条中继程序规则数量保持一致。`-StopFile` 触发后前台监督器以退出码 0 结束，两端事后核对本轮实例、临时目录及测试监听均已回收。系统仍保留此前两处临时程序路径的八条防火墙规则，规则清理需管理员授权。[启动说明](../Packaging/Server/Windows/README.md) · [启动前规则](Evidence/0.6.11/relay-firewall-before.json) · [退出后规则](Evidence/0.6.11/relay-firewall-after.json) · [主控清理](Evidence/0.6.11/controller-cleanup.json) · [被控清理](Evidence/0.6.11/receiver-cleanup.json)

0.6.10 被控客户端的防火墙询问已复现。0.6.11 被控端记录到连接期间出现 Windows Security 窗口，采样没有取得可确认的弹窗全文或首帧时刻的 socket 绑定。复验在保持系统防火墙设置的情况下继续出画并完成清理。首次连接仍出现约 4.8 秒出画和一次自动重试，客户端提示的具体触发点待复现定位。[时间线及 Windows Security 观测](Evidence/0.6.11/environment.json)

最终客户端和 Windows 中继 ZIP 的 CRC 与 SHA-256 已核对。客户端为 x64、`asInvoker`，零 Qt DLL。中继包中的启动脚本及两个服务二进制与实测文件逐字节一致。0.6.5 对照包继续保留。[归档校验](Evidence/0.6.11/archive.json) · [客户端构建](Evidence/0.6.11/release-0611.log) · [中继打包](Evidence/0.6.11/relay-062-verified.log)

## 0.6.10 Windows 便携版

### 默认窗口尺寸

默认先选择被控端活动的物理主屏，其次是其他物理屏。Windows 只枚举到虚拟显示器时，使用活动的虚拟显示源。首次窗口布局读取被控端源屏的像素尺寸。窗口工作区不足时按比例缩小视频区，并给标题栏留出空间。用户拖动或调整窗口后，后续画质切换保留用户设定的窗口大小。[会话窗口实现](../Src/LanRemote/Platform/Windows/Desktop.cpp) · [显示源选择](../Src/LanRemote/Platform/Windows/Runtime.cpp)

Win32 原生窗口测试在 150% DPI 通过等比初始布局、启动全屏后恢复、画质切换保留窗口尺寸以及手动调整优先。在工作区 2880×1728 的本机预检中，2880×1800 源的窗口实测外框 2678×1728，视频区 2678×1674，顶栏占 54 像素。普通窗口模式下也验证了 765×765 源按像素打开。[窗体回归](Evidence/0.6.10/before-dual/session-ui.log) · [窗口像素记录](Evidence/0.6.10/before-dual/wgc-window-probe.json)

### 双机前的回环预检

用户要求后续验收只走真实双机。以下样本采于这项变更之前，环境为主控机 Windows 11、RTX 5070 Ti、GameViewer 活动源 2880×1800 @144 Hz、150% DPI。两组测试固定其中一项参数，关闭画质自适应。统计使用到达接收端 sink 的帧计数。每档为约 3 秒的稳定短样本。[合成分辨率](Evidence/0.6.10/before-dual/quality-sizes.log) · [合成帧率](Evidence/0.6.10/before-dual/quality-rates-final.log) · [WGC 分辨率](Evidence/0.6.10/before-dual/wgc-quality-sizes.log) · [WGC 帧率](Evidence/0.6.10/before-dual/wgc-quality-rates.log)

| 30 fps 的尺寸档位 | 3840×2160 合成源的解码尺寸 | 2880×1800 WGC 的解码尺寸 |
| --- | --- | --- |
| 720p | 1280×720 | 1152×720 |
| 1080p | 1920×1080 | 1728×1080 |
| 2K QHD | 2560×1440 | 2304×1440 |
| 4K | 3840×2160 | 2880×1800 |
| 自定义 1600×1000 | 1600×900 | 1600×1000 |
| 跟随远端屏幕 | 3840×2160 | 2880×1800 |

同一 AV1 会话往返通过。WGC 各尺寸约 29.8–30.0 fps，提交到新画面确认 36–72 ms，样本内呈现队列丢帧增量为零。固定 1920×1080 的合成输入通过 15、24、25、30、50、60、90、120、144、165、180、200、240 fps，240 档实际 238.80 fps，降回 30 档后为 29.95 fps。合成源第一次测试在 240 降到 30 后停帧。修正方式是在原生帧率探针中固定测试源时钟并在下游调整采样率。[修正前探针](Evidence/0.6.10/before-dual/quality-rates.log) · [修正后探针](Evidence/0.6.10/before-dual/quality-rates-final.log)

真实桌面固定 1080p 档后实际解码为 1728×1080。15、24、25 和返回 30 fps 的样本到达对应帧率。50 至 144 fps 的请求虽能应用，该机实测接收约 48 fps。相同活动源直接接 WGC 原始帧计数探针，去掉编码、网络、解码和远控窗后，60、120、144 三档仍各约 48 fps。D3D11 动态测试窗同期约 144 次成功 Present/秒。由此把本机限制定位到该环境的 WGC 采集链路。144 Hz 源上的 240 fps 请求被拒绝，原画面继续出帧。[原始 WGC 144 档](Evidence/0.6.10/before-dual/raw-wgc-144.log) · [动态窗口 Present](Evidence/0.6.10/before-dual/capture-isolation-motion.csv) · [验收工具源](Evidence/0.6.10/motion-fixture.cpp)

### 构建与发布物

最终 Windows x64 ZIP 的 CRC、SHA-256、`asInvoker` 和零 Qt DLL 校验通过。0.6.5 对照包保留。Flutter 静态检查和 21 项测试在双机前的开发构建通过。[发行包校验](Evidence/0.6.10/archive.json) · [最终发行构建](Evidence/0.6.10/before-dual/release-build.log) · [Flutter 检查](Evidence/0.6.10/before-dual/flutter.log)

### WKAANIG 双机经本机中继

最终 ZIP 两端分别解包，以普通用户通过 LR2 配对，并经本机 TURN TLS 出画。两次点击到观测首帧分别为 4.75 与 4.37 秒，均包含初次授权与一次自动重试。被控端为 RTX 4060 Laptop、WLAN 和活动 GameViewer 显示 2880×1800 @144 Hz。主控端有线网络、RTX 5070 Ti。窗口视频区为 2678×1674，应用各档时窗口尺寸保持不变。[双机日志和窗口尺寸](Evidence/0.6.10/dual/measurements.json) · [被控环境](Evidence/0.6.10/dual/final-environment.json)

| 目标档位 | 解码尺寸 | 实际接收 | 提交到确认新画面 |
| --- | --- | ---: | ---: |
| 720p · 30 | 1152×720 | 28.05 fps | 476 ms |
| 1080p · 30 | 1728×1080 | 28.67 fps | 423 ms |
| 2K QHD · 30 | 2304×1440 | 30.13 fps | 1,707 ms |
| 4K · 30 | 2880×1800 | 18.30 fps | 931 ms |
| 1080p · 60 | 1728×1080 | 33.55 fps | 515 ms |
| 1080p · 120 | 1728×1080 | 34.02 fps | 226 ms |
| 1080p · 144 | 1728×1080 | 33.75 fps | 42 ms |

720p、1080p 维持同一 H.264 代次。切到 QHD 时切换 AV1，后续 4K 及帧率变化维持 AV1 代次，均沿用原设备信任。4K 样本采集仍约 30 fps，收到约 18 fps。1080p 的高帧率样本采集和接收都在 33 至 35 fps。表内样本各约 5 秒，呈现队列丢帧增量为零。4K 流畅度及 60 fps 以上的持续表现未通过该环境验收。双机自定义和跟随远端屏幕的完整往返仍待验证。[主控原始事件](Evidence/0.6.10/dual/final-viewer.jsonl) · [被控日志](Evidence/0.6.10/dual/final-host.log) · [被控 Present 记录](Evidence/0.6.10/dual/final-motion.csv)

本轮在被控端的远控画面中看到 Windows Security 的 LanRemote 防火墙询问，连接已显示 TURN TLS。此前协作端的进程级检查未捕捉到该窗口，因此以远控画面为准。测试完成后被控端撤销本轮信任，关闭 LanRemote 和 D3D11 动态窗并删除解包及配置。[被控清理](Evidence/0.6.10/dual/final-cleanup.json)

## 0.6.9 Windows 便携版

远控窗左侧优先显示设备名，右侧并排显示会话控制、最小化、最大化或还原和关闭。早期构建的浅色顶栏在 Windows 合成后文字和按钮几乎不可见。最终包使用不透明标题内容与 Win32 窗体命令，150% DPI 下实测浅色、500 DIP 深色窄窗、定位与点击三键、F11 往返以及关闭画质窗后把焦点交回视频 HWND。[最终浅色实拍](Evidence/0.6.9/dual-machine/WinDual-068-20261124-a1/topbar-light.png) · [最终深色窄窗实拍](Evidence/0.6.9/dual-machine/WinDual-068-20261124-a1/topbar-dark-500dip.png) · [修正前实拍](Evidence/0.6.9/dual-machine/WinDual-068-20261124-a1/caption-light-composited.png) · [操作事件](Evidence/0.6.9/dual-machine/WinDual-068-20261124-a1/viewer-events.jsonl)

### 双机直连与中继

主控端接有线网，被控端走同一 IPv4 子网的 Wi-Fi 公用配置。两端在普通用户交互桌面运行。被控端 Windows 通过 GameViewer 虚拟适配器提供 2880×1800、144 Hz、150% DPI 的活动显示。双方通过已核对 SHA-256 的 0.6.8 解包客户端做 `LR1` 配对，随后主控改用 0.6.9，原设备身份、信任和服务配置继续可读。[环境](Evidence/0.6.8/dual-machine/WinDual-068-20261124-a1/environment.json) · [0.6.8 主控事件](Evidence/0.6.8/dual-machine/WinDual-068-20261124-a1/viewer-events.jsonl) · [0.6.9 主控事件](Evidence/0.6.9/dual-machine/WinDual-068-20261124-a1/viewer-events.jsonl)

| 观测 | 实测 |
| --- | --- |
| 0.6.8 两机局域网首次连接 | 点击至观测首帧 22.788 秒，包含被控端确认 |
| 0.6.8 两机局域网已授权回连 | 20/20 出画，主控进程常驻，首帧 P95 593 ms，范围 469–601 ms |
| 0.6.8 两机 1080p 档直连长测 | 1,802.147 秒，338 个统计样本，实际解码 1728×1080，平均采集 21.08 fps、接收 21.03 fps，呈现队列丢帧增量 0 |
| 最终 0.6.9 主控连接 0.6.8 被控端，经本机 Windows 0.6.1 中继 | 已授权的两次 TURN TLS 首帧为 3.520 秒与 3.470 秒 |

长测请求上限为 60 fps 且帧率自适应开启，最后一张连接详情显示串流上限降至 30 fps。被控端同期测试窗口平均绘制 54.66 次/秒，未取得持续 60 fps 的证据。主控端在长测期间有标时的后台编译和原生回归。另一次关闭自适应的中继短测确认串流上限为 60 fps，采样时被控桌面活动较少。两个主控接口上的 DNS-SD 探针均未收到来自该被控机的响应。互联网保持连通以供当前远程协作，离线冷启动仍待验证。[全部测量](Evidence/0.6.8/dual-machine/WinDual-068-20261124-a1/measurements.json) · [长测帧计数](Evidence/0.6.8/dual-machine/WinDual-068-20261124-a1/lan-soak.stats.log) · [被控绘制计数](Evidence/0.6.8/dual-machine/WinDual-068-20261124-a1/host-motion.csv) · [长测末端连接详情](Evidence/0.6.8/dual-machine/WinDual-068-20261124-a1/lan-soak-final-details.png) · [DNS-SD 观测](Evidence/0.6.8/dual-machine/WinDual-068-20261124-a1/dns-sd-probe.json)

Windows 0.6.0 中继在该内网地址上能注册和鉴权，媒体协商超时。0.6.1 允许部署在同一私有 IPv4 的中继收发服务已分配的媒体端口。新服务在同一对电脑上完成出画，连接详情显示「自建中继 · TURN TLS」。被控端先配置服务并选「仅中继」时没有 45861、45862 监听，协作端未复现 Windows 系统权限窗。被控端撤销后两端结束串流，被控端移除信任，主控保留既有设备卡片并得到 `trust` 断开结果。[旧链路失败日志](Evidence/0.6.8/dual-machine/WinDual-068-20261124-a1/host-before-soak.stats.log) · [中继构建与测试](Evidence/0.6.9/build-relay.log) · [最终中继详情](Evidence/0.6.9/dual-machine/WinDual-068-20261124-a1/relay-details-final.png) · [被控最终诊断](Evidence/0.6.9/dual-machine/WinDual-068-20261124-a1/host-final.stats.log)

最终 ZIP 经 SHA-256、CRC、121 项包内文件及 x64 校验，客户端为 `asInvoker`，无 Qt DLL。Flutter 检查和 21 项测试通过，最终原生 CTest 7/7。双机轮次的实例、配置、解包目录及测试中继均已回收。签名 IddCx 扩展屏的真机周期、物理屏、多屏跨 DPI 和实体触控仍需对应环境。[归档校验](Evidence/0.6.9/archives.json) · [Flutter 检查](Evidence/0.6.9/build-flutter.log) · [最终原生回归](Evidence/0.6.9/native-caption-final-ctest.log) · [双机收尾](Evidence/0.6.9/dual-machine/WinDual-068-20261124-a1/closure.json)

## 0.6.8 Windows 便携版

连接详情首屏列出所选档位、实际采集和解码尺寸、实际帧率、帧率上限、RTP 码率及呈现丢帧。采集尺寸与计数来自被控端实际进入采集管线的帧。双方协商后回传采集统计，旧版仍使用原有心跳格式。[快速开始](../Apps/CrossPlatform/QuickStart.md) · [QHD 连接详情实拍](Evidence/0.6.8/pair-final/run-9576d95f31764ec6a30e7947fdc8698c/session-capture-details.png)

### 最终 ZIP 双解包

0.6.8 Windows x64 ZIP 的 CRC、SHA-256 与包内 121 项文件校验通过，程序清单使用 `asInvoker`，包内 Qt DLL 数为零。最终包用两份解包客户端和本机中继通过添加码配对、接收授权、画质往返、超规格拒绝、授权回连、撤销和进程退出。触控板模式入口从会话内打开，双向中文文件收发及覆盖保存均核对 SHA-256。[归档校验](Evidence/0.6.8/archive.json) · [全流程结果](Evidence/0.6.8/pair-final-retry/run-29afd635713047a488c97953e0632a5f/result.json) · [事件记录](Evidence/0.6.8/pair-final-retry/run-29afd635713047a488c97953e0632a5f/pair.jsonl)

| 观测 | 0.6.5 对照 | 0.6.8 最终包 |
| --- | ---: | ---: |
| 点击连接到脚本观测到首帧，含被控端确认 | 5,251 ms | 4,115 ms |
| 客户端记录的首个视频 sink 帧 | 5,188 ms | 4,013 ms |
| 提交 720p 到新尺寸帧 | — | 216 ms，1152×720 |
| 提交返回 1080p 到新尺寸帧 | — | 215 ms，1728×1080 |
| 提交 H.264 → AV1 QHD 到新尺寸帧 | — | 1,297 ms，2304×1440 |
| 提交 AV1 QHD → 4K 档到新尺寸帧 | — | 294 ms，2880×1800 |
| 已授权重连到脚本观测到首帧 | — | 3,456 ms |
| 撤销到观测两端退出会话且移除信任 | 1,515 ms | 383 ms |

画质切换计时使用客户端的 `video_change_ms`。720p 与 1080p 往返保留 H.264 媒体代次，QHD 与 4K 档保留 AV1 媒体代次。认证控制连接计数在各次切换前后均为 2。4K 档按源尺寸出画，8K 被拒后继续接收 2880×1800。已授权重连的客户端首帧计时为 3,312 ms。表内均为单轮样本。[0.6.5 事件记录](Evidence/0.6.6/baseline-0.6.5/pair.jsonl) · [0.6.8 主控统计](Evidence/0.6.8/pair-final-retry/run-29afd635713047a488c97953e0632a5f/viewer.stats.log)

- 先用 0.6.5 主控连接 0.6.8 被控端并出画，再升级主控。两次启动复用同一隔离配置，设备身份、信任、默认画质和自建服务配置继续可读。[升级报告](Evidence/0.6.8/upgrade-final/run-a7f6fec2072c44158464594ca8622532/result.json) · [升级事件](Evidence/0.6.8/upgrade-final/run-a7f6fec2072c44158464594ca8622532/pair.jsonl)
- 实拍覆盖浅色首启、深色设置、500 DIP 长中文与配对。快捷键和启动偏好经过重启复验。会话可打开画质与显示器入口，驱动缺失时显示原因及已有显示源。[外观报告](Evidence/0.6.8/appearance-final/run-e2ba999488754eeea02451021a0cf2e1/result.json) · [浅色首页](Evidence/0.6.8/appearance-final/run-e2ba999488754eeea02451021a0cf2e1/devices-light.png) · [深色设置](Evidence/0.6.8/appearance-final/run-e2ba999488754eeea02451021a0cf2e1/window-settings-dark.png) · [窄窗长中文](Evidence/0.6.8/appearance-final/run-e2ba999488754eeea02451021a0cf2e1/device-long-label.png) · [QHD 预览](Evidence/0.6.8/pair-final-retry/run-29afd635713047a488c97953e0632a5f/session-qhd-preview.png) · [显示器入口](Evidence/0.6.8/pair-final-retry/run-29afd635713047a488c97953e0632a5f/session-display.png)

### 画质恢复与撤销

- 原生 CTest 7/7，Flutter 静态检查及 21 项测试通过。强制被控端在预检通过后启动新媒体失败，主控沿用同一条认证连接恢复 H.264、原显示源、策略和输入。H.264 切 AV1 的故障夹具从提交到恢复样本为 1,395 ms。H.264 和 AV1 同编码尺寸往返另有独立探针。[原生测试](Evidence/0.6.8/native/build-revocation.log) · [Flutter 构建与测试](Evidence/0.6.8/build.log) · [跨编码失败夹具](Evidence/0.6.8/native/av1-rollback-final.log) · [H.264 热切](Evidence/0.6.8/native/live-h264.log) · [AV1 热切](Evidence/0.6.8/native/live-av1-qhd.log)
- 一次扩展屏夹具在撤销后复现了主控继续尝试恢复的问题。修正后，被控端先释放输入并禁用权限，再在当前认证连接发送撤销结果。扩展屏用例连续四轮通过，包含断线回到默认屏、按会话回收租约和撤销。剪贴板仍通过隔离夹具验证双向 Unicode 与重连权限重置。[修正前失败](Evidence/0.6.8/native/build-final.log) · [四轮复测](Evidence/0.6.8/native/extension-revocation-repeat.log) · [剪贴板回归](Evidence/0.6.8/native/workspace.log)
- 原生 HWND 探针在 150% DPI 下验证 500 DIP 布局、全屏唤回、恢复窗体、面板释放按键，以及远控窗体取得焦点后交给视频 HWND。解包全流程复测关闭画质面板三次，系统文件选择器占据前台，三次均记录 `EXTERNAL_FOREGROUND`。解包环境的真实键盘前台交还仍待复验。[会话窗探针](Evidence/0.6.8/native/session-ui-final.log) · [包级焦点记录](Evidence/0.6.8/pair-final-retry/run-29afd635713047a488c97953e0632a5f/pair.jsonl) · [Win32 焦点语义](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setfocus)

### 同机 WGC 样本

Windows 11 x64 26300.9974、普通用户、150% DPI、RTX 5070 Ti 驱动 32.0.16.2114。两份便携客户端通过 127.0.0.1 的 0.6.0 服务使用 TURN TLS。活动采集模式为 2880×1800、144 Hz，与 Windows 中 GameViewer Virtual Display Adapter 15.6.5.199 报告的当前模式一致。QHD 请求 2560×1440，解码结果为 2304×1440。[归档校验](Evidence/0.6.8/archive.json) · [最终包原始统计](Evidence/0.6.8/pair-final/run-9576d95f31764ec6a30e7947fdc8698c/viewer.stats.log)

| QHD 观察窗口 | 计数区间 | 平均采集帧率 | 平均接收帧率 | 呈现丢帧增量 |
| --- | ---: | ---: | ---: | ---: |
| 日常桌面变化 | 15.992 秒 | 22.51 fps | 22.51 fps | 0 |
| 额外重绘一扇测试进程自有的窗口 | 16.276 秒 | 19.91 fps | 19.97 fps | 0 |

使用首尾累积计数和单调时钟计算平均帧率。0.6.7 的两轮复测只有瞬时读数，其中静置一轮为 1.3–5.3 fps，另一轮加测试窗口后为 2.7–6.7 fps。新包的两个计数窗口内，采集和接收差异很小。各轮桌面内容和显示驱动实际交付的帧不同，仍缺少受控双机数据来判定速度变化和持续帧率。[0.6.7 静置原始记录](Evidence/0.6.8/baseline-0.6.7/run-ece5ff1ce9d9483b92432f6ef9733fbf/pair.jsonl) · [0.6.7 重绘原始记录](Evidence/0.6.8/baseline-motion/run-71274fec3e894c52b66043123d021efd/pair.jsonl) · [采样汇总](Evidence/0.6.8/measurements.json)

性能轮于 QHD 采样和 4K 出画后遇到验收脚本读取诊断日志的共享冲突，已改为允许并发写入且只读取完整行。最终 ZIP 由同一 SHA-256 的独立回归补齐配对至撤销的全流程。[性能轮日志](Evidence/0.6.8/pair-final/run-9576d95f31764ec6a30e7947fdc8698c/pair.jsonl) · [全流程结果](Evidence/0.6.8/pair-final-retry/run-29afd635713047a488c97953e0632a5f/result.json)

### 仍需的实机环境

日用判断还需要两台 Windows 真机验证离线发现、LAN 直连、首帧 P95、30 分钟 1080p60 SDR、双向剪贴板和真实键盘焦点。虚拟屏仍需明确授权的独立签名 IddCx 环境，验证新增屏枚举、拖入应用、采集与控制、切回物理屏及异常退出回收。实际 125% 和 200% DPI、多屏拖动、实体触控、原生 8K、高刷与 HDR 继续待验。替换显示方案排在扩展屏实测之后。源码以本地 ZIP 交付，项目许可证待选定。

本轮九次包级验收的临时进程、中继、配置和解包副本均已回收。[清理记录](Evidence/0.6.8/cleanup.txt)

## 0.6.7 Windows 便携版

0.6.7 的 Windows x64 ZIP 通过 CRC、SHA-256 和 121 项包内文件校验。PE 清单要求 `asInvoker`，包内 Qt DLL 数为零。0.6.5 ZIP 同轮复核，作为配对、延迟和配置兼容的对照。[归档校验](Evidence/0.6.7/archive.json) · [构建与 Flutter 21 项测试](Evidence/0.6.7/build.log) · [最终打包](Evidence/0.6.7/package-final.log)

### 最终 ZIP 同机回环

Windows 11 x64 26300.9974、150% DPI、RTX 5070 Ti，使用普通用户桌面。两份客户端分别解包，使用隔离用户配置和 127.0.0.1 的 0.6.0 自建中继。WGC 采集当前活动显示目标，Windows 枚举为 2880×1800、144 Hz。包级流程通过配对确认、会话出画、常用画质往返、超规格提示、授权回连、双向中文文件、覆盖保存及撤销。文件收发分别比对 SHA-256。切到触控板模式后面板收起并回到会话。[双解包结果](Evidence/0.6.7/pair/run-26f67834e0a44e969fd01994eb5f8e2d/result.json) · [操作记录](Evidence/0.6.7/pair/run-26f67834e0a44e969fd01994eb5f8e2d/pair.jsonl)

| 观测 | 0.6.5 对照 | 0.6.7 最终包 |
| --- | --- | --- |
| 点击连接到首个视频 sink 帧，含确认 | 5,188 ms | 3,883 ms |
| 720p，30 帧/秒上限 | 1152×720，29.3 fps | 178 ms，1152×720，33.3 fps |
| 返回 1080p | — | 215 ms，1728×1080，23.9 fps |
| H.264 切至 AV1 QHD | — | 1,221 ms，2304×1440，9.8 fps |
| AV1 QHD 切至 4K 档 | — | 215 ms，2880×1800，25.7 fps |
| 已授权断开后重新连接到首帧 | — | 3,228 ms |
| 撤销到两端结束会话并移除信任 | 1,515 ms | 857 ms |

720p ↔ 1080p 在媒体代次 2 内完成，切到 AV1 后 QHD → 4K 保持媒体代次 3。H.264 到 AV1 的切换使用已有认证连接。8K 请求被拒后，代次 3 继续接收 2880×1800。表中主动切换的计时从提交到观测新帧，实际帧率和码率来自对应时点的媒体统计。0.6.7 各样本的呈现丢帧计数为 0。上述为单轮点样本，QHD 本轮仅 9.8 fps，持续帧率、首帧 P95 和长期日用表现待实机验证。[0.6.5 原始记录](Evidence/0.6.6/baseline-0.6.5/pair.jsonl) · [0.6.7 主控统计](Evidence/0.6.7/pair/run-26f67834e0a44e969fd01994eb5f8e2d/viewer.stats.log) · [被控统计](Evidence/0.6.7/pair/run-26f67834e0a44e969fd01994eb5f8e2d/host.stats.log)

- 实拍覆盖浅色首启、深色设置、500 DIP 本机接收和配对、长中文备注、远控标题栏及画质和显示器工具窗。缺少可用 IddCx 驱动时仍能查看当前显示目标和原因。窗口启动偏好和快捷键重启后保留。[浅色首页](Evidence/0.6.7/appearance/run-f7adaf075b0a401d9f45d0141d8a764b/devices-light.png) · [窄窗长备注](Evidence/0.6.7/appearance/run-f7adaf075b0a401d9f45d0141d8a764b/device-long-label.png) · [会话标题栏](Evidence/0.6.7/pair/run-26f67834e0a44e969fd01994eb5f8e2d/session-caption.png) · [QHD 预览](Evidence/0.6.7/pair/run-26f67834e0a44e969fd01994eb5f8e2d/session-qhd-preview.png) · [显示器](Evidence/0.6.7/pair/run-26f67834e0a44e969fd01994eb5f8e2d/session-display.png)
- 0.6.5 配对后在同一隔离配置升级到 0.6.7，身份、信任、默认画质和自建服务设置继续可读，已有设备重新出画。最终包反复打开和关闭画质窗口，连续三次焦点均交回视频 HWND。[升级结果](Evidence/0.6.7/upgrade/run-a2da05ac9d6d4520a4eb7acd1ebc0056/result.json) · [升级操作记录](Evidence/0.6.7/upgrade/run-a2da05ac9d6d4520a4eb7acd1ebc0056/pair.jsonl)

### 合成夹具和源码回归

- 显示扩展租约通过认证信令走完 QHD 拒绝、4K 创建、选择、切回物理屏样本、显式删除。被选中的竖屏租约在连接中断后回收，2,972 ms 恢复默认屏和输入。撤销回收最后一块夹具屏。Widget 验证了试过的尺寸和刷新率反馈，未试组合显示「创建时确认」。使用真机驱动时，运行时用 Windows 的适配器 LUID 和目标 ID 确认租约，查询实际模式，等待扩展出现在枚举中后才确认创建。[生命周期测试](Evidence/0.6.7/native/workspace-extensions.log) · [原生构建与 CTest 6/6](Evidence/0.6.7/native/build-winui-ctest.log)
- 原生窗口探针验证 500 DIP、全屏鼠标唤回、F11 恢复、打开面板释放远端按键和关闭后交回输入。剪贴板夹具验证双向授权、Unicode 和重连后的权限重置。触控核心测试覆盖点按、拖动、双指滚动和中断。H.264 和 AV1 合成视频验证尺寸往返、超规格拒绝后继续转发输入。[远控窗实测](Evidence/0.6.7/native/session-ui.log) · [剪贴板](Evidence/0.6.7/native/workspace.log) · [H.264](Evidence/0.6.7/native/live-h264.log) · [AV1](Evidence/0.6.7/native/live-av1-qhd.log)
- 旧 WinUI、GTK Runner、原生测试与工具脚本继续按符号迁移 PascalCase。WinUI 使用 MSBuild 完成构建，GTK Runner 使用 WSL 的 C++20 编译器检查，Go 测试夹具完成构建。已有序列化字段和平台入口沿用各自契约。[项目指令](../AGENTS.md) · [源码验证记录](Evidence/0.6.7/source-checks.txt)
- 独立 Hub 协议回归在已发布的 0.6.0 和修正前的源码构建中各有两次提前 EOF。源码在发送终止帧后显式关闭发送方向，再关闭套接字。修正后同一协议探针连续六轮通过。上面的客户端回环使用原有 0.6.0 服务 ZIP。[旧版与修正前记录](Evidence/0.6.7/native/hub-comparison.log) · [修正后记录](Evidence/0.6.7/native/hub-shutdown.log) · [Windows 套接字关闭](https://learn.microsoft.com/en-us/windows/win32/winsock/graceful-shutdown-linger-options-and-socket-closure-2)

### 仍需的实机环境

| 项目 | 环境与验收内容 |
| --- | --- |
| 附近发现和长会话 | 两台 Windows 真机，验证有线与 Wi-Fi、离线冷启动发现、LR1 配对、重复首帧及 30 分钟持续帧率和掉帧。 |
| IddCx 扩展屏 | 独立且明确授权的 Windows 测试机及兼容的签名驱动。验证实际新增 Windows 显示器、拖入应用、采集与点击、切回、删除和异常退出回收。扩展屏实测通过后进入替换显示方案。 |
| DPI 和实体硬件 | 多屏及 125% 和 200% 缩放、实体触屏、原生 8K、高刷和两端 HDR。 |

本版本通过当前同机环境的主要流程回归。长期日用目标仍需上表实测。本轮解包副本、试验配置、中继、原生夹具和临时工具目录均已回收。源码以本地 ZIP 交付，项目许可证待确定。[清理记录](Evidence/0.6.7/cleanup.txt)

## 0.6.6 Windows 便携版

0.6.6 已通过 Windows x64 便携包校验和同机回环走查。测试在 Windows 11 26300.9974、150% DPI、RTX 5070 Ti（32.0.16.2114）和标准用户桌面运行。两份客户端由同一个 ZIP 分别解包，使用隔离用户配置和 127.0.0.1 自建中继。WGC 采集的是本机 UU 会话的活动显示目标，Windows 报告该目标为 2880×1800、144 Hz。发布包校验了 121 项文件，PE 为 x64，清单要求 `asInvoker`，包内没有 Qt DLL。[归档校验](Evidence/0.6.6/archive.json) · [双解包结果](Evidence/0.6.6/pair/result.json)

### 同机回环与 0.6.5 对照

| 事件 | 0.6.5 正式包 | 0.6.6 正式包 |
| --- | --- | --- |
| 点击连接到首个 sink 帧，包含被控端确认 | 5,188 ms | 3,919 ms |
| 720p，30 帧/秒上限 | 1152×720，29.3 fps，呈现丢帧 0 | 178 ms 出新尺寸，1152×720，31.9 fps，呈现丢帧 0 |
| 返回 1080p，同一媒体代次 | — | 181 ms，1728×1080，28.0 fps，呈现丢帧 0 |
| 从 H.264 切到 AV1 QHD | — | 1,166 ms，2304×1440，22.1 fps，呈现丢帧 0。沿用已认证控制连接 |
| AV1 QHD 切到 4K 档，同一媒体代次 | — | 250 ms，2880×1800，23.9 fps，呈现丢帧 0 |
| 已授权断开后点连接到首个 sink 帧 | — | 3,275 ms |
| 撤销到观察两端空闲及信任条目消失 | 1,515 ms | 848 ms |

表中是各包单轮实测。首帧和画质切换使用客户端诊断的单调时钟，撤销用脚本的观察时钟。帧率和丢帧来自对应时点的呈现统计。当前样本无法判定点击到首帧的 P95 或持续 60 fps。[0.6.5 原始记录](Evidence/0.6.6/baseline-0.6.5/pair.jsonl) · [0.6.6 原始记录](Evidence/0.6.6/pair/pair.jsonl) · [0.6.6 主控统计](Evidence/0.6.6/pair/viewer.stats.log) · [被控统计](Evidence/0.6.6/pair/host.stats.log)

- 双解包走查通过首次配对、被控端确认、出画、720p 和 1080p 往返、QHD 和 4K、8K 原生来源要求、授权回连和即时撤销。8K 被拒后沿用原代次接收 2880×1800。中文文件双向传输按 SHA-256 比对，其中一侧覆盖了已有文件。两端均正常退出，中继和试验目录已回收。[双解包结果](Evidence/0.6.6/pair/result.json) · [画质实拍](Evidence/0.6.6/pair/session-qhd-preview.png)
- 升级走查由 0.6.5 主控完成配对，再在同一隔离配置下启动 0.6.6。新版本保留了身份、信任、画质设置和服务配置文件，显示已有设备并连通。升级轮中三次关闭会话画质工具，Windows 焦点均回到视频 HWND，且工具打开时远控窗保留启用状态。[升级记录](Evidence/0.6.6/upgrade/pair.jsonl) · [升级结果](Evidence/0.6.6/upgrade/result.json)
- 原生探针通过 500 DIP、全屏入口收起与鼠标唤回、F11、键盘焦点交回、打开面板释放远端按键、收起后转发输入和故障恢复。隔离剪贴板验证了授权前双向拒绝、Unicode 文本双向可用和重连后权限重置。两个合成显示目标间往返通过。真实 WGC 探针中 H.264 和 AV1 在拒绝超规格后仍转发相对指针输入。[会话窗口](Evidence/0.6.6/native/session-ui.log) · [剪贴板与合成显示器](Evidence/0.6.6/native/workspace.log) · [H.264](Evidence/0.6.6/native/live-h264.log) · [AV1](Evidence/0.6.6/native/live-av1-qhd.log)
- 实拍检查浅色首次启动、深色设置、500 DIP 接收与配对、长中文设备备注、远控标题栏和显示器工具窗。长备注在窄窗截断时保留连接和菜单入口，辅助功能树仍提供完整名称。选中「记住上次状态」和 F8 控制面板快捷键，重启后两项设置仍可读取。显示器页报告兼容驱动不可用，保留已枚举的当前显示目标。Flutter 静态检查、20 项测试及 CTest 5/5 通过。[浅色首页](Evidence/0.6.6/appearance/devices-light.png) · [窄窗长备注](Evidence/0.6.6/appearance/device-long-label.png) · [重启后设置](Evidence/0.6.6/appearance/window-settings-restored.png) · [远控标题栏](Evidence/0.6.6/pair/session-caption.png) · [显示器实拍](Evidence/0.6.6/pair/session-display.png) · [CTest](Evidence/0.6.6/native/build-ctest.log) · [最终构建](Evidence/0.6.6/build.log)
- PascalCase 规则已写入项目指令。Dart 工作区、C++ 核心、信令、媒体、Windows 平台和 Flutter Runner 按模块迁移。便携 Linux 主控核心也已迁移，GTK 调用点通过 WSL GNU C++ 语法检查。旧 WinUI 入口通过重新构建，Hub 通过 Windows 协议回归，TURN 通过 Windows 测试与 Linux 交叉构建。旧 WinUI、GTK Runner 和部分工具脚本仍有原命名。[项目指令](../AGENTS.md) · [源码验证记录](Evidence/0.6.6/source-checks.txt)

### 实机验收所需条件

| 项目 | 所需环境与验收内容 |
| --- | --- |
| 两台 Windows 真机 | 同一有线或 Wi-Fi 子网，断外网冷启动后验证附近发现、LR1 配对和直接连接。用持续变化的画面测长会话、实际帧率、掉帧和多轮首帧。 |
| 扩展虚拟屏 | 在独立、已授权的 Windows 上准备兼容的 SudoVDA IddCx 适配器。逐项验证创建后的 Windows 枚举、真实应用拖入、正确采集与输入、切回及删除，还需验证断线、撤销和异常退出后的回收。扩展屏实测后再处理替换显示。 |
| 显示与外设 | 需要实际 125% 和 200% 缩放、多屏拖动、实体触屏、原生 8K、高刷与两端 HDR 硬件。144 Hz 源的枚举结果只用于画质预检，本轮没有测量 120/144 fps 持续出画。 |

本轮回环可以复测常用流程。两台真机、扩展屏、长期稳定性和硬件覆盖仍需现场验收，日用产品目标保留待验结论。测试全程使用普通用户并保留 UU。早先一份独立生成的测试身份目录清理被工具审批拦截，路径为 `out/Takeover-065/prepare/run-20c01eadb3f74d38a0edb59306a2c273/TEST-hub-identities`。上述正式验收各轮的临时资源均已回收。

## 0.6.5 Windows 画质保护、触控与测试权限

- 在 0.6.4 解包客户端上复现了切换到 8K 后的断线。旧版先切换到 AV1 并结束当前媒体会话，随后在非原生 8K 显示源上拒绝该请求，下一次回退已无法使用之前的授权。0.6.5 在活动会话上查询能力，校验通过才切换编码或显示源，失败时保留已确认的画质和授权。实际新尺寸收到帧后才提交热切结果。[旧包复现](Evidence/0.6.5/065-regression-baseline.json)
- Windows 11 x64、RTX 5070 Ti 同机回环的 H.264、AV1 和真实 WGC 路径都完成降档、升档以及拒绝不可用的 8K 和虚拟屏。拒绝后仍在同一代次出画，收到相对指针事件。指定的中断随后恢复键鼠，撤销结束会话。[H.264](Evidence/0.6.5/live-h264.log) · [AV1](Evidence/0.6.5/live-av1.log) · [WGC 桌面](Evidence/0.6.5/wgc-h264.log)
- Windows 会话的「操作 → 触控模式」提供直接触控与触控板。核心测试覆盖黑边、DPI、点击与拖动顺序、双指滚动、右键和取消后的晚到事件。相对移动经过实际 WebRTC 输入通道。触屏硬件手势和移动端客户端另行验收。[会话控件探针](Evidence/0.6.5/session-ui.log)
- 最终 ZIP 以普通用户运行，内嵌清单为 `asInvoker`。两个解包实例通过回环自建服务和「仅中继」配对，接收端的局域网信令、配对监听为零。测试路径在 Windows 防火墙活动存储中的记录为 0 → 0。[清单](Evidence/0.6.5/runner.manifest) · [权限记录](Evidence/0.6.5/windows-privileges.json)
- 解包双端验收完成 720p／30 帧同代次切换、画质窗三次焦点交接、触控模式选择、双向中文文件及覆盖、撤销和进程退出。候选包曾在 TURN TLS 撤销时卡在被控端清理。最终包先请求 WebRTC 释放中继分配，保留桥接处理该请求，再关闭桥接和媒体资源。真桌面原生回环人为断线后的恢复样本为 2,817 ms。最终包撤销操作到观察两端空闲约 665 ms。[触控实拍](Evidence/0.6.5/session-touch.png) · [候选包回归](Evidence/0.6.5/relay-revocation-regression.json) · [真桌面 TURN TLS](Evidence/0.6.5/relay-tls-wgc.log) · [最终解包记录](Evidence/0.6.5/result.json)
- Flutter 静态检查和 19 项测试、C++ CTest 5/5、ZIP CRC 与 121 项文件哈希通过。解包验收的进程、临时配置和文件已回收。工具审批拦截了对单独原生中继探针目录 `out/LR-065-relay-baseline` 的清理，该目录的测试进程已退出。[构建](Evidence/0.6.5/build.log) · [CTest](Evidence/0.6.5/ctest.log) · [归档校验](Evidence/0.6.5/archive.json)

## 0.6.4 Windows 会话内热切画质

- 画质和显示器选择从远控窗口的「控制面板 → 画面」进入。Flutter 静态检查与 18 项界面测试通过，C++ CTest 5/5。发行 ZIP 通过 CRC 和 121 项包内文件校验。[构建](Evidence/0.6.4/build.log) · [CTest](Evidence/0.6.4/ctest.log) · [发行校验](Evidence/0.6.4/archive.json)
- Windows 11 x64、RTX 5070 Ti 同机原生探针中，H.264 和 AV1 动态测试源均完成 1920×1080／60 帧上限 → 1280×720／30 帧上限 → 恢复。真实 WGC 桌面保持 16∶10 比例，完成 1728×1080 → 1152×720 → 恢复，两次从提交到观测到新尺寸的接收帧均为 760 ms。三组热切保持同一代次，随后通过输入保序、故障恢复与撤销。[H.264 样本](Evidence/0.6.4/live-h264.log) · [AV1 样本](Evidence/0.6.4/live-av1.log) · [真实桌面样本](Evidence/0.6.4/wgc-h264.log)
- 两个最终解包实例在 150% DPI 下，通过本机自建服务完成配对、授权和 WGC 出画。在画质窗选中 720p 与 30 帧上限后，代次 3 持续收到 1152×720 帧，活跃样本为 30.6 fps。接着前台重新打开和取消画质窗三次，均恢复画面焦点。双向中文文件和覆盖保存校验通过，撤销终止会话，测试实例和隔离数据已清理。候选包关闭工具窗曾在销毁 Flutter 视图后才交还焦点，最终包提前启用会话并交还焦点。[画质窗实拍](Evidence/0.6.4/session-quality.png) · [交互记录](Evidence/0.6.4/pair.jsonl) · [最终解包验收](Evidence/0.6.4/result.json)
- 热切适用于两端支持的同编码、同物理 SDR 显示源。编码、颜色模式或显示源变化使用媒体重新协商。实测计时边界是应用请求到接收端观察新尺寸，异地网络、高刷和物理 HDR 的耗时待另测。

## 0.6.3 Windows 工作区与会话画面设置

便携包 `LanRemote-0.6.3-win11-x64.zip` 的 SHA-256 为 `4467bbef43d117a7386dd343043a6fd1a61cb31f62822e407ed45795c96e6ebb`。ZIP CRC 和 121 个包内文件校验通过。[最终构建](Evidence/0.6.3/build.log) · [静态检查及 18 项 Flutter 测试](Evidence/0.6.3/build-checks.log) · [发行校验](Evidence/0.6.3/archive.json)

- Windows 11 150% DPI 实拍验证 1040 DIP 双栏设备入口与 500 DIP 底部导航。宽窗选中「画质预设」后缩窄窗口，页面保留当前分类。425 DIP 高度下，画质正文显示滚动条并保留底部操作。[宽窗](Evidence/0.6.3/devices-wide-light.png) · [窄窗设置](Evidence/0.6.3/settings-narrow-dark.png) · [矮窗画质](Evidence/0.6.3/quality-short-dark.png)
- 两个解包实例经同机服务完成配对与真实 WGC 出画。独立画面设置窗由远控窗口持有，打开时远端输入失焦，主工作区仍可操作。应用 30 帧上限后观察到新的会话代次与持续出画，默认画质文件的 SHA-256 匹配修改前样本。之后连续打开、取消三次均恢复画面焦点，双向中文文件与覆盖保存通过，撤销立即终止会话。包级测试后移除了服务、临时配置和解包副本。[会话画质窗](Evidence/0.6.3/session-quality.png) · [原始记录](Evidence/0.6.3/pair.jsonl) · [包级验收](Evidence/0.6.3/result.json)
- CTest 5/5 及原生会话探针通过。候选包在重新打开辅助视图时曾出现 `flutter_windows.dll` 访问异常。最终包的画面设置窗使用兼容渲染，已通过上述重开测试。最终同机样本中，从点画质到可操作约 363 ms，打开前后进程私有内存差约 55 MiB。关闭后数值仍高于首次打开前，本组样本包含媒体重协商，内存长期趋势待测。[CTest](Evidence/0.6.3/ctest.log) · [会话探针](Evidence/0.6.3/session-ui.log) · [候选包异常](Evidence/0.6.3/quality-window-fault.log)

## 0.6.2 Windows 字体与弹窗

便携包 `LanRemote-0.6.2-win11-x64.zip` 通过 ZIP CRC 和 121 个包内文件的 SHA-256 校验。最终包在 Windows 11 150% DPI 下实拍浅色、深色、500 DIP 窄窗、425 DIP 高度下的画质弹窗，以及配对与原生会话控制。短窗的画质弹窗保留标题和保存操作，档位等宽排列。[包校验](Evidence/0.6.2/archive.json) · [浅色画质](Evidence/0.6.2/quality-wide-light.png) · [窄窗画质](Evidence/0.6.2/quality-narrow-dark.png) · [短窗画质](Evidence/0.6.2/quality-short-dark.png) · [实拍记录](Evidence/0.6.2/appearance.log)

Flutter 静态检查和 18 项测试通过。使用解包运行库通过 5 项 CTest。原生会话测试覆盖控制面板焦点、全屏、断线恢复和撤销。两个独立解包实例经本机自建服务完成配对、WGC 出画、会话画质、双向中文文件与覆盖保存。此次文件回归使用固定画质。程序、服务和临时配置在测试后关闭或移除。[构建](Evidence/0.6.2/build.log) · [CTest](Evidence/0.6.2/ctest.log) · [原生会话](Evidence/0.6.2/session-ui.log) · [解包验收](Evidence/0.6.2/result.json)

## 0.6.1 Windows 界面

便携包 `LanRemote-0.6.1-win11-x64.zip` 的 SHA-256 为 `9908f3e6e5d8ec3c2a50e2bb6e38f7ece73ce3e197cabee10c3917d1671faaf1`。ZIP CRC 和 121 个包内文件哈希校验通过。客户端使用 Flutter 3.50.1 与 Win32/D3D11 会话，包内 Qt DLL 数量为零。[构建](Evidence/0.6.1/build.log) · [ZIP 校验](Evidence/0.6.1/archive.json)

- Windows 11 x64、150% DPI 实拍覆盖「我的设备」「我的」、浅色和深色，以及 500 DIP 下的接收、配对和默认画质。Flutter 静态检查和 18 项界面流程测试通过。[浅色首页](Evidence/0.6.1/first-run-light.png) · [深色账号与设置](Evidence/0.6.1/my-dark.png) · [窄窗画质](Evidence/0.6.1/quality-narrow-dark.png)
- 以解包运行库通过 5 项 CTest。独立原生会话探针覆盖展开时视频区域尺寸、输入释放、Esc 焦点恢复、全屏唤出入口、短时传输中断后的恢复及撤销。[CTest](Evidence/0.6.1/ctest.log) · [会话探针](Evidence/0.6.1/session-ui.log)
- 最终 ZIP 的两个隔离实例经同机服务完成异地添加码、被控端确认、真实 WGC 出画、选择显示器界面、会话画质、双向中文文件、覆盖确认和撤销。双向文件使用固定画质测试，接收文件与源文件逐个核对 SHA-256。[解包验收](Evidence/0.6.1/result.json) · [原始流程记录](Evidence/0.6.1/pair.jsonl) · [控制面板](Evidence/0.6.1/session-tools.png) · [显示器选择](Evidence/0.6.1/session-display.png)
- 一次候选包测试在选择文件时自动降档重连，旧代次的文件请求没有送达。最终包检查选择前后的会话代次，变化时提示重新打开发送入口。最终测试结束后关闭了测试程序及本机测试服务，并移除了隔离配置和解包副本。[候选重连记录](Evidence/0.6.1/reconfigure-before-fix.log)

## 0.6.0 Windows、服务端与 Linux 主控

| 项目 | 环境与结果 |
| --- | --- |
| Windows 构建 | Windows 11 x64，Flutter 3.50.1、MSVC x64、GStreamer 1.28.9、OpenSSL 3.5.9。Flutter 静态检查和 18 项流程测试通过。界面使用 Flutter，会话使用 Win32/D3D11。 |
| 画质 | 核心测试覆盖尺寸适配、持续压力下降档和稳定后恢复。账号会话由真实 WebRTC 连接重新协商至 960×540、30 fps，更新代次并继续输入。 |
| 账号、文件与剪贴板 | 同机两个 Windows 原生运行时使用独立 DPAPI 配置。邀请码注册、登录、目录、重启恢复及解绑通过。HTTP CONNECT、SOCKS5 承载信令、文件和 TURN TLS。文件确认保存、512 Kbps 限速、显式位图发送、按次授权的双向文本同步与撤回通过。剪贴板使用隔离夹具。 |
| 免登录协助 | 解包 Windows 服务上，批准、拒绝、一次性密钥重用拒绝、固定密钥逐次确认及轮换通过。协助开放桌面和输入权限。 |
| 网络配置 | 回环测试验证代理认证失败时停止连接。PCP 夹具验证申请、IPv4 公网映射解析与释放报文。实际路由器待验。 |
| 服务端 | Windows 原生和 WSL Ubuntu 26.04 amd64 均通过 v1/v2 协议回归。Linux Compose 的离线 ZIP 在两个隔离 NAT 网关下通过旧协议的 TURN UDP 与仅出站 TCP 443、账号 TURN UDP、访客邀请及 TURN TLS 四组双向载荷验证。 |
| Linux 主控预览 | Ubuntu 24.04 x64 隔离环境中，Flutter 静态检查、18 项流程测试和 2 项 CTest 通过。0.6.0 deb 在 WSLg X11 和 Wayland 真实打开窗口。局域网原生夹具验证 1280×720 H.264、回传输入及撤销断开。 |

[Windows 原生解包验证](Evidence/0.6.0/workspace-package.log) · [Linux Compose 双 NAT](Evidence/0.6.0/compose-package.log) · [Linux 安装和 LAN 验证](Evidence/0.6.0/linux-viewer.log)

最终 Windows ZIP 的 121 个包内文件、Windows 服务的 32 个文件和 Linux 服务的 68 个文件通过逐项哈希校验。Windows 发行程序直接导入 Flutter、Windows 原生及 GStreamer 库，包内 Qt DLL 数量为零。[发行哈希](Evidence/0.6.0/integrity.json) · [Windows 直接依赖](Evidence/0.6.0/app-imports.txt)

两份 Windows 客户端从最终压缩包解包，在同一物理桌面创建两份隔离配置。通过回环服务完成 LR2 配对、WGC 出画、双向中文文件、覆盖确认和撤销。首帧送入窗口为 7.139 秒，包含本地确认与公网媒体路径尝试。最终回归在 1728×1080 记录到 21.3 fps 的活跃窗口样本。同一原生链路的前一轮界面回归自动从 1728×1080 协商到 1152×720，后者记录接收 27.9 fps。此类回环会采集会话自身所在的桌面，结果用于功能验证。[界面流程](Evidence/0.6.0/pair.jsonl) · [实时统计](Evidence/0.6.0/viewer.stats.log) · [尺寸自动调整样本](Evidence/0.6.0/quality-auto-gui.stats.log)

150% DPI 实际走查完成深浅色、连接设置及 500 DIP 协助页。包内运行库通过 5 项 CTest。另一次 1080p NVENC AV1 回环中，编码目标由 12,000 Kbps 动态升至 13,258 Kbps，短时中断后 2.575 秒恢复视频与有序输入。[浅色设置](Evidence/0.6.0/network-settings-light.png) · [深色设置](Evidence/0.6.0/network-settings-dark.png) · [窄窗协助](Evidence/0.6.0/assistance-narrow.png) · [媒体回归](Evidence/0.6.0/native-media.log)

最终包的两个实际 Flutter 客户端还复测了管理员邀请码注册、同账号登录、在线设备行、本机确认和 WGC 出画。该回环账号路径从点击到视频 sink 首帧为 6.856 秒。[账号设备实拍](Evidence/0.6.0/account-device.png) · [账号界面记录](Evidence/0.6.0/account-gui.log)

### 20 对原生性能对照

相同 Windows 11 26H2（26300.9974）、RTX 5070 Ti（驱动 32.0.16.2114）、解包运行库和 1080p60 H.264 动态测试源。0.5.0 与 0.6.0 的探针都启动新进程，每对交换先后顺序。首帧计到视频 sink，输入计到被控进程的输入观察器。

| 指标 | 0.5.0 | 0.6.0 |
| --- | ---: | ---: |
| 首帧 P50 | 2.220 s | 2.242 s |
| 首帧 P95 | 2.397 s | 2.362 s |
| 输入 P95 | 0.813 ms | 0.768 ms |
| 显示入口平均帧率 | 59.960 fps | 59.973 fps |
| 两端进程合计 CPU | 0.198 核 | 0.152 核 |
| 显示入口丢帧 | 0 | 0 |

两版各匹配 1,920 次输入。本组为同机原生链路，双机目标和物理输入到屏幕仍需现场测量。[汇总](Evidence/0.6.0/performance/summary.json) · [逐次会话](Evidence/0.6.0/performance/sessions.csv) · [输入数据](Evidence/0.6.0/performance/motion.csv) · [探针 SHA-256](Evidence/0.6.0/performance/binaries.csv)

双 Windows 真机离线冷启动、有线与 Wi-Fi、真实路由器端口映射、跨运营商线路、干净 Windows、系统服务管理员安装、实机 HDR／签名虚拟屏和原生 8K 高刷待验。Linux 当前提供局域网主控预览，实际 GNOME Wayland 和 Linux 被控端仍待验与适配。macOS、Android、iOS/iPadOS 安装包待交付。邀请码自建流程已具备，官方域名和公开试运行部署待提供运营资源。

## 0.5.4 Windows 界面

便携包 `LanRemote-0.5.4-win11-x64.zip` 的 SHA-256 为 `7f4d15b942d02b210fbea0ef122f5ebb0e0c1f87dd8179e84849174675e1804d`。ZIP CRC、121 个包内文件、Flutter 静态检查及 16 项测试均通过。C++ 使用包内运行库复测 5 项 CTest，另验证原生会话的宽窄布局、焦点、滚轮、工具栏收起、全屏与断线恢复。包内无 Qt 与 WinUI DLL。[构建](Evidence/0.5.4/build.log) · [包级校验](Evidence/0.5.4/package-integrity.json) · [原生测试](Evidence/0.5.4/native-checks.log)

- 在 Windows 11 的 150% DPI 下，从最终 ZIP 分别以浅色和深色启动，验证设置、设备页、窗口控制及 500 DIP 的接收入口。应用重启后恢复已选主题。出画期间切换主题时，原生会话保持连接，工具栏同步换色。[浅色设置](Evidence/0.5.4/settings-light.png) · [深色设置](Evidence/0.5.4/settings-dark.png) · [重启验证](Evidence/0.5.4/visual-light.log)
- 浅色和深色各用两个解包实例走完回环自建服务配对、核验证书、本地授权、真实桌面出画、会话菜单打开文件面板、双向中文文件传输、覆盖确认和即时撤销。会话实拍遮盖了视频区域，指标来自测试会话。[浅色记录](Evidence/0.5.4/pair-light.jsonl) · [深色记录](Evidence/0.5.4/pair-dark.jsonl) · [会话实拍](Evidence/0.5.4/session-dark.png) · [接收文件实拍](Evidence/0.5.4/files-receive-dark.png)
- 发布验收脚本在成功和失败结束时都移除临时工作文件。生成自建服务测试身份的模式保留所请求的身份文件。[清理回归](Evidence/0.5.4/test-cleanup.log)

## 0.5.3 Windows 工作区

便携包 `LanRemote-0.5.3-win11-x64.zip` 的 SHA-256 为 `268c4f5652ebc7134e5ce62d0fc4738dc3250c0a4db6cc0b5d044c2fde4dc32a`。ZIP CRC 和 121 个包内文件校验通过。Flutter 静态检查和 15 项测试通过。包内无 Qt 与 WinUI DLL，应用可执行文件导入 Flutter 和 D3D11。[构建](Evidence/0.5.3/build.log) · [包级校验](Evidence/0.5.3/package-integrity.json)

- 从最终 ZIP 启动空白配置及隔离示例配置。在 Windows 11 的 150% DPI 下验证浅色、深色、侧栏折叠、窗口区域命中、最大化、还原、最小化和退出。500 DIP 窄窗显示完整的首启操作和本机接收入口。[深色设备页](Evidence/0.5.3/devices-dark.png) · [浅色设备页](Evidence/0.5.3/devices-light.png) · [窄窗首启](Evidence/0.5.3/first-run-500dip.png) · [窄窗接收](Evidence/0.5.3/receiving-500dip.png)
- 同机两个解包客户端通过回环自建服务完成证书核验、配对、本地授权、真实桌面出画和即时撤销。双向传输带中文文件名的样本，核验接收文件的 SHA-256，并验证覆盖确认。[配对结果](Evidence/0.5.3/pair-result.json) · [执行步骤](Evidence/0.5.3/pair-steps.txt)

## 0.5.2 Windows 工作区

便携包 `LanRemote-0.5.2-win11-x64.zip` 的 SHA-256 为 `5fcc13415720e1c560d8f5a9ed48ae19b9bc99eae2238f009ce32ee0f4645304`。解包校验 121 个文件。Flutter 静态检查和 14 项测试通过。[构建](Evidence/0.5.2/build.log) · [包级校验](Evidence/0.5.2/package-integrity.json)

- 从同一 ZIP 用空白配置和带三台测试设备的隔离配置启动。实际 Windows 11 的 150% DPI 下验证统一顶栏、侧栏折叠、窗口控制及 500 DIP 窄窗上的接收开关与生成码入口。测试验证 Win32 的拖拽、缩放和最大化区域命中，并以辅助功能按钮实际完成最大化、还原、最小化及退出。深色与 200% 缩放覆盖于 Flutter 界面测试。[设备页](Evidence/0.5.2/devices.png) · [首次打开](Evidence/0.5.2/first-run.png) · [折叠侧栏](Evidence/0.5.2/collapsed.png) · [窄窗接收](Evidence/0.5.2/receiving-500dip.png)
- 同机两个解包实例在隔离配置中通过自建服务进行证书核验、首次配对、本地授权、真实桌面出画及撤销。[配对结果](Evidence/0.5.2/pair-result.json) · [已执行步骤](Evidence/0.5.2/pair-steps.txt)

## 0.5.0 Flutter Windows 11 x64

便携包 `LanRemote-0.5.0-win11-x64.zip` 大小为 26,675,451 字节，SHA-256 为 `ce7d986a23347f66d3ad8e1076147d412478391aeb97758375b850b2a9defa2b`。解包核对 121 个文件，发行清单包含 Flutter、GStreamer、OpenSSL、VC++ 运行时与许可证。Flutter 静态检查通过，12/12 界面测试通过。从发行运行库跑 C++ CTest 5/5。[包级校验](Evidence/0.5.0/package.json) · [构建日志](Evidence/0.5.0/windows-release-build.log) · [CTest](Evidence/0.5.0/ctest.log)

| 场景 | 环境和实际结果 |
| --- | --- |
| 新用户、配对、控制和撤销 | 同一 Windows 上从解包目录启动两份 Flutter 程序，各用独立配置。两端通过本机 Windows 自建服务登记和配对，被控端确认后主控的 Win32 窗口收到真实 WGC 画面。扩展文件用例的首帧送显入口为 7.007 秒，包含本地授权和本机自建服务路径尝试。撤销后两端结束会话，被控端移除信任行。[操作与诊断](Evidence/0.5.0/paired-apps.jsonl) |
| 双向文件 | 125,000 和 138,000 字节的两份中文名文件从正常界面双向发送，接收方用系统对话框选位置。反向测试确认覆盖现有的隔离文件，两个落盘文件 SHA-256 均与源文件一致。拒绝、取消及原文件保全另由原生回环测试。[文件对话框记录](Evidence/0.5.0/files.log) |
| 升级与窄窗 | 从已有 WinUI 测试配置读取设备身份、信任和默认画质，重启后仍可识别设备，三个持久化文件的 SHA-256 一致。150% DPI、500 DIP 窄窗在首屏开启接收并生成局域网码。[迁移记录](Evidence/0.5.0/profile-migration.json) · [实际配对设备](Evidence/0.5.0/devices.png) · [三台测试设备](Evidence/0.5.0/windows-devices-benchmark.png) · [窄窗接收](Evidence/0.5.0/receiving-narrow.png) |
| Windows 自建服务 | 从 0.4.0 服务 ZIP 解包复测，7/7 通过。覆盖错误服务证书、未经准入设备、公网直连、TURN UDP、TURN TLS、UDP 失败回退及服务重启。[七项原始记录](Evidence/0.5.0/windows-hub.log) |
| Linux Compose 自建服务 | WSL 内隔离 Docker 从 0.4.0 服务 ZIP 加载两份离线镜像并启动三容器。独立的两个 NAT 网关验证 UDP 中继和仅出站 TCP 443 的 TLS 中继，两端测试客户端在内部 TLS 上核验设备证书。[Compose 与双 NAT 记录](Evidence/0.5.0/linux-compose.log) |
| 声音、上限与虚拟屏回退 | 本机 WASAPI 经 Opus/WebRTC 得到 53 个解码音频缓冲。动态码率探针的网络上限为 1,000 Mbps，AV1 编码目标从 12.0 调至 13.5 Mbps，测试画面的接收 RTP 为 0.215 Mbps。禁止虚拟屏的测试会话退回物理屏模式的 H.264，并以新会话代次恢复输入。[声音](Evidence/0.5.0/audio.log) · [码率](Evidence/0.5.0/adaptive.log) · [回退](Evidence/0.5.0/virtual-fallback.log) |

### 20 对同机性能对照

Windows 11 x64、RTX 5070 Ti、相同的 0.5.0 解包媒体运行库、1080p60 GPU 动态测试源、H.264 45 Mbps 配置。0.4.0 最终原生探针与 0.5.0 原生探针交替执行。首帧终点为视频 sink 收到首个缓冲，输入终点为被控进程的观察器。两个探针均匹配 1,920/1,920 个移动事件。[逐次会话](Evidence/0.5.0/sessions.csv) · [逐事件输入](Evidence/0.5.0/motion.csv) · [二进制哈希](Evidence/0.5.0/binaries.csv)

| 指标 | 0.4.0 | 0.5.0 |
| --- | ---: | ---: |
| 首帧 P50 | 2.344 秒 | 2.412 秒 |
| 首帧 P95 | 3.000 秒 | 2.616 秒 |
| 鼠标消息至输入观察器 P95 | 1.0162 ms | 0.9626 ms |
| 平均送显入口帧率 | 60.0137 fps | 59.9941 fps |
| 接收 sink 报告丢帧 | 0 | 0 |
| 稳态采样窗合计 CPU | 0.1697 核 | 0.2237 核 |

尾部首帧缩短 384 ms，中位数增加 68 ms。这组样本也观察到稳态 CPU 增加。初版试验在含音频或 RTP 拥塞反馈的会话中遇到提前生成 SDP 的问题，成包前已改为等待首批媒体参数，并复测声音和动态码率。首帧诊断分别记录认证、主机准备、答复、首 RTP、解码和 sink 的时标。

### 解包程序启动和空闲占用

在 150% DPI 下交替启动四对 0.4.0 WinUI 和 0.5.0 Flutter 解包程序。每次创建新进程和测试配置，保留操作系统文件缓存。两版均读取同样的三份设备记录。记录从创建进程到可见窗口和首页就绪的时间。就绪后等待五秒，在同等窗口尺寸和前台状态下取 15 秒空闲样本。[原始采样](Evidence/0.5.0/gui-benchmark-raw.json) · [按轮次复算](Evidence/0.5.0/gui-benchmark-summary.json)

| 中位数 | 0.4.0 WinUI | 0.5.0 Flutter |
| --- | ---: | ---: |
| 首页就绪 | 3.917 秒 | 3.893 秒 |
| 空闲 CPU，以单核为 100% | 0.572% | 0.208% |
| 主进程工作集 | 218.9 MiB | 239.0 MiB |
| 主进程私有内存 | 146.6 MiB | 261.1 MiB |
| 主进程句柄 | 2,022.5 | 1,793 |

两版首页就绪时间接近，Flutter 版在这组空闲样本里占用约多 115 MiB 私有内存。原始汇总在 PowerShell 5.1 中未正确读取有序字典的轮次字段。按样本显式分组后，四对均满足空闲比较条件，脚本已同步修正。

集成 Linux 适配后的同一份源码再次通过 Windows Flutter Release 构建、Flutter 静态检查、13 项界面测试和 Windows CTest 5/5。便携 ZIP 使用已完成解包验收的 0.5.0 构建。[Flutter 重建记录](Evidence/0.5.0/windows-integrated-flutter.log) · [原生与旧入口重建记录](Evidence/0.5.0/windows-integrated-native.log)

### 30 分钟 1080p60 长测

使用 0.5.0 解包运行库，本机两个进程将 D3D11 持续移动的测试画面经 NVIDIA Media Foundation H.264、WebRTC 和 DXVA 送入 Win32 窗口。持续 1,801.35 秒，360 个采样窗口都有新帧，累计 108,121 帧，首末采样平均 60.0128 fps，sink 报告丢帧 0。发送端私有内存首末相差约 4.0 MiB，接收端首末相差约 −0.4 MiB。两进程的句柄数分别从 1,747／1,646 变为 1,739／1,625，正常退出。使用实体两台电脑持续控制办公桌面另待测试。[长测摘要](Evidence/0.5.0/soak-summary.json) · [每五秒样本](Evidence/0.5.0/soak-samples.csv)

8K60 和 8K120 的同机合成图探针分别得到约 61.25 和 99.93 fps 的短窗口送显计数。原生 8K 显示源和双机持续会话仍待查验。8K240 未开放。物理 HDR10 输出、签名 IddCx 驱动的创建和清理、两块物理屏切换、真实双机离线及有线/Wi‑Fi、干净 Windows、125% 与 200% 系统 DPI、输入到屏幕外部测量，以及与 UU 的同条件性能对照仍待相应环境。[8K60 探针](Evidence/0.5.0/8k60.log) · [8K120 探针](Evidence/0.5.0/8k120.log)

## 0.5.0 Linux 主控预览

Ubuntu 24.04 amd64 的 `LanRemote-Viewer-0.5.0-linux-amd64.deb` 大小为 8,143,682 字节，SHA-256 为 `ffbff22df120e2739dcf85fbf66ca48e6e261e4b71a0baaea30af0d15bfddfe9`。在 WSL 内的 Ubuntu 24.04.5 隔离根文件系统用 Flutter 3.50.1、GTK 3.24.41、GStreamer 1.24.2、OpenSSL 3.0.13 和 Boost 1.91 构建。Flutter 静态检查和 13 个界面测试通过，C++ 核心与 TLS 的 CTest 2/2 通过。[构建](Evidence/0.5.0/linux-build.log) · [C++ 测试](Evidence/0.5.0/linux-native-final.log)

- 在隔离网络命名空间用两个私有 IPv4 和两份设备证书完成 LR1 配对。主控从实际 WebRTC 会话解出 1280×720 H.264 动态测试画面，测试被控端收到预期的 DataChannel 输入，撤销后主控退出。会话测试使用无窗口呈现探针。[本机串流记录](Evidence/0.5.0/linux-lan-fixture.log)
- Avahi 的本地服务发布测试验证附近设备能读取实际 IPv4、端口和 TXT 信息，发布端退出后设备移除。发现记录用于提示可配对设备，身份仍由连接时的证书确认。[发现与移除记录](Evidence/0.5.0/linux-mdns.log)
- 用当前 `loadProfile` 实现连接隔离的 GNOME Keyring。重开应用进程、D-Bus 会话和钥匙环守护进程后，设备指纹与已保存设备记录一致。禁用测试 Secret Service 时进入临时身份模式。[钥匙环记录](Evidence/0.5.0/linux-profile.log)
- 从 `.deb` 安装的 Flutter 主控在隔离 X11 窗口中显示 Avahi 设备，从界面输入添加码，向已核验证书的测试被控端发起默认画质连接。两张 GTK 窗口截图记录了 WebRTC 动态画面。测试被控端收到键盘事件，发送撤销后会话窗口关闭，应用可正常退出。[设备实拍](Evidence/0.5.0/linux-devices.png) · [画面样本一](Evidence/0.5.0/linux-session-1.png) · [画面样本二](Evidence/0.5.0/linux-session-2.png) · [安装包流程](Evidence/0.5.0/linux-installed-gui.log)
- 包级测试复现了设备撤销时的异常退出。原构建中 `libstdc++` 的异常展开符号同时绑定 Flutter 内置库和系统库。调整 Linux runner 的链接顺序后，动态加载日志显示这些符号都由 `libgcc_s` 提供。用重建的包复测撤销并正常退出。[链接与动态加载](Evidence/0.5.0/linux-unwind-bindings.log)
- 最终包通过两次完整会话及撤销测试，也通过两次协商中断测试。后者在已完成设备双向 TLS 核验时关闭对端连接，主控结束本次请求并留在工作区。WSLg Wayland 对同一安装包验证了顶层窗口创建及缓冲提交。Xvfb 环境的 Flutter 退出日志仍有隐式视图移除诊断，四次应用退出码均为 0。[安装包流程](Evidence/0.5.0/linux-installed-gui.log) · [WSLg Wayland](Evidence/0.5.0/linux-wayland.log)
- Linux 包面向局域网 SDR/H.264 主控。真机 GNOME Wayland、真实 Linux 控 Windows、硬件解码、Linux 被控与异地中继仍待专项验收或开发。当前 WSL 网卡到 Windows 测试监听未建立连接。macOS、Android、iOS/iPadOS 的原生客户端和发行仍待完成。[WSL 连通性探针](Evidence/0.5.0/linux-wsl-connectivity.log) · [Linux 快速开始](../Apps/CrossPlatform/linux/QuickStart.md)

## 0.4.0 基线

2026-11-21 在本机 Windows 11 x64 build 26300 验证。显卡为 NVIDIA GeForce RTX 5070 Ti，驱动 32.0.16.2114，同时装有 Intel UHD 770，驱动 32.0.101.7088。真实桌面探针使用 GameViewer 主显示器 2880×1800、144 Hz。双进程媒体测试使用 127.0.0.1。界面监听测试在本机私有以太网接口上进行。

### 0.4.0 发布包

三份运行包均由本仓库源码构建。桌面包是自包含、未签名的 Windows 便携程序。Linux 服务包附带两个可离线加载的 amd64 镜像。Windows 服务包包含原生 Hub 和 Pion TURN。两套服务读取同一份部署 JSON，部署时生成自己的证书和准入名单。

| 发行包 | SHA-256 | 包内清单核验 |
| --- | --- | ---: |
| `LanRemote-0.4.0-win11-x64.zip` | `1be7d07b5051068b4333a8800c8bf99a39cac85fd4ba93df9d3d779069dc0eb7` | 412 个文件 |
| `LanRemote-Server-0.4.0-linux-amd64-compose.zip` | `66ef29bf385577ed5b945a39afa92ad52aa61f89805fb2ba4fd3e884b08a75b2` | 63 个文件 |
| `LanRemote-Server-0.4.0-win-x64.zip` | `c6944bb6dba3909f55ea0ba3e933b222ad9843bec6e8a01b62e94a249414be98` | 31 个文件 |

Windows 测试机运行 Windows 11 专业版 build 26300，CPU 为 i9-13900K。WGC 读取本机已登录桌面的 GameViewer 2880×1800、144 Hz 显示源，系统 DPI 为 120（125%）。目标 H.264 档为 1920×1080 时，该 16:10 桌面按比例编码为 1728×1080。单独的 16:9 性能测试源为原生 1920×1080。正常 GUI 测试均使用独立用户数据目录及临时设备证书。[环境记录](Evidence/0.4.0/environment/windows.json)

### 自建服务与网络

| 场景 | 状态与边界 | 证据 |
| --- | --- | --- |
| Linux Compose 离线部署 | 通过。WSL Ubuntu 26.04 中的隔离 Docker 29.1.3 与 Compose 2.40.3 从解压 ZIP 加载两个镜像，启动 Hub、TURN UDP 及 TURN TCP 三个容器。使用容器内实际分发的 OpenSSL 和 coturn 4.6.1。 | [包校验、启动及收发日志](Evidence/0.4.0/compose-release.log) |
| 双 NAT、仅 TCP 443 | 通过。两个测试客户端各有独立网关和有状态 NAT。双方主动出站，在嵌套 TLS 内验证设备身份，申请短期中继凭据并双向传输数据。第二轮网关仅放行到服务器的 TCP 443。测试使用文档化的基准网络地址及协议测试客户端。 | [主控数据回执](Evidence/0.4.0/two-nat/viewer-tls.log) · [被控数据回执](Evidence/0.4.0/two-nat/host-tls.log) · [网关规则与计数](Evidence/0.4.0/two-nat/gateway-1-tls.rules) |
| 信令和准入 | Windows 与 Linux 协议测试通过。覆盖未登记设备、拒绝、过期或复用票据、有界帧、心跳、双向字节流及 TURN TLS 分流。Windows 中继另测凭据到期、更新后的同设备配额、配额归还与带宽限额。预发布调试期间一次票据超时收到 EOF，随后 Windows 连续 12 次、Linux 连续 3 次通过。 | [Windows 集成构建](Evidence/0.4.0/build/windows-release.log) · [Linux 原生构建](Evidence/0.4.0/build/linux-release.log) |

Linux 首次同时申请两个中继时曾出现 401。该版 coturn 即使使用静态 REST 密钥，也会查询 SQLite。认证线程同时初始化空数据库时日志出现 `no such table: turn_secret`。发行配置预先建立空表并以只读方式挂载，两个 NAT 客户端均通过正式认证。TURN TLS 在 TCP 443 使用 `stun.turn` ALPN。[coturn 4.6.1 认证代码](https://github.com/coturn/coturn/blob/4.6.1/src/apps/relay/userdb.c) · [RFC 7443](https://www.rfc-editor.org/rfc/rfc7443.html)

### Windows 桌面与性能

| 解压包场景 | 状态与观测 |
| --- | --- |
| Windows Release | 通过。核心、TLS、运行时配对、双进程远控及媒体回环 5/5，WinUI x64 成功生成。此机的本地 SDK 布局有一条 MSB3785 警告。[最终桌面构建](Evidence/0.4.0/build/windows-desktop.log) |
| 设备页、会话窗口和旧版升级 | 通过。中文及空格路径、系统 PATH、独立用户目录下启动。验证深浅色、宽窄布局、搜索、筛选、固定、备注、重启、失败原因及重试，保留 10 张窗口截图。真实 0.3.0 程序写入的配置随后由 0.4.0 读取。旧版与新版混合媒体会话待测。[逐步记录](Evidence/0.4.0/windows-ui/workspace.json) · [深色设备页](Evidence/0.4.0/windows-ui/paired-wide-dark.png) · [窄窗](Evidence/0.4.0/windows-ui/paired-narrow-light.png) |
| 实际 WGC 与输入恢复 | 同机通过 5 次。首帧分别为 1,868、1,912、2,143、1,939、2,067 ms。中断测试信令后，新一代会话恢复视频和有序输入分别用时 2,596、2,575、2,579、2,610、2,582 ms。键鼠终点为隔离的主机输入观察器。[媒体原始日志](Evidence/0.4.0/shipping-media-final.log) |
| 8K AV1 | 同机 GPU 合成的 7680×4320、P010 图像经 NVENC、WebRTC、DXVA 送入 Win32 窗口。30、60、120 fps 三个请求档位，窗口输入短样本分别为 30.07、59.84、98.17 fps。120 档未达到持续 120 fps。当前显示源无原生 8K，8K240 未开放。[逐档实测](Evidence/0.4.0/media-results.json) |
| HDR 与虚拟屏 | 强制 FP16 WGC 的 HDR10 路径得到 D3D11Memory、P010、BT.2020 PQ，映射到 SDR 的路径得到 P010 BT.709。缺少兼容虚拟屏驱动时，在开始媒体前给出拒绝。实际虚拟屏创建、清理和物理 HDR 输出待相应设备。[媒体原始日志](Evidence/0.4.0/shipping-media-final.log) |
| 动态码率 | 本机受控样本中，网络上限为 1,000,000 kbps，AV1 编码上限为 240,000 kbps。起始目标 12,000 kbps，根据 16,816 kbps 的估计调到 13,452 kbps，低复杂度测试图的接收 RTP 为 254.089 kbps。[原始反馈数值](Evidence/0.4.0/media-results.json) |
| 声音、剪贴板、显示器和文件 | 正常会话默认关闭系统声音，WASAPI 回环经 Opus 到接收端得到 53 个解码缓冲。隔离剪贴板验证双向 Unicode、拒绝和新会话清除授权。本机枚举到一个活动目标，验证选择显示器 9 并重新协商采集。两块物理屏之间的切换待测。文件探针验证双向字节一致、拒绝、取消、原文件保全和视频继续送达。[媒体原始日志](Evidence/0.4.0/shipping-media-final.log) |

两个独立的打包版 `LanRemote.exe` 在同一台 Windows 上使用各自的新用户目录，通过 WinUI 配置服务、提交添加码、核对设备名并在被控端确认。主控窗口实际收到 WGC 桌面。关闭两端后重新启动，主控继续识别同一证书，被控机授权该设备后即可一键连接。在传输中从设备菜单撤销，主控退出会话。自建服务测试另从解压包验证错误指纹、未准入设备、UDP 直连、TURN UDP、TURN TLS、UDP 失败回退和实际停止再启动 Hub。[真实应用验收](Evidence/0.4.0/ui-udp-loss.json) · [自建服务七项回归](Evidence/0.4.0/hub/summary.log)

在正在传输的桌面会话中，使测试专用的 UDP 端口停止转发，同时保留 TCP 443。第一版从丢失 UDP 到观察到恢复后的桌面统计用时 34.616 秒。在已认证的发送端报告帧及 RTP 字节持续增加、接收端连续四秒均无进展时提前重协商，最终包同项用时 11.836 秒，连接详情显示 TURN TLS。这是两个各一次的实际故障样本，终点包含等待下一次统计上报。[变更前](Evidence/0.4.0/ui-udp-loss-previous.json) · [最终包](Evidence/0.4.0/ui-udp-loss.json)

从正常桌面界面实测双向文件选择和接收。被控机向主控发送 124,000 字节的中文名文件，反向发送 132,000 字节并在接收机的系统保存对话框确认覆盖既有测试文件。两次落盘内容的 SHA-256 均与源文件一致。会话另以短期凭据重新协商后继续收到桌面帧，无需再次本地确认。工具栏截图截取自真实会话的视频区域上方。[双应用逐项记录](Evidence/0.4.0/paired-apps.json) · [会话工具栏](Evidence/0.4.0/session-toolbar.png)

#### 20 对新进程的有序输入与首帧

同机 GPU 动态测试画面、1080p60、H.264 编码目标 45 Mbps、35 ms 抖动缓冲，以及相同的硬件编码与 DXVA 输出。两侧各预热一次，再运行 20 对，每对交替执行顺序。两个版本均从最终解压目录加载同一套运行库。首帧从发起已授权直连计到首个视频 sink 输入。输入时标从 Win32 鼠标移动消息计到被控进程的输入观察器。P95 使用最近秩，鼠标分位数汇合所有成功匹配的事件。[原始会话统计](Evidence/0.4.0/performance/sessions.csv) · [逐事件输入时标](Evidence/0.4.0/performance/motion.csv) · [二进制身份](Evidence/0.4.0/performance/binaries.csv)

| 指标 | 修改前 | 0.4.0 最终包对应探针 |
| --- | ---: | ---: |
| 首帧 P50 / P95 | 2,699 / 5,283 ms | 2,118 / 4,349 ms |
| 鼠标消息到被控观察器 P50 / P95 | 8.203 / 15.927 ms | 0.505 / 0.880 ms |
| 鼠标消息到主控派发 P95 | 15.557 ms | 0.418 ms |
| 平均送入窗口帧率 | 59.93 fps | 59.93 fps |
| 接收 sink 报告丢帧 | 0 | 0 |
| 配对得到的移动样本 | 1,919 / 1,920 | 1,920 / 1,920 |
| 稳态窗口内两进程合计 CPU | 0.231 核 | 0.232 核 |
| 单次进程生命周期 CPU 秒，主机 / 主控 | 4.680 / 2.903 | 4.380 / 2.917 |

![每对新进程的首帧和鼠标输入 P95](Evidence/0.4.0/performance/comparison.png)

同机冷进程首帧 P95 改善 934 ms，仍高于 3 秒。准确的双机有线 P95 需在两台电脑上采样。优化前的插件跟踪中，有一次发送端加载 D3D11 插件的间隔为 0.79 秒，随后加载 Media Foundation 插件的间隔为 2.77 秒。最终版在开启接收和准备主控时异步加载相应插件，采集和输入仍需会话授权。[插件加载时标](Evidence/0.4.0/plugin-trace) · [提前加载前的 20 对](Evidence/0.4.0/performance-before-preload/summary.json)

OpenSSL 3.5.9 使用同版源码，分别从禁用汇编和启用 x64 汇编的两个目录运行 `openssl speed`。每种算法交替测三对，每轮两秒，块大小 16 KiB。AES-128-GCM 的中位速率由 235.05 增至 9,278.24 MB/s，AES-256-GCM 由 201.91 增至 7,983.88 MB/s。这是本机 CPU 的 AEAD 运算速率，网络吞吐单独测量。[原始微基准](Evidence/0.4.0/openssl/aes-gcm.csv)

画质对话框的 1–1,000 Mbps 是用户网络上限。0.4.0 的公网稳定策略进一步限制会话预算，UDP 直连或中继最高取 30 Mbps，TURN TLS 最高取 12 Mbps。编码器保留传输余量，再根据反馈调整实际目标。自建服务器的总带宽配额独立设置。长测使用持续移动的测试球，其实际 RTP 码率随画面复杂度变化。[正在传输时的连接详情](Evidence/0.4.0/connection-details.png)

#### 30 分钟 1080p60 会话

本机两个进程传输 D3D11 动态测试球，经 Media Foundation NVIDIA H.264 编码、WebRTC 和 NVIDIA DXVA 解码送入会话 HWND。持续 1,801.11 秒，360 个采样窗口均有新帧，末次窗口累计 108,089 帧。首末样本之间平均 60.003 fps，接收 sink 报告丢帧 0。主机首末私有内存为 231.68 / 221.69 MiB，句柄为 1,753 / 1,735。主控为 184.71 / 169.73 MiB，句柄为 1,623 / 1,626。两个测试进程正常退出。真实双机办公桌面的 30 分钟项目另列在下方。[长测汇总](Evidence/0.4.0/soak/summary.json) · [每五秒原始数据](Evidence/0.4.0/soak/samples.csv)

### 实机验收条件

| 待验收项目 | 已有环境与所需条件 |
| --- | --- |
| 两台 Windows 冷启动，离线发现与控制 | 当前有一台 Windows。需第二台独立设备，在私有有线和 Wi-Fi 网络分别断开外网上行，复核 DNS-SD、手动地址、首帧 P95、30 分钟变化办公桌面、锁屏与恢复后真实键鼠。 |
| 干净 Windows 和系统服务安装 | 已在交互式普通用户桌面从解压包启动。当前令牌未提升且无 Windows Sandbox 启动器。需无开发工具的新系统复测，并在专用机器执行 SCM 安装、自启动、日志和卸载。 |
| 显示、输入和公网实测 | 需兼容且签名的 SudoVDA 驱动、实际 HDR 输出和原生 8K 高刷新源。单列 200% DPI 与跨屏、外部输入至屏幕延迟、音频听感、小字号可读性及真实跨运营商线路。8K240 仍受能力门控。与 UU 的同条件对照待有相同设备、网络和画质后测量。 |

## 0.3.0 发布包

未签名的 Win11 x64 便携包为 `dist/windows/LanRemote-0.3.0-win11-x64.zip`，SHA-256 为 `634a947dbd64e02f9defe207103f7ad47e4f350b92144e2905c957210264f2b0`。应用、运行库及校验表随包，系统驱动独立部署。Release 构建见 `out/release-030-release-build.log`，5 项 CTest 见 `out/release-030-ctest.log`。MSBuild 在本地 SDK 布局报告 MSB3785，生成成功。解压包验证见 `out/release-030-acceptance.log`。

| 项目 | 状态 | 验证环境与结果 |
| --- | --- | --- |
| WinUI 设备、画质和网络 | 本机通过 | 核验 403 个文件，从含中文和空格的路径以系统 PATH 启动。可保存 1080p 高码率、8K 30/60/120 和 1,000 Mbps 上限。检查两个设置对话框、配对监听、接收开关和正常退出。 |
| Win32 会话界面 | 本机通过 | 125% DPI 下缩放宽窗和窄窗，检查工具栏换行、内嵌详情、焦点隔离、收起和 F11 全屏往返。 |
| 虚拟扩展屏 | 接口及缺驱动路径已验证 | 支持授权后按尺寸、刷新率创建，通过目标 ID 绑定 WGC 和输入。缺少兼容驱动时在启动媒体前拒绝。当前会话无驱动安装权限，创建、异常退出清理和卸载待安装环境。 |
| HDR10 与 SDR 映射 | 本机媒体链通过 | 在当前桌面强制启动 FP16 WGC 测试，1728×1080 到 D3D11/DXVA 解码。HDR 取到 P010 BT.2020 PQ，SDR 取到色调映射后的 P010 BT.709。两组用会话窗口、真实采集源和测试键鼠观察器。实机 HDR 输出的亮度、色域和元数据待测。 |
| 1,000 Mbps 设置和动态编码 | 本机通过 | AV1 移动球测试中从 12.00 Mbps 自动调到 13.40 Mbps，带宽估计 16.75 Mbps，接收 RTP 0.214 Mbps。此组合编码上限 240 Mbps。高负载、低带宽竞争及实际千兆吞吐待实机。 |
| 公网媒体选择和回退 | 隔离回环通过 | 两进程通过 IPv4 信令和本机 Pion TURN 探针完成直连、TURN UDP 和 TURN TLS。拒绝错误的中继证书指纹。停用探针的 UDP 应答后，第 2 次协商选择 TURN TLS，首帧 3985 ms。断开后视频和输入恢复 2977 ms。实际 NAT 穿越及公网传输仍待双机。 |
| H.264 和 8K AV1 回归 | 本机通过 | 真实 WGC H.264 和 8K30/60/120 的加密回环通过。8K120 合成画面短测约 119.9 fps 送入 D3D11 窗口，原生 8K 双机持续验证继续待办。 |

解压包共跑 14 个媒体、界面和拒绝路径探针。TURN 探针在连接被测试程序切断时报告部分 TLS 关闭通知未送达，原始日志保留这些记录。防火墙脚本对局域网和显式公网规则执行了 `-WhatIf`，返回预期的应用、接口和端口范围。

实体双机离线局域网、无开发工具的新 Windows、物理 HDR 屏、签名虚拟屏驱动、真实跨运营商链路和 30 分钟稳定性保留实机验收状态。

## 0.2.0 发布包

`LanRemote-0.2.0-win11-x64.zip` 是未签名的便携版。SHA-256 为 `896c4186119144d47dab4f6adfe3083e57eca13b6d3fbd99dca1b33a1e83079f`。

| 项目 | 状态 | 证据 |
| --- | --- | --- |
| Win11 x64 Release 构建、打包和自动化测试 | 本机通过 | `out/av1-release-build.log` 记录 Release 构建及打包。`out/av1-present-ctest.log` 记录最新 5 项 CTest 全部通过。MSBuild 使用本地 SDK 布局，报告 MSB3785 和本地 `LIB` 搜索路径警告，生成成功。 |
| 包内文件校验和 WinUI 操作 | 本机通过 | `out/av1-present-package-test.log` 核验 403 个文件的哈希。在解压目录用系统 PATH 启动，保存 8K30、8K60、8K120，开启接收和配对，关闭监听后正常退出。`out/av1-ui-layout.log` 记录 125% 缩放下宽窗和窄窗验证。 |
| 真实 WGC H.264 回归 | 本机通过 | `out/av1-present-package-test.log` 的第一组回环使用 WGC、Media Foundation NVIDIA 编码和 D3D11/DXVA 解码，解码分辨率 1728×1080。 |
| 8K AV1 的已授权回环 | 本机通过 | `out/av1-present-package-test.log` 的三组回环使用 7680×4320 合成图和 P010 D3D11Memory，接入实际 Win32 会话窗口。三档均通过输入保序、失联释放、恢复和撤销。 |
| 8K 持续帧率 | 部分验证 | 8K60 送入 D3D11 窗口约 60.1 fps，8K120 三次窗口短测为 101.3–108.6 fps。实体 8K 采集和双机持续呈现待验证。见 [测量明细](Evidence/advanced-media-20261121.md)。 |
| 8K 主机显示模式门槛 | 本机通过 | `out/av1-120-window-comparison.log` 的已配对主机使用 2880×1800，在媒体启动前拒绝 8K 请求。 |
| 8K240 | 实验未达标 | RTX 5070 Ti 的 8K240 纯编码短测约 122.5 fps，编解码短测约 102.9 fps。0.2.0 的最高 8K 选项为 120 fps。 |

双机离线局域网、无开发工具的干净 Windows、30 分钟有线与 Wi-Fi 稳定性和外部输入延迟仍待验收。

## 0.1.0 基线

| 项目 | 状态 | 本机证据 |
| --- | --- | --- |
| C++20、WinUI 3 Release 构建和打包 | 通过 | `out/release-build.log`。官方 MSVC x64 工具链构建，OpenSSL 3.5.9，生成 Win11 x64 ZIP 和 SHA-256。MSBuild 本地 SDK 布局有一条 MSB3785 警告，所需 WinMD 由本地 SDK 显式提供。 |
| 发布包文件完整性和启动 | 通过 | `out/release-package-test.log`。校验 394 个文件，在含中文和空格的解压目录以系统 PATH 启动。确认 Windows App SDK、VC++ CRT、OpenSSL 和 GStreamer 从解压目录加载。 |
| WinUI 设备页操作 | 通过 | UI Automation 验证默认关闭接收，应用并保存 1080p60、45 Mbps 预设，开启接收、生成合法添加码、关闭两个 TCP 监听，以退出码 0 结束。125% 缩放下宽窗并排、窄窗上下布局也通过。见 `out/release-layout.log`。 |
| 配对、消息上限和信任 | 通过 | `out/windows-x64-nmake/Testing/Temporary/LastTest.log` 的 5 项 CTest 均通过。覆盖错误证书、未配对客户端、过期及重放、超长消息、DPAPI 持久化、输入顺序和坐标映射。 |
| 两进程软件 H.264 和恢复 | 本机通过 | `remote_loopback` 使用软件编码和解码、720p 测试画面及输入观察器。验证 TLS 中断后释放输入、自动恢复、旧 generation 拒绝和撤销即时生效。 |
| 1920×1080/60 GPU 媒体链 | 本机短测通过 | `out/msvc-media-probes/test-pattern-gpu.log` 记录硬件编解码和 D3D11 呈现。另用 360 帧连续变化的 GPU 合成图、45 Mbps 目标码率测试，输出 35,919,332 字节 H.264，按 6 秒媒体时长为 47.89 Mbps。解码端最后一次统计为 339 帧、60.23 帧/秒、0 丢弃，到达 EOS。见 `high-bitrate-snow.log` 和 `high-bitrate-snow-summary.txt`。此探针无网络。 |
| 真实 WGC → WebRTC → Win32 窗口 | 本机通过 | `out/release-package-test.log` 的 5 次双进程解压包测试。1920×1080 为上限，16:10 桌面按比例协商 1728×1080。NV12 D3D11Memory 到达编码器输入及解码器输出，两端记录 RTX 5070 Ti。尚未用 GPU 跟踪量化内部拷贝次数。 |
| 高码率档媒体会话 | 本机通过 | 5 次会话均使用 45 Mbps 目标码率和 60 帧 caps。桌面变化不受控，接收样本为 20.0–50.6 帧/秒和 2.704–27.073 Mbps。目标码率是编码配置，实际 RTP 随画面而变。 |
| 物理双机发现、手动连接、离线上行 | 待实机 | 当前只有一台可用 Windows 测试机。mDNS 源码和 GUI 已接入，需要在隔离局域网验证对端发现、冷启动及配对。 |
| 干净 Windows 环境 | 待环境 | 已验证解压包独立 PATH 和全新应用用户目录。当前会话无权查询或启动 Hyper-V 客体。 |
| 有线与 Wi-Fi、30 分钟 1080p60、首帧 P95 | 待实机 | 需要两台 Windows 11 x64、16:9 持续变化的桌面、指定有线和 Wi-Fi 环境及重复采样。 |
| 实际 SendInput、锁屏和小字号 | 待实机 | 双进程探针用观察器验证输入顺序、释放和恢复，实机还需检查中文文字、滚轮、组合键、缩放与失焦、屏幕变化、UAC 和锁屏。 |
| 输入到屏幕完整延迟 | 待设备 | 需要外部摄像或传感器测量。目前记录信令 RTT、首个视频 sink 输入时间和恢复阶段。 |

## 解压包的本机回环样本

两个新进程使用隔离 DPAPI 数据。被控进程为该测试设备开启直连。首帧计到接收视频 sink 的首个输入缓冲。恢复计到新会话达到至少 20 个接收帧并重新收到一条顺序输入。测试只切断应用的 TLS 链路。

| 重复 | 首帧 ms | 视频和输入恢复 ms | 编码/接收帧率样本 | 接收 RTP Mbps 样本 |
| --- | ---: | ---: | ---: | ---: |
| 1 | 2381 | 4897 | 22.63 / 25.29 | 7.865 |
| 2 | 2692 | 4180 | 9.88 / 19.98 | 6.990 |
| 3 | 2637 | 2609 | 48.21 / 50.62 | 2.704 |
| 4 | 2565 | 2627 | 49.37 / 49.25 | 4.301 |
| 5 | 2537 | 2162 | 51.95 / 47.94 | 27.073 |

本记录对应 `LanRemote-0.1.0-win11-x64.zip`，SHA-256 为 `d8773f45a83d1b751ada5defd0b169b0ff0bfd1e8f37ad0b69b9470dd7a04ee3`。

## 双机验收步骤

1. 两台机器解压同一 ZIP，记录 GPU、驱动、显示模式、刷新率、网络链路及版本。用无开发工具的机器验证启动。
2. 断开专用网络外网上行并保留局域网。冷启动两边。验证发现、添加码、手动 IPv4、首次确认和重启后的识别。
3. 测试撤销后的当前连接与重连资格。检查过期码、拒绝确认、证书变化和异常断开。
4. 在变化的 1920×1080 办公桌面保持 30 分钟会话，记录发送和接收帧率、码率、卡顿和稳定性。用直连权限多次采样点击到首帧并计算 P95。
5. 分别用有线和 Wi-Fi 测试短时断网、恢复后的键鼠和释放状态。检查窗口大小、不同 DPI、中文文字、小字号、滚轮和组合键。
6. 通过外部设备测量输入到屏幕的完整延迟。软件的信令 RTT 和送显时间另记。
