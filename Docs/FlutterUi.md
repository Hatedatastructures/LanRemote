# LanRemote 界面迁移到 Flutter

## 框架选择

LanRemote 采用 Flutter 共享设备、接收、配对和设置界面。C++ 管理设备身份、授权、寻址、编解码及键鼠。Windows 通过 MethodChannel 提交命令，EventChannel 发送变化的状态快照，恢复前台时读取一次当前状态。Windows 的键鼠和视频送显在独立 Win32/D3D11 会话内完成。Qt 依赖为零。[接入代码](../Apps/CrossPlatform/windows/runner/Workspace/Bridge.cpp) · [Flutter 原生互操作](https://docs.flutter.dev/platform-integration/platform-channels)

| 框架 | 适合的范围与需要验证的成本 |
| --- | --- |
| **Flutter，当前选型** | 一套可自定义界面覆盖 Windows、Linux、macOS、Android 和 iOS。平台通道可调用现有 C++。桌面和手机可以共享交互组件并按宽度换导航。官方已公布逐步退出 Intel Mac 支持，需要维护明确的版本兼容表。[支持平台](https://docs.flutter.dev/reference/supported-platforms) |
| Avalonia | 适合偏桌面、使用 .NET 和 XAML 的产品。也支持 Android 和 iOS，移动发布受 .NET MAUI 的支持周期约束。Linux 默认 X11，原生 Wayland 可选且仍需逐项验证。[平台支持](https://docs.avaloniaui.net/Docs/supported-platforms) · [Linux 后端](https://docs.avaloniaui.net/Docs/platform-specific-guides/linux) |
| Compose Multiplatform | Android 原生对接方便，桌面和 iOS 也有共享 UI。采用 Kotlin 工具链，桌面发布包含 JVM 运行时。仍需接现有 C++ 及平台窗口和视频表面。[兼容版本](https://kotlinlang.org/Docs/multiplatform/compose-compatibility-and-versioning.html) |

macOS 的 Intel 目标先以能在相应机器上构建、签名和运行的 Flutter 版本验收。后续是否保留单独的旧机分支，以安全更新和用户覆盖判断。Linux 上 Flutter 界面能启动与 GNOME/KDE 是否授予采集、控制是两项独立测试。移动端的软键盘、触控、系统文件选择和视频表面逐端接入。[跨平台系统适配](CrossPlatform.md)

## 界面

Windows 主窗口以 848 × 584 逻辑像素（约 1.452∶1）在主显示器的可用工作区居中打开。Windows 缩放为 150% 时对应 1272 × 876 像素。空间不足时按同一比例缩小，跨显示器移动时按目标工作区和 DPI 重新计算。标题栏可拖动，保留最小化和关闭。边框、标题栏双击和系统命令均不能拉伸或最大化主窗口。独立的 Win32/D3D11 远控会话仍支持调整尺寸、最大化和全屏。会话内的画质和显示器子窗口按其宿主布局。[工作区尺寸](../Apps/CrossPlatform/windows/runner/Win32Window.cpp) · [标题栏](../Apps/CrossPlatform/windows/runner/WindowChrome.cpp)

「我的设备」在没有电脑时显示添加入口和本机接收状态。有电脑时，侧栏显示电脑搜索、按系统区分的电脑列表和「全部设备」，可按名称、地址和系统搜索。选中单台电脑后使用「连接桌面」或「配对」，更多操作在设备名称旁的菜单内。「全部设备」支持按在线、局域网和已置顶筛选。可用空间较小或文字放大时，侧栏折叠，搜索和列表入口移到主区。移动主控在「本机接收 → 已授权移动主控」管理。[设备工作区](../Apps/CrossPlatform/lib/windows_devices_workbench.dart)

「远程协助」按邀请和主动协助两个方向提供下一步操作。「本机接收」将接收开关、添加码有效期、屏幕状态和已授权设备分开。中继数字码使用 120 秒的一次性请求。工作区状态字段 `autoApprovesPairing` 为真时，添加码旁会提示配对后可直接远控。工作区状态字段 `canChooseLanCodeDuration` 为假时，安装版代理使用固定的两分钟局域网码。便携版局域网码默认「永久有效」，自定义时长须为正整数且短于原生运行时按永久码处理的 50 年阈值。「设置」按常规、网络与服务、本机与诊断分组，切换分组保留未提交的网络偏好。非会话操作的结果提示保留在收到该结果的页面，通道故障和会话授权仍在当前页面可见。

安装版的接收状态、中继和配对在主窗口的「本机接收」中显示。安装时获授权的 Windows 账户日常用普通权限打开界面，即可修改接收设置和发起远控。「免确认连接」默认关闭，开启后仍需逐台授权。需要访问登录屏、锁屏和 UAC 时，在同一页启用「允许控制 Windows 安全桌面」。已授权的远控会话用 Ctrl+Alt+End 请求 Ctrl+Alt+Del，实际执行受 Windows 本机策略管理。

Windows 主窗口的关闭按钮将界面隐藏到系统托盘。点击图标恢复主窗口，右键选择「退出界面」结束前端进程。安装版的接收服务继续运行。

Windows 新配置默认浅色。侧栏与主区使用不同明度的底色，选中项与主按钮跟随 Windows 强调色。「设置 → 常规」支持跟随系统、浅色或深色。未保存偏好时可通过 `LanRemote.exe --theme=light` 或 `LanRemote.exe --theme=dark` 指定启动主题。[工作区配色](../Apps/CrossPlatform/lib/winui3_controls.dart) · [会话配色](../Include/LanRemote/Platform/Windows/Detail/SessionStyle.hpp)

标题栏的「会话控制」位于窗体三键左侧。主菜单显示当前显示器、串流尺寸、声音状态和连接详情。通过显示器列表在同一个会话窗口切换画面。列表末尾提供全屏和红字「退出远控」，F11 显示为快捷键。剪贴板、文件、输入文字和触控方式位于「会话工具」。打开时释放远端按键，按 Esc 或点回有效画面后继续远控。全屏时将指针移到顶部中央，或按默认的 Ctrl+Alt+Home 唤出控制。断开后可在同一窗口重试。[原生会话窗口](../Src/LanRemote/Platform/Windows/Desktop/SessionWindow.cpp) · [Segoe Fluent Icons](https://learn.microsoft.com/en-us/windows/apps/design/iconography/segoe-fluent-icons-font)

「设置 → 常规」提供账号登录，「设置 → 网络与服务」提供自建服务和网络偏好入口。会话控制里的显示器、画质和工具在选中行右侧展开。鼠标斜着移向子菜单时短暂保留原选项，竖直移向另一行立即切换，点击和键盘可直接选择。「详细画质」和「管理显示器」仍在会话内展开。画质请求按会话代次校验，关闭后释放 Flutter 视图并回到画面。[会话菜单](../Src/LanRemote/Platform/Windows/Desktop/SessionMenus.cpp) · [鼠标指向子菜单的交互原理](https://github.com/kamens/jQuery-menu-aim)

Windows 0.6.2 的应用界面以系统微软雅黑 UI 为首选，并为缺字提供后备字体。弹窗用字级和行距区分标题、说明和选项。内容滚动时标题与底部操作留在原位。分辨率选项按可用宽度等宽排列，在窄窗和较大文字缩放下自动换行。[字体参考](https://learn.microsoft.com/en-us/typography/font-list/microsoft-yahei) · [深色画质实拍](Evidence/0.6.2/quality-narrow-dark.png)

Windows 0.5.0 支持高级默认画质和本次会话画质。双向文件采用系统文件对话框，剪贴板由被控端按会话授权。旧设备身份、信任和默认画质设置按原格式读取。 [设备页](Evidence/0.5.0/devices.png) · [窄窗接收](Evidence/0.5.0/receiving-narrow.png)

## 构建

已用 Flutter 3.50.1、Dart 3.14.0、MSVC x64 19.44、GStreamer 1.28.9、OpenSSL 3.5.9 和 Boost 1.91.0 编译。依赖目录使用 Windows 构建文档中的环境变量。完整安装 Visual Studio 时运行以下命令。使用项目的本地工具链时，从 x64 开发者 shell 加上 `-DeveloperShell`。

~~~powershell
.\Scripts\Build-FlutterWorkspace.ps1 -FlutterSdk 'C:\SDKs\flutter' -RunChecks -ReleasePackage
~~~

该命令将便携包放在 `dist/windows`。可用 `-VCRedistDirectory` 传入 x64 VC++ 运行库。包内包含 Flutter 及媒体运行库、依赖清单、许可证和文件哈希。[Windows 构建说明](Build.md)

## 验证结果

0.5.0 的证据覆盖真实解包程序配对、文件对话框与双向校验、撤销、已有配置迁移、断线恢复、流畅度与资源占用。实机待测条件见[发行验收](Acceptance.md#050-flutter-windows-11-x64)。

### 0.4.0 验证版记录

- Windows 11 x64 从解包目录运行。121 个包内文件校验通过，Qt 和 WinUI 的 DLL 及导入均为零。150% DPI 下验证宽窗和 500 DIP 窄窗。包使用现有 C++ 探针写入的隔离 DPAPI 设备记录，截图中的设备是测试记录。[Windows 验证包](../out/flutter-release/LanRemote-0.4.0-flutter-preview-win11-x64.zip) · [宽窗实拍](Evidence/flutter-ui/flutter-paired-wide.png) · [窄窗实拍](Evidence/flutter-ui/flutter-paired-narrow.png) · [接收页实拍](Evidence/flutter-ui/flutter-receiving.png)
- 两个解包 Flutter 实例在同一台 Windows 上，从界面配置实际自建服务和证书、生成一次性添加码、配对及批准远控。主控端打开原生会话窗口并收到实际桌面帧。被控端从界面撤销信任后，会话停止。通过 MSAA 导航和读取界面，在其文本设置接口无法使用时，向测试进程拥有的窗口投递键盘输入。[双应用验收](Evidence/flutter-ui/paired-apps.json)
- Dart 静态检查通过，两个界面测试覆盖搜索、按设备身份连接、窄窗接收开关和配对入口。原 WinUI 源码也重新构建，C++ 回归 5/5。Linux、macOS、Android、iOS 的平台桥接与发行待开发及单独验收。[Flutter 构建与测试](../out/flutter-release-build.log) · [原 WinUI 构建和 C++ 测试](../out/flutter-winui-regression.log)
