#include "BridgeState.hpp"

#include "../SessionQualityWindow.hpp"
#include "../Utils.hpp"

#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include "WorkspaceText.hpp"

#include <flutter/event_stream_handler_functions.h>
#include <flutter/standard_method_codec.h>
#include <wtsapi32.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <span>
#include <stdexcept>
#include <utility>

namespace
{

    namespace win = lr::windows;

} // namespace

WorkspaceBridge::State::State(flutter::BinaryMessenger* Messenger, HWND Hwnd, bool InstalledWorker)
    : Window_(Hwnd),
      Receiver_(InstalledWorker),
      HasInstalledReceiver_(!Receiver_ && win::InstalledReceiverAvailable()),
      InstalledReception_(
          HasInstalledReceiver_ && win::IsInstalledReceiverDirectory(ExecutableDirectory())),
      MachineAgent_(InstalledReception_ &&
          std::filesystem::is_regular_file(ExecutableDirectory() / L"LanRemoteReceiverAgent.exe")),
      ReceiverPage_(Hwnd),
      Wake_(std::make_shared<workspace::WorkspaceWake>(Hwnd)),
      Channel_(Messenger, "lanremote/workspace", &flutter::StandardMethodCodec::GetInstance()),
      Appearance_(Messenger, "lanremote/appearance", &flutter::StandardMethodCodec::GetInstance()),
      Events_(Messenger, "lanremote/workspace/events", &flutter::StandardMethodCodec::GetInstance())
{
    Appearance_.SetMethodCallHandler(
        [this](const auto& Call, auto Result) { HandleAppearanceCall(Call, Result); });
    Channel_.SetMethodCallHandler(
        [this](const auto& Call, auto Result) { HandleWorkspaceCall(Call, Result); });
    using StreamError = std::unique_ptr<flutter::StreamHandlerError<workspace::Value>>;
    Events_.SetStreamHandler(std::make_unique<flutter::StreamHandlerFunctions<workspace::Value>>(
        [this](const workspace::Value*, std::unique_ptr<flutter::EventSink<workspace::Value>>&& Subscriber)
            -> StreamError
        {
            try
            {
                Initialize();
                Sink_ = std::move(Subscriber);
                LastSnapshot_.reset();
                Wake_->Post();
                return {};
            }
            catch (const std::exception& Error)
            {
                return std::make_unique<flutter::StreamHandlerError<workspace::Value>>(
                    "workspaceUnavailable", win::Utf8(win::StatusText(Error.what())), nullptr);
            }
        },
        [this](const workspace::Value*) -> StreamError
        {
            Sink_.reset();
            LastSnapshot_.reset();
            return {};
        }));
}

WorkspaceBridge::State::~State()
{
    Closing_ = true;
    Alive_->store(false, std::memory_order_release);
    QualityWindow_.reset();
    Wake_->Stop();
    Events_.SetStreamHandler(nullptr);
    Channel_.SetMethodCallHandler(nullptr);
    Appearance_.SetMethodCallHandler(nullptr);
    Sink_.reset();
    KillTimer(Window_, workspace::DiscoveryTimer);
    KillTimer(Window_, workspace::PairingCountdown);
    KillTimer(Window_, workspace::ConnectionDeadline);
    KillTimer(Window_, workspace::ReceptionRetry);
    KillTimer(Window_, workspace::ReceiverNetworkRefresh);
    KillTimer(Window_, workspace::ReceiverStatusPoll);
    if (KeepAwake_)
    {
        SetThreadExecutionState(ES_CONTINUOUS);
    }
    WTSUnRegisterSessionNotification(Window_);
    if (LanInterfacesPoll_.valid())
    {
        try
        {
            LanInterfacesPoll_.wait();
        }
        catch (...)
        {
        }
    }
    MediaWarmup_ = {};
    // 先关闭并汇合所有独立 UI 线程的会话窗口，再销毁 Service_，彻底杜绝跨线程输入/重绘回调悬空指针。
    {
        std::scoped_lock Guard(CursorWindowsMutex_);
        CursorWindows_.clear();
    }
    DetachedWindows_.clear();
    ClosingDetachedWindows_.clear();
    Viewer_.reset();
    {
        std::scoped_lock Guard(WorkspaceTaskMutex_);
        WorkspaceTasks_.clear();
    }
    Discovery_.reset();
    Service_.reset();
}

auto WorkspaceBridge::State::LoadPersistedSettings()
    -> void
{
    Profile_ = win::AppDataDirectory();
    Machine_ = win::ComputerName();
    Internet_ = win::LoadInternet(Profile_ / L"internet.bin");
    Preferences_ = win::LoadDevicePreferences(Profile_ / L"device-preferences.bin");
    DefaultQuality_ = win::LoadQuality(Profile_ / L"video-settings.txt", &DefaultPolicy_);
    try
    {
        const auto Saved = lr::LoadUserSettings(Profile_ / L"session-ui.bin");
        if (Saved.size() == 6 && Saved[0] == 1 &&
            Saved[1] <= static_cast<unsigned>(win::SessionLaunch::Remember) &&
            std::ranges::all_of(std::span(Saved).subspan(2), [](auto Byte) { return Byte < 2; }))
        {
            SessionUi_ = {static_cast<win::SessionLaunch>(Saved[1]), Saved[2] != 0, Saved[3] != 0,
                Saved[4] != 0, Saved[5] != 0};
        }
    }
    catch (const std::exception&)
    {
        SessionUi_ = {};
    }
    std::ifstream(Profile_ / L"file-speed.txt") >> FileLimitKbps_;
    if (FileLimitKbps_ && (FileLimitKbps_ < 32 || FileLimitKbps_ > lr::MaxNetworkKbps))
    {
        FileLimitKbps_ = 0;
    }
    // 被控端默认始终共享系统声音，由主控端决定是否收听或静音。
    HostAudio_ = true;
    VirtualAllowed_ = true;
    ScreenModesAllowed_ = true;
    ScreenScalingAllowed_ = true;
    VirtualStatus_ = win::ProbeVirtualDisplay();
}

auto WorkspaceBridge::State::StartMediaWarmup()
    -> void
{
    const auto Registry = Profile_ / L"gst-registry-flutter-1.28.9-x64.bin";
    const auto GstRoot = ExecutableDirectory() / L"gstreamer";
    const auto GstPlugins = GstRoot / L"lib" / L"gstreamer-1.0";
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetEnvironmentVariableW(L"GST_REGISTRY", Registry.c_str());
    if (std::filesystem::is_directory(GstPlugins))
    {
        SetEnvironmentVariableW(L"GST_PLUGIN_PATH", nullptr);
        SetEnvironmentVariableW(L"GST_PLUGIN_PATH_1_0", nullptr);
        SetEnvironmentVariableW(L"GST_PLUGIN_SYSTEM_PATH_1_0", GstPlugins.c_str());
        SetEnvironmentVariableW(L"GST_REGISTRY_UPDATE", L"yes");
        SetEnvironmentVariableW(L"GST_REGISTRY_FORK", L"no");
    }
    TraceStartup("workspace.gstreamer.async");
    // 异步预热 GStreamer，消除主窗口冷启动卡顿（首次连接通过 std::call_once 自动同步等待就绪）。
    MediaWarmup_ = std::jthread(
        [GstRoot](std::stop_token)
        {
            try
            {
                lr::media::Initialize(GstRoot);
            }
            catch (const std::exception&)
            {
            }
        });
}

auto WorkspaceBridge::State::BuildDesktopOptions()
    -> win::DesktopOptions
{
    win::DesktopOptions Options;
    Options.ClipboardOwner = Window_;
    Options.Internet = Internet_;
    Options.ReceiveAudio = true;
    Options.ShareAudio = true;
    Options.PreferUnifiedNvenc = true;
    Options.ListDisplays = true;
    Options.FileTransfer = !Receiver_;
    Options.AdaptiveFallback = true;
    Options.FileLimitKbps = FileLimitKbps_;
    Options.AllowVirtualDisplay = !Receiver_ && VirtualAllowed_;
    Options.AllowScreenModes = !Receiver_ && ScreenModesAllowed_;
    Options.AllowScreenScaling = !Receiver_ && ScreenScalingAllowed_;
    Options.RequireLocalConsent = Receiver_;
    Options.ManagedReceiver = Receiver_;
    Options.DefaultClipboardShare = true;
    Options.AutoDirectNewPeers = true;
    Options.AutoApproveDirectSessions = !Receiver_;
    if (MachineAgent_)
    {
        // 安装/升级/开机后后台接收代理可能正在拉起命名管道，短退避重试避免冷启动偶发失败。
        for (int Attempt = 0; Attempt < 45; ++Attempt)
        {
            Options.MachineIdentity = ReadReceiverIdentity();
            if (Options.MachineIdentity)
            {
                break;
            }
            if (Attempt + 1 < 45)
            {
                Sleep(100);
            }
        }
        if (!Options.MachineIdentity)
        {
            // 若后台服务已停止或管道暂不可用，降级为本进程身份以保证客户端可正常打开与发起远控。
            MachineAgent_ = false;
            LocalStatus_ = "未能连接到本机后台接收服务，请确认 LanRemoteReceiver 服务已启动。";
        }
        else
        {
            Managed_ = ReadReceiverSnapshot();
            if (Managed_)
            {
                Options.MachinePeers = Managed_->State.Peers;
                if (Managed_->CanManage)
                {
                    if (auto Shared = ReadReceiverNetwork())
                    {
                        Internet_ = std::move(*Shared);
                        Options.Internet = Internet_;
                    }
                }
            }
            Options.StoreMachinePeer = StoreReceiverPeer;
        }
    }
    return Options;
}

auto WorkspaceBridge::State::Initialize()
    -> void
{
    if (Service_)
    {
        return;
    }
    TraceStartup("workspace.initialize.begin");
    LoadPersistedSettings();
    StartMediaWarmup();
    auto Options = BuildDesktopOptions();
    const auto Notify = [Signal = std::weak_ptr(Wake_)]() noexcept
    {
        if (const auto Alive = Signal.lock())
        {
            Alive->Post();
        }
    };
    Options.StateChanged = Notify;
    Options.CursorChanged = [this](lr::CursorShapeId Shape) { DispatchRemoteCursor(Shape); };
    auto DiscoveryService = std::make_unique<win::DiscoveryService>(Notify);
    auto DesktopService = std::make_unique<win::DesktopService>(Profile_, Machine_, Options);
    Discovery_ = std::move(DiscoveryService);
    Service_ = std::move(DesktopService);
    WTSRegisterSessionNotification(Window_, NOTIFY_FOR_THIS_SESSION);
    RefreshDiscovery(Service_->Snapshot(), true);
    try
    {
        const auto SavedTrustedLan = lr::String(lr::LoadUserSettings(Profile_ / L"trusted-lan-direct.bin"));
        Service_->SetTrustedLanDirect(SavedTrustedLan != "disabled");
    }
    catch (const std::exception&)
    {
        Service_->SetTrustedLanDirect(true);
    }
    Service_->SetUnattendedAccess(true);
    if (Receiver_)
    {
        RestoreReception();
    }
    else if (!InstalledReception_ && !MachineAgent_)
    {
        bool AutoReceive = true;
        try
        {
            const auto Saved = lr::String(lr::LoadUserSettings(Profile_ / L"receiving-enabled.bin"));
            if (Saved == "disabled")
            {
                AutoReceive = false;
            }
        }
        catch (const std::exception&)
        {
        }
        if (AutoReceive && !Networks_.empty())
        {
            std::optional<lr::IPv4> PreferredIp;
            try
            {
                PreferredIp = lr::IPv4::Parse(
                    lr::String(lr::LoadUserSettings(Profile_ / L"preferred-interface.bin")));
            }
            catch (const std::exception&)
            {
            }
            auto Chosen = PreferredIp
                ? std::ranges::find(Networks_, *PreferredIp, &win::Interface::Address)
                : Networks_.end();
            if (Chosen == Networks_.end())
            {
                Chosen = Networks_.begin();
            }
            Service_->Listen(*Chosen);
        }
    }
    SetTimer(Window_, workspace::DiscoveryTimer, 20000, nullptr);
    if (MachineAgent_)
    {
        const auto [CachedUser, CachedSecret] = Service_->AccountLanCredentials();
        if (CachedSecret && !CachedUser.empty())
        {
            static_cast<void>(SyncReceiverAccount(CachedUser, CachedSecret));
            SyncedAccountUser_ = CachedUser;
            SyncedAccountSecret_ = CachedSecret;
        }
        static_cast<void>(PollMachineReceiver());
        SetTimer(Window_, workspace::ReceiverStatusPoll, 750, nullptr);
    }
    TraceStartup("workspace.initialize.done");
}

auto WorkspaceBridge::State::PollMachineReceiver()
    -> bool
{
    bool Updated = false;
    if (ReceiverPoll_.valid())
    {
        if (ReceiverPoll_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return false;
        }
        Managed_ = ReceiverPoll_.get();
        Updated = true;
        if (Managed_ && Managed_->Fingerprint == Service_->Fingerprint())
        {
            Service_->RefreshMachinePeers(Managed_->State.Peers);
        }
    }
    ReceiverPoll_ = std::async(std::launch::async, ReadReceiverSnapshot);
    return Updated;
}

auto WorkspaceBridge::State::UpdateInputPause()
    -> void
{
    // 仅在本地弹出系统文件选择框时暂停输入，避免主窗口/管理窗口可见导致误触发"无法输入"提示。
    if (Service_)
    {
        Service_->SetLocalInteraction(FileDialog_);
    }
}

auto WorkspaceBridge::State::ShowReceiver(bool Visible, HWND Workspace)
    -> void
{
    if (!Receiver_)
    {
        return;
    }
    ReceiverPage_.Bind(Workspace);
    if (Visible)
    {
        ShowWindow(Window_, IsIconic(Window_) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(Window_);
    }
    else
    {
        ShowWindow(Window_, SW_HIDE);
        UpdateInputPause();
    }
    ReceiverPage_.Publish(Visible);
}

auto WorkspaceBridge::State::RefreshDiscovery(const win::DesktopState& Current, bool Force, bool Sync)
    -> void
{
    if (LanInterfacesPoll_.valid() &&
        LanInterfacesPoll_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        try
        {
            Networks_ = LanInterfacesPoll_.get();
            Discovery_->Browse(Networks_);
        }
        catch (...)
        {
        }
        NextDiscovery_ = lr::Clock::now() + std::chrono::seconds(20);
    }
    if (Force || lr::Clock::now() >= NextDiscovery_)
    {
        if (Sync || Networks_.empty())
        {
            Networks_ = win::LanInterfaces(Receiver_);
            Discovery_->Browse(Networks_);
            NextDiscovery_ = lr::Clock::now() + std::chrono::seconds(20);
        }
        else if (!LanInterfacesPoll_.valid())
        {
            // 将耗时的 COM 网卡/防火墙探测移至后台异步执行，彻底消除 UI 线程每 20s 的 50~300ms 冻结。
            LanInterfacesPoll_ = std::async(std::launch::async,
                [IsReceiver = Receiver_, WakeRef = Wake_]()
                {
                    auto List = win::LanInterfaces(IsReceiver);
                    if (WakeRef)
                    {
                        WakeRef->Post();
                    }
                    return List;
                });
            NextDiscovery_ = lr::Clock::now() + std::chrono::seconds(20);
        }
    }
    const auto Network = Current.LanListening ? Current.Network : std::nullopt;
    const auto Address = Network ? std::optional(Network->Address) : std::nullopt;
    if (Address != Advertised_ || Current.Account.LanTag != AdvertisedAccountTag_ ||
        Current.TrustedLanDirectEnabled != AdvertisedTrustedLanDirect_)
    {
        Discovery_->Advertise(Network, Machine_, Service_->Fingerprint(), Current.Account.LanTag,
            Current.TrustedLanDirectEnabled);
        Advertised_ = Address;
        AdvertisedAccountTag_ = Current.Account.LanTag;
        AdvertisedTrustedLanDirect_ = Current.TrustedLanDirectEnabled;
    }
}

auto WorkspaceBridge::State::Publish(bool Deadline)
    -> void
{
    FinishRelayJoin();
    FinishVirtualInstall();
    const auto Current = Service_->Snapshot();
    if (MachineAgent_)
    {
        const auto [AcctUser, AcctSecret] = Service_->AccountLanCredentials();
        if (AcctUser != SyncedAccountUser_ || AcctSecret != SyncedAccountSecret_)
        {
            if (SyncReceiverAccount(AcctUser, AcctSecret))
            {
                SyncedAccountUser_ = AcctUser;
                SyncedAccountSecret_ = AcctSecret;
            }
        }
    }
    UpdateKeepAwake(Current);
    if (Receiver_ && Current.Confirmation && Current.Confirmation->Id != ShownConfirmation_)
    {
        ShownConfirmation_ = Current.Confirmation->Id;
        ShowReceiver(true);
    }
    if (FilePicker_ &&
        (Current.Session.Phase != lr::Phase::Streaming || Current.Session.Generation != PickerGeneration_))
    {
        DismissFilePicker();
    }
    RefreshDiscovery(Current);
    UpdateViewer(Current, Deadline);
    if (QualityWindow_)
    {
        QualityWindow_->Publish();
    }
    const auto Effective = WithMachineReceiver(Current);
    const bool NeedsCountdown =
        ((Effective.Pairing.has_value() || !Effective.ShortPairingCode.empty()) &&
            !Effective.PairingPermanent) ||
        Effective.Assistance.Key.has_value();
    if (NeedsCountdown != Countdown_)
    {
        Countdown_ = NeedsCountdown;
        if (Countdown_)
        {
            SetTimer(Window_, workspace::PairingCountdown, 1000, nullptr);
        }
        else
        {
            KillTimer(Window_, workspace::PairingCountdown);
        }
    }
    if (!Sink_)
    {
        return;
    }
    // 串流态本地遥测会以 <=50ms 节拍推动原生 Win32 HUD 即时更新；对背后 Flutter 主窗口仅在非遥测状态变化
    // 或距上次推送满 350ms 时才序列化 55 键 EncodableMap，避免高频点击导致 UI 线程 IPC 过载。
    const auto NowPush = lr::Clock::now();
    const bool IsStreamingNow = Effective.Session.Phase == lr::Phase::Streaming;
    const bool NonTelemetryChanged = !LastSnapshot_.has_value() || Deadline ||
        IsStreamingNow != LastFlutterStreaming_ || Effective.Session.Generation != LastFlutterGen_ ||
        Effective.Session.Display != LastFlutterDisplay_ ||
        Effective.Session.Displays.size() != LastFlutterDisplayCount_ ||
        Effective.Session.DisplayStreams.size() != LastFlutterStreamCount_ ||
        Effective.Status != LastFlutterStatus_ || Effective.Accepting != LastFlutterAccepting_ ||
        Effective.Adding != LastFlutterAdding_ ||
        Effective.Confirmation.has_value() != LastFlutterHasConfirm_ ||
        Effective.Peers.size() != LastFlutterPeerCount_ ||
        Effective.Terminals.size() != LastFlutterTerminalCount_ ||
        Effective.Session.PrivacyBlank != LastFlutterPrivacy_ ||
        Effective.Session.Recording != LastFlutterRecording_ ||
        Effective.Session.AudioMuted != LastFlutterAudioMuted_ ||
        Effective.Session.File.Phase != LastFlutterFilePhase_ ||
        Effective.Session.ClipboardPending != LastFlutterClipPending_ ||
        Effective.Session.VideoTransition != LastFlutterTransition_;
    if (IsStreamingNow && !NonTelemetryChanged && NowPush - LastFlutterPush_ < std::chrono::milliseconds(350))
    {
        return;
    }
    auto Next = WorkspaceSnapshot(Effective);
    if (LastSnapshot_ && *LastSnapshot_ == Next)
    {
        return;
    }
    LastFlutterPush_ = NowPush;
    LastFlutterStreaming_ = IsStreamingNow;
    LastFlutterGen_ = Effective.Session.Generation;
    LastFlutterDisplay_ = Effective.Session.Display;
    LastFlutterDisplayCount_ = Effective.Session.Displays.size();
    LastFlutterStreamCount_ = Effective.Session.DisplayStreams.size();
    LastFlutterStatus_ = Effective.Status;
    LastFlutterAccepting_ = Effective.Accepting;
    LastFlutterAdding_ = Effective.Adding;
    LastFlutterHasConfirm_ = Effective.Confirmation.has_value();
    LastFlutterPeerCount_ = Effective.Peers.size();
    LastFlutterTerminalCount_ = Effective.Terminals.size();
    LastFlutterPrivacy_ = Effective.Session.PrivacyBlank;
    LastFlutterRecording_ = Effective.Session.Recording;
    LastFlutterAudioMuted_ = Effective.Session.AudioMuted;
    LastFlutterFilePhase_ = Effective.Session.File.Phase;
    LastFlutterClipPending_ = Effective.Session.ClipboardPending;
    LastFlutterTransition_ = Effective.Session.VideoTransition;
    LastSnapshot_ = std::move(Next);
    Sink_->Success(*LastSnapshot_);
}

WorkspaceBridge::WorkspaceBridge(flutter::BinaryMessenger* Messenger, HWND Window, bool Receiver)
    : Implementation(std::make_unique<State>(Messenger, Window, Receiver))
{
    if (Receiver)
    {
        ChangeWindowMessageFilterEx(Window, win::ShowReceiverMessage(), MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(Window, win::TrackReceiverMessage(), MSGFLT_ALLOW, nullptr);
        try
        {
            Implementation->Initialize();
        }
        catch (const std::exception&)
        {
            Implementation->ShowReceiver(true);
        }
    }
    else if (Implementation->InstalledReception_)
    {
        Implementation->ReceiverPage_.Track();
    }
}

WorkspaceBridge::~WorkspaceBridge() = default;

bool WorkspaceBridge::DeferCloseForFilePicker() noexcept
{
    return Implementation->DeferCloseForFilePicker();
}

void WorkspaceBridge::ShowReceiver(bool Visible, HWND Workspace) noexcept
{
    Implementation->ShowReceiver(Visible, Workspace);
}

bool WorkspaceBridge::ReceiverViewVisible() const noexcept
{
    return Implementation->ReceiverPage_.IsHidden();
}

void WorkspaceBridge::HandleMessage(UINT Message, WPARAM Parameter, LPARAM Value) noexcept
{
    if (Implementation->Receiver_ && Message && Message == win::TrackReceiverMessage())
    {
        Implementation->ReceiverPage_.Bind(reinterpret_cast<HWND>(Parameter));
        if (IsWindowVisible(Implementation->Window_))
        {
            Implementation->ReceiverPage_.Publish(true);
        }
        return;
    }
    if (!Implementation->Receiver_ &&
        Implementation->ReceiverPage_.HandleMessage(Message, Parameter, Value))
    {
        return;
    }
    if (Message == WM_SETTINGCHANGE || Message == WM_DWMCOLORIZATIONCOLORCHANGED ||
        Message == WM_THEMECHANGED)
    {
        Implementation->NotifySystemAppearanceChanged(Message, Parameter, Value);
    }
    if (!Implementation->Service_)
    {
        return;
    }
    try
    {
        if (Message == WM_TIMER && Parameter == workspace::ReceiverStatusPoll &&
            Implementation->MachineAgent_)
        {
            if (Implementation->PollMachineReceiver())
            {
                Implementation->Publish();
            }
            return;
        }
        if (Message == ReceiverNetworkChanged && Implementation->Receiver_)
        {
            if (!Implementation->NetworkRefreshPending_)
            {
                Implementation->NetworkRefreshPending_ =
                    SetTimer(Implementation->Window_, workspace::ReceiverNetworkRefresh, 350, nullptr) != 0;
            }
            return;
        }
        if (Message == WM_TIMER && Parameter == workspace::ReceiverNetworkRefresh)
        {
            KillTimer(Implementation->Window_, workspace::ReceiverNetworkRefresh);
            Implementation->NetworkRefreshPending_ = false;
            Implementation->RestoreReception(true, true);
            Implementation->Publish();
            return;
        }
        if (Message == workspace::OpenFilePicker)
        {
            Implementation->OpenPendingFilePicker();
            return;
        }
        if (Message == workspace::RunWorkspaceTask)
        {
            Implementation->DrainWorkspaceTasks();
            return;
        }
        if (Message == workspace::WorkspaceChanged)
        {
            Implementation->Wake_->AllowNext();
            Implementation->Publish();
            return;
        }
        if (Message == WM_TIMER &&
            (Parameter == workspace::DiscoveryTimer || Parameter == workspace::PairingCountdown))
        {
            Implementation->Publish();
        }
        if (Message == WM_TIMER && Parameter == workspace::ReceptionRetry)
        {
            Implementation->RestoreReception(true);
            Implementation->Publish();
        }
        if (Message == WM_ACTIVATE && LOWORD(Parameter) != WA_INACTIVE && Implementation->Receiver_)
        {
            Implementation->RefreshDiscovery(Implementation->Service_->Snapshot(), true);
            Implementation->Publish(true);
        }
        if (Message == WM_TIMER && Parameter == workspace::ConnectionDeadline)
        {
            KillTimer(Implementation->Window_, workspace::ConnectionDeadline);
            Implementation->Publish(true);
        }
        if (Message == WM_DISPLAYCHANGE)
        {
            Implementation->CachedLocalMonitor_ = nullptr;
            Implementation->VirtualStatus_ = win::ProbeVirtualDisplay();
            Implementation->Service_->DisplayChanged();
            Implementation->Wake_->Post();
        }
        if (Message == WM_WTSSESSION_CHANGE && Parameter == WTS_SESSION_LOCK)
        {
            Implementation->Service_->Interrupted();
        }
        if (Message == WM_WTSSESSION_CHANGE && Parameter == WTS_SESSION_UNLOCK &&
            Implementation->Receiver_)
        {
            Implementation->RestoreReception(true);
        }
        if (Implementation->Receiver_ && (Message == WM_WINDOWPOSCHANGED || Message == WM_SIZE))
        {
            Implementation->UpdateInputPause();
        }
    }
    catch (const std::exception&)
    {
        Implementation->Service_->Disconnect();
    }
}
