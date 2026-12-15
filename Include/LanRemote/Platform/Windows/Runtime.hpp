#pragma once

#include <LanRemote/Core/FileProgress.hpp>
#include <LanRemote/Core/Quality.hpp>
#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Platform/Windows/Clipboard.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>
#include <LanRemote/Platform/Windows/Network.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include <LanRemote/Signaling/HubWorkspace.hpp>
#include <LanRemote/Terminal/TerminalHost.hpp>

namespace lr::windows
{

    enum class ConnectionOrigin
    {
        Paired,
        Account,
        Assistance
    };
    enum class PairingFormat
    {
        Legacy,
        NumericPreferred
    };

    /** @brief 当前批准或活动会话可以使用的功能。 */
    enum class SessionTool
    {
        Desktop,
        Files,
        Terminal,
        View,
        ClipboardRead,
        ClipboardWrite
    };

    struct Confirmation
    {
        std::uint64_t Id;
        bool Pairing;
        Peer Peer;
        ConnectionOrigin Origin = ConnectionOrigin::Paired;
        SessionTool Tool = SessionTool::Desktop;
        /** @brief 在本机批准前显示的项目目录。 */
        std::string Directory;
    };

    struct ExtensionAttempt
    {
        DisplayCommand Mode;
        bool Confirmed = false;
    };

    struct DisplayStreamInfo
    {
        unsigned Id = 0;
        media::Stats Video{};
        std::string Error;
    };

    struct SessionInfo
    {
        Phase Phase = Phase::Disconnected;
        std::uint64_t Generation = 0;
        bool Hosting = false;
        bool WirelessDisplay = false;
        SessionTool Tool = SessionTool::Desktop;
        bool SignalingViaHub = false;
        bool Proxied = false;
        ConnectionOrigin Origin = ConnectionOrigin::Paired;
        std::string Peer;
        std::string Encoder;
        media::Stats Video;
        unsigned TargetKbps = 0;
        unsigned TargetFps = 0;
        unsigned MediaBufferMs = 0;
        double SendFps = 0;
        double ReceiveFps = 0;
        double BitrateKbps = 0;
        double SignalingRttMs = 0;
        double InputRttMs = -1;
        bool FastInputActive = false;
        bool VoiceUplinkActive = false;
        bool FullFps = false;
        bool FullBitrate = false;
        std::string VoiceOutputDevice;
        std::optional<std::int64_t> FirstVideoMs;
        unsigned ControlConnections = 0;

        struct
        {
            std::int64_t Authenticated = -1, HostReady = -1, ReceiverReady = -1, AnswerSent = -1;
        } SetupMs;

        bool InputBlocked = false;
        bool InputCovered = false;
        bool InputPaused = false;
        bool InputIntegrityBlocked = false;
        std::optional<bool> ManagedReceiverInput;
        std::uint64_t InputMoves = 0, InputButtons = 0;
        bool MediaRecovering = false;
        bool DisplayStreamsSupported = false;
        std::vector<DisplayStreamInfo> DisplayStreams;
        std::vector<unsigned> ClosedDisplayStreams;
        std::optional<ScreenModes> ScreenModeOptions;
        std::optional<ScreenScales> ScreenScaleOptions;
        std::map<unsigned, ScreenModes> DisplayScreenModes;
        std::map<unsigned, ScreenScales> DisplayScreenScales;
        bool ScreenModeChanged = false;
        bool RelativePointer = false;
        bool SasAvailable = false;
        VideoConfig Requested;
        VideoConfig ConfiguredVideo;
        QualityPolicy ConfiguredPolicy;
        unsigned EncoderLimitKbps = 0;
        unsigned AvailableKbps = 0;
        MediaRoute Route = MediaRoute::Lan;
        bool LocalQualityPath = false;
        unsigned TurnUdpPort = 0;
        VideoColor Color = VideoColor::Sdr;
        bool ToneMapped = false;
        bool HdrOutput = false;
        bool ClipboardSupported = false;
        bool ClipboardAllowed = false;
        bool ClipboardPending = false;
        bool ClipboardSync = false;
        std::optional<ClipboardResult> ClipboardResult;
        std::uint64_t ClipboardRevision = 0;
        bool AudioShared = false;
        bool AudioMuted = false;
        bool PrivacyBlank = false;
        bool Recording = false;
        unsigned Display = 0;
        unsigned SourceWidth = 0, SourceHeight = 0;

        struct
        {
            unsigned Width = 0, Height = 0;
            std::uint64_t Frames = 0;
            double Fps = 0;
        } Capture;

        unsigned SourceRefresh = 0;
        bool SourceHdr = false;
        std::optional<bool> HostAv1;
        std::string VideoTransition;
        std::shared_ptr<const media::VideoStill> TransitionStill;
        std::optional<std::int64_t> VideoChangeMs;
        bool ManagedDisplays = false;
        bool DisplayCommandPending = false;
        std::optional<DisplayInventory> DisplayDevices;
        std::vector<ExtensionAttempt> ExtensionAttempts;
        std::vector<DisplayMode> Displays;
        FileProgress File;
        std::string QualityFallback;
        std::string AutomaticAdjustment;
        std::string MappingStatus;
    };

    struct AccountState
    {
        std::string User, Status;
        std::vector<AccountDevice> Devices;
        bool Busy = false, Online = false;
        /** @brief 同账号局域网离线发现使用的 16 字节单向标签。 */
        std::optional<std::array<std::uint8_t, 16>> LanTag;
    };

    struct AssistanceState
    {
        std::optional<Digest> Key;
        Clock::time_point Until{};
        std::string Status;
        bool Busy = false, Enabled = false, Fixed = false;
    };

    struct DesktopState
    {
        bool Accepting = false;
        bool LanListening = false;
        bool HubOnline = false;
        std::string HubStatus;
        std::optional<Interface> Network;
        std::optional<PairCode> Pairing;
        std::string ShortPairingCode;
        bool PublishingShortPairingCode = false;
        Clock::time_point PairUntil{};
        bool PairingPermanent = false;
        bool PairingReusable = false;
        std::optional<Confirmation> Confirmation;
        std::vector<Peer> Peers;
        SessionInfo Session;
        std::vector<terminal::TerminalInfo> Terminals;
        std::string Status;
        bool Adding = false;
        std::string StatusCode;
        std::string PairedDevice;
        AccountState Account;
        AssistanceState Assistance;

        /** @brief 记录安装版接收端已生效的无人值守开关，默认关闭。 */
        bool UnattendedAccessEnabled = false;
        bool SecureDesktopEnabled = false;
        /** @brief 是否允许同局域网未配对设备免批准直连（默认关闭，仅在私人可信局域网由用户显式开启）。 */
        bool TrustedLanDirectEnabled = false;
        /** @brief 被控端是否设置了独立访问密码（二次安全验证）。 */
        bool AccessPasswordEnabled = false;
        /** @brief 被控端是否处于临时锁定状态（锁定期间拒绝所有新远控连接）。 */
        bool AccessLocked = false;
    };

    struct DesktopOptions
    {
        std::uint16_t Control = ControlPort;
        std::uint16_t Pair = PairingPort;
        std::optional<Interface> TestInterface;
        bool TestPattern = false;
        std::function<void(Input)> TestInput;
        std::function<bool()> TestLinkLost;
        InternetSettings Internet;
        bool AllowVirtualDisplay = false;
        bool AllowScreenModes = false;
        bool AllowScreenScaling = false;
        bool TestInternet = false;
        bool TestHdr = false;
        MediaRoute TestFirstRoute = MediaRoute::Internet;
        void* ClipboardOwner = nullptr;
        std::function<ClipboardContent()> TestReadClipboard;
        std::function<ClipboardResult(std::span<const std::uint8_t>)> TestWriteClipboard;
        bool ShareAudio = false;
        bool ReceiveAudio = false;
        bool MuteAudio = false;
        bool ListDisplays = false;
        bool PreferUnifiedNvenc = false;
        std::vector<DisplayInfo> TestDisplays{};
        bool FileTransfer = false;
        bool TestPublicCandidatesOnly = false;
        std::function<void()> StateChanged;
        /** @brief 远端操作系统硬件光标形状变更回调（来自 FastInput UDP 快通道，可能在后台 I/O 线程触发）。 */
        std::function<void(CursorShapeId)> CursorChanged;
        bool AdaptiveFallback = false;
        unsigned FileLimitKbps = 0;
        std::function<std::unique_ptr<DisplayExtension>(const DisplayCommand&)> TestCreateDisplay;
        std::function<bool(const VideoConfig&)> TestRejectVideoStart;
        unsigned TestPatternFps = 0;
        bool RequireLocalConsent = false;
        bool ManagedReceiver = false;
        /** @brief 只由托管会话代理启用，并要求每台已配对设备被重新授权。 */
        bool SecureDesktop = false;
        /** @brief 由托管会话代理提交已授权的 SAS 请求。 */
        std::function<void()> SendSas;
        /** @brief 安装版主控使用代理持有的同一设备证书。 */
        std::optional<Identity> MachineIdentity;
        std::vector<Peer> MachinePeers;
        std::function<bool(const Peer&)> StoreMachinePeer;
        /** @brief 默认始终共享剪贴板（文本、图片与文件），无需会话内开关。 */
        bool DefaultClipboardShare = true;
        /** @brief 新配对的设备默认开启直连权限，避免每次连接弹出被控端审批。 */
        bool AutoDirectNewPeers = false;
        /** @brief 已信任设备或携带有效添加码的连接直接放行，无需被控端弹窗确认。 */
        bool AutoApproveDirectSessions = false;
        /** @brief 剪贴板文件暂存根目录，空时自动按权限选择安全目录。 */
        std::filesystem::path ClipboardStagingRoot;
    };

    class DesktopService
    {
    public:
        DesktopService(std::filesystem::path Directory, std::string Name, DesktopOptions Options = {});
        ~DesktopService();

        void Listen(std::optional<Interface> Network);
        /** @brief 异步重建中继接收登记，保留已建立的远控会话。 */
        void RefreshHubRegistration();
        void StartPairing(std::chrono::seconds Duration = std::chrono::seconds(120), bool PublicCode = false,
            PairingFormat Format = PairingFormat::Legacy, bool Reusable = false);
        void CancelPairing();
        void Pair(PairCode Code);
        void Pair(std::string NumericCode);
        void CancelPairRequest();
        void Confirm(std::uint64_t Id, bool Allow);
        void Connect(Digest Peer, Address Address, VideoConfig Quality, void* Window,
            Clock::time_point RequestedAt = Clock::now(), QualityPolicy Policy = {});
        /** @brief 通过局域网直连同账号设备（不经中继、同账号自动免批准）。 */
        void ConnectLanAccount(Digest Peer, Address Address, std::string PeerName, VideoConfig Quality,
            void* Window, Clock::time_point RequestedAt = Clock::now(), QualityPolicy Policy = {});
        /** @brief 通过可信局域网免配对码直连开启了局域网直连的同网段设备。 */
        void ConnectTrustedLan(Digest Peer, Address Address, std::string PeerName, VideoConfig Quality,
            void* Window, Clock::time_point RequestedAt = Clock::now(), QualityPolicy Policy = {});
        void Disconnect();
        void LoginAccount(std::string User, std::string Password, std::optional<Digest> Invite = {});
        void LogoutAccount();
        void RemoveAccountDevice(Digest Peer);
        void RefreshAccountDirectory();
        /** @brief 同步离线局域网同账号凭据（用于主界面与后台接收代理保持一致）。 */
        void SetAccountLanCredentials(std::string User, std::optional<Digest> Secret);
        /** @brief 读取当前缓存的离线局域网同账号凭据（用户名与派生密钥）。 */
        [[nodiscard]] auto AccountLanCredentials() const
            -> std::pair<std::string, std::optional<Digest>>;
        void StartAssistance(std::optional<Digest> Admission, bool Fixed, bool Rotate);
        void StopAssistance();
        void ConnectWorkspace(Digest Peer, VideoConfig Quality, void* Window, Clock::time_point RequestedAt,
            QualityPolicy Policy, std::optional<Digest> AssistanceKey = {});
        void ConfigureInternet(InternetSettings Settings);
        void VerifyRelayEnrollment(InternetSettings Settings, std::optional<Digest> Invitation,
            std::function<void(std::string)> Finished);
        void AllowVirtualDisplay(bool Enabled);
        void AllowScreenModes(bool Enabled);
        void ChangeQuality(VideoConfig Quality, std::uint64_t Generation = 0, QualityPolicy Policy = {});
        void SetDirect(Digest Peer, bool Allow);

        /**
     * @brief 由本机调用方设置安装版接收端的无人值守授权。
     * @param Enabled 开启时，已在本机配对且允许直连的证书可免确认发起新会话。
     * @note 在运行时线程异步生效，由快照和 StateChanged 发布。普通接收端忽略该设置。
     * @note 设置仅在内存中有效，只用于后续新会话的授权判断。
     */
        void SetUnattendedAccess(bool Enabled);
        /** @brief 由托管代理在无活动会话时设置安全桌面授权。 */
        void AllowSecureDesktop(bool Enabled);
        /** @brief 控制是否允许同局域网设备免配对、免本机批准直连（默认关闭，仅作用于本机监听子网）。 */
        void SetTrustedLanDirect(bool Enabled);

        void Revoke(Digest Peer);
        /** @brief 安装版代理保存本机授权的配对记录。 */
        void RememberMachinePeer(Peer Peer);
        /** @brief 安装版主控更新代理拥有的信任记录的只读副本。 */
        void RefreshMachinePeers(std::vector<Peer> Peers);
        /** @brief 本机用户按代次标识结束对应的已授权终端。 */
        void EndTerminal(std::uint64_t Id);
        void SendInputEvent(Input Event, std::uint64_t Generation, unsigned Display = 0);
        /** @brief 在当前会话协商支持 SAS 时提交一次用户请求。 */
        void SendSas(std::uint64_t Generation);
        void SetPrivacyScreen(bool Enabled, std::uint64_t Generation);
        [[nodiscard]] std::shared_ptr<const media::VideoStill> CaptureScreenshot() const;
        bool StartRecording(std::filesystem::path OutputPath, std::uint64_t Generation);
        void StopRecording();
        void AllowClipboard(bool Allowed, std::uint64_t Generation);
        void RequestClipboard(bool ReadRemote, std::uint64_t Generation);
        void SyncClipboard(bool Enabled, std::uint64_t Generation);
        /** @brief 仅供已聚焦的会话窗口调用。空回调表示刚复制，非空回调表示等待粘贴。 */
        void ClipboardShortcut(std::uint64_t Generation, std::function<void(bool)> ResumePaste);
        void AllowSystemAudio(bool Enabled);
        void MuteSystemAudio(bool Muted, std::uint64_t Generation);
        void SelectDisplay(unsigned Display, std::uint64_t Generation);
        void OpenDisplayStream(unsigned Display, void* RenderWindow, std::uint64_t Generation);
        void CloseDisplayStream(unsigned Display);
        /** @brief 实时调整主屏或并行副屏流的前后台目标帧率（0 表示恢复全速 144Hz，5 表示后台低开销保活）。 */
        void SetDisplayStreamFps(unsigned Display, unsigned Fps, std::uint64_t Generation);
        /** @brief 实时切换普通模式 / 帧率实时打满 / 码率实时打满（零断连热生效）。 */
        void SetStreamPerformance(bool FullFps, bool FullBitrate, std::uint64_t Generation);
        /** @brief 立即请求主屏或副屏视频渲染器重绘最近一帧（消除窗口缩放或遮挡恢复时的短暂黑边）。 */
        void ExposeVideo(std::uint64_t Generation, unsigned Display = 0);
        /** @brief 开启或关闭双向语音（主控麦克风上行至被控端虚拟麦克风/扬声器）。 */
        void SetVoiceUplinkEnabled(bool Enabled, std::uint64_t Generation);
        /** @brief 设置或清除本机作为被控端时的独立安全访问密码（空字符串表示关闭）。 */
        void SetAccessPassword(std::string Password);
        /** @brief 临时锁定或解锁本机远控接入（锁定期间拒绝所有新会话）。 */
        void SetAccessLocked(bool Locked);
        /** @brief 设置本机作为主控发起连接时用于应答对端安全密码挑战的临时口令。 */
        void SetClientAccessPassword(std::string Password);
        void SetScreenSize(ScreenSize Size, std::uint64_t Generation, unsigned DisplayId = 0);
        void SetScreenScale(unsigned Percent, std::uint64_t Generation, unsigned DisplayId = 0);
        void RequestDisplayScreenOptions(unsigned DisplayId, std::uint64_t Generation);
        void ManageDisplay(DisplayCommand Command, std::uint64_t Generation);
        void OfferFile(std::filesystem::path Source, std::uint64_t Generation);
        void OfferClipboardBitmap(Bytes Bitmap, std::uint64_t Generation);
        void ApproveFile(std::optional<std::filesystem::path> Destination, std::uint64_t Generation,
            std::uint64_t Id);
        void CancelFile(std::uint64_t Generation, std::uint64_t Id);
        void SetFileLimit(unsigned Kbps);
        void SetLocalInteraction(bool Engaged);
        void Interrupted();
        void DisplayChanged();
        [[nodiscard]] DesktopState Snapshot() const;

        /**
     * @brief 从任意调用线程读取最近一次发布的无人值守设置。
     * @return 安装版接收端已开启时返回 true，其余情况返回 false。
     */
        [[nodiscard]] auto UnattendedAccessEnabled() const -> bool;
        [[nodiscard]] auto TrustedLanDirectEnabled() const -> bool;

        [[nodiscard]] Digest Fingerprint() const;

    private:
        struct State;
        std::unique_ptr<State> Implementation;
    };

} // namespace lr::windows
