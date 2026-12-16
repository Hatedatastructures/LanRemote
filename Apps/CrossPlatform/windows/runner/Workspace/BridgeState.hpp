/**
 * @file BridgeState.hpp
 * @brief WorkspaceBridge 私有 PIMPL 状态、唤醒器与跨单元内部接口声明。
 */

#pragma once

#include "../ReceiverClient.hpp"
#include "../ReceiverView.hpp"
#include "../WorkspaceBridge.hpp"
#include "Codec.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/FilePicker.hpp>
#include <LanRemote/Platform/Windows/Detail/ReceiverInterface.hpp>
#include <LanRemote/PhoneControl/PhoneControl.hpp>
#include <LanRemote/Platform/Windows/DevicePreferences.hpp>
#include <LanRemote/Platform/Windows/Discovery.hpp>

#include <flutter/event_channel.h>
#include <flutter/method_channel.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

class SessionQualityWindow;

namespace workspace
{

    /** @brief 串流时，这些控件状态的变化须立即通知工作区。长文本另行比较，避免逐帧复制。 */
    inline auto VisibleControls(const lr::windows::DesktopState& Current)
    {
        const auto& Session = Current.Session;
        return std::tuple{
            Session.Phase, Session.Generation, Session.Display, Session.Displays.size(),
            Session.DisplayStreams.size(), Session.InputBlocked,
            Session.PrivacyBlank, Session.Recording, Session.AudioMuted, Session.File.Id, Session.File.Phase,
            Session.ClipboardPending, Session.ClipboardAllowed,
            Current.Accepting, Current.Adding, Current.Confirmation.has_value(),
            Current.Confirmation ? Current.Confirmation->Id : 0, Current.Peers.size(), Current.Terminals.size(),
            Current.TrustedLanDirectEnabled, Current.UnattendedAccessEnabled, Current.SecureDesktopEnabled,
            Current.AccessLocked, Current.AccessPasswordEnabled};
    }

    using Controls = decltype(VisibleControls(std::declval<const lr::windows::DesktopState&>()));

    inline constexpr UINT WorkspaceChanged = WM_APP + 0x152;
    inline constexpr UINT OpenFilePicker = WM_APP + 0x153;
    // 避开 WorkspaceBridge::FinishClosing (+0x154)、FlutterWindow::TrayMessage (+0x155) 与 ReceiverNetworkChanged (+0x156)。
    inline constexpr UINT RunWorkspaceTask = WM_APP + 0x157;
    static_assert(RunWorkspaceTask != WorkspaceBridge::FinishClosing &&
        RunWorkspaceTask != WorkspaceBridge::ReceiverNetworkChanged);
    inline constexpr UINT_PTR DiscoveryTimer = 0x4c52;
    inline constexpr UINT_PTR PairingCountdown = 0x4c53;
    inline constexpr UINT_PTR ConnectionDeadline = 0x4c54;
    inline constexpr UINT_PTR ReceptionRetry = 0x4c55;
    inline constexpr UINT_PTR ReceiverNetworkRefresh = 0x4c56;
    inline constexpr UINT_PTR ReceiverStatusPoll = 0x4c57;

    /** @brief 将后台回调合并为单条主窗口唤醒消息。 */
    class WorkspaceWake final
    {
    public:
        explicit WorkspaceWake(HWND TargetWindow) noexcept
            : Window_(TargetWindow)
        {
        }

        /** @brief 投递一次工作区刷新唤醒，已排队时跳过重复投递。 */
        auto Post() noexcept
            -> void
        {
            const auto Target = Window_.load();
            if (Target && !Pending_.exchange(true) && !PostMessageW(Target, WorkspaceChanged, 0, 0))
            {
                Pending_ = false;
            }
        }

        /** @brief 允许下一轮唤醒消息入队。 */
        auto AllowNext() noexcept
            -> void
        {
            Pending_ = false;
        }

        /** @brief 停止向主窗口投递唤醒消息。 */
        auto Stop() noexcept
            -> void
        {
            Window_ = nullptr;
        }

    private:
        std::atomic<HWND> Window_;
        std::atomic_bool Pending_{false};
    };

    /** @brief 当前或最近一次发起远控观看的目标描述。 */
    struct ViewerTarget
    {
        lr::Digest Peer;
        lr::Address Address;
        lr::windows::ConnectionOrigin Origin;
        std::optional<lr::Digest> AssistanceKey;
        std::string Name;
        bool LanAccount = false;
        bool TrustedLan = false;
    };

} // namespace workspace

struct WorkspaceBridge::State
{
    /** @brief 正在进行中的自建中转连接码登记请求。 */
    struct RelayJoinRequest
    {
        lr::windows::InternetSettings Settings;
        std::future<std::string> Completion;
        std::unique_ptr<flutter::MethodResult<workspace::Value>> Result;
    };

    /** @brief 正在进行中的虚拟显示驱动管理员安装请求。 */
    struct VirtualInstallRequest
    {
        std::future<std::string> Completion;
        std::unique_ptr<flutter::MethodResult<workspace::Value>> Result;
    };

    // --- 生命周期、发现与发布 (Bridge.cpp) ---
    explicit State(flutter::BinaryMessenger* Messenger, HWND Hwnd, bool InstalledWorker);
    ~State();

    auto Initialize()
        -> void;
    auto LoadPersistedSettings()
        -> void;
    auto StartMediaWarmup()
        -> void;
    [[nodiscard]] auto BuildDesktopOptions()
        -> lr::windows::DesktopOptions;
    [[nodiscard]] auto PollMachineReceiver()
        -> bool;
    auto UpdateInputPause()
        -> void;
    auto ShowReceiver(bool Visible, HWND Workspace = nullptr)
        -> void;
    auto RefreshDiscovery(const lr::windows::DesktopState& Current, bool Force = false, bool Sync = false)
        -> void;
    auto Publish(bool Deadline = false)
        -> void;

    // --- 快照构建与会话详情格式化 (Snapshot.cpp) ---
    [[nodiscard]] auto WithMachineReceiver(lr::windows::DesktopState Current) const
        -> lr::windows::DesktopState;
    [[nodiscard]] auto LanPairingRestricted(const lr::windows::DesktopState& Current) const
        -> bool;
    [[nodiscard]] static auto FindNearby(const std::vector<lr::windows::DiscoveredDevice>& Devices,
        lr::Digest Id, std::optional<lr::Address> LegacyAddress = {})
        -> std::vector<lr::windows::DiscoveredDevice>::const_iterator;
    [[nodiscard]] auto Devices(const lr::windows::DesktopState& Current) const
        -> workspace::List;
    [[nodiscard]] auto WorkspaceSnapshot(const lr::windows::DesktopState& Current) const
        -> workspace::Value;
    [[nodiscard]] auto QualitySnapshot() const
        -> workspace::Value;
    [[nodiscard]] auto BuildSessionDetails() const
        -> std::wstring;

    // --- 设置持久化、外观、网络与虚拟屏操作 (SettingsOps.cpp) ---
    auto HandleAppearanceCall(const flutter::MethodCall<workspace::Value>& Call,
        std::unique_ptr<flutter::MethodResult<workspace::Value>>& Result)
        -> void;
    auto NotifySystemAppearanceChanged(UINT Message, WPARAM Parameter, LPARAM Value) noexcept
        -> void;
    auto RestoreReception(bool Refresh = false, bool NetworkChanged = false)
        -> void;
    auto UpdateKeepAwake(const lr::windows::DesktopState& Current)
        -> void;
    auto ConfigureHub(const workspace::Map& Args)
        -> void;
    auto SaveNetwork(lr::windows::InternetSettings Updated)
        -> void;
    auto JoinRelay(const workspace::Value* Payload,
        std::unique_ptr<flutter::MethodResult<workspace::Value>>& Result)
        -> void;
    auto FinishRelayJoin()
        -> void;
    auto InstallVirtualDisplay(std::unique_ptr<flutter::MethodResult<workspace::Value>>& Result)
        -> void;
    auto FinishVirtualInstall()
        -> void;
    auto ConfigureQuality(const workspace::Map& Args)
        -> void;
    auto SaveSessionUi(const lr::windows::SessionPreferences& NextPreferences) const
        -> void;
    auto ApplySessionPreferences(const workspace::Map& Args)
        -> void;
    auto SetHostAudio(bool Enabled)
        -> void;
    auto AllowVirtual(bool Enabled)
        -> void;
    auto ConfigureReception(const workspace::Map& Args)
        -> void;
    auto SetUnattendedAccess(const workspace::Map& Args)
        -> void;
    auto SetTrustedLanDirect(const workspace::Map& Args)
        -> void;
    auto UpdateDevicePreference(std::string_view Action, lr::Digest Id, const workspace::Map& Args)
        -> void;

    // --- 命令分发与机器管道翻译 (Commands.cpp) ---
    auto HandleWorkspaceCall(const flutter::MethodCall<workspace::Value>& Call,
        std::unique_ptr<flutter::MethodResult<workspace::Value>>& Result)
        -> void;
    [[nodiscard]] auto RequireStreaming(std::uint64_t Requested) const
        -> lr::windows::SessionInfo;
    [[nodiscard]] auto Command(std::string_view Action, const workspace::Value* Payload)
        -> bool;
    [[nodiscard]] auto MachineCommand(std::string_view Action, const workspace::Map& Args)
        -> bool;
    auto HandlePairingCommand(std::string_view Action, const workspace::Map& Args)
        -> void;
    auto HandleAccountCommand(std::string_view Action, const workspace::Map& Args)
        -> void;
    auto HandleAssistanceCommand(std::string_view Action, const workspace::Map& Args)
        -> void;
    auto HandleClipboardCommand(std::string_view Action, const workspace::Map& Args)
        -> void;
    auto HandleFileCommand(std::string_view Action, const workspace::Map& Args)
        -> void;
    auto HandleDeviceCommand(std::string_view Action, const workspace::Map& Args)
        -> void;

    // --- 模态文件选择与工作区唤醒 (FilePicker.cpp) ---
    auto ShowWorkspace()
        -> void;
    auto DismissFilePicker() noexcept
        -> void;
    [[nodiscard]] auto DeferCloseForFilePicker() noexcept
        -> bool;
    auto QueueFilePicker(const lr::windows::SessionInfo& Info, bool Receiving)
        -> void;
    auto OpenPendingFilePicker()
        -> void;

    // --- 主控会话窗口、拖放队列与画质/显示器子窗 (ViewerHost.cpp) ---
    auto ShowSessionTool(bool Displays)
        -> void;
    auto HandleSessionToolCommand(bool Displays, std::uint64_t OpenedGeneration, std::string_view Action,
        const workspace::Value* Payload)
        -> void;
    auto ApplySessionToolPane(bool Displays, HWND Pane, bool Restore)
        -> void;
    /** @brief 主窗口与独立屏幕共用的会话操作，不捕获显示器标识。 */
    [[nodiscard]] auto CommonViewerCallbacks()
        -> lr::windows::SessionCallbacks;
    auto StartViewer(const lr::Peer& Peer, lr::Address Address,
        lr::windows::ConnectionOrigin Origin = lr::windows::ConnectionOrigin::Paired,
        std::optional<lr::Digest> AssistanceKey = {}, bool LanAccount = false, bool TrustedLan = false)
        -> void;
    auto ConnectViewer(lr::Clock::time_point RequestedAt = lr::Clock::now())
        -> void;
    auto UpdateViewer(const lr::windows::DesktopState& Current, bool Deadline)
        -> void;
    auto EnqueueDroppedFile(std::filesystem::path Path)
        -> void;
    auto PumpDroppedFiles(const lr::windows::SessionInfo& Info)
        -> void;
    auto ApplyQuickQuality(std::optional<unsigned> FrameRate, std::optional<unsigned> Bitrate)
        -> void;
    auto CaptureViewerScreenshot()
        -> void;
    auto ToggleViewerRecording()
        -> void;
    auto ApplyTrueColor(bool Enabled)
        -> void;
    auto RegisterCursorWindow(lr::windows::SessionWindow* Target)
        -> void;
    auto UnregisterCursorWindow(lr::windows::SessionWindow* Target)
        -> void;
    auto DispatchRemoteCursor(lr::CursorShapeId Shape)
        -> void;
    auto PostWorkspaceTask(std::function<void()> Task)
        -> void;
    auto DrainWorkspaceTasks()
        -> void;

    // --- 多显示器内嵌切换、扩展虚拟屏与独立副窗 (MultiDisplay.cpp) ---
    [[nodiscard]] auto ResolveLocalRefresh()
        -> unsigned;
    auto CreateExtendedDisplayFromViewer()
        -> void;
    auto RemoveExtendedDisplayFromViewer(unsigned DisplayId = 0)
        -> void;
    auto SelectDisplayFromViewer(unsigned Display)
        -> void;
    auto OpenDetachedDisplay(unsigned DisplayId)
        -> void;
    auto CloseAllDetachedWindows()
        -> void;
    auto SyncEmbeddedParallelDesktops(const lr::windows::SessionInfo& Info)
        -> void;
    auto SyncDetachedWindows(const lr::windows::SessionInfo& Info)
        -> void;

    // --- 窗口句柄、通道与运行身份 ---
    HWND Window_;
    const bool Receiver_;
    const bool HasInstalledReceiver_;
    const bool InstalledReception_;
    bool MachineAgent_;
    std::future<std::optional<ReceiverSnapshot>> ReceiverPoll_;
    std::future<std::vector<lr::windows::Interface>> LanInterfacesPoll_;
    lr::Clock::time_point LastFlutterPush_{};
    workspace::Controls LastControls_{};
    std::string LastFlutterStatus_;
    std::string LastFlutterTransition_;
    std::optional<ReceiverSnapshot> Managed_;
    ReceiverView ReceiverPage_;
    std::uint64_t ShownConfirmation_ = 0;
    std::shared_ptr<workspace::WorkspaceWake> Wake_;
    flutter::MethodChannel<workspace::Value> Channel_;
    flutter::MethodChannel<workspace::Value> Appearance_;
    flutter::EventChannel<workspace::Value> Events_;
    std::unique_ptr<flutter::EventSink<workspace::Value>> Sink_;
    std::optional<workspace::Value> LastSnapshot_;

    // --- 配置、服务与异步操作 ---
    std::filesystem::path Profile_;
    std::string Machine_;
    lr::windows::InternetSettings Internet_;
    std::optional<RelayJoinRequest> RelayJoin_;
    std::optional<VirtualInstallRequest> VirtualInstall_;
    lr::windows::DevicePreferences Preferences_;
    std::unique_ptr<lr::windows::DiscoveryService> Discovery_;
    std::unique_ptr<lr::windows::DesktopService> Service_;
    lr::phone::PhoneController PhoneControl_;

    // --- 会话窗口与多显示器状态 ---
    std::shared_ptr<std::atomic_bool> Alive_ = std::make_shared<std::atomic_bool>(true);
    std::mutex WorkspaceTaskMutex_;
    std::deque<std::function<void()>> WorkspaceTasks_;
    mutable std::mutex CachedDetailsMutex_;
    std::wstring CachedDetails_;
    std::mutex CursorWindowsMutex_;
    std::vector<lr::windows::SessionWindow*> CursorWindows_;
    std::unique_ptr<lr::windows::SessionWindow> Viewer_;
    std::map<unsigned, std::unique_ptr<lr::windows::SessionWindow>> DetachedWindows_;
    std::map<unsigned, std::shared_ptr<std::atomic<unsigned>>> DetachedTargetIds_;
    std::map<unsigned, std::unique_ptr<lr::windows::SessionWindow>> ClosingDetachedWindows_;
    std::set<unsigned> EmbeddedDisplays_;
    std::set<unsigned> ClosingEmbeddedDisplays_;
    std::set<unsigned> FailedEmbeddedDisplays_;
    std::uint64_t FailedEmbeddedGeneration_ = 0;
    unsigned PendingEmbeddedDisplay_ = 0;
    unsigned ResizingEmbeddedDisplay_ = 0;
    lr::Clock::time_point ResizingEmbeddedUntil_{};
    std::set<unsigned> KnownVirtualDisplayIds_;
    bool AutoSelectCreatedVirtual_ = false;
    std::map<unsigned, lr::Clock::time_point> ResizingDetachedUntil_;
    HMONITOR CachedLocalMonitor_ = nullptr;
    unsigned CachedLocalRefresh_ = 60u;
    bool VirtualInstallerAvailable_ = workspace::FindVirtualDriverFiles().has_value();
    std::optional<bool> LastSystemTransparent_;
    std::optional<std::int32_t> LastSystemAccent_;
    std::deque<std::filesystem::path> DroppedFiles_;
    bool DropOfferInFlight_ = false;
    lr::Clock::time_point DropOfferSentAt_{};
    std::unique_ptr<SessionQualityWindow> QualityWindow_;
    Microsoft::WRL::ComPtr<IFileDialog> FilePicker_;
    lr::windows::detail::FilePickerState Picker_;

    // --- 发现、接收与会话运行时状态 ---
    std::vector<lr::windows::Interface> Networks_;
    std::optional<lr::windows::ReceiverInterfacePreference> ReceptionPreference_;
    bool ReceptionPreferenceRead_ = false;
    bool KeepAwake_ = false;
    bool NetworkRefreshPending_ = false;
    std::optional<lr::IPv4> Advertised_;
    std::optional<lr::windows::AccountTagDigest> AdvertisedAccountTag_;
    bool AdvertisedTrustedLanDirect_ = false;
    std::jthread MediaWarmup_;
    std::string SyncedAccountUser_;
    std::optional<lr::Digest> SyncedAccountSecret_;
    lr::Clock::time_point NextDiscovery_{};
    lr::Clock::time_point ViewerStarted_{};
    std::optional<workspace::ViewerTarget> Target_;
    std::uint64_t ClipboardPreviewGeneration_ = 0;
    DWORD ClipboardSequence_ = 0;
    std::string ClipboardPreview_;
    lr::VideoConfig DefaultQuality_ = lr::AutomaticVideo;
    lr::VideoConfig Quality_ = lr::AutomaticVideo;
    lr::QualityPolicy DefaultPolicy_ = lr::AutomaticQuality;
    lr::QualityPolicy QualityPolicy_ = lr::AutomaticQuality;
    std::string LocalStatus_;
    std::string OpenPanel_;
    std::int64_t PanelRevision_ = 0;
    std::atomic<std::uint64_t> Generation_{0};
    std::uint64_t ClipboardRevision_ = 0;
    std::wstring ClipboardNotice_;
    lr::Clock::time_point ClipboardNoticeUntil_{};
    bool HostAudio_ = true;
    bool DarkMode_ = false;
    bool LocalAv1_ = false;
    bool ToolShowsDisplays_ = false;
    lr::windows::SessionPreferences SessionUi_;
    bool VirtualAllowed_ = true;
    bool ScreenModesAllowed_ = true;
    bool ScreenScalingAllowed_ = true;
    lr::DisplayStatus VirtualStatus_ = lr::DisplayStatus::DriverMissing;
    bool FlutterDialog_ = false;
    bool Countdown_ = false;
    bool SeenViewer_ = false;
    bool Closing_ = false;
    bool ViewerEnded_ = false;
};
