<div align="center">
  <h1>LanRemote</h1>
  <p><strong>局域网优先、电竞级低延迟跨平台远程桌面与远程终端</strong></p>
  <p>
    <a href="https://github.com/Hatedatastructures/LanRemote/actions/workflows/ci.yml"><img src="https://github.com/Hatedatastructures/LanRemote/actions/workflows/ci.yml/badge.svg" alt="CI" /></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-blue.svg" alt="MIT License" /></a>
  </p>
  <p>
    C++20 · Win32 / D3D11 / DXGI · NVENC / NVDEC · DirectLan URO+FEC · Flutter 跨端工作区
  </p>
</div>

## 核心特性

- **极速局域网直连传输（DirectLan URO + RS-FEC）**：局域网优先启用自研 UDP + AVX2 Reed-Solomon FEC 直连通道与高优先级输入快通道（高频指针移动无锁 UDP 直发，点击/键盘/滚轮走有序可靠 SCTP 并原子附带最新坐标），跨网与弱网自动回退至 TLS/ICE/TURN 中继。
- **高刷高画质硬编硬解**：支持 H.264、HEVC（H.265）与 AV1 硬件编解码，最高支持 4K/8K、160–240 fps 与最高 500 Mbps 目标码率（含 4:4:4 真彩模式与 HDR 10-bit 串流），搭配实时突发帧率 HUD 与连接性能折线图。
- **原生分辨率虚拟屏与并行桌面**：集成可选 SudoVDA IddCx 虚拟显示驱动，支持按主控端真实分辨率接管虚拟屏、顶部标签一键新增/切换并行虚拟桌面以及拖出多窗口分屏。
- **零弹窗安装版后台接收服务**：Windows MSI 安装包内置 `LanRemoteReceiver` 系统服务与托盘守护进程，支持开机自启、同局域网自动发现与免批准直连、跨 UAC/安全桌面输入，以及独立被控访问密码与防窥熄屏。
- **全功能工作区与移动端原生直连**：内置 ConPTY 远程终端、拖拽/剪贴板文件与富文本同步、系统声音共享与双向语音；Android 手机/平板支持原生 `MediaCodec` 硬解直连、10 点原生触控与自适应布局。

## 快速开始

### Windows 安装使用

1. 安装 `LanRemote-<version>-win11-x64.msi`（或解压便携 ZIP 启动 **LanRemote.exe**）。安装版自动配置防火墙规则并后台拉起 `LanRemoteReceiver` 服务。
2. 同局域网设备打开「允许远控」后即可在「我的设备」自动发现并直连；也可通过一次性/固定期限添加码配对，或登录同一自建中继账号实现跨网发现与连接。
3. 远控窗口采用 Windows 11 原生透明材质顶栏，支持 `F11` 全屏、`Ctrl+Alt+Home` 唤出控制中心、`Ctrl+Alt+M` 游戏相对鼠标锁鼠；顶部标签栏右侧 `+` 可快速新建并行桌面。

详细操作见 [快速开始](Apps/CrossPlatform/QuickStart.md) · [Windows 防火墙配置](Packaging/Windows/QUICKSTART.md)。

### 从源码构建与验证

准备 [构建说明](Docs/Build.md) 中列出的 Flutter SDK、MSVC（VS Build Tools）、GStreamer MSVC x64、Boost 与 OpenSSL，在 x64 开发者 PowerShell 中运行：

```powershell
# 构建并打包 Windows 客户端 Release 与发布 ZIP
.\Scripts\Build-FlutterWorkspace.ps1 -FlutterSdk '<path-to-flutter>' -RunChecks -ReleasePackage

# 运行核心与硬件基准原生测试
ctest --test-dir out/windows-x64-nmake --output-on-failure
```

打包产物默认输出至 `dist/windows`（包含 ZIP、MSI 与 SHA-256 校验文件）。Android 客户端使用 [Build-AndroidClient.ps1](Scripts/Build-AndroidClient.ps1)，Linux 便携主控使用 [Build-LinuxWorkspace.sh](Scripts/Build-LinuxWorkspace.sh)。

## 自建中继与跨网部署

当主控端与被控端位于不同 NAT 之后，可部署 `Services/Hub`（账号、信令会合、8 位数字添加码）与 `Services/Turn`（媒体中转）：

- [Windows 服务部署指南](Packaging/Server/Windows/README.md)
- [Linux Docker Compose 部署指南](Packaging/Server/Linux/README.md)

## 文档导航

| 架构与开发 | 规范与验证 |
| :--- | :--- |
| [仓库目录说明](Docs/SourceLayout.md) | [C++ 与跨端编码规范](Docs/Standards/Coding.md) |
| [系统架构说明](Docs/Architecture.md) | [执行与验证规范](Docs/Standards/Execute.md) |
| [全平台架构与交互](Docs/CrossPlatform.md) | [完整构建与依赖说明](Docs/Build.md) |
| [媒体后端设计](Docs/MediaBackend.md) | [发行包校验与实测验收](Docs/Acceptance.md) |
| [Flutter 工作区界面](Docs/FlutterUi.md) | [8K/高刷媒体探针记录](Docs/Evidence/advanced-media-20261121.md) |
| [产品路线图](Docs/Roadmap.md) | [移动端交付说明](Docs/MobileDelivery.md) |

## 开源协议

本项目基于 [MIT License](LICENSE) 开源，第三方运行时与组件许可说明见 [THIRD-PARTY-NOTICES.md](Packaging/Windows/THIRD-PARTY-NOTICES.md)。
