# LanRemote

把书房电脑的桌面带到笔记本、手机或平板上。两台设备在同一局域网时可以直接连接。出门后，也可以通过自己的中继服务器访问已配对设备。

[下载发行包](https://github.com/Hatedatastructures/LanRemote/releases) · [快速开始](Apps/CrossPlatform/QuickStart.md) · [远控延迟对比图](Docs/Performance.md) · [版本说明](Docs/Releases/v0.6.52.md) · [构建指南](Docs/Build.md)

[![Windows 远控窗口，左侧是刚保存的骑行计划，右侧打开了控制中心](Docs/Media/Windows.webp)](Docs/Media/Windows.mp4)

**[看 22 秒远控演示](Docs/Media/Windows.mp4)** · 1080p / 60 fps · MP4，3.4 MiB · [可选中文字幕](Docs/Media/Windows.zh-CN.srt)

点「连接」约 2 秒后，视频切到远控窗口。打开「控制中心 → 画质」，把帧率调到 60 帧/秒。接着在远端打开「周六骑行.txt」，把集合时间从 08:30 改成 09:15。保存后关掉文件，重新打开确认修改，再退出远控。

演示使用模拟设备列表和隔离的样例桌面。远控窗口来自 Windows 客户端，画面和键鼠输入通过本机 WebRTC 回环传输。

## 我需要下载什么？

| 想做的事 | 选择 | 说明 |
| --- | --- | --- |
| 让 Windows 电脑长期接收连接 | Windows 11 x64 MSI | 安装接收服务。关闭工作区后，接收服务仍可运行。 |
| 在另一台 Windows 电脑上发起连接 | Windows x64 ZIP 或 MSI | 使用 ZIP 时完整解压，再运行 `LanRemote.exe`。 |
| 用手机或平板控制电脑 | Android arm64 APK | 支持触控、远程终端和文件传输。也可从 Windows [连接 Android 设备](Docs/PhoneControl.md)。 |
| 从 Ubuntu 桌面连接 Windows | Linux amd64 DEB | [局域网主控预览](Apps/CrossPlatform/linux/QuickStart.md)。 |
| 跨网络使用自己的服务器 | 名称含 Server 的服务包 | [Windows 部署](Packaging/Server/Windows/README.md) 或 [Linux 部署](Packaging/Server/Linux/README.md)。 |

发行包以对应版本的下载列表为准。安装前可以用同一版本的 `SHA256SUMS.txt` 核对文件。

## 第一次连接

以两台在同一局域网的 Windows 电脑为例。

1. **在被控电脑上开启接收。** 进入「本机接收」。安装版先打开被控端管理，便携版直接开启「允许远控」。选择局域网接收并生成添加码。
2. **在主控电脑上添加设备。** 打开「全部设备 → 添加设备」，粘贴添加码，点击「核对设备」。核对设备名，并在被控电脑上处理确认提示。
3. **进入桌面。** 选中设备，点击封面或列表中的「连接」。要发文件，回到工作区点「文件传输 → 发送文件」，等对方确认后查看进度。
4. **结束连接。** 点击「断开」。Windows 主窗口的关闭按钮会把工作区隐藏到托盘。需要停止接收时，请在被控电脑的「本机接收」中关闭接收。

添加码只交给可信的人。便携版的局域网添加码可以长期有效，配对后可手动使它失效。

## 连接或画面有问题？

- **列表里找不到电脑**　确认被控端开启了接收、两端选择了正确的网卡，再试用添加码配对。参阅 [Windows 局域网配置](Packaging/Windows/QUICKSTART.md)。
- **鼠标拖动有明显延迟**　打开会话的「连接详情」，先看实际连接路径、帧率和码率。先用较低分辨率对照，再逐项调整画质，区分网络、编码和显示造成的等待。
- **文字发虚**　对照远端采集尺寸、解码尺寸和本地窗口大小。放大低分辨率画面时，可尝试「跟随远端屏幕」。具体上限取决于双方编解码能力。
- **需要第二块屏幕**　虚拟屏需要兼容驱动和被控端授权。无线副屏仍缺少完整的实机验证，详见[版本说明](Docs/Releases/v0.6.52.md)。

## 开发与验证

工作区使用 Flutter。C++20 核心负责协议、输入和媒体处理，Windows 会话窗口使用 Win32 与 D3D11。自建服务由负责账号与信令的 [Hub](Services/Hub) 和负责媒体转发的 [TURN](Services/Turn) 组成。

只验证平台无关核心时，在仓库根目录使用 CMake 3.25 以上版本和 C++20 编译器。

```sh
cmake --preset core
cmake --build --preset core
ctest --preset core --output-on-failure
```

完整客户端、Android APK、Linux 主控、Windows 安装包和服务端分别有独立的[构建入口](Docs/Build.md)。修改前请阅读[执行与验证](Docs/Standards/Execute.md)及[编码规范](Docs/Standards/Coding.md)。

[源码目录](Docs/SourceLayout.md) · [架构](Docs/Architecture.md) · [媒体后端](Docs/MediaBackend.md) · [工作区](Docs/FlutterUi.md) · [移动端验收](Docs/MobileDelivery.md) · [历史缺陷回归](Docs/Regression.md) · [属性测试与证明](Docs/Invariants.md) · [验收记录](Docs/Acceptance.md)

## 许可

LanRemote 使用 [MIT 许可](LICENSE)。发行包中的第三方组件遵循[各自的许可](Packaging/Windows/THIRD-PARTY-NOTICES.md)。
