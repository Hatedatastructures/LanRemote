# LanRemote 执行与验证

## 开始工作

1. 先阅读 [编码规范](Coding.md) 和 [构建说明](../Build.md)。以当前源码、目标登记、CTest 注册和实测为准。
2. 先核对任务写入范围、构建目录和正在运行的进程。有 Git 元数据时查工作树。对无 Git 元数据的工作区，修改前核对路径和文件内容，必要时保存摘要或哈希。遇到并行修改时复查受影响的文件和源码清单。
3. 根目录存在 `.codegraph/` 时，先用 `codegraph_explore` 或 `codegraph explore` 定位和理解源码，再补查实际调用者或构建登记。
4. 一个模块内同步核对符号、include、目标登记、调用者和注释。检查构建和测试入口是否引用此路径或名字。涉及平台失配、协议、存量数据或 ABI 时，保留可回放的边界用例。

## 构建、隔离与产物

使用现有构建入口和依赖。可用隔离的 CMake 二进制目录和临时运行配置验证局部改动。公共 CMake、presets、运行配置和包模板随获授权的功能变更更新。构建前确定产物路径，避免覆盖用户正在使用的二进制、设置、包及证据。测试监听以回环和隔离数据为默认。能由系统选择端口的测试优先用端口 0，存在既有固定端口时确认未占用并串行运行。

双解包在本机中继下运行，使用普通用户和各自的配置。驱动、管理员权限、显示模式及拓扑操作仅在独立测试环境取得明确授权后执行。到退出或失败时，按 PID 回收本轮启动的实例和服务，清理本轮临时配置和解包目录。验收证据和发布物按任务范围保留。

## 代码与文档同步

| 改动 | 同批核对 |
| --- | --- |
| 参数、返回、错误、发送顺序、借用、线程、关闭 | 调用点、紧邻声明的注释、对应的行为与生命周期用例 |
| 入口、模块职责、关键调用链 | [架构](../Architecture.md)、[跨平台架构](../CrossPlatform.md)、所属模块的入口说明 |
| 通道、配置、命令、部署和用户可见行为 | [Flutter 界面](../FlutterUi.md)、构建、打包及部署说明 |
| 文件路径、目标和验收命令 | CMake 或平台工程登记、脚本入口及 [构建说明](../Build.md) |

## 按目录选择验证入口

- 先以目录和实际所有权列出文件。记录手写、生成、依赖和本地证据，单独核对构建、清单、锁文件等声明式输入的引用。
- 查当前以及拟改的名字。核对 C++ include、目标登记、资源绑定，Dart 生成与覆写入口，Go 可见性与构建标记，脚本参数及调用者。
- 核对外部契约。按涉及的路径比较协议字节和校验结果，或运行旧格式读取、通道、注册表、SQLite、安装和升级用例。
- 用接口头的真实编译参数做单头编译。核对新增依赖和 owner，审查回调与资源生命周期。格式化只选择本次的手写文件。
- 按下面的模块选择现有验证。记录配置、工具链、测试注册、实际命令和结果。静态检查、编译、功能回环、实机互操作、压力和性能分别记账。报告中标明未运行项。

| 模块 | 可复用验证入口 |
| --- | --- |
| `Include/LanRemote` 与 `Src/LanRemote/Core` | `lr_core_tests` 和 CTest `core`。编译公开头，并在大小写敏感环境核对 include。 |
| `Src/LanRemote/Signaling` | `signaling` preset，CTest `core`、`tls`。Windows TLS 测试再覆盖本地 DPAPI。 |
| `Src/LanRemote/Controller` | Linux `LR_LINUX_VIEWER` 构建 `lr_portable_viewer`、`lr_portable_lan_probe`。 |
| `Src/LanRemote/Media` | Windows 和 Linux viewer 构建 `lr_media`。Windows 运行 `media_loopback`、`video_rollback_loopback`。 |
| `Src/LanRemote/Platform/Windows` | Windows 原生 CMake 和 CTest，包括输入、配对、远控回环和接收视图。 |
| `Apps/CrossPlatform/lib`、`test` | Flutter 工作区内 `flutter analyze`、`flutter test`。 |
| `Apps/CrossPlatform/windows/runner` | `Build-FlutterWorkspace.ps1` 和 `Test-FlutterProduct.ps1`。 |
| `Apps/CrossPlatform/linux/runner` | `Build-LinuxWorkspace.sh`、`lr_linux_discovery_probe`。 |
| `Services/Hub`、`Test/LanRemote/Hub` | 独立 CMake 构建及 CTest。涉及账户与访客时同步核对 `TestV2.py`。 |
| `Services/Turn` | 模块内 `go test -mod=readonly ./...`，分别核对 Windows 与非 Windows 构建标记。 |
| `Test/LanRemote/Unit`、`Integration` | 根 CMake CTest，Go 夹具、Shell 和 PowerShell 探针。互操作在隔离环境确认。 |
| `Scripts` | PowerShell 解析检查、`bash -n`、Python `ast.parse`，并通过对应构建或包验证入口参数。 |
| `Packaging/Server`、`Packaging/Windows` | 核对 SQL、服务配置、WiX、包清单和实际发布路径。 |

下列命令按当前目录盘点手写源码与资源定义，排除生成物和历史验收证据。

```powershell
$Excluded = '(^|[\\/])(\.dart_tool|\.widget_preview|\.git|build|ephemeral|Generated Files|packages|obj|bin|Evidence|_deps|node_modules|\.vs)([\\/]|$)'
$Extensions = '\.(cc|cpp|cxx|c|h|hpp|inl|cppm|dart|go|ps1|psm1|sh|py|bat|cmd|rc|wxs|sql)$'
$Sources = @(rg --files --hidden --no-ignore Include Src Test Scripts Packaging Services Apps Docs |
    Where-Object {
        $_ -match $Extensions -and $_ -notmatch $Excluded -and
        $_ -notmatch '[\\/]generated_plugin_registrant\.'
    })
$Sources | Group-Object { Split-Path $_ -Parent } | Sort-Object Name | Select-Object Count, Name
$Sources.Count
```
