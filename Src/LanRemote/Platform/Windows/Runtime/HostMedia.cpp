#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace lr::windows
{
    auto DesktopService::State::LocalSdp(media::Endpoint& Endpoint,
        const std::shared_ptr<ControlChannel>& Wire, runtime::Session& Current, IPv4 Local)
        -> asio::awaitable<std::string>
    {
        const auto Until = Clock::now() + runtime::SetupWait;
        std::optional<Address> Mapped;
        const auto Mapping = Options.Internet.PortMapping;
        bool Checked = Current.Info.Route != MediaRoute::Internet || Mapping == PortMapping::Off ||
            Options.TestInternet;
        while (Wire->Open() && Clock::now() < Until)
        {
            if (!Checked)
            {
                Endpoint.Poll();
                if (const auto Port = Endpoint.LocalUdpPort())
                {
                    Checked = true;
                    if (Mapping == PortMapping::Manual)
                    {
                        Mapped = Address{Options.Internet.MappedAddress, *Port};
                        Current.Info.MappingStatus = "已公布手动映射候选";
                    }
                    else
                    {
                        try
                        {
                            if (const auto Gateway = PcpGateway(Local))
                            {
                                auto Lease = std::make_shared<PortLease>(
                                    Io.get_executor(), Local, *Gateway, *Port);
                                Current.PortLease = Lease;
                                Mapped = co_await Lease->Start();
                            }
                        }
                        catch (const std::exception&)
                        {
                        }
                        Current.Info.MappingStatus = Mapped
                            ? "网关已分配 PCP 映射"
                            : "网关未提供可用映射，继续尝试直连";
                    }
                    if (!Wire->Open() || Current.Stopped)
                    {
                        break;
                    }
                }
            }
            if (auto Text = Endpoint.LocalDescription(Mapped))
            {
                co_return *Text;
            }
            co_await runtime::Pause(std::chrono::milliseconds(2));
        }
        throw std::runtime_error("WebRTC ICE gathering timed out");
    }

    auto DesktopService::State::WaitForMedia(media::Endpoint& Endpoint,
        const std::shared_ptr<ControlChannel>& Wire, bool RequireFrames)
        -> asio::awaitable<void>
    {
        const auto Until = Clock::now() + runtime::SetupWait;
        while (Wire->Open() && Clock::now() < Until)
        {
            Endpoint.Poll();
            if (Endpoint.Connected() && Endpoint.DataReady() &&
                (!RequireFrames || Endpoint.HasVideoFrame()))
            {
                co_return;
            }
            co_await runtime::Pause(std::chrono::milliseconds(2));
        }
        throw std::runtime_error("timed out waiting for video or input channel");
    }

    auto DesktopService::State::StartDisplayCapture(media::Options Setup,
        const std::shared_ptr<runtime::Session>& Current, bool Virtual, bool GatherEarly)
        -> asio::awaitable<std::unique_ptr<media::Endpoint>>
    {
        Setup.NvencH264 = Setup.Video.Codec == VideoCodec::H264 && !Setup.Video.Software &&
            media::UseNvencH264(Options.PreferUnifiedNvenc);
        Setup.UseWgc = !Current->SecureDesktop;
        // 原生 DXGI 脏矩形局部动态渲染（HdrCapture 内置多显卡 IDXGIOutputDuplication）兼容安全桌面与服务代理，
        // 若极少数环境初始化失败，循环内自动无缝回退 d3d11screencapturesrc。
        Setup.NativeWgc = !Setup.CaptureHdr && !Setup.TestPattern;
        if (Options.ManagedReceiver && !Setup.TestPattern)
        {
            // 缓存当前活跃桌面状态（200ms 刷新），消除每帧 144~240 次 OpenInputDesktop 内核锁争用
            struct DesktopCache
            {
                std::atomic<std::int64_t> LastCheckMs{0};
                std::atomic<int> CachedDesktop{static_cast<int>(ActiveDesktop::Default)};
            };
            auto Cache = std::make_shared<DesktopCache>();
            Setup.CaptureAllowed = [Secure = Current->SecureDesktop, Cache = std::move(Cache)]
            {
                const auto NowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    Clock::now().time_since_epoch())
                                       .count();
                const auto PrevMs = Cache->LastCheckMs.load(std::memory_order_relaxed);
                ActiveDesktop Desktop = static_cast<ActiveDesktop>(
                    Cache->CachedDesktop.load(std::memory_order_relaxed));
                if (NowMs - PrevMs >= 200 || NowMs < PrevMs)
                {
                    Desktop = ReadActiveDesktop();
                    Cache->CachedDesktop.store(
                        static_cast<int>(Desktop), std::memory_order_relaxed);
                    Cache->LastCheckMs.store(NowMs, std::memory_order_relaxed);
                }
                return Desktop == ActiveDesktop::Default ||
                    (Secure && Desktop == ActiveDesktop::Winlogon);
            };
        }
        bool TriedAlternateCapture = false;
        const auto Deadline = Clock::now() + runtime::DisplayCaptureWait;
        for (;;)
        {
            std::unique_ptr<media::Endpoint> Endpoint;
            try
            {
                Endpoint = std::make_unique<media::Endpoint>(Setup);
                Endpoint->Start();
                if (Virtual && !Setup.TestPattern)
                {
                    // 新建的静态 SudoVDA 并行虚拟桌面可能尚未触发首次 DWM 合成：主动轻触一次零偏移重绘确保 <50ms 秒出首帧
                    INPUT Nudge{};
                    Nudge.type = INPUT_MOUSE;
                    Nudge.mi.dwFlags = MOUSEEVENTF_MOVE;
                    SendInput(1, &Nudge, sizeof(Nudge));
                }
                if (GatherEarly)
                {
                    Endpoint->Offer();
                }
                const auto Started = Clock::now();
                const auto Until = std::min(Deadline, Started + runtime::CaptureFrameWait);
                while (!Endpoint->HasVideoFrame() && Clock::now() < Until &&
                    Current->Wire->Open() && !Current->Stopped)
                {
                    Endpoint->Poll();
                    // 启动时及时推进 SDP，若一百毫秒仍未出帧则退回低频检查。
                    const bool Starting = Clock::now() - Started < std::chrono::milliseconds(100);
                    co_await runtime::Pause(std::chrono::milliseconds(Starting ? 2 : 20));
                }
                Endpoint->Poll();
                if (!Endpoint->HasVideoFrame() || Current->Stopped)
                {
                    throw std::runtime_error("capture or encoder produced no frames");
                }
                co_return Endpoint;
            }
            catch (const std::exception&)
            {
                const bool Alternate = !Current->SecureDesktop && !TriedAlternateCapture &&
                    !Setup.TestPattern && (!Endpoint || !Endpoint->HasVideoFrame()) &&
                    ((!Setup.UseWgc && Endpoint && Endpoint->UsesDesktopDuplication()) ||
                        (Setup.UseWgc && !Setup.CaptureHdr));
                if (!Current->Wire->Open() || Current->Stopped || Clock::now() >= Deadline)
                {
                    throw;
                }
                if (std::exchange(Setup.NativeWgc, false))
                {
                    continue;
                }
                if (Alternate)
                {
                    TriedAlternateCapture = true;
                    Setup.UseWgc = !Setup.UseWgc;
                    continue;
                }
                if (Setup.Video.Codec == VideoCodec::Av1 || Setup.Video.Software)
                {
                    throw;
                }
                if (!std::exchange(Setup.NvencH264, false))
                {
                    Setup.Video.Software = true;
                }
            }
        }
    }

    auto DesktopService::State::SessionDisplays(const runtime::DisplayLease& Lease,
        unsigned* OwnedId) const
        -> std::vector<DisplayInfo>
    {
        auto Displays = Options.TestPattern ? Options.TestDisplays : ActiveDisplays();
        for (const auto& Item : Lease.Entries)
        {
            if (const auto Owned = Item.Extension ? Item.Extension->Active() : std::nullopt)
            {
                auto Entry = std::ranges::find(Displays, Owned->Id, &DisplayInfo::Id);
                if (Entry != Displays.end())
                {
                    *Entry = *Owned;
                }
                else if (Displays.size() < MaxSessionDisplays)
                {
                    Displays.push_back(*Owned);
                }
                else
                {
                    continue;
                }
                if (OwnedId)
                {
                    *OwnedId = Owned->Id;
                }
            }
        }
        return Displays;
    }

    auto DesktopService::State::SourceReply(const DisplayInfo& Display, bool NativeSession) const
        -> Bytes
    {
        const auto Mode = Display.Mode();
        SourceCapabilities Source{Mode.Width, Mode.Height, Mode.Refresh};
        if (Source.Width < 64 || Source.Height < 64 || Source.Width > 16384 ||
            Source.Height > 16384 || Source.Refresh > 1000)
        {
            return {};
        }
        const auto Av1 = InitialSourceQuality(AutomaticVideo, Source, VideoCodec::Av1, false);
        Source.Av1 = media::SupportsAv1Video(true, Av1.MaxWidth, Av1.MaxHeight);
        if (NativeSession)
        {
            const auto H264 =
                InitialSourceQuality(AutomaticVideo, Source, VideoCodec::H264, false, true);
            Source.NativeH264 = media::SupportsVideoFormat(true, H264, Options.PreferUnifiedNvenc) ||
                media::SupportsVideoFormat(true, H264);
        }
        return MakeSourceCapabilities(Source, NativeSession);
    }

    auto DesktopService::State::HandleDisplayCommand(runtime::Session& Current,
        runtime::DisplayLease& Lease, std::unique_ptr<VirtualDisplay>& PrimaryVirtual,
        DisplayCommand Command, bool RestartCapture, std::unique_ptr<media::Endpoint>& Endpoint,
        std::unique_ptr<TurnTlsBridge>& Bridge)
        -> asio::awaitable<DisplayInventory>
    {
        Lease.PruneMissing();
        const bool Fixture = Options.TestPattern && Options.TestCreateDisplay;
        auto Result = !Lease.Empty() || PrimaryVirtual || Fixture ? DisplayStatus::Available
            : Options.TestPattern                                 ? DisplayStatus::DriverMissing
                                                                  : ProbeVirtualDisplay();
        if (Result == DisplayStatus::Available && !Options.AllowVirtualDisplay)
        {
            Result = DisplayStatus::Denied;
        }

        auto* TargetRemove = Command.Action == DisplayAction::Remove
            ? (Command.TargetId ? Lease.Find(Command.TargetId) : Lease.Latest())
            : nullptr;
        const auto Owned = TargetRemove && TargetRemove->Extension
            ? TargetRemove->Extension->Active()
            : std::nullopt;
        const bool IsCurrent = TargetRemove &&
            (TargetRemove->Id == Current.Info.Display ||
                (Owned &&
                    (Owned->Id == Current.Info.Display ||
                        (Owned->Monitor && Owned->Monitor == Current.Display.Monitor))));
        const bool Removing = Command.Action == DisplayAction::Remove && TargetRemove != nullptr;
        // 新建并行扩展虚拟桌面与 PrimaryTakeover 解耦共存，不再中断当前正在直播的主桌面；
        // 仅移除当前正在主画面观看的扩展屏时才停采重建。
        const bool NeedsCaptureStop = RestartCapture && Removing && IsCurrent;
        if (NeedsCaptureStop)
        {
            Current.UpdatingDisplay = true;
            Current.Permit->Disable();
            co_await runtime::CloseMedia(Endpoint, Bridge);
            if (Current.Stopped || !Current.Wire->Open())
            {
                co_return DisplayInventory{};
            }
        }

        if (Command.Action == DisplayAction::Create && Result == DisplayStatus::Available)
        {
            const bool CanAddMore = Fixture ? Lease.Empty() : !Lease.Full();
            if (!CanAddMore)
            {
                Result = DisplayStatus::AlreadyCreated;
            }
            else
            {
                try
                {
                    VideoConfig Mode{Command.Width, Command.Height, Command.Refresh};
                    std::unique_ptr<DisplayExtension> Extension = Fixture
                        ? Options.TestCreateDisplay(Command)
                        : std::make_unique<VirtualDisplay>(Mode, VirtualDisplayRole::Extend);
                    if (!Extension)
                    {
                        throw std::runtime_error("virtual display unavailable");
                    }
                    const auto Deadline = Clock::now() + std::chrono::seconds(5);
                    std::optional<DisplayInfo> Created;
                    while (!Created && !Current.Stopped && Current.Wire->Open() &&
                        Clock::now() < Deadline)
                    {
                        Created = Extension->Ready();
                        if (!Created)
                        {
                            co_await runtime::Pause(std::chrono::milliseconds(50));
                        }
                    }
                    if (!Created)
                    {
                        throw std::runtime_error(
                            "Windows did not enumerate the requested extension mode");
                    }
                    VideoConfig StoredMode = Mode;
                    if (Created->Bounds.Width >= 320 && Created->Bounds.Height >= 180)
                    {
                        StoredMode.MaxWidth = static_cast<unsigned>(Created->Bounds.Width) & ~1u;
                        StoredMode.MaxHeight = static_cast<unsigned>(Created->Bounds.Height) & ~1u;
                    }
                    if (Created->Refresh >= 15)
                    {
                        StoredMode.Fps = std::clamp(Created->Refresh, 30u, 240u);
                    }
                    Lease.Entries.push_back({std::move(Extension), Created->Id, StoredMode});
                }
                catch (const VirtualDisplayError& Error)
                {
                    Result = Error.Status;
                }
                catch (const std::exception&)
                {
                    Result = DisplayStatus::ModeRejected;
                }
            }
        }
        else if (Command.Action == DisplayAction::Remove && TargetRemove && TargetRemove->Extension)
        {
            const unsigned RemoveId = TargetRemove->Id;
            const bool Removed = TargetRemove->Extension->Remove();
            const auto Deadline = Clock::now() + std::chrono::seconds(2);
            while (Removed && TargetRemove->Extension->IsPresent() && !Current.Stopped &&
                Current.Wire->Open() && Clock::now() < Deadline)
            {
                co_await runtime::Pause(std::chrono::milliseconds(50));
            }
            if (TargetRemove->Extension->IsPresent())
            {
                Result = DisplayStatus::ModeRejected;
            }
            else
            {
                Lease.Erase(RemoveId);
                if (IsCurrent)
                {
                    Current.Info.Display = 0;
                }
            }
        }

        DisplayInventory Inventory{Result, 0, {}};
        const auto Displays = SessionDisplays(Lease, &Inventory.OwnedId);
        if (Inventory.OwnedId && !Lease.Empty())
        {
            Lease.Entries.back().Id = Inventory.OwnedId;
        }
        if (Command.Action == DisplayAction::Create && Result == DisplayStatus::Available &&
            !Inventory.OwnedId)
        {
            Lease.PruneMissing();
            Inventory.Status = DisplayStatus::ModeRejected;
        }
        for (const auto& Display : Displays)
        {
            Inventory.Modes.push_back(Display.Mode());
        }
        Current.Info.DisplayDevices = Inventory;
        Current.Info.Displays = Inventory.Modes;
        Update();
        co_return Inventory;
    }

    auto DesktopService::State::PrepareHostCapture(const std::shared_ptr<runtime::Session>& Current,
        const std::shared_ptr<ControlChannel>& Wire, const ConnectRequest& Request,
        runtime::HostControlSession& ControlSession, bool Extended, bool Workspace,
        bool NativeDirect, bool AllowPhysicalFallback, bool ExtendSecondScreen)
        -> asio::awaitable<runtime::HostCapturePlan>
    {
        auto& Lease = ControlSession.Display;
        runtime::HostCapturePlan Plan;
        Plan.Capture = Request.Quality;
        auto& Capture = Plan.Capture;
        const bool Av1 = Capture.Codec == VideoCodec::Av1;

        if (!Options.TestPattern)
        {
            SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
            INPUT WakeInput{};
            WakeInput.type = INPUT_MOUSE;
            WakeInput.mi.dwFlags = MOUSEEVENTF_MOVE;
            SendInput(1, &WakeInput, sizeof(WakeInput));
        }
        auto& Screen = Current->Display;
        Screen = Options.TestPattern
            ? DisplayInfo{0,
                  {0, 0, static_cast<int>(Capture.MaxWidth), static_cast<int>(Capture.MaxHeight)},
                  Capture.Fps, Options.TestHdr}
            : ReadDisplayInfo();
        if (!Capture.VirtualDisplay &&
            (Request.ListDisplays || (!Options.TestPattern && Screen.IsVirtual)))
        {
            const auto Available = SessionDisplays(Lease);
            auto Choice = Request.Display
                ? std::ranges::find(Available, Request.Display, &DisplayInfo::Id)
                : runtime::PreferredDisplay(Available);
            if (Request.Display && Choice == Available.end() &&
                (ControlSession.PrimaryVirtual || ControlSession.ChangingScreen))
            {
                Choice = runtime::PreferredDisplay(Available);
            }
            if (Request.Display && Choice == Available.end())
            {
                throw runtime::Denied(Rejection::Monitor);
            }
            if (Choice != Available.end())
            {
                Screen = *Choice;
                // 若主控端为已创建的虚拟屏（主屏接管或扩展屏）调高了目标帧率，自动按新刷新率重建虚拟屏，
                // 避免先建 4K@60 再切 144/160fps 时被旧虚拟屏的 60Hz 刷新率锁死。
                if (!Options.TestPattern && Screen.IsVirtual && Capture.Fps > Screen.Refresh + 2u)
                {
                    const unsigned TargetHz = std::clamp(Capture.Fps, 30u, 240u);
                    const unsigned TargetW = static_cast<unsigned>(Screen.Bounds.Width) & ~1u;
                    const unsigned TargetH = static_cast<unsigned>(Screen.Bounds.Height) & ~1u;
                    if (ControlSession.PrimaryVirtual && Screen.Primary && TargetW >= 320u &&
                        TargetH >= 180u)
                    {
                        try
                        {
                            ControlSession.PrimaryVirtual.reset();
                            co_await runtime::Pause(std::chrono::milliseconds(120));
                            auto Upgraded = std::make_unique<VirtualDisplay>(
                                VideoConfig{TargetW, TargetH, TargetHz},
                                VirtualDisplayRole::PrimaryTakeover);
                            const auto Until = Clock::now() + std::chrono::seconds(5);
                            std::optional<DisplayInfo> ReadyUp;
                            while (!ReadyUp && Wire->Open() && !Current->Stopped &&
                                Clock::now() < Until)
                            {
                                ReadyUp = Upgraded->Ready();
                                if (!ReadyUp)
                                {
                                    co_await runtime::Pause(std::chrono::milliseconds(50));
                                }
                            }
                            if (ReadyUp)
                            {
                                ControlSession.PrimaryVirtual = std::move(Upgraded);
                                Screen = *ReadyUp;
                            }
                        }
                        catch (const std::exception&)
                        {
                            Screen = ReadDisplayInfo();
                        }
                    }
                    else if (auto* OwnedExt = Lease.Find(Screen.Id);
                        OwnedExt && OwnedExt->Extension && TargetW >= 320u && TargetH >= 180u)
                    {
                        try
                        {
                            const unsigned OldId = OwnedExt->Id;
                            (void)OwnedExt->Extension->Remove();
                            Lease.Erase(OldId);
                            co_await runtime::Pause(std::chrono::milliseconds(120));
                            auto Upgraded = std::make_unique<VirtualDisplay>(
                                VideoConfig{TargetW, TargetH, TargetHz}, VirtualDisplayRole::Extend);
                            const auto Until = Clock::now() + std::chrono::seconds(5);
                            std::optional<DisplayInfo> ReadyUp;
                            while (!ReadyUp && Wire->Open() && !Current->Stopped &&
                                Clock::now() < Until)
                            {
                                ReadyUp = Upgraded->Ready();
                                if (!ReadyUp)
                                {
                                    co_await runtime::Pause(std::chrono::milliseconds(50));
                                }
                            }
                            if (ReadyUp)
                            {
                                Lease.Entries.push_back(
                                    {std::move(Upgraded), ReadyUp->Id, VideoConfig{TargetW, TargetH, TargetHz}});
                                Screen = *ReadyUp;
                            }
                        }
                        catch (const std::exception&)
                        {
                        }
                    }
                }
                if (Request.ListDisplays)
                {
                    const auto Fresh = SessionDisplays(Lease);
                    for (const auto& Item : Fresh)
                    {
                        Plan.Modes.push_back(Item.Mode());
                    }
                }
            }
        }
        // 测试图只使用夹具的屏幕，主屏接管和副屏创建均不得走真实驱动。
        if (Options.TestPattern && Capture.VirtualDisplay)
        {
            if (!AllowPhysicalFallback || ExtendSecondScreen)
            {
                throw runtime::Denied(Rejection::VirtualDisplay);
            }
            Capture.VirtualDisplay = false;
        }
        Plan.PhysicalHostHdr = Options.TestHdr || Screen.Hdr ||
            (!Options.TestPattern && std::ranges::any_of(ActiveDisplays(),
                [](const DisplayInfo& D) { return !D.IsVirtual && D.Hdr; }));
        if (Capture.VirtualDisplay)
        {
            // 物理显示器未启用 HDR 时，禁止移动端通过虚拟屏强开 HDR，避免污染系统显示器 HDR 配置导致过曝
            if (!Plan.PhysicalHostHdr && Capture.Color == VideoColor::Hdr10)
            {
                Capture.Color = VideoColor::Sdr;
            }
            try
            {
                // 远控开启虚拟屏采用主屏接管模式：完整保留电脑现有打开的窗口、桌面图标与任务栏，
                // 并在断开或切分辨率时自动恢复原实体显示器拓扑。
                const auto CreateUntil = Clock::now() + std::chrono::seconds(3);
                while (!Plan.VirtualScreen && Wire->Open() && !Current->Stopped)
                {
                    bool BusyRetry = false;
                    try
                    {
                        Plan.VirtualScreen = std::make_unique<VirtualDisplay>(Capture,
                            ExtendSecondScreen ? VirtualDisplayRole::Extend
                                               : VirtualDisplayRole::PrimaryTakeover);
                    }
                    catch (const VirtualDisplayError& Error)
                    {
                        if (Error.Status != DisplayStatus::DriverBusy || Clock::now() >= CreateUntil)
                        {
                            throw;
                        }
                        BusyRetry = true;
                    }
                    if (BusyRetry)
                    {
                        co_await runtime::Pause(std::chrono::milliseconds(120));
                    }
                }
                if (!Plan.VirtualScreen)
                {
                    throw runtime::Denied(Rejection::VirtualDisplay);
                }
                const auto Until = Clock::now() + std::chrono::seconds(6);
                std::optional<DisplayInfo> Ready;
                while (!Ready && Wire->Open() && !Current->Stopped && Clock::now() < Until)
                {
                    Ready = Plan.VirtualScreen->Ready();
                    if (!Ready)
                    {
                        co_await runtime::Pause(std::chrono::milliseconds(50));
                    }
                }
                if (!Ready)
                {
                    throw runtime::Denied(Rejection::VirtualDisplay);
                }
                Screen = *Ready;
                // 同步虚拟屏真实落盘分辨率（例如非 8 像素对齐手机分辨率由驱动微调后的实际尺寸）
                if (Screen.Bounds.Width >= 320 && Screen.Bounds.Height >= 180)
                {
                    Capture.MaxWidth = static_cast<unsigned>(Screen.Bounds.Width);
                    Capture.MaxHeight = static_cast<unsigned>(Screen.Bounds.Height);
                }
            }
            catch (const std::exception&)
            {
                if (AllowPhysicalFallback && !ExtendSecondScreen)
                {
                    Plan.VirtualScreen.reset();
                    Capture.VirtualDisplay = false;
                    Screen = ReadDisplayInfo();
                    // 回落至物理屏时按物理屏真实纵横比重算流尺寸，避免 16:9 实体屏强压进 16:10/20:9 画布产生黑边或拉伸。
                    if (Screen.Bounds.Width >= 320 && Screen.Bounds.Height >= 180)
                    {
                        const auto Fitted = FitStreamToSource(
                            {Capture.MaxWidth, Capture.MaxHeight, Capture.Fps, Capture.Kbps},
                            static_cast<unsigned>(Screen.Bounds.Width),
                            static_cast<unsigned>(Screen.Bounds.Height));
                        Capture.MaxWidth = Fitted.Width;
                        Capture.MaxHeight = Fitted.Height;
                    }
                }
                else
                {
                    throw runtime::Denied(Rejection::VirtualDisplay);
                }
            }
        }
        else if (Options.TestHdr)
        {
            Screen.Hdr = true;
        }
        if (Screen.Bounds.Width < 64 || Screen.Bounds.Height < 64)
        {
            throw std::runtime_error("capture monitor unavailable");
        }
        Current->Info.SourceWidth = static_cast<unsigned>(Screen.Bounds.Width);
        Current->Info.SourceHeight = static_cast<unsigned>(Screen.Bounds.Height);
        Current->Info.SourceRefresh = Screen.Refresh;
        Current->Info.SourceHdr = Screen.Hdr;
        if ((!Extended || Capture.VirtualDisplay) && Screen.Refresh >= 15 &&
            Capture.Fps > Screen.Refresh)
        {
            Capture.Fps = Screen.Refresh;
        }
        if (const auto Issue = runtime::CheckVideoSource(Capture, Screen))
        {
            throw runtime::Denied(*Issue);
        }
        if (Capture.Color == VideoColor::Hdr10 && (!Request.HdrSink || !Screen.Hdr))
        {
            if (NativeDirect)
            {
                Capture.Color = VideoColor::Sdr;
            }
            else if (!Request.HdrSink)
            {
                throw runtime::Denied(Rejection::Hdr);
            }
        }
        if (!Extended && Av1)
        {
            for (const auto& Candidate : EightK)
            {
                if (Candidate.Fps <= Request.Quality.Fps && Candidate.Fps <= Screen.Refresh)
                {
                    Capture.Fps = Candidate.Fps;
                }
            }
        }
        Capture.Color = Capture.Color != VideoColor::Sdr && Screen.Hdr && Request.HdrSink
            ? VideoColor::Hdr10
            : VideoColor::Sdr;
        Plan.ToneMapped = Screen.Hdr && Capture.Color == VideoColor::Sdr;
        Capture = runtime::FitVideoConfigToSource(
            Capture, Current->Info.SourceWidth, Current->Info.SourceHeight, Screen.Refresh);
        Plan.EncoderLimit = NativeDirect
            ? std::max(VideoBitrateLimit(Capture), 500000u)
            : VideoBitrateLimit(Capture);
        Capture.Kbps = std::min(Capture.Kbps, Plan.EncoderLimit);
        Plan.ShareAudio =
            Workspace && Request.Audio && Options.ShareAudio && media::SupportsSystemAudio(true);
        Plan.DirectAudio = Options.ShareAudio;
        Current->Info.AudioShared = NativeDirect ? Plan.DirectAudio : Plan.ShareAudio;
        if (Options.TestPattern && Options.TestRejectVideoStart &&
            Options.TestRejectVideoStart(Capture))
        {
            throw std::runtime_error("test fixture could not start the requested video format");
        }
        co_return Plan;
    }
} // namespace lr::windows
