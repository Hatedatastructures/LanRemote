# LanRemote 仓库目录说明

## 先看这张图

这是 `LanRemote` 仓库当前的目录布局。`Apps/` 是客户端界面和平台入口，`Include/` 与 `Src/` 是原生引擎，`Services/` 是可选的自建中继。

```text
LanRemote/
├─ Apps/CrossPlatform/           Flutter 客户端
│  ├─ lib/                       工作区入口与分层模块（`features/`、`widgets/`、`mobile/`）
│  ├─ windows/runner/            Windows 启动、界面桥接（`Workspace/`）与窗口切换
│  ├─ android/                   Android 原生桥接（`desktop/`、`fec/`、`MobileStore`）
│  ├─ linux/runner/              Linux 启动、附近设备发现和原生视频窗口
│  └─ test/                      Flutter 界面测试
├─ Include/LanRemote/            C++ 头文件
│  ├─ Core/Detail/               核心内部编解码与 IMA-ADPCM 共享头
│  ├─ Media/Detail/              媒体模块私有头文件与统一线程/编码控制头
│  └─ Platform/Windows/Detail/   Windows 平台私有头文件（`Display/`、`Desktop/`、`Runtime/`）
├─ Src/LanRemote/                C++ 实现文件
│  ├─ Core/                      控制协议（`Protocol`/`Pairing`/`WireVideo`）、授权、FEC、输入和画质规则
│  ├─ Signaling/                 设备证书、TLS、控制连接、TURN-TLS 与中继客户端
│  ├─ Media/                     采集（`HdrCapture`/`DxgiDuplicator`/`HdrTonemap`）、编码、WebRTC 与直连媒体
│  ├─ Controller/                便携主控会话，供 Linux 客户端使用
│  └─ Platform/Windows/          Windows 显示（`Display/`）、会话窗口（`Desktop/`）、运行时（`Runtime/`）与工具服务
├─ Services/                     单独部署的中继服务器
│  ├─ Hub/                       设备登记、账号、数字添加码和连接会合
│  └─ Turn/                      中转直连困难的 WebRTC 流量
├─ Test/LanRemote/               单元测试、双端回环和 Hub 测试
├─ Scripts/                      构建、打包和自动验收脚本
├─ Packaging/                    Windows 安装包定义以及中继部署脚本和模板
├─ Docs/                         架构、编码规范、使用说明和验收记录
├─ .deps/                        本机准备的 SDK、第三方库、工具和缓存
├─ out/                          本地构建目录、测试结果和候选包
├─ dist/                         发布包输出目录
└─ CMakeLists.txt                 登记 C++ 源文件、编译目标和原生测试
```

## 想改某个功能，先打开这里

| 想改什么 | 从哪份文件入手 |
| --- | --- |
| 「本机接收」页面上的开关、按钮和提示 | [receive_controls.dart](../Apps/CrossPlatform/lib/features/workspace/receive_controls.dart) |
| 「添加设备」输入框或「连接中转服务」弹窗 | [workspace_dialogs.dart](../Apps/CrossPlatform/lib/workspace_dialogs.dart) |
| Windows 设备目录、搜索、重排和选择 | [workspace.dart](../Apps/CrossPlatform/lib/workspace.dart) 与 [device_cards.dart](../Apps/CrossPlatform/lib/features/devices/device_cards.dart) |
| 手机和平板的附近设备与分组列表 | [udp_lan_discovery.dart](../Apps/CrossPlatform/lib/mobile/udp_lan_discovery.dart) 与 [home_devices_tab.dart](../Apps/CrossPlatform/lib/mobile/home/home_devices_tab.dart) |
| Android 本机媒体进程的就绪状态与备用队列 | [DaemonIpc.kt](../Apps/CrossPlatform/android/app/src/main/kotlin/org/lanremote/lanremote/phonehost/DaemonIpc.kt) 与 [FrameRelay.kt](../Apps/CrossPlatform/android/app/src/main/kotlin/org/lanremote/lanremote/phonehost/FrameRelay.kt) |
| Flutter 点下按钮后，Windows 实际调用什么 | [Workspace/Commands.cpp](../Apps/CrossPlatform/windows/runner/Workspace/Commands.cpp) 与 [Workspace/Bridge.cpp](../Apps/CrossPlatform/windows/runner/Workspace/Bridge.cpp) |
| 主窗口与被控端管理窗口之间怎么切换 | [ReceiverView.cpp](../Apps/CrossPlatform/windows/runner/ReceiverView.cpp) |
| 安装版接收服务怎么启动，为什么能操作管理员窗口 | [ReceiverService.cpp](../Src/LanRemote/Platform/Windows/ReceiverService.cpp) 和 [Receiver.wxs](../Packaging/Windows/Receiver.wxs) |
| 连接要不要本机确认，免确认对谁生效 | [Runtime/Inbound.cpp](../Src/LanRemote/Platform/Windows/Runtime/Inbound.cpp) 与 [Runtime/InputPermit.cpp](../Src/LanRemote/Platform/Windows/Runtime/InputPermit.cpp) |
| 远端画面点不动、点偏、拖动或滚轮异常 | [Desktop/InputInjector.cpp](../Src/LanRemote/Platform/Windows/Desktop/InputInjector.cpp) 和 [Input.cpp](../Src/LanRemote/Core/Input.cpp) |
| 画面黑屏、编码、解码或 GStreamer 管线 | [Endpoint.cpp](../Src/LanRemote/Media/Endpoint.cpp) 与 [EncoderControl.cpp](../Src/LanRemote/Media/EncoderControl.cpp) |
| 生成和兑换 8 位数字添加码 | [Hub 服务端](../Services/Hub/Hub.cpp)（含 `ProtocolV1.cpp` / `ProtocolV2.cpp`）和 [Hub 客户端](../Src/LanRemote/Signaling/Hub.cpp) |
| 打 Windows 安装包或部署中继 | [打包脚本](../Scripts/Package-WindowsInstaller.ps1) 和 [Windows 中继部署说明](../Packaging/Server/Windows/README.md) |

例如，排查「能看到画面但点不了任务管理器」时，先看 `Runtime/InputPermit.cpp` 的输入授权，再看 `Desktop/InputInjector.cpp` 如何调用 Windows 输入接口。核对安装版接收进程的启动权限时看 `ReceiverService.cpp`。

## `.hpp` 和 `.cpp` 放在哪里

LanRemote 沿用 Prism 的布局。公开的 [Protocol.hpp](../Include/LanRemote/Core/Protocol.hpp) 在 `Include/LanRemote/Core/`，对应的 [Protocol.cpp](../Src/LanRemote/Core/Protocol.cpp) 在 `Src/LanRemote/Core/`。模块私有头放在 `Include/` 下对应模块的 `Detail/`，例如 Windows 平台的 [FileTransfer.hpp](../Include/LanRemote/Platform/Windows/Detail/FileTransfer.hpp)。

`Apps/CrossPlatform` 保留 Flutter 所用的 `lib/`、`test/`、`windows/`、`linux/`、`runner/` 和生成目录的拼写。旧 WinUI 工程已退役，Windows 客户端由 Flutter runner 构建。
