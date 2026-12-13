# LanRemote 项目指令

每次工作先读 [执行与验证](Docs/Standards/Execute.md) 和 [编码规范](Docs/Standards/Coding.md)。构建入口与依赖见 [构建说明](Docs/Build.md)。根目录存在 `.codegraph/` 时，先用 CodeGraph 查找或理解源码。

## 工程与契约

- Windows 客户端沿用 Flutter 工作区、C++20 核心和 Win32/D3D11 会话窗口。新增依赖保持零 Qt。
- C++ 头文件位于 `Include/LanRemote`，私有头放在所属模块的 `Detail/`，C++ 实现文件位于 `Src/LanRemote`，原生测试位于 `Test/LanRemote`。项目自有 C++ 文件和目录使用 PascalCase，Flutter 工具链路径使用其规定的拼写。
- 项目自有手写标识符使用 PascalCase。C++ 私有状态成员加末尾下划线，Dart 私有声明保留前导 `_`。平台入口、覆写、生成代码、协议、方法通道、持久化和脚本公开参数沿用各自契约。
- 改名和结构调整按实际模块所有权推进。同步核对调用方、构建登记、受影响的契约注释和文档，使用对应的现有测试验收。

## 执行边界

日常测试使用普通用户、回环和隔离配置。双解包经本机中继同时运行。构建优先复用固定的 `out/windows-x64-nmake` 与 `out/FlutterWindows`，禁止随手新建额外临时命名的 `out/*` 构建目录。任务结束回收本轮启动的进程、临时服务、配置及解包目录，保留验收证据和发布物。驱动、管理员权限、显示模式及拓扑操作仅在独立测试环境取得明确授权后执行。
