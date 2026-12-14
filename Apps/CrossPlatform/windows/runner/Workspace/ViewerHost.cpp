#include "BridgeState.hpp"

#include "../SessionQualityWindow.hpp"
#include "../Utils.hpp"

#include <LanRemote/Platform/Windows/System.hpp>
#include "WorkspaceText.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <thread>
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

auto WorkspaceBridge::State::HandleSessionToolCommand(
    bool Displays, std::uint64_t OpenedGeneration, std::string_view Action, const workspace::Value* Payload)
    -> void
{
    const auto* Fields = Payload ? std::get_if<workspace::Map>(Payload) : nullptr;
    if (!Fields || !workspace::Provided(*Fields, "generation"))
    {
        throw std::runtime_error("会话已变化。");
    }
    const auto RequestGeneration = static_cast<std::uint64_t>(workspace::Integer(*Fields, "generation"));
    if (Displays)
    {
        static_cast<void>(RequireStreaming(RequestGeneration));
        const auto Info = Service_->Snapshot().Session;
        if (!Info.VideoTransition.empty() || Info.DisplayCommandPending)
        {
            throw std::runtime_error("请等待当前显示器操作完成。");
        }
        if (Action == "displaySelect")
        {
            const auto Id = workspace::Integer(*Fields, "id");
            if (Id < 1 || Id > 65535)
            {
                throw std::runtime_error("所选显示器不可用。");
            }
            Service_->SelectDisplay(static_cast<unsigned>(Id), RequestGeneration);
        }
        else
        {
            if (!Info.ManagedDisplays)
            {
                throw std::runtime_error("请升级被控端以使用虚拟屏。");
            }
            lr::DisplayCommand DisplayCmd;
            if (Action == "displayCreate")
            {
                DisplayCmd = {lr::DisplayAction::Create,
                    static_cast<unsigned>(workspace::Integer(*Fields, "width")),
                    static_cast<unsigned>(workspace::Integer(*Fields, "height")),
                    static_cast<unsigned>(workspace::Integer(*Fields, "refresh"))};
            }
            else if (Action == "displayRemove")
            {
                DisplayCmd.Action = lr::DisplayAction::Remove;
            }
            Service_->ManageDisplay(DisplayCmd, RequestGeneration);
        }
        return;
    }
    if (RequestGeneration != OpenedGeneration)
    {
        throw std::runtime_error("会话已变化，请重新打开画质设置。");
    }
    auto Args = *Fields;
    Args[workspace::Value("session")] = workspace::Value(true);
    ConfigureQuality(Args);
}

auto WorkspaceBridge::State::ApplySessionToolPane(bool Displays, HWND Pane, bool Restore)
    -> void
{
    if (!Viewer_)
    {
        return;
    }
    int Height = 492;
    if (Pane && Displays)
    {
        const auto Info = Service_->Snapshot().Session;
        const auto Inventory = Info.DisplayDevices;
        const bool CanCreate = Inventory && !Inventory->OwnedId &&
            (Inventory->Status == lr::DisplayStatus::Available ||
                Inventory->Status == lr::DisplayStatus::ModeRejected);
        Height = CanCreate ? 440 : 285;
    }
    Viewer_->SetToolPane(Pane, Restore && !Closing_, Height);
}

auto WorkspaceBridge::State::ShowSessionTool(bool Displays)
    -> void
{
    if (!Viewer_ || !Generation_ || ViewerEnded_ || Closing_)
    {
        return;
    }
    const auto Owner = GetParent(static_cast<HWND>(Viewer_->VideoHandle()));
    if (!Owner)
    {
        return;
    }
    if (QualityWindow_ && QualityWindow_->GetHandle())
    {
        if (ToolShowsDisplays_ == Displays)
        {
            QualityWindow_->Focus();
            return;
        }
        QualityWindow_.reset();
    }
    if (!Displays)
    {
        LocalAv1_ = lr::media::SupportsAv1Video(false, 1280, 720);
    }
    const auto OpenedGeneration = Generation_;
    auto Tool = std::make_unique<SessionQualityWindow>(
        Owner, ExecutableDirectory() / L"data", OpenedGeneration, DarkMode_, Displays,
        [this] { return QualitySnapshot(); },
        [this, OpenedGeneration, Displays](std::string_view Action, const workspace::Value* Payload)
        {
            HandleSessionToolCommand(Displays, OpenedGeneration, Action, Payload);
        },
        [this, Displays](HWND Pane, bool Restore) { ApplySessionToolPane(Displays, Pane, Restore); });
    if (Tool->Open())
    {
        ToolShowsDisplays_ = Displays;
        QualityWindow_ = std::move(Tool);
    }
    else
    {
        MessageBoxW(Owner, Displays ? L"未能打开显示器面板。" : L"未能打开画质设置。", L"LanRemote",
            MB_OK | MB_ICONWARNING);
    }
}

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

auto WorkspaceBridge::State::CaptureViewerScreenshot()
    -> void
{
    if (!Generation_ || !Service_)
    {
        return;
    }
    const auto Still = Service_->CaptureScreenshot();
    if (!Still)
    {
        ClipboardNotice_ = L"截屏失败：当前画面尚未就绪";
        ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(3);
        Publish();
        return;
    }
    const auto Dest = workspace::MediaOutputDirectory(FOLDERID_Pictures) /
        (L"LanRemote_" + workspace::TimestampTag() + L".png");
    ClipboardNotice_ = L"正在后台保存截屏至 图片\\LanRemote…";
    ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(4);
    Publish();
    // 卸载 WIC PNG 编码与落盘至后台线程，零阻塞 Win32 UI 消息泵。
    std::thread([Still, Dest] { static_cast<void>(workspace::SaveVideoStillPng(*Still, Dest)); }).detach();
}

auto WorkspaceBridge::State::ToggleViewerRecording()
    -> void
{
    if (!Generation_ || !Service_)
    {
        return;
    }
    const auto Info = Service_->Snapshot().Session;
    if (Info.Recording)
    {
        Service_->StopRecording();
        ClipboardNotice_ = L"已保存录屏至 视频\\LanRemote";
        ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(4);
    }
    else
    {
        const auto Dest = workspace::MediaOutputDirectory(FOLDERID_Videos) /
            (L"LanRemote_" + workspace::TimestampTag() + L".mp4");
        if (Service_->StartRecording(Dest, Generation_))
        {
            ClipboardNotice_ = L"开始本地录屏 (MP4)…";
        }
        else
        {
            ClipboardNotice_ = L"无法启动录屏（MP4 封装器未就绪）";
        }
        ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(4);
    }
    Publish();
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
    Viewer_.reset();
    ViewerEnded_ = false;
    Closing_ = false;
    Target_ = workspace::ViewerTarget{
        Peer.Fingerprint, Address, Origin, AssistanceKey, Peer.Name, LanAccount, TrustedLan};
    Quality_ = DefaultQuality_;
    QualityPolicy_ = DefaultPolicy_;

    win::SessionCallbacks Callbacks;
    Callbacks.Input = [this](lr::Input Input)
    {
        if (Service_)
        {
            Service_->SendInputEvent(Input, Generation_);
        }
    };
    Callbacks.Closed = [this]
    {
        Closing_ = true;
        if (Service_)
        {
            Service_->Disconnect();
        }
    };
    Callbacks.QualityProfile = [this](lr::QualityPolicy Policy)
    {
        if (Generation_)
        {
            Service_->ChangeQuality(lr::AutomaticVideo, Generation_, Policy);
        }
    };
    Callbacks.QuickQuality = [this](std::optional<unsigned> FrameRate, std::optional<unsigned> Bitrate)
    {
        ApplyQuickQuality(FrameRate, Bitrate);
    };
    Callbacks.ScreenResolution = [this](lr::ScreenSize Size)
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
        // 按当前窗口正在显示的桌面独立切换分辨率（主桌面与并行虚拟桌面互不干扰）。
        const unsigned TargetDisp =
            (Viewer_ && Viewer_->ActiveEmbeddedDisplay() != 0) ? Viewer_->ActiveEmbeddedDisplay()
                                                               : Info.Display;
        Service_->SetScreenSize(Size, Generation_, TargetDisp);
    };
    Callbacks.ScreenScale = [this](unsigned Percent)
    {
        if (!Generation_)
        {
            return;
        }
        const auto Info = Service_->Snapshot().Session;
        const unsigned TargetDisp =
            (Viewer_ && Viewer_->ActiveEmbeddedDisplay() != 0) ? Viewer_->ActiveEmbeddedDisplay()
                                                               : Info.Display;
        Service_->SetScreenScale(Percent, Generation_, TargetDisp);
    };
    Callbacks.Details = [this] { return BuildSessionDetails(); };
    Callbacks.Configure = [this] { ShowSessionTool(false); };
    Callbacks.OpenDisplays = [this] { ShowSessionTool(true); };
    Callbacks.CreateExtendedDisplay = [this] { CreateExtendedDisplayFromViewer(); };
    Callbacks.RemoveExtendedDisplay = [this] { RemoveExtendedDisplayFromViewer(); };
    Callbacks.FullscreenChanged = [this](bool Fullscreen)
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
    };
    Callbacks.Clipboard = [this](bool ReadRemote) { Service_->RequestClipboard(ReadRemote, Generation_); };
    Callbacks.ClipboardSync = [this](bool Enabled) { Service_->SyncClipboard(Enabled, Generation_); };
    Callbacks.MuteAudio = [this](bool Muted) { Service_->MuteSystemAudio(Muted, Generation_); };
    Callbacks.ToggleVoiceMic = [this](bool Enabled)
    {
        if (Generation_)
        {
            Service_->SetVoiceUplinkEnabled(Enabled, Generation_);
        }
    };
    Callbacks.InputForDisplay = [this](lr::Input Input, unsigned Display)
    {
        if (Generation_)
        {
            Service_->SendInputEvent(Input, Generation_, Display);
        }
    };
    Callbacks.SelectDisplay = [this](unsigned Display) { SelectDisplayFromViewer(Display); };
    Callbacks.DetachDisplay = [this](unsigned Display) { OpenDetachedDisplay(Display); };
    Callbacks.PrivacyBlank = [this](bool Enabled)
    {
        if (Generation_)
        {
            Service_->SetPrivacyScreen(Enabled, Generation_);
        }
    };
    Callbacks.DropFile = [this](std::filesystem::path Path) { EnqueueDroppedFile(std::move(Path)); };
    Callbacks.Screenshot = [this] { CaptureViewerScreenshot(); };
    Callbacks.ToggleRecording = [this] { ToggleViewerRecording(); };
    Callbacks.TrueColor = [this](bool Enabled) { ApplyTrueColor(Enabled); };
    Callbacks.SendSas = [this]
    {
        if (!Generation_ || !Service_->Snapshot().Session.SasAvailable)
        {
            return false;
        }
        Service_->SendSas(Generation_);
        return true;
    };
    Callbacks.Retry = [this]
    {
        if (Target_ && ViewerEnded_ && !Closing_)
        {
            ConnectViewer();
        }
    };
    Callbacks.Files = [this]
    {
        ShowWorkspace();
        OpenPanel_ = "files";
        ++PanelRevision_;
        Wake_->Post();
    };

    auto Session = std::make_unique<win::SessionWindow>(std::move(Callbacks));
    Session->SetPreferences(SessionUi_);
    Session->SetDarkTheme(DarkMode_);
    Session->Create(L"LanRemote · " + win::Wide(Peer.Name),
        reinterpret_cast<void*>(GetClassLongPtrW(Window_, GCLP_HICON)));
    Viewer_ = std::move(Session);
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
                Info.PrivacyBlank, Info.Recording, Is444, Info.VoiceUplinkActive});
        Generation_ = Streaming ? Info.Generation : 0;
    }
    else if (Closing_)
    {
        KillTimer(Window_, workspace::ConnectionDeadline);
        DroppedFiles_.clear();
        CloseAllDetachedWindows();
        QualityWindow_.reset();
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
