#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::HostDisplayStream(const std::shared_ptr<runtime::Session>& Main,
        const runtime::DisplayLease& Lease, const ConnectRequest& Request, IPv4 Local, IPv4 Remote,
        const media::IceConfig& Ice, std::map<unsigned, runtime::DisplayStream>& Streams)
        -> asio::awaitable<void>
    {
        const auto& Wire = Main->Wire;
        if (Request.Route != Main->Info.Route || !Request.ListDisplays || !Request.Display ||
            Request.Resume || Request.Clipboard || Request.Audio || Request.Files ||
            Request.Quality.VirtualDisplay)
        {
            throw ProtocolError("invalid additional display request");
        }
        const auto Available = SessionDisplays(Lease);
        const auto Display = std::ranges::find(Available, Request.Display, &DisplayInfo::Id);
        if (Display == Available.end() || Request.Display == Main->Info.Display)
        {
            co_await Reject(Wire, Rejection::Monitor);
            co_return;
        }
        if (Streams.contains(Request.Display) || Streams.size() >= runtime::MaxDetachedDisplays)
        {
            co_await Reject(Wire, Rejection::Busy);
            co_return;
        }
        auto Capture = Request.Quality;
        if (const auto Issue = runtime::CheckVideoSource(Capture, *Display))
        {
            co_await Reject(Wire, *Issue);
            co_return;
        }
        if (Capture.Color == VideoColor::Hdr10 && !Request.HdrSink)
        {
            co_await Reject(Wire, Rejection::Hdr);
            co_return;
        }
        Capture.Color = Capture.Color != VideoColor::Sdr && Display->Hdr && Request.HdrSink
            ? VideoColor::Hdr10
            : VideoColor::Sdr;
        Capture = runtime::FitVideoConfigToSource(
            Capture, Display->Mode().Width, Display->Mode().Height, Display->Refresh);
        const auto Limit = VideoBitrateLimit(Capture);
        Capture.Kbps = std::min(Capture.Kbps, Limit);
        runtime::DisplayStream Stream;
        Stream.Display = *Display;
        runtime::Session Mapping;
        Mapping.Info.Route = Main->Info.Route;
        std::string Offer;
        std::optional<Rejection> Failure;
        std::optional<Digest> DirectKey;
        if (Request.Route == MediaRoute::Lan && !Options.TestPattern && Wire->NativeSession())
        {
            DirectKey = runtime::RandomDigest();
        }
        try
        {
            media::Options StreamSetup{true, Capture, Local, Remote, nullptr, Display->Monitor,
                Options.TestPattern, {}, {}, Ice, Limit, true, false, Display->Hdr,
                Display->SdrWhiteNits, false, false, false, Options.TestPatternFps};
            if (DirectKey)
            {
                StreamSetup.DirectLanKey = *DirectKey;
            }
            Stream.Endpoint =
                co_await StartDisplayCapture(std::move(StreamSetup), Main, Display->IsVirtual, true);
            Offer = co_await LocalSdp(*Stream.Endpoint, Wire, Mapping, Local);
            if (DirectKey)
            {
                if (const auto DirectPort = Stream.Endpoint->DirectLanLocalPort())
                {
                    Offer += std::string(runtime::DirectVideoOfferPrefix) +
                        std::to_string(*DirectPort) + ":" + Hex(*DirectKey) + "\r\n";
                }
            }
        }
        catch (const media::Av1EncoderOpenError&)
        {
            Failure = Rejection::Codec;
        }
        catch (const std::exception&)
        {
            Failure = Rejection::Unavailable;
        }
        if (Failure || Main->Stopped)
        {
            co_await runtime::CloseEndpoint(Stream.Endpoint, Ice.Route == MediaRoute::TurnTls);
            if (Wire->Open() && !Main->Stopped)
            {
                co_await Reject(Wire, *Failure);
            }
            co_return;
        }
        Stream.Lease = std::move(Mapping.PortLease);
        const Accepted Reply{Capture.MaxWidth, Capture.MaxHeight, Capture.Fps, Capture.Kbps,
            runtime::RandomDigest(), Stream.Endpoint->ReadStats().Backend, Limit, Capture.Color,
            Display->Hdr && Capture.Color == VideoColor::Sdr, false, false, Display->Id,
            {Display->Mode()}, false};
        co_await Wire->Write(Kind::AcceptedWorkspace,
            MakeAdvancedAccepted(Reply, Capture.Codec, true), runtime::WireWait);
        co_await Wire->Write(Kind::Offer, ToBytes(Offer), runtime::WireWait);
        const auto Answer = co_await Wire->Read(runtime::SetupWait);
        if (Answer.Kind == Kind::DisplayStreamClose && ReadDisplayId(Answer.Body) == Display->Id)
        {
            co_await runtime::CloseEndpoint(Stream.Endpoint, Ice.Route == MediaRoute::TurnTls);
            co_return;
        }
        if (Answer.Kind != Kind::Answer)
        {
            throw ProtocolError("expected additional display answer");
        }
        auto AnswerSdp = String(Answer.Body);
        if (const auto PeerDirectPort = runtime::StripDirectVideoAnswer(AnswerSdp))
        {
            Stream.Endpoint->SetDirectLanPeer(Address{Remote, *PeerDirectPort});
        }
        Stream.Endpoint->SetRemote(AnswerSdp);
        if (Main->Stopped)
        {
            co_await runtime::CloseEndpoint(Stream.Endpoint, Ice.Route == MediaRoute::TurnTls);
            co_return;
        }
        Main->Permit->SetDisplay(Display->Id, Display->Bounds);
        Streams.emplace(Display->Id, std::move(Stream));
    }

    auto DesktopService::State::HandleHostDisplayControl(runtime::HostControlContext& Ctx,
        const Message& Control)
        -> asio::awaitable<bool>
    {
        auto& Current = Ctx.ActiveSession;
        auto& Screen = Current->Display;
        auto& Lease = Ctx.ControlSession.Display;
        const auto Command = ReadDisplayCommand(Control.Body);
        if (Command.Action != DisplayAction::List)
        {
            Current->SuppressDisplayChangeUntil = Clock::now() + std::chrono::seconds(8);
        }
        if (Command.Action == DisplayAction::Remove && Options.AllowVirtualDisplay)
        {
            const auto* Removing = Command.TargetId ? Lease.Find(Command.TargetId) : Lease.Latest();
            if (Removing && Removing->Id != 0)
            {
                // 仅关闭正在移除的扩展虚拟屏自身副流，保留其他正在显示的物理/虚拟副屏独立窗口流。
                if (const auto It = Ctx.Streams.find(Removing->Id); It != Ctx.Streams.end())
                {
                    Current->Permit->RemoveDisplay(It->first);
                    co_await runtime::CloseEndpoint(It->second.Endpoint, static_cast<bool>(Ctx.Bridge));
                    Ctx.Streams.erase(It);
                }
            }
        }
        auto Inventory = co_await HandleDisplayCommand(*Current, Lease,
            Ctx.ControlSession.PrimaryVirtual, Command, Ctx.DisplayRestart, Ctx.Endpoint,
            Ctx.Bridge);
        if (Command.Action != DisplayAction::List)
        {
            Current->SuppressDisplayChangeUntil = Clock::now() + std::chrono::seconds(2);
        }
        if (!Ctx.Wire->Open() || Current->Stopped || Closing)
        {
            co_return false;
        }
        if (Current->UpdatingDisplay && !Options.TestPattern)
        {
            // 若当前观看的扩展虚拟屏刚被移除或主屏接管刚切回，刷新 Screen 到物理主屏，避免误判“显示器变化”而断开会话
            if (!runtime::RefreshCaptureDisplay(Screen, Options.TestHdr))
            {
                Screen = ReadDisplayInfo();
            }
            Current->Display = Screen;
            if (!UserDesktopActive() || !Screen.Id)
            {
                Ctx.AllowRetry = false;
                Status = "the desktop was locked or the primary monitor changed";
                co_await Ctx.Wire->Write(Kind::Close, {}, std::chrono::seconds(1));
                co_return false;
            }
        }
        else if (!Options.TestPattern && Command.Action != DisplayAction::List)
        {
            // 并行挂载/卸载扩展虚拟屏后，Windows 会重新分配物理屏 HMONITOR 句柄；
            // 立即刷新 Screen 句柄并同步给采集端与 Current->Display，防止异步 WM_DISPLAYCHANGE 误判主屏变化而拆断会话！
            const auto PrevMonitor = Screen.Monitor;
            if (!runtime::RefreshCaptureDisplay(Screen, Options.TestHdr))
            {
                const auto FreshList = SessionDisplays(Lease);
                const auto Match = std::ranges::find(FreshList, Screen.Id, &DisplayInfo::Id);
                if (Match != FreshList.end())
                {
                    Screen = *Match;
                }
            }
            Current->Display = Screen;
            if (Ctx.Endpoint && Screen.Monitor && Screen.Monitor != PrevMonitor)
            {
                (void)Ctx.Endpoint->SwitchMonitor(Screen.Monitor,
                    static_cast<unsigned>(Screen.Bounds.Width),
                    static_cast<unsigned>(Screen.Bounds.Height));
            }
        }
        if (!Ctx.Wire->ExtendedSession() && Inventory.Status > DisplayStatus::AlreadyCreated)
        {
            Inventory.Status = DisplayStatus::DriverMissing;
        }
        const auto ReplyKind = Current->UpdatingDisplay ? Kind::DisplayControlRestart
                                                        : Kind::DisplayControlReply;
        co_await Ctx.Wire->Write(ReplyKind, MakeDisplayInventory(Inventory), runtime::WireWait);
        co_return true;
    }

    auto DesktopService::State::HandleHostSelectDisplay(runtime::HostControlContext& Ctx,
        const Message& Control)
        -> asio::awaitable<void>
    {
        auto& Current = Ctx.ActiveSession;
        auto& Screen = Current->Display;
        // 零重连 <20ms 无感切屏：原位热切换 DXGI 采集句柄并注入单帧 IDR，不拆 WebRTC/NVENC/解码器
        const auto WantedId = ReadDisplayId(Control.Body);
        const auto List = SessionDisplays(Ctx.ControlSession.Display);
        const auto Match = std::ranges::find(List, WantedId, &DisplayInfo::Id);
        Bytes HotReply;
        if (!Options.TestPattern && Ctx.Endpoint && Match != List.end() && Match->Monitor != 0 &&
            Match->Bounds.Width >= 64 && Match->Bounds.Height >= 64 && Match->Hdr == Screen.Hdr &&
            Ctx.Endpoint->SwitchMonitor(Match->Monitor,
                static_cast<unsigned>(Match->Bounds.Width),
                static_cast<unsigned>(Match->Bounds.Height)))
        {
            Screen = *Match;
            const unsigned NewW = static_cast<unsigned>(Screen.Bounds.Width) & ~1u;
            const unsigned NewH = static_cast<unsigned>(Screen.Bounds.Height) & ~1u;
            Ctx.Capture.MaxWidth = NewW;
            Ctx.Capture.MaxHeight = NewH;
            Current->Display = Screen;
            Current->Info.Display = Screen.Id;
            Current->Info.SourceWidth = NewW;
            Current->Info.SourceHeight = NewH;
            Current->Info.SourceRefresh = Screen.Refresh;
            Current->Permit->Enable(Screen.Bounds);
            HotReply = SourceReply(Screen, true);
            Update();
        }
        co_await Ctx.Wire->Write(Kind::SourceInfoReply, std::move(HotReply), runtime::WireWait);
    }

    auto DesktopService::State::HandleHostScreenModes(runtime::HostControlContext& Ctx,
        const Message& Control)
        -> asio::awaitable<void>
    {
        auto& Current = Ctx.ActiveSession;
        auto& Screen = Current->Display;
        auto& Lease = Ctx.ControlSession.Display;
        auto& ScreenMode = Ctx.ControlSession.ScreenMode;
        Bytes Reply;
        if (Options.AllowScreenModes && Current->Info.Origin != ConnectionOrigin::Assistance)
        {
            const unsigned TargetId =
                Control.Body.size() == 2 ? ReadDisplayId(Control.Body) : 0u;
            DisplayInfo TargetDisp = Screen;
            bool TargetFound = (TargetId == 0 || TargetId == Screen.Id);
            if (!TargetFound)
            {
                const auto List = SessionDisplays(Lease);
                if (const auto It = std::ranges::find(List, TargetId, &DisplayInfo::Id);
                    It != List.end())
                {
                    TargetDisp = *It;
                    TargetFound = true;
                }
            }
            if (TargetFound)
            {
                auto ScreenModeList = ScreenMode.Modes(TargetDisp);
                if (ScreenModeList.Original.Width)
                {
                    // 主机支持 SudoVDA 虚拟屏时，将顶配 8K/5K/4K/超宽/16:10 常用分辨率完整呈现到「其他分辨率」列表
                    if (Options.AllowVirtualDisplay &&
                        (Ctx.ControlSession.PrimaryVirtual || !Lease.Empty() ||
                            VirtualDisplayAvailable()))
                    {
                        static constexpr std::array<ScreenSize, 22> VirtualCatalog{{
                            {7680, 4320}, {5120, 2880}, {5120, 2160}, {5120, 1440},
                            {3840, 2400}, {3840, 2160}, {3840, 1600}, {3440, 1440},
                            {2880, 1800}, {2560, 1600}, {2560, 1440}, {2560, 1080},
                            {2304, 1440}, {2048, 1152}, {1920, 1200}, {1920, 1080},
                            {1680, 1050}, {1600, 900}, {1440, 900}, {1366, 768},
                            {1280, 800}, {1280, 720},
                        }};
                        for (const auto Candidate : VirtualCatalog)
                        {
                            if (std::ranges::find(ScreenModeList.Sizes, Candidate) ==
                                ScreenModeList.Sizes.end())
                            {
                                ScreenModeList.Sizes.push_back(Candidate);
                            }
                        }
                    }
                    Reply = MakeScreenModes(ScreenModeList);
                }
            }
        }
        co_await Ctx.Wire->Write(Kind::ScreenModesReply, std::move(Reply), runtime::WireWait);
    }

    auto DesktopService::State::HandleHostScreenScale(runtime::HostControlContext& Ctx,
        const Message& Control)
        -> asio::awaitable<void>
    {
        auto& Current = Ctx.ActiveSession;
        auto& Screen = Current->Display;
        auto& Lease = Ctx.ControlSession.Display;
        auto& ScreenMode = Ctx.ControlSession.ScreenMode;
        Bytes ScaleReply;
        if (Options.AllowScreenScaling && Current->Info.Origin != ConnectionOrigin::Assistance)
        {
            unsigned TargetId = 0;
            unsigned Percent = 0;
            bool ValidBody = false;
            if (Control.Kind == Kind::ScreenScaleGet)
            {
                ValidBody = Control.Body.empty() || Control.Body.size() == 2;
                if (Control.Body.size() == 2)
                {
                    TargetId = ReadDisplayId(Control.Body);
                }
            }
            else
            {
                ValidBody = Control.Body.size() == 2 || Control.Body.size() == 4;
                if (ValidBody)
                {
                    Percent = ReadDisplayId(std::span<const std::uint8_t>(Control.Body).first(2));
                    if (Control.Body.size() == 4)
                    {
                        TargetId =
                            ReadDisplayId(std::span<const std::uint8_t>(Control.Body).subspan(2, 2));
                    }
                }
            }
            DisplayInfo TargetDisp = Screen;
            bool TargetFound = ValidBody && (TargetId == 0 || TargetId == Screen.Id);
            if (ValidBody && !TargetFound)
            {
                const auto List = SessionDisplays(Lease);
                if (const auto It = std::ranges::find(List, TargetId, &DisplayInfo::Id);
                    It != List.end())
                {
                    TargetDisp = *It;
                    TargetFound = true;
                }
            }
            if (TargetFound)
            {
                const bool Applied = Control.Kind == Kind::ScreenScaleGet
                    ? true
                    : ScreenMode.Scale(TargetDisp, Percent);
                if (Applied)
                {
                    if (const auto Scales = ScreenMode.Scales(TargetDisp))
                    {
                        ScaleReply = MakeScreenScales(*Scales);
                    }
                    Current->Info.ScreenModeChanged = ScreenMode.Changed();
                }
            }
        }
        co_await Ctx.Wire->Write(Kind::ScreenScaleReply, std::move(ScaleReply), runtime::WireWait);
    }

    auto DesktopService::State::HandleHostScreenModeSet(runtime::HostControlContext& Ctx,
        const Message& Control)
        -> asio::awaitable<bool>
    {
        auto& Current = Ctx.ActiveSession;
        auto& Screen = Current->Display;
        auto& Lease = Ctx.ControlSession.Display;
        auto& ScreenMode = Ctx.ControlSession.ScreenMode;
        const auto Size = ReadScreenSize(std::span<const std::uint8_t>(Control.Body).first(4));
        const unsigned TargetId = Control.Body.size() == 6
            ? ReadDisplayId(std::span<const std::uint8_t>(Control.Body).subspan(4, 2))
            : 0u;
        const unsigned EffectiveId = TargetId ? TargetId : Screen.Id;
        const bool IsSecondary = TargetId != 0 && TargetId != Screen.Id;
        const bool IsMainOwnedExt = !IsSecondary && Lease.Find(Screen.Id) != nullptr;
        if (IsSecondary || IsMainOwnedExt)
        {
            // 独立窗口 / 并行副屏 / 当前主画面绑定的扩展虚拟屏改分辨率：只原地调整该块屏幕，绝不误清其余虚拟屏！
            const auto List = SessionDisplays(Lease);
            const auto Match = std::ranges::find(List, EffectiveId, &DisplayInfo::Id);
            if (!Options.AllowScreenModes ||
                Current->Info.Origin == ConnectionOrigin::Assistance || Match == List.end())
            {
                co_await Ctx.Wire->Write(Kind::ScreenModesReply, {}, runtime::WireWait);
                co_return true;
            }
            const auto TargetDisp = *Match;
            auto* OwnedExt = Lease.Find(EffectiveId);
            const bool IsOwnedExt = OwnedExt && OwnedExt->Extension != nullptr;
            ScreenSize Desired = Size;
            if (!Desired.Width && IsOwnedExt)
            {
                // 「跟随被控屏幕」：恢复为被控物理主屏原生分辨率
                const auto PrimaryPhys = ReadDisplayInfo();
                const auto RefBounds =
                    PrimaryPhys.Bounds.Width >= 640 ? PrimaryPhys.Bounds : Screen.Bounds;
                Desired.Width = static_cast<unsigned>(RefBounds.Width) & ~1u;
                Desired.Height = static_cast<unsigned>(RefBounds.Height) & ~1u;
            }
            const auto TargetModes = ScreenMode.Modes(TargetDisp);
            const bool DirectSupported = !Desired.Width ||
                std::ranges::find(TargetModes.Sizes, Desired) != TargetModes.Sizes.end();
            const bool ValidVirtualSize = Desired.Width >= 320u && Desired.Height >= 180u &&
                Desired.Width <= 7680u && Desired.Height <= 4320u;
            if (!DirectSupported && !(IsOwnedExt && Options.AllowVirtualDisplay && ValidVirtualSize))
            {
                co_await Ctx.Wire->Write(Kind::ScreenModesReply, {}, runtime::WireWait);
                co_return true;
            }
            Current->SuppressDisplayChangeUntil = Clock::now() + std::chrono::seconds(10);
            if (IsMainOwnedExt)
            {
                Current->UpdatingDisplay = true;
                Current->Permit->Disable();
                Privacy_.EndSession();
                for (auto& [Id, Stream] : Ctx.Streams)
                {
                    co_await runtime::CloseEndpoint(Stream.Endpoint, static_cast<bool>(Ctx.Bridge));
                }
                Ctx.Streams.clear();
                co_await runtime::CloseMedia(Ctx.Endpoint, Ctx.Bridge);
                if (!Ctx.Wire->Open() || Current->Stopped || Closing)
                {
                    co_return false;
                }
            }
            else if (auto SIt = Ctx.Streams.find(EffectiveId); SIt != Ctx.Streams.end())
            {
                Current->Permit->RemoveDisplay(EffectiveId);
                co_await runtime::CloseEndpoint(SIt->second.Endpoint, static_cast<bool>(Ctx.Bridge));
                Ctx.Streams.erase(SIt);
            }
            bool Ok = false;
            std::optional<DisplayInfo> ResizedDisp;
            if (DirectSupported && ScreenMode.Apply(TargetDisp, Desired))
            {
                if (IsOwnedExt && Desired.Width >= 320 && Desired.Height >= 180)
                {
                    OwnedExt->Mode.MaxWidth = Desired.Width & ~1u;
                    OwnedExt->Mode.MaxHeight = Desired.Height & ~1u;
                    if (TargetDisp.Refresh >= 15)
                    {
                        OwnedExt->Mode.Fps = std::clamp(TargetDisp.Refresh, 30u, 240u);
                    }
                }
                const auto Fresh = SessionDisplays(Lease);
                if (const auto Changed = std::ranges::find(Fresh, EffectiveId, &DisplayInfo::Id);
                    Changed != Fresh.end())
                {
                    ResizedDisp = *Changed;
                }
                Ok = true;
            }
            else if (IsOwnedExt && Options.AllowVirtualDisplay && ValidVirtualSize)
            {
                try
                {
                    (void)OwnedExt->Extension->Remove();
                    const auto RmDeadline = Clock::now() + std::chrono::seconds(2);
                    while (OwnedExt->Extension->IsPresent() && Ctx.Wire->Open() && !Current->Stopped &&
                        Clock::now() < RmDeadline)
                    {
                        co_await runtime::Pause(std::chrono::milliseconds(40));
                    }
                    Lease.Erase(EffectiveId);
                    co_await runtime::Pause(std::chrono::milliseconds(80));
                    const unsigned TargetHz = std::clamp(
                        std::max({Current->Info.Requested.Fps, Ctx.Capture.Fps, Screen.Refresh}),
                        60u, 240u);
                    VideoConfig VdMode{Desired.Width & ~1u, Desired.Height & ~1u, TargetHz};
                    auto Ext = std::make_unique<VirtualDisplay>(VdMode, VirtualDisplayRole::Extend);
                    const auto Until = Clock::now() + std::chrono::seconds(5);
                    std::optional<DisplayInfo> Created;
                    while (!Created && Ctx.Wire->Open() && !Current->Stopped && Clock::now() < Until)
                    {
                        Created = Ext->Ready();
                        if (!Created)
                        {
                            co_await runtime::Pause(std::chrono::milliseconds(50));
                        }
                    }
                    if (Created)
                    {
                        Lease.Entries.push_back({std::move(Ext), Created->Id, VdMode});
                        ResizedDisp = *Created;
                        Ok = true;
                    }
                }
                catch (const std::exception&)
                {
                    Lease.PruneMissing();
                }
            }
            if (IsMainOwnedExt)
            {
                Bytes Reply;
                if (Ok && ResizedDisp)
                {
                    Screen = *ResizedDisp;
                    Ctx.ControlSession.ChangingScreen = Screen.Id;
                    Current->Info.ScreenModeChanged = ScreenMode.Changed();
                    Reply = SourceReply(Screen, true);
                }
                Current->SuppressDisplayChangeUntil = Clock::now() + std::chrono::seconds(2);
                co_await Ctx.Wire->Write(Kind::ScreenModeRestart, std::move(Reply), runtime::WireWait);
                co_return true;
            }
            // 虚拟副屏变更后刷新主桌面 HMONITOR，确保 Desktop 1 零中断、零断连
            if (!Options.TestPattern)
            {
                const auto PrevMon = Screen.Monitor;
                if (!runtime::RefreshCaptureDisplay(Screen, Options.TestHdr))
                {
                    const auto Fresh = SessionDisplays(Lease);
                    if (const auto P = std::ranges::find(Fresh, Screen.Id, &DisplayInfo::Id);
                        P != Fresh.end())
                    {
                        Screen = *P;
                    }
                }
                Current->Display = Screen;
                if (Ctx.Endpoint && Screen.Monitor && Screen.Monitor != PrevMon)
                {
                    (void)Ctx.Endpoint->SwitchMonitor(Screen.Monitor,
                        static_cast<unsigned>(Screen.Bounds.Width),
                        static_cast<unsigned>(Screen.Bounds.Height));
                }
            }
            Current->SuppressDisplayChangeUntil = Clock::now() + std::chrono::seconds(2);
            if (!Ok)
            {
                co_await Ctx.Wire->Write(Kind::ScreenModesReply, {}, runtime::WireWait);
                co_return true;
            }
            DisplayInventory Inv;
            Inv.Status = DisplayStatus::Available;
            const auto FreshDisplays = SessionDisplays(Lease, &Inv.OwnedId);
            for (const auto& D : FreshDisplays)
            {
                Inv.Modes.push_back(D.Mode());
            }
            Current->Info.Displays = Inv.Modes;
            Current->Info.ScreenModeChanged = ScreenMode.Changed();
            Update();
            co_await Ctx.Wire->Write(
                Kind::DisplayControlReply, MakeDisplayInventory(Inv), runtime::WireWait);
            co_return true;
        }
        const auto PhysicalModes = ScreenMode.Modes(Screen);
        const bool PhysicalSupports = Size.Width && !Ctx.ControlSession.PrimaryVirtual &&
            std::ranges::find(PhysicalModes.Sizes, Size) != PhysicalModes.Sizes.end();
        const bool ValidVirtualSize = Size.Width >= 320u && Size.Height >= 180u &&
            Size.Width <= 7680u && Size.Height <= 4320u;
        const bool CanUseVirtualTakeover = Options.AllowVirtualDisplay && ValidVirtualSize &&
            (Ctx.ControlSession.PrimaryVirtual || !Lease.Empty() || VirtualDisplayAvailable());
        if (!Options.AllowScreenModes || Current->Info.Origin == ConnectionOrigin::Assistance ||
            (Size.Width && !PhysicalSupports && !CanUseVirtualTakeover))
        {
            co_await Ctx.Wire->Write(Kind::ScreenModesReply, {}, runtime::WireWait);
            co_return true;
        }
        Current->SuppressDisplayChangeUntil = Clock::now() + std::chrono::seconds(12);
        Current->UpdatingDisplay = true;
        Current->Permit->Disable();
        Privacy_.EndSession();
        for (auto& [Id, Stream] : Ctx.Streams)
        {
            co_await runtime::CloseEndpoint(Stream.Endpoint, static_cast<bool>(Ctx.Bridge));
        }
        Ctx.Streams.clear();
        co_await runtime::CloseMedia(Ctx.Endpoint, Ctx.Bridge);
        if (!Ctx.Wire->Open() || Current->Stopped || Closing)
        {
            co_return false;
        }
        // 主屏切换分辨率前快照所有现存扩展虚拟屏配置：
        // ActivateExclusivePrimary / RestoreSavedConfiguration 会重置 CCD 拓扑，必须在主屏切完后无损恢复全部扩展虚拟屏。
        Lease.PruneMissing();
        struct SavedExtendSpec
        {
            unsigned Id = 0;
            VideoConfig Mode{};
        };
        std::vector<SavedExtendSpec> SavedExtends;
        SavedExtends.reserve(Lease.Entries.size());
        for (const auto& Item : Lease.Entries)
        {
            VideoConfig Spec = Item.Mode;
            if (Item.Extension)
            {
                if (const auto ActiveInfo = Item.Extension->Active())
                {
                    if (ActiveInfo->Bounds.Width >= 320 && ActiveInfo->Bounds.Height >= 180)
                    {
                        Spec.MaxWidth = static_cast<unsigned>(ActiveInfo->Bounds.Width) & ~1u;
                        Spec.MaxHeight = static_cast<unsigned>(ActiveInfo->Bounds.Height) & ~1u;
                    }
                    if (ActiveInfo->Refresh >= 15)
                    {
                        Spec.Fps = std::clamp(ActiveInfo->Refresh, 30u, 240u);
                    }
                }
            }
            if (Spec.MaxWidth < 320 || Spec.MaxHeight < 180)
            {
                Spec.MaxWidth = 1920;
                Spec.MaxHeight = 1080;
            }
            if (Spec.Fps < 30 || Spec.Fps > 240)
            {
                Spec.Fps = 60;
            }
            SavedExtends.push_back({Item.Id, Spec});
        }
        const bool TouchesPrimaryVirtual =
            (!Size.Width && Ctx.ControlSession.PrimaryVirtual != nullptr) ||
            (Size.Width && !PhysicalSupports && CanUseVirtualTakeover);
        if (TouchesPrimaryVirtual && !Lease.Empty() && !Options.TestPattern)
        {
            // 先平滑卸载现有扩展屏并等待 Windows CCD 彻底注销后再切主屏接管，杜绝 DriverBusy 与拓扑冲突。
            for (auto& Item : Lease.Entries)
            {
                if (Item.Extension)
                {
                    (void)Item.Extension->Remove();
                }
            }
            const auto UnmountUntil = Clock::now() + std::chrono::seconds(2);
            while (Ctx.Wire->Open() && !Current->Stopped && Clock::now() < UnmountUntil)
            {
                const bool AnyPresent = std::ranges::any_of(Lease.Entries,
                    [](const auto& Item) { return Item.Extension && Item.Extension->IsPresent(); });
                if (!AnyPresent)
                {
                    break;
                }
                co_await runtime::Pause(std::chrono::milliseconds(40));
            }
            Lease.Clear();
            co_await runtime::Pause(std::chrono::milliseconds(100));
        }
        Bytes Reply;
        if (!Size.Width)
        {
            // 跟随被控屏幕：若当前为主屏接管虚拟屏，先原子恢复物理显示器拓扑；否则恢复物理屏原始分辨率
            if (Ctx.ControlSession.PrimaryVirtual)
            {
                Ctx.ControlSession.PrimaryVirtual.reset();
                co_await runtime::Pause(std::chrono::milliseconds(200));
                Screen = ReadDisplayInfo();
                Ctx.ControlSession.ChangingScreen = Screen.Id;
                Current->Info.ScreenModeChanged = ScreenMode.Changed();
                if (Screen.Id)
                {
                    Reply = SourceReply(Screen, true);
                }
            }
            else if (ScreenMode.Apply(Screen, Size))
            {
                Ctx.ControlSession.ChangingScreen = Screen.Id;
                Current->Info.ScreenModeChanged = ScreenMode.Changed();
                const auto ActiveList = ActiveDisplays();
                const auto Changed = std::ranges::find(ActiveList, Screen.Id, &DisplayInfo::Id);
                if (Changed != ActiveList.end())
                {
                    Reply = SourceReply(*Changed, true);
                }
            }
        }
        else if (PhysicalSupports && ScreenMode.Apply(Screen, Size))
        {
            Ctx.ControlSession.ChangingScreen = Screen.Id;
            Current->Info.ScreenModeChanged = ScreenMode.Changed();
            const auto ActiveList = ActiveDisplays();
            const auto Changed = std::ranges::find(ActiveList, Screen.Id, &DisplayInfo::Id);
            if (Changed != ActiveList.end())
            {
                Reply = SourceReply(*Changed, true);
            }
        }
        else if (CanUseVirtualTakeover)
        {
            // 物理屏不支持所选/主控端分辨率时，按主控端分辨率创建 PrimaryTakeover 主屏接管虚拟屏：
            // 被控实体屏息屏让出桌面，所有窗口与任务栏无缝移至主控窗口显示，断开或还原时自动恢复实体屏。
            try
            {
                Ctx.ControlSession.PrimaryVirtual.reset();
                co_await runtime::Pause(std::chrono::milliseconds(120));
                const unsigned TargetHz = std::clamp(
                    std::max({Current->Info.Requested.Fps, Ctx.Capture.Fps, Screen.Refresh}), 60u,
                    240u);
                VideoConfig VdMode{Size.Width & ~1u, Size.Height & ~1u, TargetHz};
                auto Taken = std::make_unique<VirtualDisplay>(VdMode, VirtualDisplayRole::PrimaryTakeover);
                const auto Until = Clock::now() + std::chrono::seconds(5);
                std::optional<DisplayInfo> ReadyDisp;
                while (!ReadyDisp && Ctx.Wire->Open() && !Current->Stopped && Clock::now() < Until)
                {
                    ReadyDisp = Taken->Ready();
                    if (!ReadyDisp)
                    {
                        co_await runtime::Pause(std::chrono::milliseconds(50));
                    }
                }
                if (ReadyDisp)
                {
                    Ctx.ControlSession.PrimaryVirtual = std::move(Taken);
                    Screen = *ReadyDisp;
                    Ctx.ControlSession.ChangingScreen = Screen.Id;
                    Current->Info.ScreenModeChanged = true;
                    Reply = SourceReply(Screen, true);
                }
            }
            catch (const std::exception&)
            {
                Ctx.ControlSession.PrimaryVirtual.reset();
                Screen = ReadDisplayInfo();
            }
        }
        // 主屏分辨率切换完成后，立即无损恢复先前存在的全部扩展虚拟屏（无论物理切换还是主屏接管切换）。
        if (!SavedExtends.empty() && Options.AllowVirtualDisplay && !Options.TestPattern &&
            Ctx.Wire->Open() && !Current->Stopped && !Closing)
        {
            Lease.PruneMissing();
            for (const auto& Saved : SavedExtends)
            {
                if (Lease.Full() || !Ctx.Wire->Open() || Current->Stopped || Closing)
                {
                    break;
                }
                if (Lease.Find(Saved.Id) != nullptr)
                {
                    continue;
                }
                try
                {
                    Current->SuppressDisplayChangeUntil = Clock::now() + std::chrono::seconds(6);
                    auto Ext = std::make_unique<VirtualDisplay>(Saved.Mode, VirtualDisplayRole::Extend);
                    const auto ExtUntil = Clock::now() + std::chrono::seconds(4);
                    std::optional<DisplayInfo> ReadyExt;
                    while (!ReadyExt && Ctx.Wire->Open() && !Current->Stopped && Clock::now() < ExtUntil)
                    {
                        ReadyExt = Ext->Ready();
                        if (!ReadyExt)
                        {
                            co_await runtime::Pause(std::chrono::milliseconds(50));
                        }
                    }
                    if (ReadyExt)
                    {
                        Lease.Entries.push_back({std::move(Ext), ReadyExt->Id, Saved.Mode});
                    }
                }
                catch (const std::exception&)
                {
                    // 单块扩展屏恢复失败不阻断其余扩展屏与主屏重连
                }
            }
            // 重新挂载扩展屏可能刷新主屏 HMONITOR，同步刷新 Screen 句柄
            const auto FreshMain = ReadDisplayInfo();
            if (FreshMain.Id)
            {
                Screen = FreshMain;
                Ctx.ControlSession.ChangingScreen = Screen.Id;
                if (!Reply.empty())
                {
                    Reply = SourceReply(Screen, true);
                }
            }
        }
        Current->SuppressDisplayChangeUntil = Clock::now() + std::chrono::seconds(2);
        co_await Ctx.Wire->Write(Kind::ScreenModeRestart, std::move(Reply), runtime::WireWait);
        co_return true;
    }
} // namespace lr::windows
