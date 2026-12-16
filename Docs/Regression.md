# 历史缺陷与回归入口

本次检查的基线是 `0903149`。本地和远端主分支的 41 条提交可以一一对应，最早的 `f3b9ac1` 直接导入了 0.6.51。可访问的已关闭议题和拉取请求列表为空。[历史验收记录](Acceptance.md) 还描述了导入前的问题。

下表按行为追踪。一个提交可以包含多个修复，同一缺陷也可能经历多次修改。「属性」检查一组生成的状态、顺序或参数。「回环」运行实际端点。「契约」检查工程登记、声明或编号。数学证明和反例的前提见[不变量](Invariants.md)。测试入口的存在不代表所有设备均已验收。

## 提交中明确写出的修复

| 记录 | 可重复的检查 | 保留的验证边界 |
| --- | --- | --- |
| `0903149` | [工作区事件](../Apps/CrossPlatform/test/workspace_events_test.dart) 穷举三次离开和恢复的开关顺序。对不可用、重新可用和拒绝编辑分别断言。手机媒体另有原生队列和交叉解码回放。 | 系统服务重启和厂商后台调度 |
| `e0547b1` | [平板与通知](../Apps/CrossPlatform/test/mobile_workspace_test.dart) 切换横竖屏、手机接收设置和返回路径。两种通知入口核对精确目标、过期项、队列回退和重复通知。进入终端列表不应记为成功连接。[索引](../Apps/CrossPlatform/test/device_index_test.dart) 对照线性扫描。 | 锁屏推送、真实旋转和多窗口切换 |
| `46276e4` | [PhoneTransportTest](../Test/LanRemote/Unit/PhoneTransportTest.java) 的 `panelProperties` 生成亮度、刷新率和码率档位，核对恢复值和降档保持时间。 | ColorOS 面板实际亮度和后台保活 |
| `97eed31` | 同一测试的 `queueProperties` 重放配置、同步帧、积压及音频环回，另测 [PCM 缓冲](../Test/LanRemote/Unit/Regression.cpp)。 | 现行视频队列容量与历史八槽设计不同。厂商编码器、电源和屏幕唤醒仍需硬件。 |
| `7f693b6` | [DisplayProperties](../Test/LanRemote/Unit/DisplayFixture/DisplayProperties.java) 用 128 组参数检查默认显示源和释放次数。[PhoneWindow](../Test/LanRemote/Integration/PhoneWindow.cpp) 检查 32 个隐藏窗口的标题、128 个子控件和关闭通知。 | Android 厂商反射实现与设备合成器 |
| `e0294fb` | [PhoneTarget](../Test/LanRemote/Unit/Regression.cpp) 生成同型号、多设备、地址和名字冲突。显式地址未命中时不可误选另一台设备。隐藏窗口检查渲染子控件的指针传递。 | USB 实际枚举、连接和 D3D11 实际触控 |
| `6bb83a4` | [IPC 契约](../Test/LanRemote/Unit/Invariants.py) 核对默认回环地址与端口。[Java 连接端](../Test/LanRemote/Unit/PhoneTransportTest.java) 遍历全部 16 位端口参数和 32 次早断或重连。[Kotlin 监听端](../Test/LanRemote/Unit/PhoneRelayProperties.kt) 检查 64 次替换、消息截断和状态归属，同样覆盖 `e0294fb`。 | 真实设备上的两阶段启动、退出和厂商进程管理另验。 |
| `f3f87b9` | [移动设备发现](../Apps/CrossPlatform/test/mobile_features_test.dart) 改变端口、平台与分隔符，手机接收广播不能混入桌面设备。[工作区事件](../Apps/CrossPlatform/test/workspace_events_test.dart) 穷举 256 种设备状态并重放共享手机重试与撤回。[开关参数](../Apps/CrossPlatform/test/mobile_events_test.dart) 覆盖省略、开启和关闭的九种组合。 | 真实广播、手机端提示和偏好持久化 |
| `db196cb` | [WindowsInput](../Test/LanRemote/Integration/WindowsInput.cpp) 用随机内存快照检查换序及位置变化。既有显示器消失或尺寸改变必须能被识别。 | 物理热插拔、第三块及之后的实际虚拟屏 |
| `08fbd51` | [Framing](../Test/LanRemote/Unit/Regression.cpp) 随机切分至 `StreamPerfControl` 的全部消息。[Android](../Test/LanRemote/Unit/InputProperties.kt) 枚举两位性能参数四个组合。 | 当前界面和编码策略已经演进，旧版满码率菜单不作为现行断言。 |
| `4a8f546` | [FecProperties](../Test/LanRemote/Unit/FecProperties.kt) 用独立多项式乘法生成校验，核对乱序、重复、丢片、补发、裁剪和长短分片复用。 | 实机弱网和文字清晰度 |
| `234ccb5` | [画质策略](../Test/LanRemote/Integration/ExtendedHost.cpp)、[直连媒体](../Test/LanRemote/Integration/DirectLanBenchmark.cpp) 与拖动输入回放分别检查阈值、帧和鼠标释放。 | 拖动时感知画质、窗口路由和多屏应用启动 |
| `88ec8e8` | [WindowsInput](../Test/LanRemote/Integration/WindowsInput.cpp) 验证部分提交后松键，以及触控中断后实体鼠标能接手。[移动输入](../Apps/CrossPlatform/test/mobile_events_test.dart) 验证触点取消和复用。 | 实体触控笔、真实系统提示和输入到屏幕的时间 |
| `9b1fcd9` | [workspace](../Test/LanRemote/Unit/Invariants.py) 读取三处声明，验证六个工作区消息偏移在合法范围且互不冲突。 | 新消息拥有者需纳入提取器。操作系统队列时序另验。 |

## 验收记录和其他提交

| 记录 | 性质或检查入口 |
| --- | --- |
| `8116ca1` | [ReleaseAssets](../Test/LanRemote/Unit/ReleaseAssets.py) 在不同层次的临时目录重放产物整理，核对文件、旁车摘要和无关文件排除。 |
| `c5da234` | [Nack、Reorder、Slices](../Test/LanRemote/Unit/Regression.cpp) 对照选择性重发掩码、序号回绕和切片归组。 |
| 0.6.44 | [TLS](../Test/LanRemote/Integration/Tls.cpp) 对新建的临时测试身份枚举对端时钟落后 0 到 59 秒的时间点，检查起始时间。 |
| 0.6.30 | [ExtendedHost](../Test/LanRemote/Integration/ExtendedHost.cpp) 覆盖 256 种格式回执、帧计数和尺寸组合，另对照 2,401 个整数毫秒到达点的检查计划。 |
| 0.6.38 至 0.6.39 | [输入回放](../Test/LanRemote/Integration/WindowsInput.cpp) 检查被中断的触点、边缘位置、前后顺序和延迟到达的通知。 |
| 0.6.27 至 0.6.29 | [ExtendedHost](../Test/LanRemote/Integration/ExtendedHost.cpp) 穷举一段子网的主控地址。画质建议可识别与中继共址的主控，普通对端路由仍排除本机。 |
| 0.6.22 | [图表纹理](../Test/LanRemote/Integration/DxgiSurface.cpp) 在 3168×1440、1920×872、标准横屏和竖屏两种像素格式下检查 D3D11 纹理尺寸、采样数、格式和子资源编号。覆盖当前离屏图表和实际呈现入口，原来的外部图表创建程序未随仓库导入。 |
| 0.6.18 至 0.6.24 | [FilePicker](../Test/LanRemote/Unit/Regression.cpp) 对照五态模型，探测主窗口在模态回调返回前关闭的问题。[脚本](../Test/LanRemote/Unit/WorkspaceProperties.ps1) 检查写入期间只读取完整行。外部交接程序的替换时序仍缺原环境。 |
| 0.6.13 | Hub 构建需要覆盖默认 OpenSSL 与 `HUB_SYSTEM_ARGON2=ON` 两条条件编译分支。符号名能否解析由真实编译、链接和同一套 CTest 判断。 |
| 0.6.10 | [Remote](../Test/LanRemote/Integration/Remote.cpp) 的 `quality-rates-offscreen` 使用固定 240 fps 合成源，依次改变下游速率至 240 再回 30，检查实际新帧和代次。 |
| 0.6.9 | [顶栏模型](../Test/LanRemote/Unit/SessionInvariants.py) 从生产声明读取尺寸、按钮顺序和命令编号，验证 500 DIP 以上窗口在 96 至 384 DPI 下的按钮中心和状态区。真实桌面合成、焦点与点击仍需窗口验收。 |
| 0.6.8 | `display_extension_loopback` 通过隔离夹具重放拒绝、切换、删除、断线回收和撤销。剪贴板方向与重连权限由独立内存夹具检查。 |
| 0.6.7 | [TestProtocol](../Test/LanRemote/Hub/TestProtocol.py) 交叉组合拒绝、超时和四种应用层读取粒度。读完整个终止帧才可收到 EOF。 |
| 0.6.4 至 0.6.5 | [源能力预检](../Test/LanRemote/Integration/ExtendedHost.cpp) 枚举 8K 屏幕尺寸、HDR 与刷新率边界。另有 `video_rollback_loopback` 检查切换失败后的恢复。 |
| 0.5.0 | [媒体协商](../Test/LanRemote/Integration/ExtendedHost.cpp) 验证音频与 RTP 反馈预算开关。PowerShell 测试打乱有序字典并只匹配同轮、同前后台、不同版本的样本。[Linux 构建](../Scripts/Build-LinuxWorkspace.sh) 检查 ELF 中 GNU 异常展开库的装载顺序，另用 65 组依赖列表重放。 |
| 0.4.0 | 远端同时增加帧数和 RTP 字节、本地连续无进展的时长达到阈值才能触发恢复。见 [ExtendedHost](../Test/LanRemote/Integration/ExtendedHost.cpp)。 |

## 本轮新增回归

- [移动发现](../Apps/CrossPlatform/test/discovery_properties_test.dart) 对照逐码点参考实现，覆盖换行、回车换行、旧制表符格式。交叉两次端口绑定、广播配置和监听失败，检查每个已取得的端口恰好关闭一次，过期启动不能终止当前发现。
- [工作区重名设备](../Apps/CrossPlatform/test/workspace_events_test.dart) 生成 1 到 96 台重复标识和重复名称的设备，反转快照并过滤。复现同 IP 下选第三项却打开第一项的情况。窄窗放大字体后滚动到末项，再点击确认详情。
- [移动设备列表](../Apps/CrossPlatform/test/mobile_workspace_test.dart) 在手机和平板上滚动到不完整的最后一行。搜索后核对最后一台设备仍能显示。
- [手柄状态](../Test/LanRemote/Unit/InputProperties.kt) 检查按键掩码和轴值的重复上报、初始零值以及状态重置。
- [手机应用中转](../Test/LanRemote/Unit/PhoneRelayProperties.kt) 将 65,536 步混合数据与独立队列对照。满队时依赖帧不能越过替换它们的关键帧，关闭或替换读端应唤醒等待者。另让读写线程交接 16,384 条等长消息，检查顺序、正文与复用的存储对象数。

- [设备目录](../Apps/CrossPlatform/test/workspace_events_test.dart) 在 4,096 台模拟设备中跳到最后一行，倒序更新列表，筛选置顶项并核对目标设备。搜索缓存逐份快照对照全表扫描。
- [帧采样](../Test/LanRemote/Unit/Regression.cpp) 用三名并发读者检查发布计数和尺寸的一致性，按有序多重集合对照活动帧率，另覆盖 65 字节拆分产生的 31 个纯填充片和首片丢失后的恢复。

- [直连 H.264](../Test/LanRemote/Integration/DirectLanBenchmark.cpp) 在发送端首个关键帧产生后再接入。错过 3、11、25 帧的接收端都要独立解出至少四帧。该子项需要支持 NVENC 的设备。
- [重组与交付](../Test/LanRemote/Unit/Regression.cpp) 的 `ReuseShards` 将不同长度的帧交错输入，混入校验片和重复包，逆序交付并复用同一个输出。每次交付核对全部字节和纠错计数。未收齐时旧输出保持不变。另用 [DxgiSurface](../Test/LanRemote/Integration/DxgiSurface.cpp) 生成 1 到 255 块正文，清空输入后读取解码缓冲。
- [D3D11 上传](../Test/LanRemote/Integration/DxgiSurface.cpp) 检查软件生成的测试图经过上传和呈现后没有待提交的暂存写入。该检查不需要捕获真实桌面。
- [顶栏绘制](../Test/LanRemote/Integration/WindowsInput.cpp) 在 32 种 DPI、主题和透明度组合上检查文字可见性、嵌套绘制和不透明背景。另将 4096 次随机裁剪的逐行混合与逐通道计算对照，覆盖未对齐和行末像素。

- [采集末帧](../Test/LanRemote/Unit/Regression.cpp) 用虚拟时钟交叉 1 至 240 fps 与七种限帧设置，检查目标前后 1 纳秒、静止前最后一帧、提前刷新和迟到两帧后的恢复。实际 DXGI 和 WGC 桌面捕获需要单独验收。

- [原生设备列表](../Test/LanRemote/Integration/ExtendedHost.cpp) 交叉 1,024 种广播、归属、共享开关和别名组合，另测地址与指纹命中不同行、同指纹接收条目更新。[工作区通知](../Test/LanRemote/Unit/SessionInvariants.py) 检查确认请求被同类新请求替换时的限频条件。

- [移动桌面启动](../Apps/CrossPlatform/test/desktop_startup_test.dart) 交叉网页先就绪、设置先就绪、损坏的偏好和中途离开。重复的网页通知只能引起一次连接前网络检查。取消流量确认或退出页面后不得发起串流。

- [直连视频帧序](../Test/LanRemote/Unit/Regression.cpp) 对照 64 位时间线，跨过帧号回绕，插入缺号、重复帧、拥塞、超时与提交失败。[分块检查](../Test/LanRemote/Integration/DxgiSurface.cpp) 遍历 1 至 255 块，每次释放原始数据后再核对 GStreamer 缓冲，短块和空正文应被拒绝。

- [安卓纠错队列](../Test/LanRemote/Unit/FecQueueProperties.kt) 暂停首帧计算，推入 0 至 32 帧，再让旧帧成功或失败。关键帧允许替换积压工作，旧链的迟到错误不能阻止新链。另在 5 个帧位置分别返回失败或抛出异常，后续预测帧必须等待新关键帧。

- [首次会话快照](../Test/LanRemote/Integration/Remote.cpp) 在同步回调中记下首次 Streaming 通知，检查协商成功且本机启用的剪贴板同步不能等到下一次遥测才出现。自动验证使用内存夹具。未授权、显式授权和重连撤销各有单独检查。
- [局域网视频时钟](../Test/LanRemote/Integration/DxgiSurface.cpp) 枚举四种路由和八种发送、音频与直连组合。仅局域网无音轨 WebRTC 发送允许跳过入口时钟。离屏速率回放另查新帧、代次与目标速率。
- [浏览器终端](../Test/LanRemote/Unit/WebTerminal.js) 分别走原生和兼容的 Base64 解码路径。逐字节核对输出、重置顺序和异步消费后的确认。

- [手机接收状态](../Apps/CrossPlatform/test/mobile_events_test.dart) 打乱 32 种状态组合的事件和回复，重复后按序号选出最新值。旧版无序号快照仍按到达顺序更新。
- [Android 输入队列](../Test/LanRemote/Unit/InputProperties.kt) 用原来的全队列扫描作为参考，核对 128 轮触点、滚轮、按键与发送途中入队的混合负载。移动端[按压反馈](../Apps/CrossPlatform/test/coloros_motion_test.dart) 在列表中检查首帧、轻点、取消与拖动。
- [输入序号](../Test/LanRemote/Unit/Regression.cpp) 比对 64 位整数集合与线上 32 位滑动窗口，跨过回绕并插入乱序、重复和长距离跳跃。

- [混合通道输入](../Test/LanRemote/Unit/Regression.cpp) 交叉两次移动和一次点击或滚轮的快通道可用性。两次坐标不同时禁止把旧位置带回。再插入切屏、释放、相对移动或另一屏按钮，核对附带位置的归属和清空时机。

- [首条命令](../Test/LanRemote/Hub/TestProtocol.py) 在握手后等待 1.1 秒才发送。刷新期间，被替换的邀请仍按原协议返回错误，有效登记可以完成。过期单独检查。限速和不限速服务都执行此组检查。
- [通道失联](../Test/LanRemote/Integration/FastInput.cpp) 在转发暂停时退出快通道，恢复转发后可以重新进入。对端第一次回复后立即离开也必须超时，首个毫秒边界另有时钟模型。

- [任务与传输](../Apps/CrossPlatform/test/transfer_properties_test.dart) 检查异步文件检查、取消、清除、进度、显式重试与过期通知。完成和取消后的迟到操作不得重开条目。
- [输入与终端命令](../Apps/CrossPlatform/test/mobile_command_test.dart) 检查单读者、等待期间的新命令、心跳、UTF-8 分块、历史重放和输入上限。
- [Flutter 原生桥接](../Apps/CrossPlatform/test/mobile_events_test.dart) 对照标准方法编码器，清空调用方缓冲后重新解码。三个订阅者按六种顺序退出。iOS 编译列表与音频、网络、手柄通道另有源码检查。
- [可靠 UDP 输入](../Test/LanRemote/Integration/FastInput.cpp) 使用两个回环端点和内存回调。交叉丢失 0 至 3 个输入和 0 至 2 个确认，每次有效点击须且只能交付一次，附带坐标先交付。重传时限单独由虚拟时刻检查。
- [Hub 等待队列](../Test/LanRemote/Hub/TestBandwidth.cpp) 和 [TURN](../Services/Turn/RelayConcurrency_test.go) 分别检查取消后的 FIFO 及并发写入、关闭顺序。浏览器触摸与拖动由 [WebInput](../Test/LanRemote/Unit/WebInput.js) 重放。

这些条目没有把所有旧环境中的现象都等同于当前实现的性质。原始导入前的全部缺陷单、设备固件、厂商编码器和真实桌面回归仍无法由此清单枚举。
