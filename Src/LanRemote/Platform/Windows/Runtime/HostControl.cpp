#include "Runtime/State.hpp"

#include <LanRemote/Core/AsyncRuntime.hpp>
#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace lr::windows
{
    auto DesktopService::State::RunHostControlLoop(runtime::HostControlContext& Ctx)
        -> asio::awaitable<void>
    {
        auto& Current = Ctx.ActiveSession;
        auto& Wire = Ctx.Wire;
        auto& Screen = Current->Display;
        auto& Lease = Ctx.ControlSession.Display;
        auto Stamp = Clock::now();
        auto Previous = Ctx.Endpoint->ReadStats();
        Clock::time_point LastVideoChange{};
        std::optional<Clock::time_point> MediaInterruption;
        auto NextDisplayVerify = Clock::now() + std::chrono::seconds(2);
        while (Wire->Open() && !Closing && !Current->Stopped)
        {
            auto Control = co_await Wire->Read(runtime::WireWait);
            if (Current->Stopped)
            {
                break;
            }
            if ((Control.Kind == Kind::Close || Control.Kind == Kind::Restart ||
                    (Ctx.Extended && Control.Kind == Kind::VideoSwitch)) &&
                Control.Body.empty())
            {
                Ctx.Restart = Control.Kind == Kind::Restart;
                Ctx.SwitchOnWire = Control.Kind == Kind::VideoSwitch;
                Ctx.AllowRetry = Ctx.Restart || Ctx.SwitchOnWire;
                break;
            }
            if (!Ctx.Endpoint)
            {
                throw ProtocolError("expected video restart after updating displays");
            }
            if (Options.TestInterface && Options.TestLinkLost && Options.TestLinkLost())
            {
                throw std::runtime_error("local test stopped the control connection");
            }
            if (!Options.TestPattern && !Current->SecureDesktop)
            {
                const auto VerifyNow = Clock::now();
                const bool NeedDisplayRefresh = VerifyNow >= NextDisplayVerify;
                if (NeedDisplayRefresh)
                {
                    NextDisplayVerify = VerifyNow + std::chrono::seconds(2);
                }
                if (!UserDesktopActive())
                {
                    // 便携版/非服务模式遇到 UAC 或锁屏安全桌面时暂停输入而不踢断会话，
                    // 待本机切回用户桌面后无缝恢复（安装服务版后可直接操控 UAC）。
                    if (!Current->Info.InputCovered)
                    {
                        Current->Permit->Disable();
                        Current->Info.InputCovered = true;
                        Status = "被控端正在显示 UAC 安全桌面或锁屏（安装服务版后可直接操作）";
                        Update();
                    }
                }
                else
                {
                    if (Current->Info.InputCovered)
                    {
                        Current->Info.InputCovered = false;
                        Current->Permit->Enable(Screen.Bounds);
                        Status.clear();
                        Update();
                    }
                    if (NeedDisplayRefresh)
                    {
                        (void)runtime::RefreshCaptureDisplay(Screen, Options.TestHdr);
                    }
                }
            }
            Ctx.Endpoint->Poll();
            if (!Ctx.Endpoint->Connected() || !Ctx.Endpoint->DataReady())
            {
                if (!MediaInterruption)
                {
                    MediaInterruption = Clock::now();
                    Current->Permit->Disable();
                    Privacy_.EndSession();
                    Status = runtime::MediaInterrupted;
                    Update();
                }
                else if (Clock::now() - *MediaInterruption >= runtime::HostMediaRecoveryWait)
                {
                    throw std::runtime_error(std::string(runtime::MediaRecoveryTimeout));
                }
            }
            else if (MediaInterruption)
            {
                MediaInterruption.reset();
                Current->Permit->Enable(Screen.Bounds);
                if (Status == runtime::MediaInterrupted)
                {
                    Status.clear();
                }
                Update();
            }
            if (Control.Kind == Kind::ClipboardRead || Control.Kind == Kind::ClipboardWrite)
            {
                co_await HandleClipboard(*Current, Control);
                continue;
            }
            if (Control.Kind == Kind::ClipboardPoll)
            {
                co_await HandleRichClipboardPoll(*Current, Control);
                continue;
            }
            if (Control.Kind == Kind::ClipboardMeta)
            {
                co_await HandleRichClipboardMeta(*Current, Control);
                continue;
            }
            if (Control.Kind == Kind::PrivacyControl && Control.Body.size() == 1)
            {
                const bool EnablePrivacy = (Control.Body[0] & 0x01u) != 0;
                const bool LockOnDisconnect = (Control.Body[0] & 0x02u) != 0;
                const auto PrivacyResult = Privacy_.Apply(EnablePrivacy, LockOnDisconnect);
                Bytes Reply{static_cast<std::uint8_t>(PrivacyResult.BlankDisplayActive ? 1 : 0),
                    static_cast<std::uint8_t>(PrivacyResult.LockOnDisconnect ? 1 : 0)};
                co_await Wire->Write(Kind::PrivacyReply, std::move(Reply), runtime::WireWait);
                continue;
            }
            if (Control.Kind == Kind::FastInputOffer && Control.Body.empty() &&
                Wire->NativeSession())
            {
                Bytes Reply;
                try
                {
                    if (!Current->FastInputRecv)
                    {
                        Current->FastInputRecv = std::make_unique<media::FastInputReceiver>(
                            AsyncRuntime::Shared().IoContext(), Ctx.Local,
                            [Permit = Current->Permit](Input Event, std::uint16_t DisplayId)
                            { Permit->HandleForDisplay(Event, DisplayId); },
                            Ctx.Request.Route != MediaRoute::Lan);
                    }
                    const auto Info = Current->FastInputRecv->OfferInfo();
                    Reply.resize(24);
                    Reply[0] = static_cast<std::uint8_t>(Info.LocalPort >> 8);
                    Reply[1] = static_cast<std::uint8_t>(Info.LocalPort & 0xFFu);
                    for (std::size_t I = 0; I < 8; ++I)
                    {
                        Reply[2 + I] =
                            static_cast<std::uint8_t>((Info.Key0 >> (56 - I * 8)) & 0xFFu);
                        Reply[10 + I] =
                            static_cast<std::uint8_t>((Info.Key1 >> (56 - I * 8)) & 0xFFu);
                    }
                    Reply[18] = static_cast<std::uint8_t>((Info.PublicIp.Value >> 24) & 0xFFu);
                    Reply[19] = static_cast<std::uint8_t>((Info.PublicIp.Value >> 16) & 0xFFu);
                    Reply[20] = static_cast<std::uint8_t>((Info.PublicIp.Value >> 8) & 0xFFu);
                    Reply[21] = static_cast<std::uint8_t>(Info.PublicIp.Value & 0xFFu);
                    Reply[22] = static_cast<std::uint8_t>(Info.PublicPort >> 8);
                    Reply[23] = static_cast<std::uint8_t>(Info.PublicPort & 0xFFu);
                }
                catch (const std::exception&)
                {
                    Reply.clear();
                }
                co_await Wire->Write(Kind::FastInputOffer, std::move(Reply), runtime::WireWait);
                continue;
            }
            if (Control.Kind == Kind::FastInputReady && Control.Body.size() == 8 &&
                Current->FastInputRecv)
            {
                const std::uint16_t ClientPort = static_cast<std::uint16_t>(
                    (std::uint16_t{Control.Body[0]} << 8) | Control.Body[1]);
                const IPv4 ClientPublicIp{(std::uint32_t{Control.Body[2]} << 24) |
                    (std::uint32_t{Control.Body[3]} << 16) |
                    (std::uint32_t{Control.Body[4]} << 8) | Control.Body[5]};
                const std::uint16_t ClientPublicPort = static_cast<std::uint16_t>(
                    (std::uint16_t{Control.Body[6]} << 8) | Control.Body[7]);
                std::vector<Address> Targets;
                if (ClientPort != 0 && Ctx.Remote.Value != 0)
                {
                    Targets.push_back(Address{Ctx.Remote, ClientPort});
                }
                if (ClientPublicPort != 0 && ClientPublicIp.Value != 0)
                {
                    Targets.push_back(Address{ClientPublicIp, ClientPublicPort});
                }
                Current->FastInputRecv->PunchToClient(std::move(Targets));
                co_await Wire->Write(Kind::Pong, {}, runtime::WireWait);
                continue;
            }
            if (Control.Kind == Kind::DisplayStreamRate && Control.Body.size() == 4)
            {
                const unsigned DisplayId = (unsigned{Control.Body[0]} << 8) | Control.Body[1];
                const unsigned TargetFps = (unsigned{Control.Body[2]} << 8) | Control.Body[3];
                if (DisplayId == 0 || DisplayId == Screen.Id)
                {
                    if (Ctx.Endpoint)
                    {
                        Ctx.Endpoint->SetThrottleFps(TargetFps);
                    }
                }
                else if (auto Found = Ctx.Streams.find(DisplayId);
                    Found != Ctx.Streams.end() && Found->second.Endpoint)
                {
                    Found->second.Endpoint->SetThrottleFps(TargetFps);
                }
                co_await Wire->Write(Kind::Pong, {}, runtime::WireWait);
                continue;
            }
            if (Control.Kind == Kind::StreamPerfControl && Control.Body.size() == 1)
            {
                const bool FullFps = (Control.Body[0] & 0x01u) != 0;
                const bool FullBitrate = (Control.Body[0] & 0x02u) != 0;
                Current->Info.FullFps = FullFps;
                Current->Info.FullBitrate = FullBitrate;
                if (Ctx.Endpoint)
                {
                    Ctx.Endpoint->SetStreamPerformance(FullFps, FullBitrate);
                }
                for (auto& [Id, Stream] : Ctx.Streams)
                {
                    static_cast<void>(Id);
                    if (Stream.Endpoint)
                    {
                        Stream.Endpoint->SetStreamPerformance(FullFps, FullBitrate);
                    }
                }
                co_await Wire->Write(Kind::Pong, {}, runtime::WireWait);
                continue;
            }
            if (Control.Kind == Kind::VoiceUplink && !Control.Body.empty())
            {
                if (!Current->VoiceRouter)
                {
                    Current->VoiceRouter = std::make_unique<VoiceOutputRouter>();
                }
                Current->VoiceRouter->PushEncodedFrame(Control.Body);
                if (Current->Info.VoiceOutputDevice.empty())
                {
                    Current->Info.VoiceOutputDevice =
                        Current->VoiceRouter->ActiveOutput().DeviceName;
                }
                continue;
            }
            if (Control.Kind == Kind::SendSas && Control.Body.empty() && Current->Info.SasAvailable)
            {
                const auto Now = Clock::now();
                if (!LocalInteraction && (Current->LastSas == Clock::time_point{} ||
                        Now - Current->LastSas >= std::chrono::seconds(2)))
                {
                    Current->LastSas = Now;
                    Options.SendSas();
                }
                continue;
            }
            if (Control.Kind == Kind::DisplayControl && Ctx.Workspace && Ctx.Request.ListDisplays)
            {
                if (!(co_await HandleHostDisplayControl(Ctx, Control)))
                {
                    break;
                }
                continue;
            }
            if (Control.Kind == Kind::SelectDisplay && Control.Body.size() == 2 && Ctx.Workspace &&
                Ctx.Request.ListDisplays)
            {
                co_await HandleHostSelectDisplay(Ctx, Control);
                continue;
            }
            if (Ctx.ScreenModesSupported && Control.Kind == Kind::ScreenModes &&
                (Control.Body.empty() || Control.Body.size() == 2))
            {
                co_await HandleHostScreenModes(Ctx, Control);
                continue;
            }
            if ((Ctx.ScreenModesSupported ||
                    (!Options.TestPattern && Ctx.PeerPorts == media::LanPorts::SystemAssigned)) &&
                (Control.Kind == Kind::ScreenScaleGet || Control.Kind == Kind::ScreenScaleSet))
            {
                co_await HandleHostScreenScale(Ctx, Control);
                continue;
            }
            if (Ctx.ScreenModesSupported && Control.Kind == Kind::ScreenModeSet &&
                Ctx.DisplayRestart && (Control.Body.size() == 4 || Control.Body.size() == 6))
            {
                if (!(co_await HandleHostScreenModeSet(Ctx, Control)))
                {
                    break;
                }
                continue;
            }
            if (Control.Kind == Kind::SourceInfo && Wire->NativeSession())
            {
                Bytes Reply;
                if (Control.Body.empty())
                {
                    Reply = SourceReply(Screen, true);
                }
                else if (Ctx.Request.ListDisplays)
                {
                    const auto Displays = SessionDisplays(Lease);
                    const auto Target =
                        std::ranges::find(Displays, ReadDisplayId(Control.Body), &DisplayInfo::Id);
                    if (Target != Displays.end())
                    {
                        Reply = SourceReply(*Target, true);
                    }
                }
                co_await Wire->Write(Kind::SourceInfoReply, std::move(Reply), runtime::WireWait);
                continue;
            }
            if (Wire->NativeSession() && Ctx.Request.ListDisplays &&
                Control.Kind == Kind::DisplayStreamOpen)
            {
                co_await HostDisplayStream(Current, Lease, ReadAdvancedConnect(Control.Body, true),
                    Ctx.Local, Ctx.Remote, Ctx.Ice, Ctx.Streams);
                continue;
            }
            if (Wire->NativeSession() && Ctx.Request.ListDisplays &&
                Control.Kind == Kind::DisplayStreamClose)
            {
                const auto Id = ReadDisplayId(Control.Body);
                if (const auto Stream = Ctx.Streams.find(Id); Stream != Ctx.Streams.end())
                {
                    Current->Permit->RemoveDisplay(Id);
                    co_await runtime::CloseEndpoint(
                        Stream->second.Endpoint, static_cast<bool>(Ctx.Bridge));
                    Ctx.Streams.erase(Stream);
                }
                continue;
            }
            for (auto Stream = Ctx.Streams.begin(); Stream != Ctx.Streams.end();)
            {
                const auto PrevBounds = Stream->second.Display.Bounds;
                bool Available = Options.TestPattern ||
                    runtime::RefreshCaptureDisplay(Stream->second.Display, Options.TestHdr);
                if (Available && Stream->second.Display.Bounds != PrevBounds)
                {
                    Current->Permit->SetDisplay(Stream->first, Stream->second.Display.Bounds);
                }
                try
                {
                    if (Available)
                    {
                        Stream->second.Endpoint->Poll();
                    }
                }
                catch (const std::exception&)
                {
                    Available = false;
                }
                if (Available)
                {
                    ++Stream;
                }
                else
                {
                    Current->Permit->RemoveDisplay(Stream->first);
                    co_await runtime::CloseEndpoint(
                        Stream->second.Endpoint, static_cast<bool>(Ctx.Bridge));
                    Stream = Ctx.Streams.erase(Stream);
                }
            }
            if (Control.Kind == Kind::VideoFormat && Ctx.LiveVideo)
            {
                auto Format = ReadVideoFormat(Control.Body, Ctx.Capture.Codec);
                auto Requested = Ctx.Capture;
                Requested.MaxWidth = Format.Width;
                Requested.MaxHeight = Format.Height;
                Requested.Fps = Format.Fps;
                if (runtime::CheckVideoSource(Requested, Screen) ||
                    (Screen.IsVirtual && Requested.Fps > Screen.Refresh + 2u))
                {
                    // 若当前虚拟屏刷新率低于主控端新请求的帧率，返回空应答触发平滑重建以按新刷新率升级虚拟屏。
                    co_await Wire->Write(Kind::VideoFormatReply, {}, runtime::WireWait);
                    continue;
                }
                const auto Delay = std::chrono::ceil<std::chrono::milliseconds>(
                    LastVideoChange + std::chrono::milliseconds(500) - Clock::now());
                if (Delay > std::chrono::milliseconds(0))
                {
                    co_await runtime::Pause(Delay);
                }
                if (!Wire->Open() || Current->Stopped || Closing)
                {
                    break;
                }
                LastVideoChange = Clock::now();
                Current->Info.Requested.Fps = Requested.Fps;
                Format = FitStreamToSource(
                    Format, Current->Info.SourceWidth, Current->Info.SourceHeight);
                if (Screen.Refresh >= 15)
                {
                    Format.Fps = std::min(Format.Fps, Screen.Refresh);
                }
                Format.Kbps = std::min(Format.Kbps, Ctx.EncoderLimit);
                Bytes Reply;
                if (Format.Width >= 64 && Format.Height >= 64 &&
                    Ctx.Endpoint->ChangeVideoFormat(Format))
                {
                    Current->Info.TargetFps = Format.Fps;
                    Current->Info.TargetKbps = Format.Kbps;
                    Reply = MakeVideoFormat(Format, Ctx.Capture.Codec);
                    Update();
                }
                co_await Wire->Write(Kind::VideoFormatReply, std::move(Reply), runtime::WireWait);
                continue;
            }
            if (Control.Kind == Kind::VideoProbe && Ctx.Extended)
            {
                const auto Probe = ReadAdvancedConnect(Control.Body,
                    !Control.Body.empty() && Control.Body.front() == 2 && Ctx.Workspace);
                if (Probe.Resume || Probe.Route != Ctx.Request.Route || Probe.Audio ||
                    Probe.Clipboard || Probe.Files)
                {
                    throw ProtocolError("invalid video capability request");
                }
                const auto& Proposed = Probe.Quality;
                auto Source = Screen;
                std::optional<Rejection> Issue;
                if (Probe.Display && Probe.Display != Screen.Id)
                {
                    const auto Available = SessionDisplays(Lease);
                    const auto Target =
                        std::ranges::find(Available, Probe.Display, &DisplayInfo::Id);
                    if (Target == Available.end())
                    {
                        Issue = Rejection::Monitor;
                    }
                    else
                    {
                        Source = *Target;
                    }
                }
                if (!Issue && !Proposed.VirtualDisplay)
                {
                    Issue = runtime::CheckVideoSource(Proposed, Source);
                }
                if (Proposed.VirtualDisplay &&
                    (!Options.AllowVirtualDisplay || !VirtualDisplayAvailable()))
                {
                    Issue = Rejection::VirtualDisplay;
                }
                else if (!Issue)
                {
                    const auto Candidate = Proposed.VirtualDisplay
                        ? Proposed
                        : runtime::FitVideoConfigToSource(Proposed,
                              static_cast<unsigned>(Source.Bounds.Width),
                              static_cast<unsigned>(Source.Bounds.Height), Source.Refresh);
                    if (!media::SupportsVideoFormat(true, Candidate, Options.PreferUnifiedNvenc) &&
                        !media::SupportsVideoFormat(true, Candidate))
                    {
                        Issue = Rejection::Codec;
                    }
                }
                Bytes Reply;
                if (Issue)
                {
                    Reply.push_back(static_cast<std::uint8_t>(*Issue));
                }
                co_await Wire->Write(Kind::VideoProbeReply, std::move(Reply), runtime::WireWait);
                continue;
            }
            if (Control.Kind != Kind::Ping || !Control.Body.empty())
            {
                throw ProtocolError("unexpected control message");
            }
            const auto Stats = Ctx.Endpoint->ReadStats();
            const auto Now = Clock::now();
            if (Now - Stamp >= runtime::MinimumStatsInterval)
            {
                const auto Seconds = std::chrono::duration<double>(Now - Stamp).count();
                const double WindowSendFps =
                    static_cast<double>(Stats.Frames - Previous.Frames) / Seconds;
                Current->Info.SendFps = (Stats.Frames > Previous.Frames && Stats.ActiveFps > 0.5)
                    ? std::max(WindowSendFps, Stats.ActiveFps)
                    : WindowSendFps;
                Current->Info.Capture.Fps =
                    static_cast<double>(Stats.CaptureFrames - Previous.CaptureFrames) / Seconds;
                Current->Info.BitrateKbps =
                    static_cast<double>(Stats.RtpBytes - Previous.RtpBytes) / Seconds * 0.008;
                Previous = Stats;
                Stamp = Now;
            }
            Current->Info.Capture.Width = Stats.CaptureWidth;
            Current->Info.Capture.Height = Stats.CaptureHeight;
            Current->Info.Capture.Frames = Stats.CaptureFrames;
            Current->Info.Video = Stats;
            Current->Info.TargetKbps = Stats.TargetKbps;
            Current->Info.AvailableKbps = Stats.AvailableKbps;
            PaceFiles(*Current);
            const auto InputState = Current->Permit->ReadStatus();
            Current->Info.InputBlocked = InputState.Blocked;
            Current->Info.InputCovered = InputState.Covered;
            Current->Info.InputPaused = InputState.Paused;
            Current->Info.InputIntegrityBlocked = InputState.IntegrityBlocked;
            Current->Info.ManagedReceiverInput = Options.ManagedReceiver;
            Current->Info.InputMoves = InputState.Moves;
            Current->Info.InputButtons = InputState.Buttons;
            Update();
            auto Reply = runtime::Totals(Stats, Ctx.TotalCount);
            if (Ctx.AcceptedFiles)
            {
                Reply.push_back(
                    Current->Files && Current->Files->Progress().Phase == FilePhase::Queued ? 1 : 0);
            }
            if (Ctx.InputStatus)
            {
                unsigned Flags = (InputState.Covered ? 1u : 0u) | (InputState.Paused ? 2u : 0u) |
                    (InputState.Blocked ? 4u : 0u);
                if (Ctx.InputPermission)
                {
                    if (InputState.IntegrityBlocked)
                    {
                        Flags |= runtime::InputIntegrityBlockedFlag;
                    }
                    if (Options.ManagedReceiver)
                    {
                        Flags |= runtime::ManagedReceiverInputFlag;
                    }
                }
                Reply.push_back(
                    static_cast<std::uint8_t>(Wire->ExtendedSession() ? Flags : Flags & 1u));
            }
            co_await Wire->Write(Kind::Pong, std::move(Reply), runtime::WireWait);
        }
    }
} // namespace lr::windows
