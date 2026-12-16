#include "BridgeState.hpp"

#include "../SessionQualityWindow.hpp"
#include "../Utils.hpp"

#include <LanRemote/Platform/Windows/System.hpp>
#include "WorkspaceText.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{

    namespace win = lr::windows;

    [[nodiscard]] auto FormatClipboardResultNotice(lr::ClipboardResult Result)
        -> std::wstring_view
    {
        switch (Result)
        {
        case lr::ClipboardResult::Success:
            return L"已同步剪贴板文本";
        case lr::ClipboardResult::Denied:
            return L"请在被控端允许本次会话的剪贴板";
        case lr::ClipboardResult::Empty:
            return L"剪贴板中没有文本";
        case lr::ClipboardResult::TooLarge:
            return L"剪贴板文本超过 16 KiB";
        default:
            return L"暂时无法访问剪贴板";
        }
    }

} // namespace

auto WorkspaceBridge::State::ApplyQuickQuality(
    std::optional<unsigned> FrameRate, std::optional<unsigned> Bitrate)
    -> void
{
    if (!Generation_)
    {
        return;
    }
    const auto Info = Service_->Snapshot().Session;
    if (Info.Generation != Generation_ || Info.Phase != lr::Phase::Streaming ||
        !Info.VideoTransition.empty())
    {
        return;
    }
    auto Video = Info.ConfiguredVideo;
    auto Policy = Info.ConfiguredPolicy;
    if (FrameRate)
    {
        Policy.FollowRefresh = *FrameRate == 0;
        if (*FrameRate)
        {
            Video.Fps = *FrameRate;
        }
        Policy.AdaptFps = Policy.FollowRefresh;
    }
    if (Bitrate)
    {
        Policy.AdaptBitrate = *Bitrate == 0;
        Video.Kbps = *Bitrate ? *Bitrate : lr::AutomaticVideo.Kbps;
    }
    Service_->ChangeQuality(Video, Generation_, Policy);
}

auto WorkspaceBridge::State::ApplyTrueColor(bool Enabled)
    -> void
{
    if (!Generation_)
    {
        return;
    }
    const auto Info = Service_->Snapshot().Session;
    if (Info.Generation != Generation_ || Info.Phase != lr::Phase::Streaming ||
        !Info.VideoTransition.empty())
    {
        return;
    }
    auto Video = Info.ConfiguredVideo;
    auto Policy = Info.ConfiguredPolicy;
    Video.Chroma = Enabled ? lr::VideoChroma::Yuv444 : lr::VideoChroma::Yuv420;
    if (Enabled && Video.Codec == lr::VideoCodec::Av1)
    {
        Video.Codec = lr::VideoCodec::Hevc;
    }
    Service_->ChangeQuality(Video, Generation_, Policy);
}

auto WorkspaceBridge::State::RegisterCursorWindow(win::SessionWindow* Target)
    -> void
{
    if (!Target)
    {
        return;
    }
    std::scoped_lock Guard(CursorWindowsMutex_);
    if (std::ranges::find(CursorWindows_, Target) == CursorWindows_.end())
    {
        CursorWindows_.push_back(Target);
    }
}

auto WorkspaceBridge::State::UnregisterCursorWindow(win::SessionWindow* Target)
    -> void
{
    if (!Target)
    {
        return;
    }
    std::scoped_lock Guard(CursorWindowsMutex_);
    std::erase(CursorWindows_, Target);
}

auto WorkspaceBridge::State::DispatchRemoteCursor(lr::CursorShapeId Shape)
    -> void
{
    std::scoped_lock Guard(CursorWindowsMutex_);
    for (auto* Target : CursorWindows_)
    {
        if (Target)
        {
            Target->SetRemoteCursor(Shape);
        }
    }
}

auto WorkspaceBridge::State::PostWorkspaceTask(std::function<void()> Task)
    -> void
{
    if (!Task || !Alive_->load(std::memory_order_acquire) || !Window_)
    {
        return;
    }
    bool ShouldPost = false;
    {
        std::scoped_lock Guard(WorkspaceTaskMutex_);
        ShouldPost = WorkspaceTasks_.empty();
        WorkspaceTasks_.push_back(std::move(Task));
    }
    if (ShouldPost)
    {
        PostMessageW(Window_, workspace::RunWorkspaceTask, 0, 0);
    }
}

auto WorkspaceBridge::State::DrainWorkspaceTasks()
    -> void
{
    for (;;)
    {
        std::deque<std::function<void()>> Batch;
        {
            std::scoped_lock Guard(WorkspaceTaskMutex_);
            if (WorkspaceTasks_.empty())
            {
                return;
            }
            Batch.swap(WorkspaceTasks_);
        }
        for (auto& Task : Batch)
        {
            if (!Alive_->load(std::memory_order_acquire))
            {
                return;
            }
            if (Task)
            {
                Task();
            }
        }
    }
}

auto WorkspaceBridge::State::CommonViewerCallbacks()
    -> win::SessionCallbacks
{
    win::SessionCallbacks Callbacks;
    Callbacks.QuickQuality = [this](std::optional<unsigned> FrameRate, std::optional<unsigned> Bitrate)
    {
        PostWorkspaceTask([this, FrameRate, Bitrate] { ApplyQuickQuality(FrameRate, Bitrate); });
    };
    Callbacks.Clipboard = [this](bool ReadRemote)
    {
        PostWorkspaceTask(
            [this, ReadRemote]
            {
                if (Service_)
                {
                    Service_->RequestClipboard(ReadRemote, Generation_.load(std::memory_order_acquire));
                }
            });
    };
    Callbacks.ClipboardShortcut = [this](std::function<void(bool)> ResumePaste)
    {
        if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
        {
            Service_->ClipboardShortcut(Gen, std::move(ResumePaste));
        }
        else if (ResumePaste)
        {
            ResumePaste(false);
        }
    };
    Callbacks.ClipboardSync = [this](bool Enabled)
    {
        PostWorkspaceTask(
            [this, Enabled]
            {
                if (Service_)
                {
                    Service_->SyncClipboard(Enabled, Generation_.load(std::memory_order_acquire));
                }
            });
    };
    Callbacks.MuteAudio = [this](bool Muted)
    {
        PostWorkspaceTask(
            [this, Muted]
            {
                if (Service_)
                {
                    Service_->MuteSystemAudio(Muted, Generation_.load(std::memory_order_acquire));
                }
            });
    };
    Callbacks.StreamPerformance = [this](bool FullFps, bool FullBitrate)
    {
        PostWorkspaceTask(
            [this, FullFps, FullBitrate]
            {
                if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
                {
                    Service_->SetStreamPerformance(FullFps, FullBitrate, Gen);
                }
            });
    };
    Callbacks.PrivacyBlank = [this](bool Enabled)
    {
        PostWorkspaceTask(
            [this, Enabled]
            {
                if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
                {
                    Service_->SetPrivacyScreen(Enabled, Gen);
                }
            });
    };
    Callbacks.DropFile = [this](std::filesystem::path Path)
    {
        PostWorkspaceTask(
            [this, Path = std::move(Path)]() mutable { EnqueueDroppedFile(std::move(Path)); });
    };
    return Callbacks;
}

auto WorkspaceBridge::State::StartViewer(const lr::Peer& Peer, lr::Address Address,
    win::ConnectionOrigin Origin, std::optional<lr::Digest> AssistanceKey, bool LanAccount, bool TrustedLan)
    -> void
{
    const auto RequestedAt = lr::Clock::now();
    if (Service_->Snapshot().Session.Phase != lr::Phase::Disconnected || (Viewer_ && !ViewerEnded_))
    {
        throw std::runtime_error("请先结束当前会话。");
    }
    QualityWindow_.reset();
    UnregisterCursorWindow(Viewer_.get());
    Viewer_.reset();
    ViewerEnded_ = false;
    Closing_ = false;
    Target_ = workspace::ViewerTarget{
        Peer.Fingerprint, Address, Origin, AssistanceKey, Peer.Name, LanAccount, TrustedLan};
    Quality_ = DefaultQuality_;
    QualityPolicy_ = DefaultPolicy_;

    auto Callbacks = CommonViewerCallbacks();
    // 高频输入和重绘直接在会话 UI 线程调用，独立屏幕按各自的显示标识路由。
    Callbacks.Input = [this](lr::Input Input)
    {
        if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
        {
            Service_->SendInputEvent(Input, Gen);
        }
    };
    Callbacks.InputForDisplay = [this](lr::Input Input, unsigned Display)
    {
        if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
        {
            Service_->SendInputEvent(Input, Gen, Display);
        }
    };
    Callbacks.ExposeVideo = [this](unsigned Display)
    {
        if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
        {
            Service_->ExposeVideo(Gen, Display);
        }
    };
    Callbacks.Details = [this]() -> std::wstring
    {
        std::scoped_lock Guard(CachedDetailsMutex_);
        return CachedDetails_;
    };
    Callbacks.SendSas = [this]() -> bool
    {
        const auto Gen = Generation_.load(std::memory_order_acquire);
        if (!Gen || !Service_ || !Service_->Snapshot().Session.SasAvailable)
        {
            return false;
        }
        Service_->SendSas(Gen);
        return true;
    };
    // 控制中心管理命令投递回主工作区 UI 线程串行执行，彻底消除跨线程竞争与死锁。
    Callbacks.Closed = [this]
    {
        PostWorkspaceTask(
            [this]
            {
                Closing_ = true;
                if (Service_)
                {
                    Service_->Disconnect();
                }
            });
    };
    Callbacks.QualityProfile = [this](lr::QualityPolicy Policy)
    {
        PostWorkspaceTask(
            [this, Policy]
            {
                if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
                {
                    Service_->ChangeQuality(lr::AutomaticVideo, Gen, Policy);
                }
            });
    };
    Callbacks.ScreenResolution = [this](lr::ScreenSize Size)
    {
        PostWorkspaceTask(
            [this, Size]
            {
                const auto Gen = Generation_.load(std::memory_order_acquire);
                if (!Gen || !Service_)
                {
                    return;
                }
                const auto Info = Service_->Snapshot().Session;
                if (Info.Generation != Gen || Info.Phase != lr::Phase::Streaming ||
                    !Info.VideoTransition.empty())
                {
                    return;
                }
                const unsigned ActiveEmbedded = Viewer_ ? Viewer_->ActiveEmbeddedDisplay() : 0u;
                const unsigned TargetDisp = ActiveEmbedded != 0 ? ActiveEmbedded : Info.Display;
                if (ActiveEmbedded != 0)
                {
                    // 记住正在改分辨率的并行虚拟屏页签，防止关流重建瞬间被踢回 1 号屏！
                    PendingEmbeddedDisplay_ = ActiveEmbedded;
                    ResizingEmbeddedDisplay_ = ActiveEmbedded;
                    ResizingEmbeddedUntil_ = lr::Clock::now() + std::chrono::seconds(8);
                    KnownVirtualDisplayIds_.clear();
                    for (const auto& Disp : Info.Displays)
                    {
                        if (Disp.IsVirtual && Disp.Id != ActiveEmbedded)
                        {
                            KnownVirtualDisplayIds_.insert(Disp.Id);
                        }
                    }
                }
                Service_->SetScreenSize(Size, Gen, TargetDisp);
            });
    };
    Callbacks.ScreenScale = [this](unsigned Percent)
    {
        PostWorkspaceTask(
            [this, Percent]
            {
                const auto Gen = Generation_.load(std::memory_order_acquire);
                if (!Gen || !Service_)
                {
                    return;
                }
                const auto Info = Service_->Snapshot().Session;
                const unsigned TargetDisp =
                    (Viewer_ && Viewer_->ActiveEmbeddedDisplay() != 0) ? Viewer_->ActiveEmbeddedDisplay()
                                                                       : Info.Display;
                Service_->SetScreenScale(Percent, Gen, TargetDisp);
            });
    };
    Callbacks.OpenDisplays = [this] { PostWorkspaceTask([this] { ShowSessionTool(true); }); };
    Callbacks.CreateExtendedDisplay = [this] { PostWorkspaceTask([this] { CreateExtendedDisplayFromViewer(); }); };
    Callbacks.RemoveExtendedDisplay = [this](unsigned DisplayId)
    { PostWorkspaceTask([this, DisplayId] { RemoveExtendedDisplayFromViewer(DisplayId); }); };
    Callbacks.FullscreenChanged = [this](bool Fullscreen)
    {
        PostWorkspaceTask(
            [this, Fullscreen]
            {
                if (SessionUi_.LastFullscreen == Fullscreen)
                {
                    return;
                }
                auto Updated = SessionUi_;
                Updated.LastFullscreen = Fullscreen;
                try
                {
                    SaveSessionUi(Updated);
                    SessionUi_ = Updated;
                }
                catch (const std::exception&)
                {
                    LocalStatus_ = "无法保存上次会话的全屏状态。";
                }
            });
    };
    Callbacks.ToggleVoiceMic = [this](bool Enabled)
    {
        PostWorkspaceTask(
            [this, Enabled]
            {
                if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
                {
                    Service_->SetVoiceUplinkEnabled(Enabled, Gen);
                }
            });
    };
    Callbacks.SelectDisplay = [this](unsigned Display)
    {
        PostWorkspaceTask([this, Display] { SelectDisplayFromViewer(Display); });
    };
    Callbacks.DetachDisplay = [this](unsigned Display)
    {
        PostWorkspaceTask([this, Display] { OpenDetachedDisplay(Display); });
    };
    Callbacks.Screenshot = [this] { PostWorkspaceTask([this] { CaptureViewerScreenshot(); }); };
    Callbacks.ToggleRecording = [this] { PostWorkspaceTask([this] { ToggleViewerRecording(); }); };
    Callbacks.TrueColor = [this](bool Enabled)
    {
        PostWorkspaceTask([this, Enabled] { ApplyTrueColor(Enabled); });
    };
    Callbacks.Retry = [this]
    {
        PostWorkspaceTask(
            [this]
            {
                if (Target_ && ViewerEnded_ && !Closing_)
                {
                    ConnectViewer();
                }
            });
    };
    Callbacks.Files = [this]
    {
        PostWorkspaceTask(
            [this]
            {
                ShowWorkspace();
                OpenPanel_ = "files";
                ++PanelRevision_;
                Wake_->Post();
            });
    };

    auto Session = std::make_unique<win::SessionWindow>(std::move(Callbacks));
    Session->SetPreferences(SessionUi_);
    Session->SetDarkTheme(DarkMode_);
    // 在独立高优先级 Win32 UI 线程运行远控会话窗口，彻底脱离 Flutter 主线程卡顿影响。
    Session->Create(L"LanRemote · " + win::Wide(Peer.Name),
        reinterpret_cast<void*>(GetClassLongPtrW(Window_, GCLP_HICON)), true);
    Viewer_ = std::move(Session);
    RegisterCursorWindow(Viewer_.get());
    ConnectViewer(RequestedAt);
}

auto WorkspaceBridge::State::EnqueueDroppedFile(std::filesystem::path Path)
    -> void
{
    if (!Generation_ || !Service_ || Path.empty())
    {
        return;
    }
    DroppedFiles_.push_back(std::move(Path));
    PumpDroppedFiles(Service_->Snapshot().Session);
}

auto WorkspaceBridge::State::PumpDroppedFiles(const win::SessionInfo& Info)
    -> void
{
    const auto Phase = Info.File.Phase;
    const bool Idle = Phase == lr::FilePhase::Idle || Phase == lr::FilePhase::Complete ||
        Phase == lr::FilePhase::Failed || Phase == lr::FilePhase::Declined ||
        Phase == lr::FilePhase::Cancelled;
    if (!Idle)
    {
        DropOfferInFlight_ = false;
        return;
    }
    if (DropOfferInFlight_)
    {
        if (lr::Clock::now() - DropOfferSentAt_ < std::chrono::seconds(3))
        {
            return;
        }
        DropOfferInFlight_ = false;
    }
    if (DroppedFiles_.empty() || !Generation_ || !Service_ || Info.Hosting ||
        Info.Phase != lr::Phase::Streaming || !Info.File.Available)
    {
        return;
    }
    auto Next = std::move(DroppedFiles_.front());
    DroppedFiles_.pop_front();
    DropOfferInFlight_ = true;
    DropOfferSentAt_ = lr::Clock::now();
    ClipboardNotice_ = L"正在发送拖入文件：" + Next.filename().wstring();
    ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(4);
    Service_->OfferFile(std::move(Next), Generation_);
}

auto WorkspaceBridge::State::ConnectViewer(lr::Clock::time_point RequestedAt)
    -> void
{
    ViewerStarted_ = RequestedAt;
    Generation_ = 0;
    SeenViewer_ = false;
    ViewerEnded_ = false;
    ClipboardRevision_ = 0;
    ClipboardNotice_.clear();
    Viewer_->Update(L"正在验证设备…", 0, 0, false);
    SetTimer(Window_, workspace::ConnectionDeadline, 1000, nullptr);
    if (Target_->LanAccount)
    {
        Service_->ConnectLanAccount(Target_->Peer, Target_->Address, Target_->Name, Quality_,
            Viewer_->RenderHandle(), ViewerStarted_, QualityPolicy_);
    }
    else if (Target_->TrustedLan)
    {
        Service_->ConnectTrustedLan(Target_->Peer, Target_->Address, Target_->Name, Quality_,
            Viewer_->RenderHandle(), ViewerStarted_, QualityPolicy_);
    }
    else if (Target_->Origin == win::ConnectionOrigin::Paired)
    {
        Service_->Connect(Target_->Peer, Target_->Address, Quality_, Viewer_->RenderHandle(),
            ViewerStarted_, QualityPolicy_);
    }
    else
    {
        Service_->ConnectWorkspace(Target_->Peer, Quality_, Viewer_->RenderHandle(), ViewerStarted_,
            QualityPolicy_, Target_->AssistanceKey);
    }
}

auto WorkspaceBridge::State::UpdateViewer(const win::DesktopState& Current, bool Deadline)
    -> void
{
    if (!Viewer_)
    {
        return;
    }
    const auto& Info = Current.Session;
    if (!Info.Hosting && Info.Phase != lr::Phase::Disconnected)
    {
        SeenViewer_ = true;
        KillTimer(Window_, workspace::ConnectionDeadline);
        const bool Streaming = Info.Phase == lr::Phase::Streaming;
        const bool Ready = Streaming && !Info.MediaRecovering && !Info.TransitionStill;
        const auto InputNotice =
            Ready && Info.VideoTransition.empty() ? workspace::RemoteInputNotice(Info) : std::wstring_view{};
        auto Status = Ready ? std::wstring(win::RouteText(Info.Route)) + L" · " +
                std::to_wstring(Info.Video.Width) + L"×" + std::to_wstring(Info.Video.Height)
                            : win::PhaseText(Info.Phase);
        if (Ready)
        {
            Quality_ = Info.ConfiguredVideo;
            QualityPolicy_ = Info.ConfiguredPolicy;
            if (!Info.QualityFallback.empty())
            {
                Status = win::StatusText(Info.QualityFallback);
            }
        }
        if (Ready && Info.Generation != Generation_ && Target_ &&
            Target_->Origin != win::ConnectionOrigin::Assistance)
        {
            auto& Saved = Preferences_[Target_->Peer];
            Saved.LastConnected = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                                      .count();
            try
            {
                win::SaveDevicePreferences(Profile_ / L"device-preferences.bin", Preferences_);
            }
            catch (const std::exception&)
            {
                LocalStatus_ = "无法保存最近连接时间。";
            }
        }
        if (Info.ClipboardResult && Info.ClipboardRevision != ClipboardRevision_)
        {
            ClipboardRevision_ = Info.ClipboardRevision;
            ClipboardNotice_ = std::wstring(FormatClipboardResultNotice(*Info.ClipboardResult));
            ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(4);
        }
        if (Ready && lr::Clock::now() < ClipboardNoticeUntil_)
        {
            Status = ClipboardNotice_;
        }
        if (Ready && Info.File.Phase == lr::FilePhase::Incoming)
        {
            Status = L"收到文件 · 在主窗口确认";
        }
        if (!Info.VideoTransition.empty())
        {
            Status = win::Wide(Info.VideoTransition);
        }
        else if (Info.DisplayCommandPending)
        {
            Status = L"正在调整虚拟屏幕…";
        }
        else if (Info.MediaRecovering && !Current.Status.empty())
        {
            Status = win::StatusText(Current.Status);
        }
        else if (Info.Phase == lr::Phase::Reconnecting && !Current.Status.empty())
        {
            Status = win::PhaseText(Info.Phase) + std::wstring(L" ") + win::StatusText(Current.Status);
        }
        else if (!InputNotice.empty())
        {
            Status = InputNotice;
        }

        const unsigned LocalRefresh = ResolveLocalRefresh();
        const unsigned MaxFps = std::min(LocalRefresh, Info.ConfiguredVideo.Software ? 30u : 240u);
        const bool Is444 = Info.Requested.Chroma == lr::VideoChroma::Yuv444;
        const std::wstring CodecName = std::wstring(Info.Requested.Codec == lr::VideoCodec::Av1 ? L"AV1"
            : Info.Requested.Codec == lr::VideoCodec::Hevc                                      ? L"H.265"
                                                                                                : L"H.264") +
            (Is444 ? L" 4:4:4" : L"");
        // 提前同步 Generation_（在过渡重连期间保持非零代次），确保恢复 Streaming 的首帧就能立即重开副屏与独立窗流。
        if (Streaming)
        {
            Generation_ = Info.Generation;
        }
        else if (Info.VideoTransition.empty())
        {
            Generation_ = 0;
        }
        SyncEmbeddedParallelDesktops(Info);
        SyncDetachedWindows(Info);
        PumpDroppedFiles(Info);
        std::vector<unsigned> DetachedIds;
        DetachedIds.reserve(DetachedWindows_.size());
        for (const auto& [DisplayId, Sub] : DetachedWindows_)
        {
            static_cast<void>(Sub);
            DetachedIds.push_back(DisplayId);
        }
        // 当处于内嵌并行副屏视图时，使用当前可见副屏的实时帧率/RTT/帧计数，避免顶栏误显后台 5fps 主屏指标。
        double HudSendFps = Info.SendFps;
        double HudRecvFps = Info.ReceiveFps;
        double HudRttMs = Info.Video.MediaRttMs;
        std::uint64_t HudDropped = Info.Video.Dropped;
        std::uint64_t HudFrames = Info.Video.Frames;
        if (const unsigned ActiveSec = Viewer_->ActiveEmbeddedDisplay(); ActiveSec != 0)
        {
            if (const auto StreamIt =
                    std::ranges::find(Info.DisplayStreams, ActiveSec, &win::DisplayStreamInfo::Id);
                StreamIt != Info.DisplayStreams.end() && StreamIt->Error.empty())
            {
                HudSendFps = StreamIt->Video.ActiveFps;
                HudRecvFps = StreamIt->Video.ActiveFps;
                if (StreamIt->Video.MediaRttMs >= 0)
                {
                    HudRttMs = StreamIt->Video.MediaRttMs;
                }
                HudDropped = StreamIt->Video.Dropped;
                HudFrames = StreamIt->Video.Frames;
            }
        }
        const unsigned ActiveDispForMenu =
            Viewer_->ActiveEmbeddedDisplay() != 0 ? Viewer_->ActiveEmbeddedDisplay() : Info.Display;
        const lr::ScreenModes* ActiveModes = nullptr;
        if (const auto It = Info.DisplayScreenModes.find(ActiveDispForMenu);
            It != Info.DisplayScreenModes.end())
        {
            ActiveModes = &It->second;
        }
        else if (Info.ScreenModeOptions)
        {
            ActiveModes = &*Info.ScreenModeOptions;
        }
        const lr::ScreenScales* ActiveScales = nullptr;
        if (const auto It = Info.DisplayScreenScales.find(ActiveDispForMenu);
            It != Info.DisplayScreenScales.end())
        {
            ActiveScales = &It->second;
        }
        else if (Info.ScreenScaleOptions)
        {
            ActiveScales = &*Info.ScreenScaleOptions;
        }
        if (Streaming)
        {
            auto Details = BuildSessionDetails();
            std::scoped_lock DetailsGuard(CachedDetailsMutex_);
            CachedDetails_ = std::move(Details);
        }
        Viewer_->Update(Status, Info.Video.Width, Info.Video.Height, Ready, false,
            {Info.ClipboardSupported && !Info.ClipboardPending, Info.AudioShared, Info.AudioMuted,
                Info.Display, Info.Displays, Info.Generation, Info.File.Available,
                {HudSendFps, HudRecvFps, Info.BitrateKbps / 1000., HudRttMs, HudDropped, HudFrames,
                    Info.SignalingRttMs, Info.InputRttMs, Info.FastInputActive, CodecName},
                Info.ClipboardSync, Info.RelativePointer, Info.SourceWidth, Info.SourceHeight,
                Info.TransitionStill, !InputNotice.empty(), Info.InputPaused, Info.ConfiguredPolicy.Mode,
                Info.DisplayStreamsSupported, DetachedIds,
                Info.ConfiguredPolicy.FollowRefresh ? 0u : Info.ConfiguredVideo.Fps,
                Info.ConfiguredPolicy.AdaptBitrate ? 0u : Info.ConfiguredVideo.Kbps, MaxFps, ActiveModes,
                ActiveScales, LocalRefresh, std::max(1u, lr::VideoBitrateLimit(Info.Requested) / 1000),
                Info.PrivacyBlank, Info.Recording, Is444, Info.VoiceUplinkActive, Info.FullFps,
                Info.FullBitrate});
    }
    else if (Closing_)
    {
        KillTimer(Window_, workspace::ConnectionDeadline);
        DroppedFiles_.clear();
        CloseAllDetachedWindows();
        QualityWindow_.reset();
        UnregisterCursorWindow(Viewer_.get());
        Viewer_.reset();
        Target_.reset();
        Generation_ = 0;
    }
    else if ((SeenViewer_ || Deadline) && !ViewerEnded_)
    {
        KillTimer(Window_, workspace::ConnectionDeadline);
        DroppedFiles_.clear();
        CloseAllDetachedWindows();
        ViewerEnded_ = true;
        Viewer_->Update(
            Current.Status.empty() ? L"连接已结束" : win::StatusText(Current.Status), 0, 0, false, true);
        Generation_ = 0;
    }
}
