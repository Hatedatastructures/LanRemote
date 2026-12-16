#pragma once

/** @file
 * @brief Windows 运行时内部共享常量、状态枚举、会话对象及跨单元上下文类型。
 */

#include <LanRemote/Core/Authorization.hpp>
#include <LanRemote/Core/Quality.hpp>
#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Media/FastInputChannel.hpp>
#include <LanRemote/Media/MobileDirectHost.hpp>
#include <LanRemote/Platform/Windows/Runtime.hpp>
#include <LanRemote/Platform/Windows/VoiceChannel.hpp>
#include <LanRemote/Signaling/Control.hpp>
#include <LanRemote/Signaling/Hub.hpp>
#include <LanRemote/Signaling/TurnTls.hpp>
#include "FileTransfer.hpp"
#include "PortMapping.hpp"
#include "RichClipboard.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lr::windows::runtime
{
    inline constexpr auto WireWait = std::chrono::seconds(4);
    inline constexpr auto SetupWait = std::chrono::seconds(9);
    inline constexpr auto CaptureFrameWait = std::chrono::seconds(6);
    inline constexpr auto DisplayCaptureWait = std::chrono::seconds(20);
    inline constexpr auto ConfirmWait = std::chrono::seconds(35);
    inline constexpr auto RecoverWait = std::chrono::seconds(25);
    inline constexpr auto MinimumStatsInterval = std::chrono::milliseconds(250);
    inline constexpr auto InputRecoveryWait = std::chrono::seconds(3);
    inline constexpr auto InputRetryDelay = std::chrono::milliseconds(8);
    inline constexpr auto InputBackpressureWait = std::chrono::milliseconds(120);
    inline constexpr auto InputRejectionNotice = std::chrono::seconds(2);
    inline constexpr std::size_t MaxQueuedInput = 1024;
    inline constexpr std::size_t MaxDetachedDisplays = 9;
    inline constexpr auto HostMediaRecoveryWait = std::chrono::seconds(8);

    inline constexpr std::string_view MediaInterrupted = "WebRTC media link was interrupted";
    inline constexpr std::string_view InputBackedUp = "the input channel is recovering";
    inline constexpr std::string_view MediaRecoveryTimeout = "WebRTC media link recovery timed out";
    inline constexpr std::string_view InputRecoveryTimeout = "the input channel recovery timed out";
    inline constexpr std::string_view RelayRenewal = "renewing media relay credentials";
    inline constexpr std::string_view RemoteClosed = "the remote device ended the session";
    inline constexpr std::string_view PresentationFault = "local video presentation failed ";
    inline constexpr char FormatRestoreFailure[] = "media format could not be restored";

    // The offer is authenticated by the control channel. Old clients ignore these SDP attributes.
    inline constexpr std::string_view LiveVideoAttribute = "a=x-lanremote-video-format:1\r\n";
    inline constexpr std::string_view VideoProbeAttribute = "a=x-lanremote-video-probe:1\r\n";
    inline constexpr std::string_view DisplayRestartAttribute = "a=x-lanremote-display-restart:1\r\n";
    inline constexpr std::string_view DirectVideoOfferPrefix = "a=x-lanremote-direct-video:";
    inline constexpr std::string_view DirectVideoAnswerPrefix = "a=x-lanremote-direct-video-port:";
    inline constexpr std::string_view RelativePointerAttribute = "a=x-lanremote-relative-pointer:1\r\n";
    inline constexpr std::string_view HostAv1Available = "a=x-lanremote-av1-encoder:1\r\n";
    inline constexpr std::string_view HostAv1Unavailable = "a=x-lanremote-av1-encoder:0\r\n";
    inline constexpr std::string_view ManagedDisplayAttribute = "a=x-lanremote-display-control:1\r\n";
    inline constexpr std::string_view ScreenModesAttribute = "a=x-lanremote-screen-modes:1\r\n";
    inline constexpr std::string_view ScreenScalesAttribute = "a=x-lanremote-screen-scales:1\r\n";
    inline constexpr std::string_view CaptureStatsAttribute = "a=x-lanremote-capture-stats:1\r\n";
    inline constexpr std::string_view InputStatusAttribute = "a=x-lanremote-input-status:1\r\n";
    inline constexpr std::string_view InputPermissionAttribute = "a=x-lanremote-input-permission:1\r\n";
    inline constexpr std::string_view SasAttribute = "a=x-lanremote-sas:1\r\n";
    inline constexpr std::string_view RichClipboardAttribute = "a=x-lanremote-rich-clipboard:1\r\n";
    inline constexpr std::string_view FastInputAttribute = "a=x-lanremote-fast-input:1\r\n";

    inline constexpr unsigned InputIntegrityBlockedFlag = 8u;
    inline constexpr unsigned ManagedReceiverInputFlag = 16u;

    class InputPermit;

    /** @brief 对端明确拒绝请求时抛出的内部异常，携带协议拒绝码。 */
    class Denied : public std::runtime_error
    {
    public:
        explicit Denied(Rejection Value);

        Rejection Reason;

    private:
        [[nodiscard]] static auto Message(Rejection Value)
            -> const char*;
    };

    /** @brief 待执行的剪贴板读写或自动同步请求。 */
    struct ClipboardRequest
    {
        bool ReadRemote = false;
        ClipboardContent Outgoing{};
        std::uint64_t SyncRevision = 0;
        std::optional<Bytes> LocalAtRequest;
        void* Surface = nullptr;
    };

    /** @brief 并行附加显示器串流通道状态。 */
    struct DisplayStream
    {
        std::unique_ptr<media::Endpoint> Endpoint;
        std::shared_ptr<lr::windows::PortLease> Lease;
        DisplayInfo Display{};
        std::optional<Clock::time_point> Interrupted;
        void* RenderWindow = nullptr;
    };

    /** @brief 活动远控会话的运行时可变状态。 */
    struct Session
    {
        SessionStateMachine Machine;
        SessionInfo Info;
        Digest Peer{};
        std::shared_ptr<ControlChannel> Wire;
        std::shared_ptr<InputPermit> Permit;
        media::Endpoint* Media = nullptr;
        std::optional<std::pair<VideoConfig, lr::QualityPolicy>> NextQuality;
        std::optional<Clock::time_point> VideoChangeStarted;
        std::optional<asio::steady_timer> QualityWake;
        std::optional<Clock::time_point> InputRecoverySince;
        lr::QualityPolicy QualityPolicy;
        std::optional<unsigned> NextDisplay;
        std::optional<DisplayCommand> NextDisplayCommand;
        std::optional<std::pair<ScreenSize, unsigned>> NextScreenSize;
        std::optional<std::pair<unsigned, unsigned>> NextScreenScale;
        std::optional<unsigned> NextScreenOptionsDisplay;
        std::optional<Digest> MediaResume;
        Clock::time_point Clicked = Clock::now();
        bool Stopped = false;
        bool Revoked = false;
        bool Ready = false;
        bool UpdatingDisplay = false;
        bool SecureDesktop = false;
        bool SasPending = false;
        std::optional<bool> NextPrivacyBlank;
        Clock::time_point LastSas{};
        DisplayInfo Display;
        std::optional<runtime::ClipboardRequest> ClipboardRequest;
        std::optional<Bytes> ObservedLocal;
        std::optional<Bytes> ObservedRemote;
        std::uint64_t SyncRevision = 1;
        Clock::time_point NextClipboardSample{};
        bool LanAccountAuth = false;
        bool TrustedLanAuth = false;
        bool RichClipboardSupported = false;
        std::uint32_t LastClipboardSeq = 0;
        std::optional<Digest> LastSyncedClipboardHash;
        std::optional<ClipboardSnapshot> PendingHostRichClipboard;
        Clock::time_point NextRichClipboardPoll{};
        // 显式复制的短暂回读窗口。只在本地剪贴板未变化时接受本次新文本。
        Clock::time_point CopyUntil{};
        std::uint32_t CopySequence = 0;
        std::function<void(bool)> ResumePaste;
        Clock::time_point PasteDeadline{};
        Clock::time_point NextClipboardWake{};
        std::shared_ptr<FileLink> Files;
        std::shared_ptr<ControlChannel> FileDial;
        std::shared_ptr<HubLink> CredentialRequest;
        std::optional<Clock::time_point> RenewRelayAt;
        bool CaptureCursorVisible = false;
        std::optional<Digest> AssistanceKey;
        std::optional<Digest> HubTicket;
        std::shared_ptr<lr::windows::PortLease> PortLease;
        std::map<unsigned, void*> DisplaySurfaces;
        std::map<unsigned, media::Endpoint*> DisplayEndpoints;
        unsigned InputTarget = 0;
        bool RefreshDisplayStreams = false;
        std::vector<std::pair<unsigned, unsigned>> PendingDisplayRates;
        std::optional<std::uint8_t> NextStreamPerf;
        std::unique_ptr<VoiceMicSender> VoiceMic;
        std::mutex VoiceQueueMutex;
        std::deque<Bytes> PendingVoiceFrames;
        std::unique_ptr<VoiceOutputRouter> VoiceRouter;
        std::unique_ptr<media::FastInputReceiver> FastInputRecv;
        std::shared_ptr<media::FastInputSender> FastInputSend;
        bool FastInputNegotiated = false;
        Clock::time_point SuppressDisplayChangeUntil{};
    };

    /** @brief Hub 中继下发的入站控制或配对邀请上下文。 */
    struct HubInvitation
    {
        Digest Peer{};
        std::string Ticket;
        std::string Purpose;
        std::uint64_t Generation = 0;
        std::optional<Digest> WorkspaceRoute;
        ConnectionOrigin Origin = ConnectionOrigin::Paired;
        std::string Name;
        std::uint64_t PairGeneration = 0;
        std::weak_ptr<HubLink> ApprovedReceiver{};
        bool LocalApproval = false;
    };

    /** @brief 被控端单轮 Host 执行结束后的流转结果。 */
    enum class HostResult
    {
        Closed,
        Retry,
        Restart,
        Switching
    };

    /** @brief 观看端在线热切换视频格式的结果。 */
    enum class LiveFormatResult
    {
        Rejected,
        Applied,
        Restored
    };

    /** @brief 只有请求后出现的新帧才能确认目标尺寸，旧缓存不算。 */
    [[nodiscard]] inline auto FreshVideoFrame(const media::FrameSample& Stats, const VideoFormat& Format,
        std::uint64_t Before) noexcept
        -> bool
    {
        return Stats.Frames > Before && Stats.Width == Format.Width && Stats.Height == Format.Height;
    }

    /** @brief 调档后的前三个检查周期缩短等待，随后保持原间隔。 */
    [[nodiscard]] constexpr auto FormatCheckDelay(Clock::duration Elapsed) noexcept
        -> std::chrono::milliseconds
    {
        using namespace std::chrono_literals;
        return Elapsed < 105ms ? 5ms : 35ms;
    }

    /** @brief 内部控制流信号：收到对端重启视频请求。 */
    struct RestartVideo
    {
    };

    /** @brief 内部控制流信号：收到对端同通道视频切换请求。 */
    struct SwitchVideo
    {
    };

    /** @brief 内部控制流信号：对端主动发送 Close 结束会话。 */
    struct PeerClosed
    {
    };

    /** @brief 被控端扩展虚拟屏租约（顶配支持最多 9 块独立并行扩展屏与 1 块主屏接管虚拟屏共存，满载 SudoVDA 10 屏上限）。 */
    struct DisplayLease
    {
        struct Entry
        {
            std::unique_ptr<DisplayExtension> Extension;
            unsigned Id = 0;
            VideoConfig Mode{};
        };

        static constexpr std::size_t MaxExtensions = 9;
        std::vector<Entry> Entries;

        [[nodiscard]] auto Empty() const noexcept -> bool
        {
            return Entries.empty();
        }

        [[nodiscard]] auto Full() const noexcept -> bool
        {
            return Entries.size() >= MaxExtensions;
        }

        [[nodiscard]] auto Find(unsigned TargetId) noexcept -> Entry*
        {
            for (auto& Item : Entries)
            {
                if (Item.Id == TargetId)
                {
                    return &Item;
                }
            }
            return nullptr;
        }

        [[nodiscard]] auto Latest() noexcept -> Entry*
        {
            return Entries.empty() ? nullptr : &Entries.back();
        }

        auto PruneMissing() -> void
        {
            std::erase_if(Entries,
                [](const Entry& Item) { return !Item.Extension || !Item.Extension->IsPresent(); });
        }

        auto Erase(unsigned TargetId) -> void
        {
            std::erase_if(Entries, [TargetId](const Entry& Item) { return Item.Id == TargetId; });
        }

        auto Clear() -> void
        {
            Entries.clear();
        }
    };

    /** @brief 跨多轮媒体切换复用的被控端控制通道上下文。 */
    struct HostControlSession
    {
        DisplayLease Display;
        std::unique_ptr<VirtualDisplay> PrimaryVirtual;
        ScreenModeLease ScreenMode;
        unsigned ChangingScreen = 0;
        bool ClipboardAllowed = true;
        bool WorkspaceAuthorized = false;
        bool LanAccountAuthorized = false;
    };

    /** @brief 被控端允许短暂免确认重连的媒体恢复令牌。 */
    struct Resume
    {
        Digest Peer{};
        Digest Token{};
        Clock::time_point Until{};
        SessionTool Tool = SessionTool::Desktop;
    };

    /** @brief 被控端采集准备阶段生成的显示、虚拟屏及码率计划。 */
    struct HostCapturePlan
    {
        VideoConfig Capture{};
        std::vector<DisplayMode> Modes;
        std::unique_ptr<VirtualDisplay> VirtualScreen;
        bool PhysicalHostHdr = false;
        bool ToneMapped = false;
        unsigned EncoderLimit = 0;
        bool ShareAudio = false;
        bool DirectAudio = false;

        /** @brief 音频和 RTP 拥塞反馈依赖首批媒体参数，必须等出帧后再生成 SDP。 */
        [[nodiscard]] auto GatherEarly() const noexcept
            -> bool
        {
            return !ShareAudio && !Capture.NetworkKbps;
        }
    };

    /** @brief 被控端 WebRTC 控制循环与显示命令处理共享的会话上下文。 */
    struct HostControlContext
    {
        std::shared_ptr<Session> ActiveSession;
        std::shared_ptr<ControlChannel> Wire;
        IPv4 Local{};
        IPv4 Remote{};
        const ConnectRequest& Request;
        bool Extended = false;
        bool Workspace = false;
        media::LanPorts PeerPorts = media::LanPorts::Application;
        HostControlSession& ControlSession;
        VideoConfig& Capture;
        const media::IceConfig& Ice;
        std::unique_ptr<media::Endpoint>& Endpoint;
        std::unique_ptr<TurnTlsBridge>& Bridge;
        std::map<unsigned, DisplayStream>& Streams;
        unsigned EncoderLimit = 0;
        bool LiveVideo = false;
        bool ScreenModesSupported = false;
        bool CaptureStats = false;
        bool InputStatus = false;
        bool DisplayRestart = false;
        bool InputPermission = false;
        std::size_t TotalCount = 2;
        bool AcceptedFiles = false;
        bool& AllowRetry;
        bool& Restart;
        bool& SwitchOnWire;
    };

    /** @brief 观看端切换画质或显示器前的回滚快照。 */
    struct ViewerPreviousVideo
    {
        VideoConfig Quality{};
        lr::QualityPolicy Policy{};
        unsigned Display = 0;
    };

    /** @brief 观看端跨重连与链路降级持久化维护的会话状态。 */
    struct ViewerLoopState
    {
        std::shared_ptr<Session> ActiveSession;
        lr::Address TargetAddress{};
        void* Window = nullptr;
        Clock::time_point RetryUntil{};
        bool Fallback = false;
        ConnectionOrigin Origin = ConnectionOrigin::Paired;
        bool LanAccount = false;
        bool TrustedLan = false;
        bool WorkspaceRoute = false;
        bool Guest = false;
        std::shared_ptr<ControlChannel> CarriedWire;
        VideoConfig Quality{};
        bool FollowSource = false;
        bool SourceChecked = false;
        bool StartupAv1 = false;
        std::optional<SourceCapabilities> StartupSource;
        std::optional<std::pair<VideoConfig, lr::QualityPolicy>> Rebuilding;
        std::optional<ViewerPreviousVideo> Rollback;
        std::string RestoreReason;
        std::optional<AdaptiveQuality> Adaptation;
        bool Audio = false;
        bool Clipboard = false;
        bool Files = false;
        bool Workspace = false;
        unsigned SelectedDisplay = 0;
        std::optional<DisplayStatus> DisplayRestartFailure;
        bool Hub = false;
        std::vector<MediaRoute> Routes;
        std::size_t RouteIndex = 0;
    };

    /** @brief 观看端单次连接与媒体协商尝试的生命周期上下文。 */
    struct ViewerAttemptContext
    {
        bool Retry = false;
        bool AdvanceRoute = false;
        bool SentRestart = false;
        bool SwitchOnWire = false;
        bool KnowsVideoSwitch = false;
        bool ReceivedRejection = false;
        std::optional<Rejection> VideoFailure;
        bool AuthorizationLost = false;
        bool PresentationFailed = false;
        MediaRoute Transport = MediaRoute::Lan;
        bool Lan = false;
        bool ViaHub = false;
        bool NextRoute = false;
        bool Extended = false;
        bool Reuse = false;
        std::shared_ptr<ControlChannel> Wire;
        std::unique_ptr<TurnTlsBridge> Bridge;
        std::unique_ptr<media::Endpoint> Endpoint;
        std::map<unsigned, DisplayStream> Streams;
        std::shared_ptr<asio::steady_timer> TelemetryWake;
        std::shared_ptr<std::atomic_bool> TelemetryAlive;
        std::function<std::function<void()>()> MakeFrameActivityWake;
        bool Authenticated = false;
        bool SessionReply = false;
        Clock::time_point AttemptStart{};
        std::string AccessAuthError;
        VideoConfig Selected{};
        lr::Accepted Accepted{};
        IPv4 Local{};
        media::IceConfig Ice{};
        bool ScreenModesSupported = false;
        bool ScreenScalesSupported = false;
        bool OffersFastInput = false;
        bool LiveVideo = false;
        bool CanProbeVideo = false;
        bool CaptureStats = false;
        bool InputStatus = false;
        bool InputPermission = false;
        bool DisplayRestart = false;
        std::size_t TotalCount = 2;
        std::optional<Clock::time_point> MissingRtpSince;
        bool MainStreamThrottled = false;
        bool LoadScreenModes = false;
        bool LoadScreenScales = false;
        Clock::time_point Stamp{};
        media::Stats Previous{};
        std::optional<std::array<std::uint64_t, 6>> PreviousRemote;
        double RttFloor = -1.0;

        [[nodiscard]] auto SenderActive(const std::array<std::uint64_t, 6>& Remote) const noexcept
            -> bool
        {
            return PreviousRemote && Remote[0] > (*PreviousRemote)[0] && Remote[1] > (*PreviousRemote)[1];
        }

        /** @brief 连续两次以上采样确认对端仍在发送且本端无包也无帧，累计四秒后重协商。 */
        [[nodiscard]] auto MediaStalled(bool Sending, const media::Stats& Stats, Clock::time_point Now)
            -> bool
        {
            if (!Sending || Stats.RtpBytes != Previous.RtpBytes || Stats.Frames != Previous.Frames)
            {
                MissingRtpSince.reset();
            }
            else if (!MissingRtpSince)
            {
                MissingRtpSince = Stamp;
            }
            else
            {
                return Now - *MissingRtpSince >= std::chrono::seconds(4);
            }
            return false;
        }

        [[nodiscard]] auto ElapsedMs() const
            -> std::int64_t
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - AttemptStart)
                .count();
        }
    };
} // namespace lr::windows::runtime
