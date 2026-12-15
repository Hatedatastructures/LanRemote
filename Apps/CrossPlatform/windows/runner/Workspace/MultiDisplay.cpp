#include "BridgeState.hpp"

#include <LanRemote/Platform/Windows/System.hpp>

#include <algorithm>
#include <utility>
#include <vector>

namespace
{

    namespace win = lr::windows;

} // namespace

auto WorkspaceBridge::State::ResolveLocalRefresh()
    -> unsigned
{
    // 帧率上限以主控端显示器刷新率为准（按 HMONITOR 缓存，避免每次 Publish 调用 QueryDisplayConfig 内核查询）。
    unsigned LocalRefresh = CachedLocalRefresh_;
    if (const auto Owner = Viewer_ ? GetParent(static_cast<HWND>(Viewer_->VideoHandle())) : Window_; Owner)
    {
        const auto Monitor = MonitorFromWindow(Owner, MONITOR_DEFAULTTONEAREST);
        if (Monitor && Monitor != CachedLocalMonitor_)
        {
            CachedLocalMonitor_ = Monitor;
            const auto LocalDisplay = win::ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(Monitor));
            CachedLocalRefresh_ =
                LocalDisplay.Refresh >= 15 ? std::clamp(LocalDisplay.Refresh, 30u, 240u) : 60u;
        }
        LocalRefresh = CachedLocalRefresh_;
    }
    return LocalRefresh;
}

auto WorkspaceBridge::State::CreateExtendedDisplayFromViewer()
    -> void
{
    if (!Generation_ || !Viewer_)
    {
        return;
    }
    const auto Info = Service_->Snapshot().Session;
    if (Info.Generation != Generation_ || Info.Phase != lr::Phase::Streaming ||
        !Info.VideoTransition.empty() || Info.DisplayCommandPending)
    {
        return;
    }
    // 新建并行桌面默认跟随被控端原物理主屏分辨率与刷新率，用户随后可在该独立窗口/标签内单独切换分辨率。
    unsigned Width = 1920u;
    unsigned Height = 1080u;
    unsigned TargetRefresh = 60u;
    const auto PrimaryIt = std::ranges::find_if(
        Info.Displays, [](const lr::DisplayMode& Mode) { return Mode.Primary && !Mode.IsVirtual; });
    const auto FallbackIt = PrimaryIt != Info.Displays.end()
        ? PrimaryIt
        : std::ranges::find(Info.Displays, Info.Display, &lr::DisplayMode::Id);
    if (FallbackIt != Info.Displays.end() && FallbackIt->Width >= 640 && FallbackIt->Height >= 480)
    {
        Width = FallbackIt->Width & ~1u;
        Height = FallbackIt->Height & ~1u;
        if (FallbackIt->Refresh >= 15)
        {
            TargetRefresh = std::clamp(FallbackIt->Refresh, 30u, 240u);
        }
    }
    else if (Info.SourceWidth >= 640 && Info.SourceHeight >= 480)
    {
        Width = Info.SourceWidth & ~1u;
        Height = Info.SourceHeight & ~1u;
        if (Info.SourceRefresh >= 15)
        {
            TargetRefresh = std::clamp(Info.SourceRefresh, 30u, 240u);
        }
    }
    KnownVirtualDisplayIds_.clear();
    for (const auto& Disp : Info.Displays)
    {
        if (Disp.IsVirtual)
        {
            KnownVirtualDisplayIds_.insert(Disp.Id);
        }
    }
    AutoSelectCreatedVirtual_ = true;
    Service_->ManageDisplay({lr::DisplayAction::Create, Width, Height, TargetRefresh}, Generation_);
}

auto WorkspaceBridge::State::RemoveExtendedDisplayFromViewer(unsigned DisplayId)
    -> void
{
    if (!Generation_)
    {
        return;
    }
    const auto Info = Service_->Snapshot().Session;
    if (Info.Generation != Generation_ || Info.Phase != lr::Phase::Streaming ||
        !Info.VideoTransition.empty() || Info.DisplayCommandPending)
    {
        return;
    }
    Service_->ManageDisplay({lr::DisplayAction::Remove, 0, 0, 0, DisplayId}, Generation_);
}

auto WorkspaceBridge::State::SelectDisplayFromViewer(unsigned Display)
    -> void
{
    if (!Generation_ || !Viewer_)
    {
        return;
    }
    const auto Info = Service_->Snapshot().Session;
    // 0.1ms 无感秒切并行桌面：优先直接切换已预热的同窗口内嵌双流渲染面，零等待零重建；
    // 先立刻唤醒前台桌面至全速（0），再将后台桌面降频至 5fps，杜绝唤醒排队额外 RTT。
    if (Display == Info.Display)
    {
        PendingEmbeddedDisplay_ = 0;
        const unsigned Prev = Viewer_->ActiveEmbeddedDisplay();
        if (Prev != 0)
        {
            Viewer_->ShowEmbeddedRender(0);
            Service_->SetDisplayStreamFps(Prev, 5, Generation_);
        }
        // 无论先前是否处于副屏，切回主屏时无条件确保主桌面恢复全速，彻底杜绝残留 5fps 锁帧。
        Service_->SetDisplayStreamFps(0, 0, Generation_);
        return;
    }
    if (EmbeddedDisplays_.contains(Display))
    {
        const auto StreamIt = std::ranges::find(Info.DisplayStreams, Display, &win::DisplayStreamInfo::Id);
        if (StreamIt != Info.DisplayStreams.end() && StreamIt->Error.empty())
        {
            if (!Info.DisplayScreenModes.contains(Display))
            {
                Service_->RequestDisplayScreenOptions(Display, Generation_);
            }
            if (StreamIt->Video.Frames > 0)
            {
                PendingEmbeddedDisplay_ = 0;
                const unsigned Prev = Viewer_->ActiveEmbeddedDisplay();
                Viewer_->ShowEmbeddedRender(Display);
                Service_->SetDisplayStreamFps(Display, 0, Generation_);
                // 仅当真正发生切换时才降频旧桌面，杜绝重复点击当前标签时把自己降频到 5fps。
                if (Prev != Display)
                {
                    Service_->SetDisplayStreamFps(Prev, 5, Generation_);
                }
                return;
            }
            // 副屏仍在预热首帧时记录目标并先唤醒全速，首帧一到自动无感切入，避免回退 SelectDisplay 拆流重建。
            PendingEmbeddedDisplay_ = Display;
            Service_->SetDisplayStreamFps(Display, 0, Generation_);
            return;
        }
    }
    if (Info.DisplayStreamsSupported && !DetachedWindows_.contains(Display) &&
        !FailedEmbeddedDisplays_.contains(Display))
    {
        const auto DispIt = std::ranges::find(Info.Displays, Display, &lr::DisplayMode::Id);
        if (DispIt != Info.Displays.end() && DispIt->IsVirtual && !DispIt->Primary)
        {
            if (!EmbeddedDisplays_.contains(Display) && !ClosingEmbeddedDisplays_.contains(Display))
            {
                if (void* Render = Viewer_->EnsureEmbeddedRender(Display))
                {
                    EmbeddedDisplays_.insert(Display);
                    Service_->OpenDisplayStream(Display, Render, Generation_);
                }
            }
            PendingEmbeddedDisplay_ = Display;
            Service_->SetDisplayStreamFps(Display, 0, Generation_);
            Service_->RequestDisplayScreenOptions(Display, Generation_);
            return;
        }
    }
    PendingEmbeddedDisplay_ = 0;
    if (const unsigned Prev = Viewer_->ActiveEmbeddedDisplay(); Prev != 0)
    {
        Viewer_->ShowEmbeddedRender(0);
        Service_->SetDisplayStreamFps(0, 0, Generation_);
        Service_->SetDisplayStreamFps(Prev, 5, Generation_);
    }
    Service_->SelectDisplay(Display, Generation_);
}

auto WorkspaceBridge::State::OpenDetachedDisplay(unsigned DisplayId)
    -> void
{
    if (!Generation_ || !Service_ || !Target_ || !DisplayId)
    {
        return;
    }
    if (const auto It = DetachedWindows_.find(DisplayId); It != DetachedWindows_.end() && It->second)
    {
        It->second->Activate();
        return;
    }
    // 若该并行桌面之前以同窗内嵌方式预热，先隐藏内嵌面并恢复主屏全速，延迟至新流就绪后再销毁旧 HWND（防 D3D11 UAF）。
    if (EmbeddedDisplays_.erase(DisplayId) > 0)
    {
        if (Viewer_)
        {
            if (Viewer_->ActiveEmbeddedDisplay() == DisplayId)
            {
                Viewer_->ShowEmbeddedRender(0);
                Service_->SetDisplayStreamFps(0, 0, Generation_);
            }
            Viewer_->HideEmbeddedRender(DisplayId);
        }
        ClosingEmbeddedDisplays_.insert(DisplayId);
    }
    const auto Info = Service_->Snapshot().Session;
    if (Info.Generation != Generation_ || Info.Phase != lr::Phase::Streaming ||
        !Info.DisplayStreamsSupported || DisplayId == Info.Display)
    {
        return;
    }

    auto TargetId = std::make_shared<std::atomic<unsigned>>(DisplayId);
    win::SessionCallbacks SubCb;
    SubCb.Input = [this, TargetId](lr::Input Input)
    {
        if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
        {
            Service_->SendInputEvent(Input, Gen, TargetId->load(std::memory_order_acquire));
        }
    };
    SubCb.ExposeVideo = [this, TargetId](unsigned)
    {
        if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
        {
            Service_->ExposeVideo(Gen, TargetId->load(std::memory_order_acquire));
        }
    };
    SubCb.ScreenResolution = [this, TargetId](lr::ScreenSize Size)
    {
        PostWorkspaceTask(
            [this, TargetId, Size]
            {
                const auto Gen = Generation_.load(std::memory_order_acquire);
                const auto CurId = TargetId->load(std::memory_order_acquire);
                if (!Gen || !Service_ || !CurId)
                {
                    return;
                }
                const auto Cur = Service_->Snapshot().Session;
                if (Cur.Generation != Gen || Cur.Phase != lr::Phase::Streaming ||
                    !Cur.VideoTransition.empty())
                {
                    return;
                }
                ResizingDetachedUntil_[CurId] = lr::Clock::now() + std::chrono::seconds(8);
                Service_->SetScreenSize(Size, Gen, CurId);
            });
    };
    SubCb.ScreenScale = [this, TargetId](unsigned Percent)
    {
        PostWorkspaceTask(
            [this, TargetId, Percent]
            {
                if (const auto Gen = Generation_.load(std::memory_order_acquire); Gen && Service_)
                {
                    Service_->SetScreenScale(Percent, Gen, TargetId->load(std::memory_order_acquire));
                }
            });
    };
    SubCb.QuickQuality = [this](std::optional<unsigned> FrameRate, std::optional<unsigned> Bitrate)
    {
        PostWorkspaceTask([this, FrameRate, Bitrate] { ApplyQuickQuality(FrameRate, Bitrate); });
    };
    SubCb.StreamPerformance = [this](bool FullFps, bool FullBitrate)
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
    SubCb.MuteAudio = [this](bool Muted)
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
    SubCb.Clipboard = [this](bool ReadRemote)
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
    SubCb.ClipboardShortcut = [this](std::function<void(bool)> ResumePaste)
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
    SubCb.ClipboardSync = [this](bool Enabled)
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
    SubCb.PrivacyBlank = [this](bool Enabled)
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
    SubCb.RemoveExtendedDisplay = [this, TargetId](unsigned RequestedId)
    {
        PostWorkspaceTask(
            [this, TargetId, RequestedId]
            {
                const auto CurId = RequestedId ? RequestedId : TargetId->load(std::memory_order_acquire);
                RemoveExtendedDisplayFromViewer(CurId);
            });
    };
    SubCb.Closed = [this, TargetId]
    {
        PostWorkspaceTask(
            [this, TargetId]
            {
                const auto CurId = TargetId->load(std::memory_order_acquire);
                if (Service_ && CurId)
                {
                    Service_->CloseDisplayStream(CurId);
                }
                if (const auto It = DetachedWindows_.find(CurId); It != DetachedWindows_.end())
                {
                    if (It->second)
                    {
                        It->second->Hide();
                    }
                    ClosingDetachedWindows_[CurId] = std::move(It->second);
                    DetachedWindows_.erase(It);
                }
                DetachedTargetIds_.erase(CurId);
                Wake_->Post();
            });
    };
    SubCb.DropFile = [this](std::filesystem::path Path)
    {
        PostWorkspaceTask(
            [this, Path = std::move(Path)]() mutable { EnqueueDroppedFile(std::move(Path)); });
    };

    auto Sub = std::make_unique<win::SessionWindow>(std::move(SubCb));
    Sub->SetPreferences(SessionUi_);
    Sub->SetDarkTheme(DarkMode_);
    Sub->Create(L"LanRemote · " + win::Wide(Target_->Name) + L" · 独立屏幕 " + std::to_wstring(DisplayId),
        reinterpret_cast<void*>(GetClassLongPtrW(Window_, GCLP_HICON)), true);
    Sub->Update(L"正在打开独立屏幕…", 0, 0, false);
    void* Render = Sub->RenderHandle();
    auto* SubPtr = Sub.get();
    DetachedWindows_.emplace(DisplayId, std::move(Sub));
    DetachedTargetIds_.emplace(DisplayId, std::move(TargetId));
    RegisterCursorWindow(SubPtr);
    Service_->OpenDisplayStream(DisplayId, Render, Generation_);
    Service_->SetDisplayStreamFps(DisplayId, 0, Generation_);
    Service_->RequestDisplayScreenOptions(DisplayId, Generation_);
}

auto WorkspaceBridge::State::CloseAllDetachedWindows()
    -> void
{
    for (const auto Id : EmbeddedDisplays_)
    {
        if (Viewer_)
        {
            Viewer_->RemoveEmbeddedRender(Id);
        }
        if (Service_)
        {
            Service_->CloseDisplayStream(Id);
        }
    }
    EmbeddedDisplays_.clear();
    for (const auto Id : ClosingEmbeddedDisplays_)
    {
        if (Viewer_)
        {
            Viewer_->RemoveEmbeddedRender(Id);
        }
    }
    ClosingEmbeddedDisplays_.clear();
    FailedEmbeddedDisplays_.clear();
    FailedEmbeddedGeneration_ = 0;
    PendingEmbeddedDisplay_ = 0;
    ResizingEmbeddedDisplay_ = 0;
    ResizingEmbeddedUntil_ = {};
    KnownVirtualDisplayIds_.clear();
    AutoSelectCreatedVirtual_ = false;
    ResizingDetachedUntil_.clear();
    DropOfferInFlight_ = false;
    for (auto& [Id, Sub] : DetachedWindows_)
    {
        if (Service_)
        {
            Service_->CloseDisplayStream(Id);
        }
        if (Sub)
        {
            UnregisterCursorWindow(Sub.get());
            Sub->Close();
        }
    }
    DetachedWindows_.clear();
    DetachedTargetIds_.clear();
    for (auto& [Id, Sub] : ClosingDetachedWindows_)
    {
        static_cast<void>(Id);
        if (Sub)
        {
            UnregisterCursorWindow(Sub.get());
            Sub->Close();
        }
    }
    ClosingDetachedWindows_.clear();
}

auto WorkspaceBridge::State::SyncEmbeddedParallelDesktops(const win::SessionInfo& Info)
    -> void
{
    if (!Viewer_ || !Service_ || !Generation_ || Info.Phase != lr::Phase::Streaming ||
        !Info.DisplayStreamsSupported || !Info.VideoTransition.empty())
    {
        return;
    }
    if (FailedEmbeddedGeneration_ != Generation_)
    {
        FailedEmbeddedGeneration_ = Generation_;
        FailedEmbeddedDisplays_.clear();
    }
    // 回收已确认流停止的延迟销毁内嵌 HWND（绝不在 GStreamer 渲染中提前 DestroyWindow）。
    std::vector<unsigned> ReadyToDestroy;
    for (const auto Id : ClosingEmbeddedDisplays_)
    {
        const bool Closed =
            std::ranges::find(Info.ClosedDisplayStreams, Id) != Info.ClosedDisplayStreams.end();
        const bool DetachedReady = DetachedWindows_.contains(Id) &&
            std::ranges::any_of(Info.DisplayStreams,
                [Id](const win::DisplayStreamInfo& Stream)
                { return Stream.Id == Id && Stream.Error.empty() && Stream.Video.Frames > 0; });
        if (Closed || DetachedReady)
        {
            ReadyToDestroy.push_back(Id);
        }
    }
    for (const auto Id : ReadyToDestroy)
    {
        Viewer_->RemoveEmbeddedRender(Id);
        ClosingEmbeddedDisplays_.erase(Id);
    }
    const auto Now = lr::Clock::now();
    if (ResizingEmbeddedDisplay_ != 0 && Now > ResizingEmbeddedUntil_)
    {
        ResizingEmbeddedDisplay_ = 0;
        ResizingEmbeddedUntil_ = {};
    }
    // 虚拟屏改分辨率重建若产生新 DisplayId，立即将待切回目标重绑定到新 ID，绝不跳回主屏！
    if (ResizingEmbeddedDisplay_ != 0 &&
        std::ranges::find(Info.Displays, ResizingEmbeddedDisplay_, &lr::DisplayMode::Id) ==
            Info.Displays.end())
    {
        for (const auto& Disp : Info.Displays)
        {
            if (Disp.IsVirtual && !Disp.Primary && Disp.Id != Info.Display &&
                !DetachedWindows_.contains(Disp.Id) && !KnownVirtualDisplayIds_.contains(Disp.Id))
            {
                ResizingEmbeddedDisplay_ = Disp.Id;
                PendingEmbeddedDisplay_ = Disp.Id;
                break;
            }
        }
    }
    // 点击「+」新建扩展虚拟屏后，一旦新虚拟屏出现即自动设为前台待切目标（全速唤醒并秒切入）。
    if (AutoSelectCreatedVirtual_)
    {
        for (const auto& Disp : Info.Displays)
        {
            if (Disp.IsVirtual && !Disp.Primary && Disp.Id != Info.Display &&
                !DetachedWindows_.contains(Disp.Id) && !KnownVirtualDisplayIds_.contains(Disp.Id))
            {
                PendingEmbeddedDisplay_ = Disp.Id;
                AutoSelectCreatedVirtual_ = false;
                break;
            }
        }
    }
    // 清理已消失、已切为主屏、已出错、或已拖出独立窗口的内嵌预热流。
    std::vector<unsigned> ToRemove;
    for (const auto Id : EmbeddedDisplays_)
    {
        const bool Missing = std::ranges::find(Info.Displays, Id, &lr::DisplayMode::Id) == Info.Displays.end();
        const bool Closed =
            std::ranges::find(Info.ClosedDisplayStreams, Id) != Info.ClosedDisplayStreams.end();
        const auto StreamIt = std::ranges::find(Info.DisplayStreams, Id, &win::DisplayStreamInfo::Id);
        const bool Errored = StreamIt != Info.DisplayStreams.end() && !StreamIt->Error.empty();
        if (StreamIt != Info.DisplayStreams.end() && StreamIt->Video.Width >= 64 &&
            StreamIt->Video.Height >= 64)
        {
            Viewer_->SetEmbeddedDisplaySize(Id, StreamIt->Video.Width, StreamIt->Video.Height);
        }
        if (Missing || Closed || Errored || Id == Info.Display || DetachedWindows_.contains(Id))
        {
            // 仅真正出错才拉黑；若是原地切换副屏分辨率触发的正常关流，允许自动重建新分辨率流并保持原地页签。
            if (Errored)
            {
                FailedEmbeddedDisplays_.insert(Id);
            }
            else if ((Closed || Missing) && Id == ResizingEmbeddedDisplay_ && !DetachedWindows_.contains(Id))
            {
                PendingEmbeddedDisplay_ = Id;
            }
            ToRemove.push_back(Id);
        }
    }
    for (const auto Id : ToRemove)
    {
        if (Viewer_->ActiveEmbeddedDisplay() == Id)
        {
            // 仅在不是原地改分辨率时退回主画面；若正在改分辨率则静默等待新流首帧到齐再无缝原地替换。
            if (Id != ResizingEmbeddedDisplay_)
            {
                Viewer_->ShowEmbeddedRender(0);
                Service_->SetDisplayStreamFps(0, 0, Generation_);
            }
        }
        Viewer_->HideEmbeddedRender(Id);
        ClosingEmbeddedDisplays_.insert(Id);
        if (!DetachedWindows_.contains(Id))
        {
            Service_->CloseDisplayStream(Id);
        }
        EmbeddedDisplays_.erase(Id);
    }
    // 若存在待切入的预热并行桌面且首帧已到达，立即 0.1ms 无感切入并降频旧前台。
    if (PendingEmbeddedDisplay_ != 0 && EmbeddedDisplays_.contains(PendingEmbeddedDisplay_))
    {
        const auto StreamIt =
            std::ranges::find(Info.DisplayStreams, PendingEmbeddedDisplay_, &win::DisplayStreamInfo::Id);
        if (StreamIt != Info.DisplayStreams.end() && StreamIt->Error.empty() && StreamIt->Video.Frames > 0)
        {
            const unsigned TargetDisp = std::exchange(PendingEmbeddedDisplay_, 0u);
            if (ResizingEmbeddedDisplay_ == TargetDisp)
            {
                ResizingEmbeddedDisplay_ = 0;
                ResizingEmbeddedUntil_ = {};
            }
            const unsigned Prev = Viewer_->ActiveEmbeddedDisplay();
            Viewer_->ShowEmbeddedRender(TargetDisp);
            Service_->SetDisplayStreamFps(TargetDisp, 0, Generation_);
            if (Prev != TargetDisp)
            {
                Service_->SetDisplayStreamFps(Prev, 5, Generation_);
            }
            Service_->RequestDisplayScreenOptions(TargetDisp, Generation_);
        }
    }
    // 仅为用户主动新建的「+」并行虚拟桌面自动预热内嵌渲染面（0.1ms 无感秒切）；
    // 若该虚拟屏正是用户当前正在切分辨率或刚新建的激活目标，直接全速(0)开流而非 5fps。
    for (const auto& Disp : Info.Displays)
    {
        if (!Disp.IsVirtual || Disp.Primary || Disp.Id == Info.Display || DetachedWindows_.contains(Disp.Id) ||
            EmbeddedDisplays_.contains(Disp.Id) || ClosingEmbeddedDisplays_.contains(Disp.Id) ||
            FailedEmbeddedDisplays_.contains(Disp.Id))
        {
            continue;
        }
        if (void* Render = Viewer_->EnsureEmbeddedRender(Disp.Id))
        {
            EmbeddedDisplays_.insert(Disp.Id);
            Service_->OpenDisplayStream(Disp.Id, Render, Generation_);
            const bool PriorityFront =
                Disp.Id == PendingEmbeddedDisplay_ || Disp.Id == ResizingEmbeddedDisplay_;
            Service_->SetDisplayStreamFps(Disp.Id, PriorityFront ? 0u : 5u, Generation_);
        }
    }
}

auto WorkspaceBridge::State::SyncDetachedWindows(const win::SessionInfo& Info)
    -> void
{
    for (auto It = ClosingDetachedWindows_.begin(); It != ClosingDetachedWindows_.end();)
    {
        const bool ClosedByService =
            std::ranges::find(Info.ClosedDisplayStreams, It->first) != Info.ClosedDisplayStreams.end();
        if (ClosedByService || Info.Phase != lr::Phase::Streaming)
        {
            if (It->second)
            {
                UnregisterCursorWindow(It->second.get());
                It->second->Close();
            }
            It = ClosingDetachedWindows_.erase(It);
        }
        else
        {
            ++It;
        }
    }
    if (DetachedWindows_.empty())
    {
        return;
    }
    // 主屏分辨率/格式过渡重连期间保留全部独立副屏窗口不销毁，待主屏恢复后自动原地重连或重绑定新 DisplayId。
    if (!Info.VideoTransition.empty() && Info.Phase != lr::Phase::Disconnected)
    {
        for (auto& [Id, Sub] : DetachedWindows_)
        {
            static_cast<void>(Id);
            if (Sub) { Sub->Update(L"正在切换主屏分辨率…", 0, 0, false); }
        }
        return;
    }
    // 若主屏或副屏重建虚拟屏导致原 DisplayId 变更，将独立副窗无缝重绑定到新的未占用虚拟屏 ID。
    if (Info.Phase == lr::Phase::Streaming)
    {
        std::vector<std::pair<unsigned, unsigned>> Remaps;
        for (const auto& [Id, Sub] : DetachedWindows_)
        {
            static_cast<void>(Sub);
            if (std::ranges::find(Info.Displays, Id, &lr::DisplayMode::Id) != Info.Displays.end())
            {
                continue;
            }
            for (const auto& Disp : Info.Displays)
            {
                if (!Disp.IsVirtual || Disp.Primary || Disp.Id == Info.Display ||
                    DetachedWindows_.contains(Disp.Id) ||
                    std::ranges::any_of(Remaps, [&](const auto& P) { return P.second == Disp.Id; }))
                {
                    continue;
                }
                Remaps.emplace_back(Id, Disp.Id);
                break;
            }
        }
        for (const auto& [OldId, NewId] : Remaps)
        {
            auto WinNode = DetachedWindows_.extract(OldId);
            if (WinNode.empty())
            {
                continue;
            }
            WinNode.key() = NewId;
            auto Inserted = DetachedWindows_.insert(std::move(WinNode));
            if (auto IdNode = DetachedTargetIds_.extract(OldId); !IdNode.empty())
            {
                if (IdNode.mapped())
                {
                    IdNode.mapped()->store(NewId, std::memory_order_release);
                }
                IdNode.key() = NewId;
                DetachedTargetIds_.insert(std::move(IdNode));
            }
            ResizingDetachedUntil_.erase(OldId);
            if (Inserted.inserted && Inserted.position->second && Service_ && Generation_)
            {
                Service_->OpenDisplayStream(NewId, Inserted.position->second->RenderHandle(), Generation_);
                Service_->SetDisplayStreamFps(NewId, 0, Generation_);
                Service_->RequestDisplayScreenOptions(NewId, Generation_);
            }
        }
    }
    const unsigned LocalRefresh = CachedLocalRefresh_ ? CachedLocalRefresh_ : 60u;
    const unsigned MaxFps = std::min(LocalRefresh, Info.ConfiguredVideo.Software ? 30u : 240u);
    const bool Is444 = Info.Requested.Chroma == lr::VideoChroma::Yuv444;
    const std::wstring CodecName = std::wstring(Info.Requested.Codec == lr::VideoCodec::Av1 ? L"AV1"
        : Info.Requested.Codec == lr::VideoCodec::Hevc                                      ? L"H.265"
                                                                                            : L"H.264") +
        (Is444 ? L" 4:4:4" : L"");
    std::vector<unsigned> ToClose;
    for (auto& [Id, Sub] : DetachedWindows_)
    {
        const bool ClosedByService =
            std::ranges::find(Info.ClosedDisplayStreams, Id) != Info.ClosedDisplayStreams.end();
        const bool MissingDisplay =
            std::ranges::find(Info.Displays, Id, &lr::DisplayMode::Id) == Info.Displays.end();
        const auto ResizeIt = ResizingDetachedUntil_.find(Id);
        const bool InResizeGrace =
            ResizeIt != ResizingDetachedUntil_.end() && lr::Clock::now() <= ResizeIt->second;
        if (MissingDisplay && InResizeGrace && Info.Phase == lr::Phase::Streaming)
        {
            if (Sub)
            {
                Sub->Update(L"正在切换分辨率…", 0, 0, false);
            }
            continue;
        }
        if (MissingDisplay || Id == Info.Display || Info.Phase != lr::Phase::Streaming)
        {
            ResizingDetachedUntil_.erase(Id);
            ToClose.push_back(Id);
            continue;
        }
        const auto StreamIt = std::ranges::find(Info.DisplayStreams, Id, &win::DisplayStreamInfo::Id);
        if (ClosedByService && StreamIt == Info.DisplayStreams.end() && Sub && Service_)
        {
            // 独立窗口原地切换分辨率后流被重建：保留该独立窗口并自动按新分辨率无缝重开。
            ResizingDetachedUntil_.erase(Id);
            Service_->OpenDisplayStream(Id, Sub->RenderHandle(), Generation_);
            Service_->SetDisplayStreamFps(Id, 0, Generation_);
            Service_->RequestDisplayScreenOptions(Id, Generation_);
            continue;
        }
        if (StreamIt == Info.DisplayStreams.end() || !Sub)
        {
            continue;
        }
        const bool SubReady = StreamIt->Error.empty() && StreamIt->Video.Frames > 0;
        const std::wstring SubStatus = !StreamIt->Error.empty()
            ? win::Wide(StreamIt->Error)
            : SubReady
            ? (L"独立屏幕 · " + std::to_wstring(StreamIt->Video.Width) + L"×" +
                  std::to_wstring(StreamIt->Video.Height))
            : L"正在连接独立屏幕…";
        const lr::ScreenModes* SubModes = nullptr;
        if (const auto It = Info.DisplayScreenModes.find(Id); It != Info.DisplayScreenModes.end())
        {
            SubModes = &It->second;
        }
        else if (Info.ScreenModeOptions)
        {
            SubModes = &*Info.ScreenModeOptions;
        }
        const lr::ScreenScales* SubScales = nullptr;
        if (const auto It = Info.DisplayScreenScales.find(Id); It != Info.DisplayScreenScales.end())
        {
            SubScales = &It->second;
        }
        else if (Info.ScreenScaleOptions)
        {
            SubScales = &*Info.ScreenScaleOptions;
        }
        const auto DispIt = std::ranges::find(Info.Displays, Id, &lr::DisplayMode::Id);
        const unsigned SrcW =
            DispIt != Info.Displays.end() && DispIt->Width ? DispIt->Width : StreamIt->Video.Width;
        const unsigned SrcH =
            DispIt != Info.Displays.end() && DispIt->Height ? DispIt->Height : StreamIt->Video.Height;
        Sub->Update(SubStatus, StreamIt->Video.Width, StreamIt->Video.Height, SubReady, false,
            {Info.ClipboardSupported && !Info.ClipboardPending, Info.AudioShared, Info.AudioMuted, Id, {},
                Info.Generation, Info.File.Available,
                {StreamIt->Video.ActiveFps, StreamIt->Video.ActiveFps, Info.BitrateKbps / 1000.,
                    StreamIt->Video.MediaRttMs, StreamIt->Video.Dropped, StreamIt->Video.Frames,
                    Info.SignalingRttMs, Info.InputRttMs, Info.FastInputActive, CodecName},
                Info.ClipboardSync, Info.RelativePointer, SrcW, SrcH, {}, false, Info.InputPaused,
                Info.ConfiguredPolicy.Mode, false, {},
                Info.ConfiguredPolicy.FollowRefresh ? 0u : Info.ConfiguredVideo.Fps,
                Info.ConfiguredPolicy.AdaptBitrate ? 0u : Info.ConfiguredVideo.Kbps, MaxFps, SubModes,
                SubScales, LocalRefresh, std::max(1u, lr::VideoBitrateLimit(Info.Requested) / 1000),
                Info.PrivacyBlank, false, Is444, Info.VoiceUplinkActive, Info.FullFps, Info.FullBitrate});
    }
    for (const auto Id : ToClose)
    {
        if (const auto It = DetachedWindows_.find(Id); It != DetachedWindows_.end())
        {
            const bool ClosedByService =
                std::ranges::find(Info.ClosedDisplayStreams, Id) != Info.ClosedDisplayStreams.end();
            if (ClosedByService || Info.Phase != lr::Phase::Streaming)
            {
                if (It->second)
                {
                    UnregisterCursorWindow(It->second.get());
                    It->second->Close();
                }
            }
            else
            {
                if (Service_)
                {
                    Service_->CloseDisplayStream(Id);
                }
                if (It->second)
                {
                    It->second->Hide();
                }
                ClosingDetachedWindows_[Id] = std::move(It->second);
            }
            DetachedWindows_.erase(It);
            DetachedTargetIds_.erase(Id);
        }
    }
}
