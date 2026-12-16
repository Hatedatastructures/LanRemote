# LanRemote 全平台架构与交互

目标是 Windows、macOS 和 Linux 提供主控与被控，Android 手机和平板、iPhone 和 iPad 先提供主控。各端沿用同一套设备身份、配对和撤销流程。当前 0.6.0 提供 Windows 主控与被控，以及 Ubuntu 24.04 x64 的局域网主控预览。账号与协助可由 Windows 客户端通过两种自建服务使用。[实际验收](Acceptance.md)

## 架构选择

### 当前可执行入口

[Windows 工作区](../Apps/CrossPlatform/windows/runner/Workspace/Bridge.cpp) 和 [Linux 查看端](../Apps/CrossPlatform/linux/runner/VideoWindow.cpp) 使用 Flutter 加原生窗口。Linux 按需安排 GLib 主循环回调合并移动，避免固定的 8 ms 等待。Android 原生输入和浏览器事件分别由 [Flutter 触控层](../Apps/CrossPlatform/lib/mobile/desktop/desktop_input_layer.dart) 与 [浏览器脚本](../Apps/CrossPlatform/assets/desktop/input.js) 处理。iOS 的 [AppDelegate](../Apps/CrossPlatform/ios/Runner/AppDelegate.swift) 负责网络状态和文件接口，[LanRemoteActivity](../Apps/CrossPlatform/ios/Runner/LanRemoteActivity.swift) 对接音频和手柄事件。

下面的平台能力表包含规划目标。共享 Dart 内核和资源可以独立验证。iOS 仍需 Xcode 编译、签名及设备验收，Linux 还需桌面会话、发现及实际网络验证。

### 平台规划

公共核心使用 C++20。设备证书、授权、信令、协议编解码、输入顺序和会话代次由核心维护。保留现有 WebRTC 互通和自建服务协议。按照端的实现顺序，把生命周期逐步从 Windows 的 DesktopService 提出。核心接收系统权限变化、网卡变化、音视频能力和窗口输入事件，界面接收会话快照及可操作的失败原因。设备信任和重连状态随会话入口统一检查。[现有架构](Architecture.md)

设备、接收、配对和设置迁移到 Flutter，Qt 依赖为零。Windows 的验证版已用平台通道调用 C++。各端根据屏幕宽度和输入方式调整通用页面，视频表面、系统菜单、焦点、手势、权限及文件选择继续通过平台实现。Intel Mac 单独跟踪 Flutter SDK 支持和真机签名发布。[Flutter 迁移说明](FlutterUi.md)

界面只提交创建、连接、取消、读取快照及退出等操作。平台桥接明确返回值和缓冲区所有权。媒体优先复用 GStreamer 的 WebRTC 元件，平台负责采集、硬件编解码和图像呈现。Linux 在实际驱动上探测 VA-API、NVDEC 等路径。GPU 表面和高频输入由原生链路管理，界面只绑定可呈现对象和低频统计。会话关闭先停止输入并释放已按下的键，再关闭通道和画面。旧会话回调通过代次隔离。[GStreamer 跨平台硬件后端](https://gstreamer.freedesktop.org/features/)

## 平台能力与首批验收

| 平台 | 客户端与被控端实现 | 首批实机组合和发行形式 |
| --- | --- | --- |
| Windows | Flutter 工作区与独立 Win32 会话。WGC、D3D11 和 Media Foundation/DXVA。保持已登录普通桌面的输入权限规则。 | 先沿用 Windows 11 x64。覆盖 Intel、AMD、NVIDIA，分开验收集显、独显、混合显卡和多 DPI。ARM64 独立验证本机构建、运行库和硬件路径。 |
| macOS | Flutter 界面和 AppKit 会话表面。主控用 VideoToolbox。被控用 ScreenCaptureKit，需要系统录屏授权。键鼠需另授辅助功能权限。 | 先 Apple Silicon，再验 Intel x64，分别记录系统版本、外接屏和功能。提供签名、公证的应用包。 |
| Linux | Flutter 界面。GNOME Wayland 被控使用 ScreenCast/RemoteDesktop Portal、PipeWire，按门户能力用 EIS/libei 或 D-Bus Notify。实际 Xorg 会话另验其采集和输入后端。 | Ubuntu LTS GNOME Wayland x64 先过完整流程。再覆盖 KDE Wayland、Xorg、ARM64。验收记录写明发行版、合成器、门户和显卡版本。 |
| Android | Flutter 界面。Kotlin 接系统 DNS-SD、外接键鼠、软键盘和返回键，MediaCodec 解码到 Surface。 | ARM64 首测不同系统和芯片组合。覆盖 Pixel、三星、小米等的手机、平板与横屏/分屏，再扩展其他机型。签名 APK 和商店包逐个验收。 |
| iOS/iPadOS | Flutter 界面。UIKit 承载原生视频表面，VideoToolbox 解码。使用 Bonjour/Network framework 发现，按需申请本地网络与扫码权限。 | 真机覆盖 iPhone、iPad、外接键鼠、分屏、横竖屏和锁屏恢复。使用 Xcode 签名经 TestFlight 实测，再准备上架。 |

iPhone 和 iPad 的产品范围是主控。Android 被控若开展，另验屏幕共享授权、输入权限与发行要求。iOS/iPadOS 的局域网权限需要真机测试，macOS 的录屏和辅助功能是两项独立授权。 [Apple 局域网权限](https://developer.apple.com/documentation/technotes/tn3179-understanding-local-network-privacy) · [ScreenCaptureKit](https://developer.apple.com/documentation/screencapturekit) · [VideoToolbox](https://developer.apple.com/documentation/videotoolbox) · [macOS 公证](https://developer.apple.com/documentation/security/resolving-common-notarization-issues) · [RemoteDesktop Portal](https://flatpak.github.io/xdg-desktop-portal/Docs/doc-org.freedesktop.portal.RemoteDesktop.html) · [Android 编解码能力](https://developer.android.com/media/optimize/performance/codec) · [Android 局域网权限](https://developer.android.com/privacy-and-security/local-network-permission) · [Android 屏幕共享](https://developer.android.com/media/grow/media-projection)

## 兜底机制

| 触发情况 | 继续使用的方式 |
| --- | --- |
| 路由器隔离组播、发现不到设备 | 支持粘贴一次性添加码、扫码或输入地址。手动入口同样检查设备证书。系统禁止本地网络时，给出对应设置入口。已配置公网服务的设备可通过该服务连接。 |
| UDP 被限制、接口切换或手机切网 | 已验证的局域网优先选直连。配置自建服务时依次尝试 UDP 直连、TURN UDP、TURN TLS 443。重连重新认证和协商，保持端到端加密与撤销约束。连接中显示当前路径，以及切换是因直连失败还是网络变化。 |
| 实际解码失败、弱网或温控降频 | 以双方运行时探测和短时解码结果选择后端。高级硬件档失败时重新协商 H.264 SDR。硬解不可用时尝试软件 720p30，再按能力降低尺寸或帧率。记录实际后端与降档原因。 |
| HDR 屏、虚拟屏或高刷模式不可用 | 使用物理屏按比例适应窗口，按双方能力协商 SDR 色调映射与刷新率。旋转、缩放和黑边都用当前有效画面重新计算输入坐标。 |
| 只能共享屏幕或系统撤回输入权限 | 经本机允许后提供只观看，明确提示如何打开输入权限。断开、失焦、锁屏或撤销授权时释放键鼠。采集权限也失效时结束会话并显示下一步。 |
| 密钥存储服务不可用 | 按平台使用 DPAPI、Keychain、Android Keystore 保护的密文或 Linux Secret Service。无法安全持久化时明确告知，可另做显式的临时会话选项。 |

兼容性按设备能力和系统实际结果决定。Android 的系统版本、芯片和厂商驱动共同决定可用解码器。样机表覆盖触屏和蓝牙外设、中文输入法、权限撤回、后台恢复、Wi‑Fi 与移动数据切换。Linux 同时记录桌面和门户后端。macOS 分开测 Apple Silicon 和 Intel。替换设备、驱动或系统版本后重测出问题的组合。[Android 编解码能力](https://developer.android.com/media/optimize/performance/codec) · [RemoteDesktop Portal](https://flatpak.github.io/xdg-desktop-portal/Docs/doc-org.freedesktop.portal.RemoteDesktop.html)

## 各端的使用方式

桌面端默认打开设备列表，每行显示名称、当前状态和连接。列表上方提供搜索和添加。需要别人连进来时，切到「本机接收」，同屏看到开关、配对入口和正在连接的人。网络参数及证书放进对应设置。使用系统字体、标题栏、菜单和焦点状态，配色收在关键动作上。

手机竖屏优先添加设备和再次连接。扫描电脑显示的短期授权码后核对设备名，明确区分等待对方同意和已连接。横屏会话全屏呈现远端桌面，保留靠手边的菜单入口。默认支持可单手使用的触控板，提供直接触摸、右键、滚轮和随手唤起软键盘的方式。系统返回手势优先收起浮层或提示结束会话。

平板用实际窗口宽度适配左右分栏和全屏，支撑外接键鼠。改变分屏比例、设备方向和虚拟屏尺寸时更新视口与坐标。带键盘时显示可用快捷键，焦点在应用菜单期间交给本机。大小变化应保持选中的设备和实际会话。

UU 当前下载中心列 Windows、macOS、Android、iOS 与 Android TV。电脑交互把进入桌面和会话中的控制中心分清楚。手机把直接触摸、指针、虚拟键位和手柄分别呈现，副屏功能给分辨率、方向、画质与触控选项。可复用的是这些可操作的步骤。Linux 桌面交付按 LanRemote 自己的测试矩阵验收。[UU 下载中心](https://uuyc.163.com/download/) · [电脑远控](https://uuyc.163.com/help/20241203/40220_1197651.html) · [移动键位](https://uuyc.163.com/features/keyboard/) · [无线副屏](https://uuyc.163.com/help/20260311/40220_1286375.html)

## 实施与验收顺序

1. 验证 Windows 界面换页、窄窗首屏添加码、旧资料迁移及核心测试。把 OpenSSL 信令从 DPAPI 存储中拆出，Linux 先跑协议和相互认证。
2. Linux 主控先连现有 Windows 被控，完成安全持久化、发现、画面、键鼠、撤销和断线恢复。该会话路径跑通后做 GNOME Wayland 被控，再扩展桌面后端。Windows 和 Linux 真机两向互验。
3. Android 主控首先跑通实际硬件解码、触控、系统键盘和切网。Apple 端在 Xcode 工具链接入 macOS 主控、iPhone 与 iPad 主控及 macOS 被控。各端继续使用相同的配对与授权机制。
4. 再公开支持的设备组合和安装包。每端从安装开始验收，覆盖首次配对、回连、撤销、渲染、输入、掉线、权限变化和退出。高分辨率、高刷、HDR、虚拟屏按组合实测后展示。

## 0.4.0 的跨平台开发记录

以下 `out/` 路径记录当时的本地文件名，历史构建输出不随当前源码分发。

- **公共信令。** 证书生成、读取与指纹计算可独立于 Windows 构建。DPAPI 存储使用原来的设备身份与信任格式。Ubuntu 26.04 WSL、GCC 15.2、Boost 1.91、OpenSSL 3.5.5 的协议与双向 TLS 测试为 2/2，重复十轮通过。覆盖正确证书、指纹不匹配、未知对端和未完成消息。Linux 构建（`out/cross-platform-signaling-wsl.log`） · 重复测试（`out/cross-platform-signaling-repeat.log`） · [构建入口](Build.md#公共信令构建)
- **Windows 界面。** 原生应用改为「设备」「本机接收」切换。去掉套卡和重复大标题，常用连接留在设备行，接收选项可展开。解包程序在 150% DPI 下通过宽窄窗与深浅色检查，500 DIP 窄窗的接收开关及生成码入口在首屏。验证搜索、备注、置顶、重启、重试以及保留已由 0.3.0 写入的设备身份、信任和画质。[设备页实拍](Evidence/cross-platform/paired-narrow-light.png) · [接收页实拍](Evidence/cross-platform/receiving-narrow-light.png) · [自动化记录](Evidence/cross-platform/workspace.json)
- **Windows 验证包。** CTest 5/5，412 个包内文件哈希通过，15 项解包媒体探针通过。两个真实应用进程在一台 Windows 上通过自建服务配对、播放桌面、重启回连及撤销。在隔离测试中切断正在使用的 UDP 中继，11.705 秒后得到 TURN TLS 路径上的新帧率统计。该值包含统计等待时间。构建日志（`out/cross-platform-windows-build-r2.log`） · 包级回归（`out/cross-platform-windows-package-test-r2.log`） · [双应用记录](Evidence/cross-platform/paired-apps.json) · Windows 验证包（`out/cross-platform-preview/LanRemote-0.4.0-win11-x64.zip`）

该阶段的 Linux 证据覆盖核心与信令。图形主控在随后 0.5.0 开始交付。

## 0.5.0 客户端

Windows 发行使用 Flutter 工作区、原生会话窗口和状态事件订阅。包级检查包含真实桌面、文件对话框、撤销、旧资料迁移、20 对性能样本和 30 分钟送显。 [Windows 验收](Acceptance.md#050-flutter-windows-11-x64)

Linux 的首批交付是 Ubuntu 24.04 amd64 主控预览。Flutter 复用设备页，GTK 提供原生会话表面，C++ 主控使用已有信令和 GStreamer。接入 Avahi 的 IPv4 服务发现和 Secret Service 身份存储。隔离环境从安装包验证实际设备列表、配对、GTK 出画、输入和撤销。原计划中的真机互控、Linux 被控以及 Apple、Android 客户端仍沿用上面的平台适配顺序。[Linux 验收](Acceptance.md#050-linux-主控预览)
