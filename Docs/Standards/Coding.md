# LanRemote 编码规范

## 通用规则

- 项目自有手写类型、函数、枚举值、参数及局部变量使用 PascalCase，例如 `SessionWindow`、`ApplyQuality`、`FrameCount`。缩写采用项目已有拼法，例如 `Fps`、`Hdr`、`Tls`。C++ 项目宏使用 UPPER_CASE。名称表达职责和单位，例如 `TimeoutMs`、`MaxFrameBytes`。
- C++ 私有持久状态使用 PascalCase 加末尾下划线，例如 `LastSample_`。调用方可直接构造和读取的值对象及聚合使用 PascalCase 字段，例如 `VideoConfig::MaxWidth`。类内私有值对象的字段沿用值对象规则。
- 项目自有的 C++ 文件和源码目录使用短 PascalCase 名称，主体以 16 个英文字母为目标。单一主要类型的头文件和对应实现同名。有明确共同职责的共享类型可以单独组织。改名同步更新调用方及构建登记，并在大小写敏感文件系统验证。
- 目标间接口放在 `Include/LanRemote/`，例如 `<LanRemote/Core/Protocol.hpp>`。模块私有头放在 `Include/LanRemote/` 下对应模块的 `Detail/`，`.cpp` 实现放在 `Src/LanRemote/` 对应模块。CMake 对外发布 `Include`，需要读取私有头的目标声明对应模块的 `PRIVATE` 搜索路径。
- 保留 C++20 和零 Qt 依赖。以现有 CMake 源码登记、实际 include 和链接依赖核对模块边界。优先复用现有编译单元和公共类型，新增编译单元时核对各平台入口。

## 平台及数据契约

| 范围 | 规则 |
| --- | --- |
| C++ / Windows / Linux | 平台入口与覆写沿用契约，包括 `main`、`wWinMain`、Win32 回调签名、COM/XAML 绑定、GObject 回调和第三方 API。STL 要求的 `begin`、`end`、`size` 及 C++ 运算符遵循语言和库契约。 |
| Flutter / Dart | 项目自有标识符用 PascalCase，私有声明在名称前保留 `_`。文件、目录、package 名和 `_test.dart` 沿用 Dart 工具链的 lower_snake_case。保留 `main`、`build`、`initState`、`dispose`、`createState`、覆写与第三方命名参数。使用 Dart 自身的语法、格式和文档注释。 |
| Go | `package main`、`main`、`init`、`TestXxx`、接口方法和第三方签名遵循 Go 契约。首字母大小写决定可见性，私有包级符号用 lowerCamelCase 并保留原有导出面。使用 `gofmt`，保留 `_test.go`、`_windows.go` 后缀和 `Service_other.go` 的 `//go:build` 约束。 |
| PowerShell | 自有变量和参数使用 PascalCase，函数和脚本命令用 `Verb-Noun`。保留自动变量、环境变量、外部命令及脚本的既有公开参数、别名和退出码。改公开参数前查调用脚本、任务和打包入口。 |
| Shell、Python、构建与资源 | 沿用对应语言写法和现有入口。保留 shell 选项、环境变量、Python 互操作入口、CMake 预设与目标、资源 ID、WiX/XML 标识和服务名。 |
| 协议、平台通道和持久化 | 按现有契约保留线上的枚举值、字节序、字段顺序、位掩码和版本。方法与事件通道名、消息名和键、JSON tag、SQLite schema、注册表、DPAPI 以及配置字段按现有格式读写。核对枚举名称、类型名等经反射或序列化形成的隐式字段。 |
| 外部与生成物 | 第三方源码、Flutter registrant、Flutter ephemeral、SDK、锁文件和编译产物由原工具链维护。盘点和手工格式化按实际所有权选择文件。 |

## 模块职责

| 位置 | 所有权 |
| --- | --- |
| `Src/LanRemote/Core` | C++20 平台无关的控制协议、配对与信任记录格式、输入事件和质量决策。调用方持有网络、线程、窗口和系统资源。 |
| `Src/LanRemote/Signaling` | 设备身份、TLS、连接、代理和 Hub 客户端信令。基础授权在 `Core`，由 `lr_core` 编译。 |
| `Src/LanRemote/Controller`、`Src/LanRemote/Media` | 便携观看端负责编排会话，媒体端负责 GStreamer、编解码、采集和送显对接。 |
| `Src/LanRemote/Platform/Windows` | Windows 运行时、桌面窗口和输入回放、设备发现、显示控制、接收服务和系统资源。 |
| `Apps/CrossPlatform` | Flutter 工作区负责共享界面与命令，平台 runner 拥有桥接和原生窗口。 |
| `Services/Hub`、`Services/Turn` | Hub 拥有中继信令和账户状态，TURN 拥有媒体转发、准入及分配。 |
| `Scripts`、`Packaging`、`Test/LanRemote` | 构建、包和部署各自拥有入口。测试按真实模块或产品入口驱动。 |

类型定义由实际所有者维护。公开签名使用的共享值类型放在所属模块的公开头，跨文件共享的私有状态放在实现侧。单个文件使用的类型留在该文件。将公开操作放在私有状态前，每条声明定义一个字段。私有状态按更新职责分组，互斥阶段优先使用 `enum class`，可同时成立的条件用独立状态表示。调整声明时复核构造、析构、聚合初始化和线程回调的顺序。

核心控制协议的入口是 `<LanRemote/Core/Protocol.hpp>`。`Pairing.hpp` 拥有配对与信任库接口，`WireVideo.hpp` 拥有视频协商和显示协议接口，`Types.hpp` 提供共享类型。编解码实现由 `lr_core` 编译。

## C++ 排版与接口

- 头文件用 `#pragma once`，应当能在所属目标的编译参数下独立包含。实现先包含对应接口头，使用的完整类型由其定义头提供。
- 缩进四格，命名空间内部同样缩进。命名空间、类型、函数和控制体左大括号独占一行，访问控制标签与类型声明对齐。每条独立语句单独一行，相邻函数间留一行。指针和引用符号贴近类型。行宽以 110 列为目标。
- 普通函数用尾随返回类型，`-> T` 和 `-> void` 另起一行并缩进四格。构造、析构、强制 ABI 签名、运算符按契约书写。有意义且要求调用方使用的返回值加 `[[nodiscard]]`。对现有以抛错为验证结果的调用，先核对调用方的用法和构建告警。
- 别名在最小作用域声明，使用职责明确的名称。同一文件统一限定方式。类型名与字段同名时对类型使用所属命名空间。禁止 `using namespace`。标准库时间量优先用 `std::chrono`。
- 条件选值和控制分支使用带大括号的 `if`、`else if`、`else`。复杂条件用表达意图的命名布尔值或谓词，保留短路和求值顺序。公开接口的布尔模式优先用有名枚举表达。已有参数或布尔调用语义在调用方可同步迁移时调整。
- 以函数体 120 行、lambda 10 行、公共头 600 行、实现及测试编译单元 800 行为审查目标。参数优先收敛到两至三个，复杂边界才使用有共同职责的参数对象。超过目标时沿实际职责、依赖、状态所有者拆分，并记录当前约束。
- 媒体、输入和转发热路径审查阻塞调用、锁、每帧分配、字符串查找与容器增长。重试说明次数、超时、取消和最终结果。用已有时序和资源模型验证行为。

## 接口文档

新建或重构的 C++ 声明用简短中文 Doxygen。公开头的 `@file` 和 `@brief` 说明入口职责。类型、成员和枚举值写其含义。函数的 `@param` 和 `@tparam` 按签名顺序书写，有结果的函数用 `@return`，异常用 `@throws`。长流程放到所属模块文档，`@details` 只补充直接影响调用的一句。实现内的注释说明关键的顺序、约束和原因。

公开接口按实际适用的契约写明输入借用期、输出和错误、阻塞或回调线程、可并发调用范围、取消交付点、半关闭及最终释放资源的所有者。测试说明所覆盖的行为和边界。协议和数据兼容性随原有用例一起核对。日志、示例和测试报告避免包含真实密钥、完整连接码、凭据和用户数据。

[执行与验证](Execute.md)
