#pragma once

/** @file
 * @brief Windows 运行时内部无状态工具、输入准入与画质策略函数声明。
 */

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/Desktop/VirtualWindowRouter.hpp>
#include "GamepadHost.hpp"
#include "Runtime/Types.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lr::windows::runtime
{
    /** @brief 在软件 H.264 首帧协商期间，推迟不参与当前管线的硬件编解码插件预热。 */
    [[nodiscard]] inline auto DeferHardwarePreload(const SessionInfo& Session) noexcept
        -> bool
    {
        const auto& Video = Session.Requested;
        return Session.Phase != Phase::Disconnected && Session.Phase != Phase::Streaming &&
            Video.Software && Video.Codec == VideoCodec::H264 && Video.Chroma == VideoChroma::Yuv420;
    }

    /** @brief 被控端输入准入与多屏/安全桌面门控器。 */
    class InputPermit
    {
    public:
        /** @brief 供心跳与 HUD 汇报的输入通道状态快照。 */
        struct Status
        {
            bool Blocked = false;
            bool Covered = false;
            bool Paused = false;
            bool IntegrityBlocked = false;
            std::uint64_t Moves = 0;
            std::uint64_t Buttons = 0;
        };

        InputPermit(std::function<void(Input)> Observer, const std::atomic_bool& LocalInteraction,
            SessionTool Tool = SessionTool::Desktop, bool SecureDesktop = false);

        /** @brief 启用输入回放并绑定主采集显示区域。 */
        auto Enable(Rect Bounds)
            -> void;

        /** @brief 注册或更新指定附加显示器的坐标映射区域。 */
        auto SetDisplay(unsigned Id, Rect Bounds)
            -> void;

        /** @brief 移除已关闭的附加显示器映射并在必要时释放按键。 */
        auto RemoveDisplay(unsigned Id)
            -> void;

        /** @brief 在快通道指定目标显示器上下文中回放单条输入事件。 */
        auto HandleForDisplay(Input Event, unsigned DisplayId)
            -> void;

        /** @brief 在默认顺序通道中处理目标切换或输入回放。 */
        auto Handle(Input Event)
            -> void;

        /** @brief 在会话仍启用时主动抬起所有已按下的键鼠与手柄状态。 */
        auto Release()
            -> void;

        /** @brief 停用输入回放并立即释放全部键鼠与手柄状态。 */
        auto Disable()
            -> void;

        /** @brief 读取输入拦截、系统弹窗遮挡与统计计数快照。 */
        [[nodiscard]] auto ReadStatus()
            -> Status;

    private:
        auto HandleLocked(Input Event)
            -> void;

        std::mutex Mutex_;
        InputInjector Injector_;
        GamepadHost Gamepads_;
        VirtualWindowRouter WindowRouter_;
        std::function<void(Input)> Observer_;
        const std::atomic_bool& LocalInteraction_;
        const SessionTool Tool_;
        const bool SecureDesktop_;
        Rect Screen_{};
        std::map<unsigned, Rect> Displays_;
        unsigned Target_ = 0;
        bool Active_ = false;
        bool MoveBlocked_ = false;
        bool LastActionIntegrityBlocked_ = false;
        Clock::time_point RejectedActionUntil_{};
        std::uint64_t Moves_ = 0;
        std::uint64_t Buttons_ = 0;
    };

    // HostSpecs.cpp
    /** @brief 采集系统、硬件和网卡规格。调用方提供当前虚拟屏状态，合成测试无需探测设备。 */
    [[nodiscard]] auto CollectHostSpecsJson(std::optional<IPv4> ActiveAddress,
        DisplayStatus VirtualStatus)
        -> Bytes;

    // Helpers.cpp
    /** @brief 生成 32 字节密码学安全随机摘要。 */
    [[nodiscard]] auto RandomDigest()
        -> Digest;

    /** @brief 独占锁定配置目录中的 `running.lock` 文件。 */
    [[nodiscard]] auto LockStore(const std::filesystem::path& Directory)
        -> std::shared_ptr<void>;

    /** @brief 在当前协程执行器上异步暂停指定毫秒数。 */
    auto Pause(std::chrono::milliseconds Duration)
        -> asio::awaitable<void>;

    /** @brief 关闭媒体端点，按需等待 TURN 中继释放确认。 */
    auto CloseEndpoint(std::unique_ptr<media::Endpoint>& Endpoint, bool WaitForRelay)
        -> asio::awaitable<void>;

    /** @brief 按顺序关闭媒体端点与 TURN TLS 桥接。 */
    auto CloseMedia(std::unique_ptr<media::Endpoint>& Endpoint,
        std::unique_ptr<TurnTlsBridge>& Bridge)
        -> asio::awaitable<void>;

    /** @brief 从 Boost.Asio TCP 端点提取 IPv4 地址。 */
    [[nodiscard]] auto IpOf(const Tcp::endpoint& Endpoint)
        -> IPv4;

    /** @brief 将运行时状态文案归类为诊断日志与界面使用的稳定分类码。 */
    [[nodiscard]] auto StatusCategory(std::string_view Status)
        -> const char*;

    /** @brief 编码心跳统计报文载荷（2/4/6 个大端 64 位字段）。 */
    [[nodiscard]] auto Totals(const media::Stats& Stats, std::size_t Count)
        -> Bytes;

    /** @brief 解码心跳统计报文载荷。 */
    [[nodiscard]] auto ReadTotals(std::span<const std::uint8_t> Input, std::size_t Count)
        -> std::array<std::uint64_t, 6>;

    /** @brief 检查消息是否为 Reject 帧，是则抛出 `Denied`。 */
    auto CheckReject(const Message& Message)
        -> void;

    /** @brief 使用 OpenSSL EVP_MD_CTX 对多段字节拼接计算 SHA-256。 */
    [[nodiscard]] auto Sha256Concat(std::initializer_list<std::span<const std::uint8_t>> Parts)
        -> Digest;

    /** @brief 将字符串视图按只读字节视图暴露给摘要计算接口。 */
    [[nodiscard]] auto BytesView(std::string_view Text) noexcept
        -> std::span<const std::uint8_t>;

    /** @brief 派生离线同账号局域网认证密钥。 */
    [[nodiscard]] auto DeriveAccountLanSecret(std::string_view User, std::string_view Password)
        -> Digest;

    /** @brief 从同账号局域网密钥派生 16 字节广播信标单向标签。 */
    [[nodiscard]] auto DeriveAccountLanTag(const Digest& Secret)
        -> std::array<std::uint8_t, 16>;

    /** @brief 计算客户端与服务端证书指纹绑定的同账号局域网 HMAC-SHA256 证明。 */
    [[nodiscard]] auto ComputeAccountLanProof(const Digest& Secret, const Digest& ClientFp,
        const Digest& ServerFp)
        -> Digest;

    /** @brief 常时间校验收到的同账号局域网认证证明。 */
    [[nodiscard]] auto VerifyAccountLanProof(const Digest& Secret, const Digest& ClientFp,
        const Digest& ServerFp, std::span<const std::uint8_t> Received)
        -> bool;

    /** @brief 返回托管接收端或普通配置目录默认的剪贴板文件暂存目录。 */
    [[nodiscard]] auto DefaultClipboardStagingRoot(const std::filesystem::path& ProfileDir,
        bool ManagedReceiver)
        -> std::filesystem::path;

    // MediaPolicy.cpp
    /** @brief 将视频切换拒绝码翻译为面向用户的中文提示。 */
    [[nodiscard]] auto VideoSwitchFailure(std::optional<Rejection> Reason)
        -> const char*;

    /** @brief 刷新采集显示器 HMONITOR 句柄并校验边界、刷新率及 HDR 状态未变化。 */
    [[nodiscard]] auto RefreshCaptureDisplay(DisplayInfo& Display, bool TestHdr = false)
        -> bool;

    /** @brief 在视口适配模式下按观看端所在显示器分辨率缩放请求画质。 */
    [[nodiscard]] auto ViewerQuality(VideoConfig Video, QualityPolicy Policy, void* Window)
        -> VideoConfig;

    /** @brief 判断策略是否启用源端自适应画质配置。 */
    [[nodiscard]] auto UsesSourceProfile(QualityPolicy Policy)
        -> bool;

    /** @brief 查询指定窗口所在本机显示器的刷新率（限制在 30..240 Hz）。 */
    [[nodiscard]] auto LocalMonitorRefresh(void* Window)
        -> unsigned;

    /** @brief 同机中继也可使用局域网画质。测试提供接口时不枚举实际网卡。 */
    [[nodiscard]] auto LocalQualityPath(MediaRoute Route, bool ViaHub, bool Proxied, IPv4 Hub,
        const std::optional<Interface>& TestNetwork) -> bool;

    /** @brief 仅在策略使用本机刷新率或网卡速率时查询对应设备。 */
    [[nodiscard]] auto ResolveWindowQuality(VideoConfig Video, QualityPolicy Policy,
        const SourceCapabilities& Source, bool Local, void* Window, IPv4 LocalIp) -> VideoConfig;

    /** @brief 结合源端能力、本机刷新率与物理网卡速率决策初始视频编码与码率。 */
    [[nodiscard]] auto ResolveSourceQuality(VideoConfig Video, QualityPolicy Policy,
        const SourceCapabilities& Source, bool Local, unsigned LocalRefresh = 0,
        unsigned LocalLinkKbps = 0)
        -> VideoConfig;

    /** @brief 按传输链路、本地路径与色度抽样计算媒体抖动缓冲毫秒数。 */
    [[nodiscard]] auto MediaJitter(unsigned Configured, MediaRoute Route, bool Local,
        QualityPolicy Policy, VideoChroma Chroma = VideoChroma::Yuv420)
        -> unsigned;

    /** @brief 从 Offer SDP 提取并剥离局域网直连视频端口与密钥属性。 */
    [[nodiscard]] auto StripDirectVideoOffer(std::string& Sdp, std::uint16_t& Port, Digest& Key)
        -> bool;

    /** @brief 从 Answer SDP 提取并剥离局域网直连视频端口属性。 */
    [[nodiscard]] auto StripDirectVideoAnswer(std::string& Sdp)
        -> std::optional<std::uint16_t>;

    /** @brief 若 SDP 以指定扩展属性结尾且允许启用，则原地剥离并返回 true。 */
    [[nodiscard]] auto StripSdpSuffix(std::string& Sdp, std::string_view Suffix, bool Allowed = true)
        -> bool;

    /** @brief 判断两组视频配置是否可复用同一编解码管线热更新。 */
    [[nodiscard]] auto SameVideoPipeline(const VideoConfig& Current, const VideoConfig& Next)
        -> bool;

    /** @brief 判断当前公网设置是否禁止局域网直连监听、仅通过 Hub 接收。 */
    [[nodiscard]] auto HubOnlyReceiving(const InternetSettings& Settings)
        -> bool;

    /** @brief 检查请求的视频参数与源显示器（8K/HDR）是否兼容。 */
    [[nodiscard]] auto CheckVideoSource(const VideoConfig& Video, const DisplayInfo& Screen)
        -> std::optional<Rejection>;

    /** @brief 按源显示器宽高与刷新率上限裁剪视频流尺寸与帧率。 */
    [[nodiscard]] auto FitVideoConfigToSource(VideoConfig Video, unsigned Width, unsigned Height,
        unsigned Refresh)
        -> VideoConfig;

    /** @brief 在可用显示器列表中选出默认优先显示器（实体主屏优先）。 */
    [[nodiscard]] auto PreferredDisplay(const std::vector<DisplayInfo>& Displays)
        -> std::vector<DisplayInfo>::const_iterator;
} // namespace lr::windows::runtime
