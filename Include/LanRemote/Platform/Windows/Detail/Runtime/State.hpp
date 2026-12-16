#pragma once

/** @file
 * @brief 定义 `DesktopService::State` 内部状态结构与跨编译单元成员函数声明。
 */

#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <LanRemote/Platform/Windows/Runtime.hpp>
#include "DevPreviewHost.hpp"
#include "GameLibrary.hpp"
#include "PreviewSnapshot.hpp"
#include "PrivacyScreen.hpp"
#include "Runtime/Helpers.hpp"
#include "Runtime/InputRoute.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace lr::windows
{
    /** @brief `DesktopService` 的 PIMPL 运行时状态，所有异步状态变更均在 `Io` 线程串行执行。 */
    struct DesktopService::State
    {
        State(std::filesystem::path Directory, std::string DeviceName, DesktopOptions Config);

        // --- 持久配置与核心资源（保持既有声明顺序以严格维持构造与析构次序） ---
        DesktopOptions Options;

        /** @brief 由运行时线程管理的安装版接收端无人值守设置。 */
        bool UnattendedAccessEnabled_ = false;
        /** @brief 是否允许同局域网未配对设备免本机批准直连（默认关闭，防公共 Wi-Fi 越权）。 */
        bool TrustedLanDirectEnabled_ = false;

        std::shared_ptr<void> Lock;
        std::string Name;
        Identity DeviceIdentity;
        TrustStore Store;
        TrustRegistry Trust;
        TlsContext Server;
        TlsContext Client;
        std::filesystem::path DiagnosticPath;
        Bytes PairReceipts;
        asio::io_context Io;
        asio::executor_work_guard<asio::io_context::executor_type> KeepAlive;
        asio::steady_timer PairTimer{Io};
        std::thread Worker;
        std::shared_ptr<Tcp::acceptor> Listener;
        std::shared_ptr<Tcp::acceptor> PairListener;
        std::optional<Interface> ListenInterface;
        std::vector<std::shared_ptr<ControlChannel>> Incoming;
        std::shared_ptr<ControlChannel> PairingClient;
        bool PairingCancelled = false;
        std::string PairedDevice;
        std::shared_ptr<HubLink> Registration;
        std::shared_ptr<HubLink> EnrollmentLink;
        asio::steady_timer HubRetry{Io};
        std::uint64_t HubGeneration = 0;
        bool RefreshHubRequested_ = false;
        bool HubOnline = false;
        std::string HubStatus;
        AccountState Account;
        AssistanceState Assistance;
        std::optional<HubAuth> AccountAuth;
        mutable std::mutex AccountLanMutex_;
        std::optional<Digest> AccountLanSecret_;
        std::string AccountLanUser_;
        std::shared_ptr<HubLink> AccountRequest;
        std::shared_ptr<HubLink> AccountReceiver;
        std::shared_ptr<HubLink> AssistanceReceiver;
        asio::steady_timer AccountTimer{Io};
        std::uint64_t AccountGeneration = 0;
        bool RestoreAccount = true;
        std::optional<Bytes> PendingAccountSave_;
        std::optional<Confirmation> PendingConfirmation;
        std::optional<bool> Decision;
        std::uint64_t ConfirmationSequence = 0;
        std::uint64_t SessionSequence = 0;
        terminal::TerminalHost Terminals{[this] { Update(); }, InputDesktopIsDefault};
        PrivacyController Privacy_;
        PreviewSampler Preview_;
        DevPreviewHost DevPreview_;
        GameLibrary Games_;
        PairingWindow Tokens;
        std::optional<PairCode> Code;
        std::shared_ptr<const PairCode> PairOffer;
        std::shared_ptr<HubLink> PairOfferLink;
        std::shared_ptr<ControlChannel> ShortPairJoin;
        asio::steady_timer PairOfferChanged{Io};
        std::string ShortPairingCode;
        bool PairOfferSent = false;
        std::uint64_t PairGeneration = 0;
        Clock::time_point PairUntil{};
        std::shared_ptr<runtime::Session> Active;
        std::optional<runtime::Resume> MediaResume;
        std::string Status;
        bool Closing = false;
        std::atomic_bool LocalInteraction{false};
        std::atomic<std::uint64_t> InputGeneration{0};
        // 同一把锁排序快通道首发和普通通道入队，重传在发送器内部调度。
        std::mutex InputMutex;
        std::shared_ptr<media::FastInputSender> FastInputActiveSender;
        std::uint64_t FastInputActiveGen = 0;
        runtime::InputRoute FastRoute;
        std::shared_ptr<std::mutex> DiagnosticLogMutex_ = std::make_shared<std::mutex>();
        bool AccessLocked_ = false;
        bool AccessPasswordSet_ = false;
        std::array<std::uint8_t, 16> AccessPasswordSalt_{};
        Digest AccessPasswordHash_{};
        std::string ClientAccessPassword_;
        /** @brief 等待经有序 SCTP 通道发送的输入事件条目。 */
        struct QueuedInput
        {
            Input Event{};
            unsigned Display = 0;
        };

        std::deque<QueuedInput> PendingInput;
        std::uint64_t QueuedGeneration = 0;
        bool InputScheduled = false;
        bool InputOverflow = false;
        asio::steady_timer InputRetry{Io};
        std::optional<Clock::time_point> InputBackpressureSince;
        mutable std::mutex ViewMutex;
        DesktopState View;
        // 两个后台线程等待已发布的会话状态，先于条件变量、快照和锁销毁。
        std::condition_variable_any VideoReady;
        std::jthread CapturePreparation;
        std::jthread DisplayPreparation;
        std::string LoggedStatus;
        Phase LoggedPhase = Phase::Disconnected;
        std::array<bool, 4> LoggedInputState{};
        bool LoggedAccepting = false;
        bool Logged = false;
        Clock::time_point NextStats{};

        // --- Helpers.cpp ---
        auto LogState(const DesktopState& Latest) noexcept
            -> void;

        // --- Service.cpp ---
        auto Update()
            -> void;
        auto Post(std::function<void()> Task)
            -> void;
        auto Commit(TrustRegistry Next)
            -> void;
        auto Remember(Peer PeerInfo)
            -> void;
        auto SetPhase(const std::shared_ptr<runtime::Session>& Current, Phase Next)
            -> void;
        auto CloseDirectListener()
            -> void;
        auto StopListening()
            -> void;
        auto PrepareVideo(bool Sending)
            -> void;
        auto Shutdown()
            -> void;

        // --- ServiceSession.cpp ---
        auto CloseSession(bool Revoking = false)
            -> void;
        auto StopFiles(runtime::Session& Current)
            -> void;
        [[nodiscard]] auto CreateFileLink()
            -> std::shared_ptr<FileLink>;

        // --- InputPermit.cpp ---
        auto EnqueueInput(Input Event, std::uint64_t Generation, unsigned Display)
            -> void;
        auto DrainInput()
            -> void;
        auto BeginInputRecovery(runtime::Session& Current, std::string_view Reason)
            -> void;

        // --- HubSignaling.cpp ---
        [[nodiscard]] auto Route(IPv4 PeerIp)
            -> std::optional<Interface>;
        [[nodiscard]] auto InternetAddress(IPv4 PeerIp) const
            -> bool;
        [[nodiscard]] auto UsingHub() const
            -> bool;
        [[nodiscard]] auto UsingProxy() const
            -> bool;
        [[nodiscard]] auto OutboundProxy() const
            -> ProxySettings;
        [[nodiscard]] auto HubAddress() const
            -> Address;
        [[nodiscard]] auto HubInterface(IPv4 Selected) const
            -> IPv4;
        [[nodiscard]] auto CanUseRoute(MediaRoute Transport, bool ViaHub = false) const
            -> bool;
        auto OpenWorkspaceHub(const std::shared_ptr<HubLink>& Link, IPv4 Local = {},
            bool RequestTurnPort = false)
            -> asio::awaitable<void>;
        auto IceConfig(MediaRoute Transport, std::unique_ptr<TurnTlsBridge>& Bridge, IPv4& Local,
            runtime::Session& Current)
            -> asio::awaitable<media::IceConfig>;
        auto OpenHubTunnel(const std::shared_ptr<ControlChannel>& Wire, IPv4 Local,
            std::string Command)
            -> asio::awaitable<void>;
        auto OpenWorkspaceTunnel(const std::shared_ptr<ControlChannel>& Wire, std::string Command,
            Digest PeerFp, std::optional<Digest> Ticket = {})
            -> asio::awaitable<Digest>;
        auto JoinWorkspace(std::shared_ptr<ControlChannel> Wire, runtime::HubInvitation Invite)
            -> asio::awaitable<void>;
        auto ApproveWorkspace(const std::shared_ptr<HubLink>& Link, const runtime::HubInvitation& Invite)
            -> asio::awaitable<bool>;
        auto ReceiveWorkspace(std::shared_ptr<HubLink> Link, std::uint64_t Generation,
            std::string Command, bool IsAssistance)
            -> asio::awaitable<void>;
        auto StartAccountReceiver()
            -> void;
        auto EndAssistance()
            -> void;
        auto JoinHub(std::shared_ptr<ControlChannel> Wire, runtime::HubInvitation Invite)
            -> asio::awaitable<void>;
        auto RegisterHub(std::uint64_t Generation)
            -> asio::awaitable<void>;
        auto StopHubRegistration()
            -> void;
        auto StartHubRegistration()
            -> void;
        auto VerifyRelay(InternetSettings Settings, std::optional<Digest> Invitation)
            -> asio::awaitable<std::string>;

        // --- Account.cpp ---
        auto AccountCommand(std::string Command, bool Directory = false)
            -> asio::awaitable<std::vector<std::string>>;
        auto PersistAccount()
            -> void;
        auto AcceptAccount(std::string User, HubAuth Auth)
            -> void;
        [[nodiscard]] auto SavedAccount() const
            -> std::pair<std::string, std::optional<Digest>>;
        auto RefreshAccount(std::string User, Digest Refresh, std::uint64_t Generation)
            -> asio::awaitable<void>;
        auto ReadAccountDirectory(std::uint64_t Generation)
            -> asio::awaitable<void>;
        auto MaintainAccount()
            -> asio::awaitable<void>;
        auto ChangeAccount(std::uint64_t Generation, std::string User, std::string Command,
            std::optional<Digest> Remove = {}, std::optional<Digest> LanSecret = {})
            -> asio::awaitable<void>;
        auto LoadAccountLanCache()
            -> void;
        auto SaveAccountLanCache(std::string_view User, std::optional<Digest> Secret)
            -> void;
        auto ApplyAccountLanCredentials(std::string User, std::optional<Digest> Secret)
            -> void;
        [[nodiscard]] auto IsCachedAccountPeer(const Digest& PeerFp) const
            -> bool;
        auto ClearAccount()
            -> void;

        // --- ClipboardSync.cpp ---
        [[nodiscard]] auto ClipboardStagingRoot() const
            -> std::filesystem::path;
        [[nodiscard]] auto HasClipboard() const
            -> bool;
        [[nodiscard]] auto ReadClipboard() const
            -> ClipboardContent;
        [[nodiscard]] auto WriteClipboard(std::span<const std::uint8_t> Text,
            bool ProtectMedia = false) const
            -> ClipboardResult;
        [[nodiscard]] auto InspectTextClipboard() const
            -> std::optional<Bytes>;
        auto StopClipboardSync(runtime::Session& Current)
            -> void;
        [[nodiscard]] auto ClipboardForeground(void* Surface) const
            -> bool;
        [[nodiscard]] auto AutomaticClipboard(runtime::Session& Current, void* Surface) const
            -> std::optional<runtime::ClipboardRequest>;
        auto HandleClipboard(runtime::Session& Current, const Message& Request)
            -> asio::awaitable<void>;
        auto HandleRichClipboardPoll(runtime::Session& Current, const Message& Request)
            -> asio::awaitable<void>;
        auto HandleRichClipboardMeta(runtime::Session& Current, const Message& Request)
            -> asio::awaitable<void>;
        auto SyncRichClipboard(runtime::Session& Current, void* Surface)
            -> asio::awaitable<void>;
        auto ExchangeClipboard(runtime::Session& Current, runtime::ClipboardRequest Request)
            -> asio::awaitable<void>;

        // --- Pairing.cpp ---
        auto ClosePairing(const std::shared_ptr<ControlChannel>& ConsumedBy = {})
            -> void;
        auto ArmPairing(const Digest& Token, Clock::time_point Deadline, bool Reusable = false)
            -> void;
        auto WaitForPairOfferChange()
            -> asio::awaitable<void>;
        auto MaintainPairOffers()
            -> asio::awaitable<void>;
        auto BeginAddPeer(std::variant<PairCode, std::string> Request)
            -> void;
        auto AddPeer(std::shared_ptr<ControlChannel> Wire, std::variant<PairCode, std::string> Request)
            -> asio::awaitable<void>;

        // --- InboundTools.cpp ---
        auto HandleInboundToolRequest(const std::shared_ptr<ControlChannel>& Wire,
            const Digest& Fingerprint, const Message& First, bool LanAccountAuthorized,
            const std::function<bool()>& LinkAllowed)
            -> asio::awaitable<bool>;

        // --- Inbound.cpp ---
        [[nodiscard]] auto Bind(const Interface& Network, std::uint16_t Port, bool PairingOnly)
            -> std::shared_ptr<Tcp::acceptor>;
        auto Accept(std::shared_ptr<Tcp::acceptor> Socket, Interface Network, bool PairingOnly)
            -> asio::awaitable<void>;
        auto Ask(const std::shared_ptr<ControlChannel>& Wire, Peer PeerInfo, bool Pairing,
            bool IncludeName = false, SessionTool Tool = SessionTool::Desktop,
            std::string Directory = {})
            -> asio::awaitable<bool>;
        auto Reject(const std::shared_ptr<ControlChannel>& Wire, Rejection Reason)
            -> asio::awaitable<void>;
        auto Inbound(std::shared_ptr<ControlChannel> Wire, IPv4 Local, IPv4 Remote, bool PairingOnly,
            bool PublicLink, std::optional<runtime::HubInvitation> Invite = {})
            -> asio::awaitable<void>;

        // --- HostMedia.cpp ---
        auto LocalSdp(media::Endpoint& Endpoint, const std::shared_ptr<ControlChannel>& Wire,
            runtime::Session& Current, IPv4 Local)
            -> asio::awaitable<std::string>;
        auto WaitForMedia(media::Endpoint& Endpoint, const std::shared_ptr<ControlChannel>& Wire,
            bool RequireFrames)
            -> asio::awaitable<void>;
        auto StartDisplayCapture(media::Options Setup, const std::shared_ptr<runtime::Session>& Current,
            bool Virtual, bool GatherEarly)
            -> asio::awaitable<std::unique_ptr<media::Endpoint>>;
        [[nodiscard]] auto SessionDisplays(const runtime::DisplayLease& Lease,
            unsigned* OwnedId = nullptr) const
            -> std::vector<DisplayInfo>;
        [[nodiscard]] auto SourceReply(const DisplayInfo& Display, bool NativeSession) const
            -> Bytes;
        auto HandleDisplayCommand(runtime::Session& Current, runtime::DisplayLease& Lease,
            std::unique_ptr<VirtualDisplay>& PrimaryVirtual, DisplayCommand Command, bool RestartCapture,
            std::unique_ptr<media::Endpoint>& Endpoint, std::unique_ptr<TurnTlsBridge>& Bridge)
            -> asio::awaitable<DisplayInventory>;
        auto PrepareHostCapture(const std::shared_ptr<runtime::Session>& Current,
            const std::shared_ptr<ControlChannel>& Wire, const ConnectRequest& Request,
            runtime::HostControlSession& ControlSession, bool Extended, bool Workspace,
            bool NativeDirect, bool AllowPhysicalFallback, bool ExtendSecondScreen)
            -> asio::awaitable<runtime::HostCapturePlan>;

        // --- HostDisplay.cpp ---
        auto HostDisplayStream(const std::shared_ptr<runtime::Session>& Main,
            const runtime::DisplayLease& Lease, const ConnectRequest& Request, IPv4 Local, IPv4 Remote,
            const media::IceConfig& Ice, std::map<unsigned, runtime::DisplayStream>& Streams)
            -> asio::awaitable<void>;
        auto HandleHostDisplayControl(runtime::HostControlContext& Ctx, const Message& Control)
            -> asio::awaitable<bool>;
        auto HandleHostSelectDisplay(runtime::HostControlContext& Ctx, const Message& Control)
            -> asio::awaitable<void>;
        auto HandleHostScreenModes(runtime::HostControlContext& Ctx, const Message& Control)
            -> asio::awaitable<void>;
        auto HandleHostScreenScale(runtime::HostControlContext& Ctx, const Message& Control)
            -> asio::awaitable<void>;
        auto HandleHostScreenModeSet(runtime::HostControlContext& Ctx, const Message& Control)
            -> asio::awaitable<bool>;

        // --- HostControl.cpp ---
        auto RunHostControlLoop(runtime::HostControlContext& Ctx)
            -> asio::awaitable<void>;

        // --- HostMobileDirect.cpp ---
        auto RunMobileDirectHost(const std::shared_ptr<runtime::Session>& Current,
            const std::shared_ptr<ControlChannel>& Wire, IPv4 Local,
            runtime::HostControlSession& ControlSession, runtime::HostCapturePlan& Plan,
            bool PreferHevc, bool ExtendSecondScreen,
            std::unique_ptr<media::MobileDirectHost>& DirectHost, bool& AllowRetry)
            -> asio::awaitable<void>;

        // --- HostSession.cpp ---
        [[nodiscard]] auto CanSkipPairedConsent(const Peer& PeerInfo) const
            -> bool;
        auto PaceFiles(runtime::Session& Current) const
            -> void;
        auto HostFiles(std::shared_ptr<ControlChannel> Wire, Digest Fingerprint,
            bool LanAccountAuthorized = false)
            -> asio::awaitable<void>;
        auto Host(std::shared_ptr<ControlChannel> Wire, IPv4 Local, IPv4 Remote, Digest Fingerprint,
            ConnectRequest Request, bool Extended, bool Workspace, runtime::HubInvitation* Grant,
            runtime::HostControlSession& ControlSession, media::LanPorts PeerPorts, SessionTool Tool,
            bool NativeDirect = false, bool PreferHevc = false, bool AllowPhysicalFallback = false,
            bool ExtendSecondScreen = false)
            -> asio::awaitable<runtime::HostResult>;

        // --- ViewerStreams.cpp ---
        auto ViewFiles(std::shared_ptr<runtime::Session> Current, std::shared_ptr<FileLink> FileLink,
            Address TargetAddress, IPv4 Local, Digest Token)
            -> asio::awaitable<void>;
        auto ViewDisplayStream(runtime::Session& Main, unsigned Id, void* Window, VideoConfig Video,
            IPv4 Local, IPv4 Remote, const media::IceConfig& Ice,
            std::function<void()> OnFrameActivity = {})
            -> asio::awaitable<runtime::DisplayStream>;
        auto ConfirmDisplayStreamClosed(runtime::Session& Main, unsigned Id)
            -> void;
        auto RemoveClosedDisplayStreams(runtime::Session& Main)
            -> void;
        auto PollDisplayStreams(runtime::Session& Main,
            std::map<unsigned, runtime::DisplayStream>& Streams, bool Refresh)
            -> asio::awaitable<void>;
        auto ServiceViewerDisplayStreams(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt)
            -> asio::awaitable<void>;
        auto HandleViewerDisplayCommand(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, DisplayCommand Command, bool& RestartVideo)
            -> asio::awaitable<void>;

        // --- ViewerQuality.cpp ---
        [[nodiscard]] auto LowerViewerQuality(runtime::ViewerLoopState& Loop,
            std::string_view Reason) const
            -> bool;
        auto FinishViewerVideoChange(runtime::ViewerLoopState& Loop, bool Success) const
            -> void;
        auto BeginViewerAdaptation(runtime::ViewerLoopState& Loop, const VideoConfig& Selected) const
            -> void;
        auto ExchangeViewerVideoFormat(runtime::ViewerAttemptContext& Attempt, VideoFormat Wanted)
            -> asio::awaitable<std::optional<VideoFormat>>;
        auto ApplyViewerLiveFormat(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, VideoConfig Next, bool AdaptBitrate)
            -> asio::awaitable<runtime::LiveFormatResult>;
        auto ProbeViewerVideoFormat(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, const VideoConfig& Next, bool SamePipeline,
            unsigned DisplayId = 0)
            -> asio::awaitable<std::string>;
        auto ResolveViewerDisplayQuality(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, VideoConfig Proposed, QualityPolicy Policy,
            unsigned DisplayId)
            -> asio::awaitable<VideoConfig>;
        auto HandleViewerQualityChange(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, std::pair<VideoConfig, QualityPolicy> Pending,
            bool& RestartVideo)
            -> asio::awaitable<void>;
        auto HandleViewerSelectDisplay(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, unsigned NextDisplay, bool& RestartVideo)
            -> asio::awaitable<void>;
        auto HandleViewerAdaptiveSample(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, const media::Stats& Stats,
            const std::array<std::uint64_t, 6>& Remote, Clock::time_point Now)
            -> asio::awaitable<void>;
        auto HandleViewerRollback(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt)
            -> void;

        // --- ViewerControl.cpp ---
        auto HandleViewerScreenOptionsAndSize(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, bool Recovering, bool& RestartVideo)
            -> asio::awaitable<void>;
        auto HandleViewerFastInputAndTools(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt, bool Recovering)
            -> asio::awaitable<bool>;
        auto HandleViewerHeartbeat(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt)
            -> asio::awaitable<bool>;
        auto RunViewerControlLoop(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt)
            -> asio::awaitable<void>;

        // --- ViewerHandshake.cpp ---
        auto RunViewerTelemetry(std::shared_ptr<runtime::Session> Current,
            std::unique_ptr<media::Endpoint>* Endpoint,
            std::map<unsigned, runtime::DisplayStream>* Streams,
            std::shared_ptr<asio::steady_timer> TelemetryWake,
            std::shared_ptr<std::atomic_bool> TelemetryAlive)
            -> asio::awaitable<void>;
        auto NegotiateViewerAttempt(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt)
            -> asio::awaitable<void>;

        // --- ViewerSession.cpp ---
        auto CleanupViewerAttempt(runtime::ViewerLoopState& Loop,
            runtime::ViewerAttemptContext& Attempt)
            -> asio::awaitable<bool>;
        auto ViewPeer(std::shared_ptr<runtime::Session> Current, Address TargetAddress,
            VideoConfig Quality, void* Window)
            -> asio::awaitable<void>;
    };
} // namespace lr::windows
