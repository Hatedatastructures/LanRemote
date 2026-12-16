# 架构

## Windows 应用

Windows 0.6.0 通过 Flutter 平台通道发出操作并订阅 `DesktopService` 快照。信令用独立 Asio 线程串行处理授权、读写和会话状态。原生桥接在线程间合并工作区更新。GStreamer 线程处理媒体和 DataChannel，Win32 会话窗口管理视频 HWND、比例缩放、全屏、键鼠和焦点。工具栏控件获焦时，按键交给本机控件。

### Windows 控制 Android

手机原桌面镜像和独立虚拟屏共用视频解码及显示路径。安卓局域网直连在加密 TCP 上协商独立的 UDP 音视频通道并保留 TCP 回退，控制消息继续走 TCP。[传输与恢复](PhoneControl.md#局域网-udp-媒体)原桌面按 Windows 视频区域的物理像素选择编码上限，独立虚拟屏沿用自身的尺寸和应用管理。协议、档位、过载处理及复测方法见[手机远控](PhoneControl.md)。

### 安装式被控端

一个 Windows MSI 安装 Flutter 主界面、LanRemoteReceiver 服务和原生 LanRemoteReceiverAgent。服务在 Session 0 监督代理，将限制了附加特权的 LocalSystem 令牌绑定到活动控制台会话。控制台已有会话编号即可启动代理。锁屏或注销时沿用同一控制台代理，控制台会话变更后切换代理。关闭主界面可独立保留后台接收。[Windows 服务与交互会话](https://learn.microsoft.com/en-us/windows/win32/Services/interactive-services)

MSI 先设定 5 秒故障重启，服务启动时向 SCM 写入 1、5、15 秒的递进重启间隔。24 小时无故障后重置计数。服务将唤醒、网卡和 IPv4 地址变更通知到当前接收进程。接收进程优先复用已选网卡，地址变化时重新绑定，地址相同时重新登记中继并保留已建立的会话。开启接收和免确认时，接收进程阻止系统自动睡眠，关闭其中一项或退出进程时释放状态。

代理持有 `ReceiverData\Machine` 中的设备身份、信任库和接收配置。在主窗口通过只接受本机连接的命名管道查看状态和管理接收。安装时授权服务登记活动控制台的 Windows 账户 SID，服务将其保存在受 HKLM 保护的机器设置中。管道验证 Windows 令牌及活动控制台会话。获授权的账户在 Default 桌面用普通权限配置接收、配对和发起远控。主控使用同一份公开证书，TLS 代签留在接收代理中。

安装版默认要求被控机确认每次新会话。在接收页启用「免确认连接」后，还需单独授权已配对设备。只有本机信任记录匹配来访的 TLS 证书且设备已授权，才能跳过会话弹窗。首次配对、协助和账号邀请保留本机确认。关闭开关将恢复对后续新会话的确认。已批准会话的短时媒体恢复沿用原授权。

安装版为本应用开放同子网的配对、控制和媒体端口，规则适用专用、公用和域网络。跨子网使用已认证的自建中继。启用免确认和安全桌面访问，并为单台配对设备单独授权后，该设备可以进入 Default 和 Winlogon。代理使用 DXGI 采集安全桌面，键鼠注入线程按当前输入桌面附着。文本剪贴板限于 Default 桌面，安装式代理的文件传输继续关闭。SAS 在经授权的会话中使用 Ctrl+Alt+End 发送，由系统服务遵循本机策略执行。[DXGI Desktop Duplication](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutput1-duplicateoutput) · [Windows SendSAS](https://learn.microsoft.com/en-us/windows/win32/api/sas/nf-sas-sendsas)

主窗口的本机接收页提供「中继设置」与添加码入口。完成首次登记后，代理保存已核验的服务地址与证书指纹。更换中继时使用新服务的连接码。支持数字码的中继上线后优先显示 8 位数字添加码，旧中继仍使用 `LR2`，选择「仅局域网」时使用直连添加码。

### 机器级配置迁移要求

升级后的代理自动迁移唯一旧接收身份。若升级前有多个接收身份，由本机管理员在受保护的 `ReceiverData\migration-source.txt` 中写入选定的 Windows 用户 SID，然后启动服务。代理检查 SID 路径和配置文件的所有权、ACL 与重解析点，在 LocalSystem 下验证 DPAPI 和证书，将身份、信任库及网络设置原子发布到 `Machine`。原 SID 目录保留。使用其他身份的对端重新配对。

迁移保留配对关系。免确认和安全桌面访问需要由管理员重新授权。Windows 软件 SAS 策略由本机管理员管理。

## 身份和局域网

每台设备生成自己的证书和密钥，私钥和信任记录用当前用户的 DPAPI 保护。配对码含地址、证书指纹和一次性令牌。主控端核对指纹后在 TLS 1.3 连接上提交令牌，被控端需在本机确认。配对入口限时开放。正式连接通过双向 TLS 检查证书和本地信任。会话授权与持久信任分开，信任撤销会关闭当前会话及其恢复资格。

系统 DNS-SD 公布设备名、系统、能力和地址。局域网连接查找可达的同子网 IPv4 接口，媒体只使用与已认证连接地址匹配的 host ICE。手动 IPv4 同样走双向 TLS 验证。媒体传输用 WebRTC DTLS-SRTP，键鼠用 DTLS 上的可靠有序 DataChannel。

0.4.0 的新令牌在 32 字节中保留 192 位独立随机数，并附带格式标记和失效时间。被控机用单调时钟和一次性消费记录决定授权。主控只在连接失败时用时间提示解释过期原因。新主控通过固定指纹的 TLS 连接读取被控机名称，在被控端确认前显示验证结果。双方与旧令牌交互时仍可使用原有配对消息。主控用当前用户的 DPAPI 保存最近 32 个已消费令牌的摘要，以便重复粘贴时提示直接连接或重新生成。诊断日志只记录配对状态类别。

公网接收由用户开启并配置可达的 IPv4 信令入口。主控按公网 UDP 直连、TURN UDP、TURN TLS 顺序申请媒体，按各路径限制 ICE 候选。TLS 回退使用进程内短期回环监听，把 libnice 的 TURN TCP 流接到 OpenSSL TLS 连接，验证配置的叶证书指纹后才转发。两端的设备认证、DTLS-SRTP 和 DataChannel 密钥贯穿各传输路径。公网设置和中继凭据用当前用户 DPAPI 存储。[ICE](https://www.rfc-editor.org/rfc/rfc8445) · [TURN](https://www.rfc-editor.org/rfc/rfc8656)

## 自建公网服务

[Hub](../Services/Hub/Hub.cpp) 在首条命令到达之前只保留连接自身的设备标识。读帧仍受控制超时约束，收齐后由原有协议处理器核对当前状态。周期复核继续覆盖已登记的活动会话。

0.4.0 的可选自建服务使用常驻出站 TLS 注册和单次会合票据。管理员准入设备证书，`LR2` 添加码绑定设备指纹、服务指纹、服务地址和本机的一次性令牌。信令与文件分别接入服务配对的字节流，再在流内建立设备到设备的 TLS 1.3。接收开关、配对时限、本地确认和设备信任均在被控端检查。重配服务器或关闭接收会终止对应注册。局域网直连仍使用持久配对证书。含服务绑定的新信任记录可同时保存已有局域网设备。读取器接受 0.3 的旧记录。

数字添加码只在同一已核验证书的自建中继上兑换。中继按设备、来源地址和全局窗口限制尝试次数，短码最多有效 120 秒，成功兑换一次即失效。配对窗口取消会关闭本机令牌并撤回中继记录。发起方继续在同一隧道内核对被控设备的 TLS 证书，被控端本机确认后才保存配对。客户端的服务登记与数字添加码是两个独立步骤。

服务用 TLS ALPN `lanremote-hub/1` 接收设备信令，`stun.turn` 仅接通配置内的本机 TURN TCP 监听。短期凭据由设备认证通道签发，Linux coturn 与 Windows Pion 均验证同一套 HMAC 凭据。连接上限、中继端口和带宽由部署者配置。服务重启后，被控端使用退避重试登记，主控对仍有效的授权重新协商。信令路径和媒体路径分别显示。[TURN](https://www.rfc-editor.org/rfc/rfc8656) · [TURN ALPN](https://www.rfc-editor.org/rfc/rfc7443)

0.6.0 增加 `lanremote-hub/2`。账号服务用 SQLite 保存设备绑定和令牌摘要，密码使用 Argon2id。客户端在当前用户 DPAPI 中保存刷新令牌，恢复时校验服务地址和证书指纹。访客会合票据绑定两台设备，批准后仍建立独立的设备到设备 TLS。账号文件流还验证父控制会话及本次文件授权。退出登录、解绑设备或关闭接收，会关闭对应控制与文件流。一次性协助批准后消费密钥，固定密钥的每个请求都需要批准。[服务线协议](../Packaging/Server/hub-v2-wire.md)

代理模式把服务注册、连接、文件和 TURN TLS 交给所选代理。公网直连可通过 PCP 为已分配的媒体 UDP 端口申请租约，或公布用户配置的手动映射候选。端口映射失败时保留常规 ICE 路径。[PCP](https://www.rfc-editor.org/rfc/rfc6887)

## 视频和输入

### 连接、输入和呈现

- [输入队列](../Src/LanRemote/Platform/Windows/Runtime/InputPermit.cpp) 在同一把锁下检查代次、尝试非阻塞快通道和安排有序回退。点击与滚轮可以附带本屏最新的绝对位置。释放、相对移动、切屏和恢复都会清除待交接位置。

- [后台预热](../Src/LanRemote/Platform/Windows/Runtime/Service.cpp) 与工作区快照共用锁。软件 H.264、4:2:0 会话正在准备时，后台线程等到当前连接开始传输、结束或改用其他格式，再继续加载可选硬件插件。停止令牌打断等待。D3D11 仍用于采集和合成画面。
- Windows 的 [窗口队列](../Include/LanRemote/Platform/Windows/Detail/Desktop/Pointer.hpp) 只保留尚未投递的最新有效位置。同步按键冲刷保留已有窗口通知，失焦清空坐标并更新代次。[发送端](../Src/LanRemote/Media/FastInputSender.cpp) 分开处理高频移动和带确认的离散输入。快速通道不可用时仍能使用 WebRTC。
- [可靠输入](../Include/LanRemote/Media/Detail/InputRetries.hpp) 的非阻塞首发与待确认登记使用同一把锁，确认不能先于登记完成。按最早截止时间唤醒，取出到期批次后在锁外重传。单包最多重试 12 次，待确认区满时沿用淘汰最早项的策略。可靠性有界，持续断网仍可导致交付失败。
- [共享 DXGI 呈现](../Src/LanRemote/Media/DxgiSurface.cpp) 统一桌面与手机画面的交换链、纹理处理与提交路径。启用撕裂的回退、颜色转换、尺寸取整及帧延迟仍由各使用端配置。隐藏窗口测试能检查提交，不能判断物理显示器何时刷新。
- [终端历史](../Include/LanRemote/Terminal/Detail/OutputHistory.hpp) 由 Windows ConPTY 和 Linux PTY 共用。读取时预留协议前缀，超出历史窗口的游标移至最早保留位置。移动端按返回偏移识别缺口，达到本次连接的水位后才允许输入。

### 视频时钟与会话发布

Windows 主控发出连接请求后，[主会话](../Src/LanRemote/Platform/Windows/Runtime/ViewerHandshake.cpp) 和[附加视频流](../Src/LanRemote/Platform/Windows/Runtime/ViewerStreams.cpp) 都可以利用等候对端的时间准备接收设备。[接收端](../Src/LanRemote/Media/Endpoint.cpp) 只为明确选择硬件、SDR、4:2:0 的请求投递任务。后台工作只持有弱引用，在写回准备结果时短暂取得所有权。每次请求独立，管线不等待后台创建完成。

管线按最终协商配置重新判断，解码器必须为 D3D11，适配器 LUID 必须匹配，设备必须可用。取走的设备只供这条管线设置上下文。创建失败、到达过晚、切换硬件或撤销请求时，管线仍可按需创建设备。上下文由 GStreamer 接管，后台任务不持有窗口和会话。

[DXGI 采集](../Src/LanRemote/Media/DxgiDuplicator.cpp) 在下一次取帧前等待，允许提前四分之一个帧周期。等待时释放采集互斥锁。帧率重置、切屏、请求重放与停止均可提前唤醒。这样不会为了限帧而消费静止前的最后一次变化。画面复制到输出缓冲后才推进时间，强制提前刷新的画面保留下一帧原来的时刻。WGC 回调和合成视频源各有自己的时钟。

移动端读取视口偏好时可并行加载网页，两个前提完成后再检查网络并发起连接。Android 局域网原生连接延迟到回退时才构建 WebView。Linux 主控在协商与等待首帧时分别使用短时快速检查，持续连接的心跳间隔保持不变。

Windows 原生局域网对端协商 [DirectLan](../Src/LanRemote/Media/DirectVideoBridge.cpp) 时，每个视频访问单元的分块由接收线程重排，整块移交给重组槽。分块收齐后按序写入一个连续的 [GStreamer 缓冲](../Include/LanRemote/Media/Detail/DirectBuffer.hpp)，跳过各块的头部。提交失败、帧号断开或等待队列积压时，请求关键帧恢复。Android 的 UDP 视频接收将纠错和解密排在同一个计算线程，最多等待四帧，新的关键帧可以替换尚未开始计算的旧帧。

[直连分片](../Src/LanRemote/Core/DirectTransport.cpp) 按数据片编号写入连续存储，校验片到达时再分配校验区。集齐后优先交换输出缓冲，避免把上一个大帧的多余容量交给小帧。直连 NVENC H.264 在关键帧上重复发送 SPS/PPS，以便端口协商完成后才开始收包的接收端独立解码。软件上传的帧由共享 DXGI 呈现层确认暂存写入已提交，再交给视频处理器。

局域网 WebRTC 发送端在无音轨且未使用 DirectLan 时依靠采集源控制视频帧间隔。[编码控制](../Src/LanRemote/Media/EncoderControl.cpp) 只关闭 `webrtcbin` 直接子元素 `clocksync` 的额外等待。传输层节奏控制和接收端抖动缓冲保持原样。音视频同步、公网和 TURN 会话保留原有时钟。

[主控握手](../Src/LanRemote/Platform/Windows/Runtime/ViewerHandshake.cpp) 在进入 Streaming 前准备已协商的剪贴板本地状态和显示命令。进入该阶段时立即发布快照，订阅者可以在首次通知中读取协商结果。能否向远端传输仍由被控端按本次会话授权判断。

### 设备列表与工作区

Windows 侧栏和目录共享一份快照的搜索结果。[设备目录](../Apps/CrossPlatform/lib/features/devices/device_cards.dart) 只布局视口及其预取区。宽度、字体缩放和错误提示允许预知行高时，滚动到任意位置都能直接换算索引。旧广播可能给不同端口的条目提供相同 IP 标识。[工作区快照](../Apps/CrossPlatform/lib/workspace.dart) 对这类条目增加仅在界面使用的行键，平台命令仍传原始 Id。

[Windows 原生列表](../Src/LanRemote/Platform/Windows/Runtime/DeviceList.cpp) 按指纹合并配对与账号记录，保留同地址的行号顺序。设备改址时同步更新地址索引，最后按置顶、可信或同账号、最近连接、附近状态稳定排序。工作区负责把结果编码为 Flutter 的值。连接命令独立校验最新的配对、账号与共享信息。[Linux 工作区](../Apps/CrossPlatform/linux/runner/WorkspaceValues.cpp) 按地址保留首条广播，先列出配对设备，再按发现顺序补充未展示地址。

### 原有协议与版本说明

主机的 WGC 源生成 D3D11 纹理，D3D11 转换缩放后由 Media Foundation 编码 H.264，经 RTP 送入 WebRTC。主控端 H.264 RTP 解包后用 D3D11/DXVA 解码，D3D11 视频 sink 绑定会话窗口。可用 OpenH264 软件编解码，并在界面展示实际后端。编码前和解码后队列有界。恢复时重建媒体链和密钥，等待可解码的关键帧。每次协商有新会话 generation，延迟到达的旧输入由 generation 检查挡住。

0.2.0 的 8K AV1 走独立的已认证信令消息，保持 H.264 消息格式和信任存储兼容。AV1 目标码率按 32 位 bps 传递。双方检查 D3D11Memory、P010 及 7680×4320 的插件 caps。发送端用 NVENC，接收端用 D3D11/DXVA，SDP 只接受当前会话所协商的 RTP 编码。8K 路径使用原生 8K 主显示源，按刷新率从 30、60、120 帧选项中取值。

0.3.0 在已认证的控制通道上使用高级画质消息，记录宽高、帧率、颜色、显示源、网络上限和传输路径。传统 H.264 和 8K AV1 格式仍可连接，保存的配对信任可以沿用。动态模式用 RTP TWCC 驱动 `rtpgccbwe`，媒体线程读取估计并通知编码器更新目标值。网络上限、编码上限、当前目标和实测 RTP 分别显示。公网路径另外限制初始码率和接收缓冲。[GStreamer GCC](https://gstreamer.freedesktop.org/documentation/rsrtp/rtpgccbwe.html)

主机只为已获会话授权的用户创建临时虚拟屏，按 SudoVDA 返回的适配器与目标 ID 定位屏幕。WGC 和 SendInput 使用同一目标及其桌面坐标，会话结束请求移除扩展屏。HDR 源使用 WGC FP16 scRGB，在 D3D11 像素着色器中转换为 BT.2020 PQ 后输出 P010。SDR 主控协商 SDR 流，主机在 GPU 上映射高光并转换到 BT.709。[SudoVDA 驱动](https://github.com/SudoMaker/SudoVDA) · [Windows 高级色彩](https://learn.microsoft.com/en-us/windows/win32/direct3darticles/high-dynamic-range)

指针映射使用实际视频矩形，排除黑边。双方支持时，过期绝对移动通过独立的无重传 DataChannel 丢弃。按下和抬起带准确坐标，和键盘、滚轮一起可靠有序送达。失焦、会话关闭、撤销及丢失连接时释放会话持有的输入。锁屏时关闭接收，采集目标发生变化时结束对应会话。

输入的窗口覆盖由被控进程的 Windows 权限决定。绝对移动的排队、应用响应、下一帧采集、编码、传输、解码及显示刷新分别影响反馈时间。对照验收固定显示器刷新率、串流尺寸、帧率、码率、网络路径及点击目标，记录输入到被控应用和点击到主控见到变化的分布。光标与桌面画面分开呈现是后续拖动优化项，实际窗口反馈仍按画面变化测量。

日志存放在 `%LOCALAPPDATA%\LanRemote\diagnostics.log`。记录状态、错误分类和数值统计，按大小轮换。连接详情中的信令 RTT 是 TLS 心跳往返，首帧时间截止接收端视频 sink 输入。两项均为软件测量。

0.4.0 为已授权的工作区协商可选 Opus 立体声音轨、文本剪贴板、显示器列表及文件通道。WASAPI 回环采集默认关闭。文件通道验证当前设备和本次授权令牌，以 32 KiB 缓冲进行重叠磁盘读写。接收方先选择保存位置，文件完整后在目标目录原子更名，普通断线或取消清理临时文件。主窗口和本机文件选择器有独立输入边界。Win32 鼠标移动按需调度，IO 队列只合并相邻的移动，窗口失焦及会话代次变化时释放输入。

质量档位管理器使用连续活动的发送样本判断持续拥塞和呈现负载。它在码率在线控制之外协调帧率和尺寸重协商。新一代出画后才恢复输入。正在收发文件时延后自动降档，Windows 工作区按文件通道实际写入能力发送，不再读取旧限速值或按媒体预算限流。独立调用原生接口仍可显式设置文件速率。
