#include "Runtime/State.hpp"

#include <LanRemote/Core/AsyncRuntime.hpp>

#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace lr::windows
{
    auto DesktopService::State::HandleViewerScreenOptionsAndSize(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, bool Recovering, bool& RestartVideo)
        -> asio::awaitable<void>
    {
        auto& Current = Loop.ActiveSession;
        auto& Wire = Attempt.Wire;
        if (!Recovering && std::exchange(Attempt.LoadScreenModes, false))
        {
            co_await Wire->Write(Kind::ScreenModes, {}, runtime::WireWait);
            const auto ModeReply = co_await Wire->Read(runtime::WireWait);
            if (ModeReply.Kind == Kind::Close)
            {
                throw runtime::PeerClosed{};
            }
            if (ModeReply.Kind != Kind::ScreenModesReply)
            {
                throw ProtocolError("invalid physical screen modes reply");
            }
            if (!ModeReply.Body.empty())
            {
                const auto Parsed = ReadScreenModes(ModeReply.Body);
                Current->Info.ScreenModeOptions = Parsed;
                if (Current->Info.Display)
                {
                    Current->Info.DisplayScreenModes[Current->Info.Display] = Parsed;
                }
            }
            Update();
        }
        if (!Recovering && Current->NextScreenOptionsDisplay)
        {
            const unsigned QueryId = *std::exchange(Current->NextScreenOptionsDisplay, std::nullopt);
            const Bytes QueryBody =
                (QueryId && QueryId != Current->Info.Display) ? MakeDisplayId(QueryId) : Bytes{};
            if (Attempt.ScreenModesSupported)
            {
                co_await Wire->Write(Kind::ScreenModes, QueryBody, runtime::WireWait);
                const auto ModeReply = co_await Wire->Read(runtime::WireWait);
                if (ModeReply.Kind == Kind::Close)
                {
                    throw runtime::PeerClosed{};
                }
                if (ModeReply.Kind == Kind::ScreenModesReply && !ModeReply.Body.empty())
                {
                    const auto Parsed = ReadScreenModes(ModeReply.Body);
                    const unsigned Key = QueryId ? QueryId : Current->Info.Display;
                    if (Key)
                    {
                        Current->Info.DisplayScreenModes[Key] = Parsed;
                    }
                    if (!QueryId || QueryId == Current->Info.Display)
                    {
                        Current->Info.ScreenModeOptions = Parsed;
                    }
                }
            }
            if (Attempt.ScreenScalesSupported)
            {
                co_await Wire->Write(Kind::ScreenScaleGet, QueryBody, runtime::WireWait);
                const auto ScaleReply = co_await Wire->Read(runtime::WireWait);
                if (ScaleReply.Kind == Kind::Close)
                {
                    throw runtime::PeerClosed{};
                }
                if (ScaleReply.Kind == Kind::ScreenScaleReply && !ScaleReply.Body.empty())
                {
                    const auto Parsed = ReadScreenScales(ScaleReply.Body);
                    const unsigned Key = QueryId ? QueryId : Current->Info.Display;
                    if (Key)
                    {
                        Current->Info.DisplayScreenScales[Key] = Parsed;
                    }
                    if (!QueryId || QueryId == Current->Info.Display)
                    {
                        Current->Info.ScreenScaleOptions = Parsed;
                    }
                }
            }
            Update();
        }
        if (!Recovering && Attempt.ScreenScalesSupported &&
            (Attempt.LoadScreenScales || Current->NextScreenScale))
        {
            Attempt.LoadScreenScales = false;
            const auto ScaleReq = std::exchange(Current->NextScreenScale, std::nullopt);
            const unsigned ScaleDisp = ScaleReq ? ScaleReq->second : 0u;
            Bytes ReqBody;
            if (ScaleReq)
            {
                ReqBody = MakeDisplayId(ScaleReq->first);
                if (ScaleDisp && ScaleDisp != Current->Info.Display)
                {
                    const auto DispBytes = MakeDisplayId(ScaleDisp);
                    ReqBody.insert(ReqBody.end(), DispBytes.begin(), DispBytes.end());
                }
            }
            co_await Wire->Write(ScaleReq ? Kind::ScreenScaleSet : Kind::ScreenScaleGet,
                std::move(ReqBody), runtime::WireWait);
            const auto ScaleReply = co_await Wire->Read(runtime::WireWait);
            if (ScaleReply.Kind == Kind::Close)
            {
                throw runtime::PeerClosed{};
            }
            if (ScaleReply.Kind != Kind::ScreenScaleReply)
            {
                throw ProtocolError("unexpected screen scaling reply");
            }
            if (!ScaleReply.Body.empty())
            {
                const auto Parsed = ReadScreenScales(ScaleReply.Body);
                const unsigned Key = ScaleDisp ? ScaleDisp : Current->Info.Display;
                if (Key)
                {
                    Current->Info.DisplayScreenScales[Key] = Parsed;
                }
                if (!ScaleDisp || ScaleDisp == Current->Info.Display)
                {
                    Current->Info.ScreenScaleOptions = Parsed;
                }
            }
            else
            {
                if (!ScaleDisp || ScaleDisp == Current->Info.Display)
                {
                    Current->Info.ScreenScaleOptions.reset();
                }
                if (ScaleReq)
                {
                    Current->Info.QualityFallback = "未能调整被控端的屏幕缩放。";
                }
            }
            Update();
        }
        if (const auto SizeReq =
                Recovering ? std::nullopt : std::exchange(Current->NextScreenSize, std::nullopt))
        {
            const auto Size = SizeReq->first;
            const unsigned SizeDisp = SizeReq->second;
            Bytes ReqBody = MakeScreenSize(Size);
            if (SizeDisp && SizeDisp != Current->Info.Display)
            {
                const auto DispBytes = MakeDisplayId(SizeDisp);
                ReqBody.insert(ReqBody.end(), DispBytes.begin(), DispBytes.end());
            }
            co_await Wire->Write(Kind::ScreenModeSet, std::move(ReqBody), runtime::WireWait);
            const auto SizeReply =
                co_await Wire->Read(runtime::DisplayCaptureWait + runtime::WireWait);
            if (SizeReply.Kind == Kind::Close)
            {
                throw runtime::PeerClosed{};
            }
            if (SizeReply.Kind == Kind::DisplayControlReply && SizeDisp &&
                SizeDisp != Current->Info.Display)
            {
                // 并行副屏/独立窗口原地切换分辨率完成：主桌面零中断，仅重建该副屏流并刷新分辨率菜单
                auto Inventory = ReadDisplayInventory(SizeReply.Body);
                if (auto SIt = Attempt.Streams.find(SizeDisp); SIt != Attempt.Streams.end())
                {
                    Current->DisplayEndpoints.erase(SizeDisp);
                    co_await runtime::CloseEndpoint(
                        SIt->second.Endpoint, Attempt.Ice.Route == MediaRoute::TurnTls);
                    Attempt.Streams.erase(SIt);
                }
                Current->DisplaySurfaces.erase(SizeDisp);
                std::erase_if(Current->Info.DisplayStreams,
                    [SizeDisp](const DisplayStreamInfo& Item) { return Item.Id == SizeDisp; });
                if (std::ranges::find(Current->Info.ClosedDisplayStreams, SizeDisp) ==
                    Current->Info.ClosedDisplayStreams.end())
                {
                    Current->Info.ClosedDisplayStreams.push_back(SizeDisp);
                }
                Current->Info.DisplayScreenModes.erase(SizeDisp);
                Current->Info.DisplayScreenScales.erase(SizeDisp);
                Current->Info.Displays = Inventory.Modes;
                Current->Info.DisplayDevices = std::move(Inventory);
                FinishViewerVideoChange(Loop, true);
            }
            else if (SizeReply.Kind == Kind::ScreenModeRestart)
            {
                Loop.Rollback = runtime::ViewerPreviousVideo{
                    Loop.Quality, Current->QualityPolicy, Current->Info.Display};
                // PrimaryTakeover 切换虚拟屏或恢复实体屏会变更 Windows DisplayId（如 DISPLAY1 <-> DISPLAY2），
                // 设为 0 让被控端自动绑定新激活的主显示器，杜绝 Rejection::Monitor 断连。
                Loop.SelectedDisplay = 0;
                if (!SizeReply.Body.empty())
                {
                    const auto Source = ReadSourceCapabilities(SizeReply.Body, true);
                    auto Policy = Current->QualityPolicy;
                    Policy.SizeMode = VideoSizeMode::Source;
                    auto Video = Current->Info.ConfiguredVideo;
                    if (runtime::UsesSourceProfile(Policy))
                    {
                        Loop.Quality = runtime::ResolveSourceQuality(Video, Policy, Source,
                            Current->Info.LocalQualityPath,
                            runtime::LocalMonitorRefresh(Loop.Window),
                            runtime::LocalLinkSpeedKbps(Attempt.Local));
                    }
                    else
                    {
                        Loop.Quality = InitialSourceQuality(Video, Source, Video.Codec,
                            Current->Info.LocalQualityPath,
                            Source.NativeH264 && !Video.Software);
                        Video = Loop.Quality;
                    }
                    Current->QualityPolicy = Policy;
                    Loop.Rebuilding.emplace(Video, Policy);
                }
                else
                {
                    Loop.RestoreReason = "被控端未能切换分辨率，正在恢复画面。";
                }
                Loop.Adaptation.reset();
                RestartVideo = true;
            }
            else if (SizeReply.Kind == Kind::ScreenModesReply && SizeReply.Body.empty())
            {
                Current->Info.QualityFallback = "被控端未授权或不支持这个分辨率。";
                FinishViewerVideoChange(Loop, false);
            }
            else
            {
                throw ProtocolError("invalid physical screen mode result");
            }
            Update();
        }
    }

    auto DesktopService::State::HandleViewerFastInputAndTools(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, bool Recovering)
        -> asio::awaitable<bool>
    {
        auto& Current = Loop.ActiveSession;
        auto& Wire = Attempt.Wire;
        if (Current->Info.SasAvailable && std::exchange(Current->SasPending, false))
        {
            co_await Wire->Write(Kind::SendSas, {}, runtime::WireWait);
        }
        if (!Recovering && !Current->FastInputNegotiated && Attempt.OffersFastInput &&
            !Options.TestPattern)
        {
            Current->FastInputNegotiated = true;
            co_await Wire->Write(Kind::FastInputOffer, {}, runtime::WireWait);
            const auto OfferMsg = co_await Wire->Read(runtime::WireWait);
            if (OfferMsg.Kind == Kind::FastInputOffer && OfferMsg.Body.size() == 24)
            {
                media::FastInputOfferInfo FastOffer{};
                FastOffer.LocalPort = static_cast<std::uint16_t>(
                    (std::uint16_t{OfferMsg.Body[0]} << 8) | OfferMsg.Body[1]);
                for (std::size_t I = 0; I < 8; ++I)
                {
                    FastOffer.Key0 = (FastOffer.Key0 << 8) | OfferMsg.Body[2 + I];
                    FastOffer.Key1 = (FastOffer.Key1 << 8) | OfferMsg.Body[10 + I];
                }
                FastOffer.PublicIp = IPv4{(std::uint32_t{OfferMsg.Body[18]} << 24) |
                    (std::uint32_t{OfferMsg.Body[19]} << 16) |
                    (std::uint32_t{OfferMsg.Body[20]} << 8) | OfferMsg.Body[21]};
                FastOffer.PublicPort = static_cast<std::uint16_t>(
                    (std::uint16_t{OfferMsg.Body[22]} << 8) | OfferMsg.Body[23]);
                try
                {
                    std::vector<lr::Address> HostCands;
                    if (FastOffer.LocalPort != 0 && Loop.TargetAddress.Ip.Value != 0)
                    {
                        HostCands.push_back(lr::Address{Loop.TargetAddress.Ip, FastOffer.LocalPort});
                    }
                    auto Sender = std::make_shared<media::FastInputSender>(
                        AsyncRuntime::Shared().IoContext(), FastOffer, std::move(HostCands));
                    if (Options.CursorChanged)
                    {
                        Sender->SetCursorCallback(Options.CursorChanged);
                    }
                    const std::uint16_t LocalUdp = Sender->LocalPort();
                    Current->FastInputSend = Sender;
                    {
                        std::scoped_lock FastGuard(FastInputMutex);
                        FastInputActiveSender = Sender;
                        FastInputActiveGen = Current->Info.Generation;
                    }
                    Bytes ReadyBody(8, 0);
                    ReadyBody[0] = static_cast<std::uint8_t>(LocalUdp >> 8);
                    ReadyBody[1] = static_cast<std::uint8_t>(LocalUdp & 0xFFu);
                    co_await Wire->Write(
                        Kind::FastInputReady, std::move(ReadyBody), runtime::WireWait);
                    (void)co_await Wire->Read(runtime::WireWait);
                }
                catch (const std::exception&)
                {
                }
            }
        }
        if (Current->FastInputSend)
        {
            Current->Info.FastInputActive = Current->FastInputSend->Ready();
            Current->Info.InputRttMs = Current->FastInputSend->InputRttMs();
        }
        if (auto NextPrivacy =
                Recovering ? std::nullopt : std::exchange(Current->NextPrivacyBlank, std::nullopt))
        {
            Bytes Body{static_cast<std::uint8_t>(*NextPrivacy ? 0x01u : 0x00u)};
            co_await Wire->Write(Kind::PrivacyControl, std::move(Body), runtime::WireWait);
            const auto PrivacyReply = co_await Wire->Read(runtime::WireWait);
            if (PrivacyReply.Kind == Kind::PrivacyReply && !PrivacyReply.Body.empty())
            {
                Current->Info.PrivacyBlank = PrivacyReply.Body[0] != 0;
                Update();
            }
        }
        if (auto Clip =
                Recovering ? std::nullopt : std::exchange(Current->ClipboardRequest, std::nullopt))
        {
            co_await ExchangeClipboard(*Current, std::move(*Clip));
            if (!Wire->Open() || Current->Stopped)
            {
                co_return false;
            }
        }
        else if (!Recovering && Current->RichClipboardSupported)
        {
            co_await SyncRichClipboard(*Current, Loop.Window);
            if (!Wire->Open() || Current->Stopped)
            {
                co_return false;
            }
        }
        else if (auto Automatic =
                     Recovering ? std::nullopt : AutomaticClipboard(*Current, Loop.Window))
        {
            co_await ExchangeClipboard(*Current, std::move(*Automatic));
            if (!Wire->Open() || Current->Stopped)
            {
                co_return false;
            }
        }
        co_return true;
    }

    auto DesktopService::State::HandleViewerHeartbeat(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt)
        -> asio::awaitable<bool>
    {
        auto& Current = Loop.ActiveSession;
        auto& Wire = Attempt.Wire;
        const auto Ping = Clock::now();
        co_await Wire->Write(Kind::Ping, {}, runtime::WireWait);
        auto Response = co_await Wire->Read(runtime::WireWait);
        if (Response.Kind == Kind::Close)
        {
            throw runtime::PeerClosed{};
        }
        runtime::CheckReject(Response);
        if (Response.Kind != Kind::Pong)
        {
            throw ProtocolError("invalid heartbeat");
        }
        if (Attempt.InputStatus)
        {
            const unsigned MaxFlags = Attempt.InputPermission ? 31u
                : Wire->ExtendedSession()                     ? 7u
                                                              : 1u;
            if (Response.Body.size() !=
                    Attempt.TotalCount * 8 + (Attempt.Accepted.Files ? 2 : 1) ||
                Response.Body.back() > MaxFlags)
            {
                throw ProtocolError("invalid input status");
            }
            const auto Flags = Response.Body.back();
            Current->Info.InputCovered = (Flags & 1u) != 0;
            Current->Info.InputPaused = (Flags & 2u) != 0;
            Current->Info.InputBlocked = (Flags & 4u) != 0;
            if (Attempt.InputPermission)
            {
                Current->Info.InputIntegrityBlocked =
                    (Flags & runtime::InputIntegrityBlockedFlag) != 0;
                Current->Info.ManagedReceiverInput =
                    (Flags & runtime::ManagedReceiverInputFlag) != 0;
            }
            Response.Body.pop_back();
        }
        if (Attempt.Accepted.Files)
        {
            if (Response.Body.size() != Attempt.TotalCount * 8 + 1 || Response.Body.back() > 1)
            {
                throw ProtocolError("invalid file channel status");
            }
            if (Response.Body.back() && Current->Files)
            {
                Current->Files->PeerHasOffer();
            }
            Response.Body.pop_back();
        }
        const auto Remote = runtime::ReadTotals(Response.Body, Attempt.TotalCount);
        if (Attempt.CaptureStats)
        {
            const auto Width = static_cast<unsigned>(Remote[5] >> 32);
            const auto Height = static_cast<unsigned>(Remote[5]);
            if (Width > 65535 || Height > 65535 ||
                (Attempt.PreviousRemote && Remote[4] < (*Attempt.PreviousRemote)[4]))
            {
                throw ProtocolError("invalid capture statistics");
            }
            Current->Info.Capture.Width = Width;
            Current->Info.Capture.Height = Height;
            Current->Info.Capture.Frames = Remote[4];
        }
        if (Attempt.Extended)
        {
            if (Remote[2] < 500 || Remote[2] > Attempt.Accepted.EncoderLimitKbps ||
                Remote[3] > Attempt.Selected.NetworkKbps)
            {
                throw ProtocolError("invalid rate feedback");
            }
            Current->Info.TargetKbps = static_cast<unsigned>(Remote[2]);
            Current->Info.AvailableKbps = static_cast<unsigned>(Remote[3]);
            PaceFiles(*Current);
        }
        const auto Now = Clock::now();
        Current->Info.SignalingRttMs =
            std::chrono::duration<double, std::milli>(Now - Ping).count();
        const auto Stats = Attempt.Endpoint->ReadStats();
        const bool SampleReady = Now - Attempt.Stamp >= runtime::MinimumStatsInterval;
        if (SampleReady)
        {
            // The authenticated sender is producing new RTP while no packets or
            // decoded frames reach us. A genuinely static desktop clears this timer.
            const bool Missing = !Current->InputRecoverySince && Attempt.PreviousRemote &&
                Remote[1] > (*Attempt.PreviousRemote)[1] &&
                Remote[0] > (*Attempt.PreviousRemote)[0] &&
                Stats.RtpBytes == Attempt.Previous.RtpBytes &&
                Stats.Frames == Attempt.Previous.Frames;
            if (!Missing)
            {
                Attempt.MissingRtpSince.reset();
            }
            else if (!Attempt.MissingRtpSince)
            {
                Attempt.MissingRtpSince = Attempt.Stamp;
            }
            else if (Now - *Attempt.MissingRtpSince >= std::chrono::seconds(4))
            {
                Attempt.Endpoint->Send({InputKind::Release});
                co_await Wire->Write(Kind::Restart, {}, runtime::WireWait);
                Attempt.SentRestart = true;
                Status = "media packets stopped while the sender was active";
                Attempt.AdvanceRoute = Attempt.NextRoute;
                Attempt.Retry = true;
                co_return false;
            }
            const auto Seconds = std::chrono::duration<double>(Now - Attempt.Stamp).count();
            Current->Info.ReceiveFps = Stats.ActiveFps;
            Current->Info.BitrateKbps =
                static_cast<double>(Stats.RtpBytes - Attempt.Previous.RtpBytes) / Seconds * 0.008;
            if (Attempt.PreviousRemote && Remote[0] >= (*Attempt.PreviousRemote)[0])
            {
                Current->Info.SendFps =
                    static_cast<double>(Remote[0] - (*Attempt.PreviousRemote)[0]) / Seconds;
            }
            if (Attempt.CaptureStats && Attempt.PreviousRemote)
            {
                Current->Info.Capture.Fps =
                    static_cast<double>(Remote[4] - (*Attempt.PreviousRemote)[4]) / Seconds;
            }
            co_await HandleViewerAdaptiveSample(Loop, Attempt, Stats, Remote, Now);
        }
        Current->Info.Video = Stats;
        if (SampleReady || !Attempt.PreviousRemote)
        {
            Attempt.Previous = Stats;
            Attempt.PreviousRemote = Remote;
            Attempt.Stamp = Now;
        }
        Update();
        co_return true;
    }

    auto DesktopService::State::RunViewerControlLoop(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt)
        -> asio::awaitable<void>
    {
        auto& Current = Loop.ActiveSession;
        auto& Wire = Attempt.Wire;
        auto& QualityWake = Current->QualityWake.emplace(Io);
        Attempt.LoadScreenModes = Attempt.ScreenModesSupported && Attempt.DisplayRestart;
        Attempt.LoadScreenScales = Attempt.ScreenScalesSupported;
        Attempt.Stamp = Clock::now();
        Attempt.Previous = Attempt.Endpoint->ReadStats();
        Attempt.PreviousRemote.reset();
        Attempt.MissingRtpSince.reset();
        Attempt.RttFloor = -1.0;
        Attempt.MainStreamThrottled = false;
        auto NextPeriodicTick = Clock::now();
        while (!Closing && !Current->Stopped && Wire->Open())
        {
            Attempt.Endpoint->Poll();
            const bool LinkReady = Attempt.Endpoint->Connected() && Attempt.Endpoint->DataReady();
            if (!LinkReady)
            {
                BeginInputRecovery(*Current, runtime::MediaInterrupted);
            }
            if (const auto Since = Current->InputRecoverySince)
            {
                if (LinkReady &&
                    Attempt.Endpoint->Send({InputKind::Release}) == media::InputSendResult::Sent)
                {
                    Current->InputRecoverySince.reset();
                    Current->Info.MediaRecovering = false;
                    InputGeneration.store(Current->Info.Generation, std::memory_order_release);
                    if (Status == runtime::MediaInterrupted || Status == runtime::InputBackedUp)
                    {
                        Status.clear();
                    }
                    Update();
                }
                else if (Clock::now() - *Since >= runtime::InputRecoveryWait)
                {
                    Status =
                        LinkReady ? runtime::InputRecoveryTimeout : runtime::MediaRecoveryTimeout;
                    Attempt.SwitchOnWire = Attempt.KnowsVideoSwitch;
                    co_await Wire->Write(
                        Attempt.SwitchOnWire ? Kind::VideoSwitch : Kind::Restart, {},
                        runtime::WireWait);
                    Attempt.SentRestart = Attempt.Retry = true;
                    break;
                }
            }
            const bool Recovering = Current->InputRecoverySince.has_value();
            // 最高优先级快速通道：并行桌面标签前后台切换帧率与语音上行，绝不被后续低频轮询或副屏协商阻塞
            if (!Recovering && !Current->PendingDisplayRates.empty())
            {
                auto RawRates = std::exchange(Current->PendingDisplayRates, {});
                std::vector<std::pair<unsigned, unsigned>> Ordered;
                Ordered.reserve(RawRates.size());
                for (const auto& [DispId, TargetFps] : RawRates)
                {
                    auto It = std::ranges::find_if(Ordered,
                        [DispId](const auto& Item) { return Item.first == DispId; });
                    if (It != Ordered.end())
                    {
                        It->second = TargetFps;
                    }
                    else
                    {
                        Ordered.emplace_back(DispId, TargetFps);
                    }
                }
                std::stable_partition(Ordered.begin(), Ordered.end(),
                    [](const auto& Item) { return Item.second == 0 || Item.second >= 60; });
                for (const auto& [DispId, TargetFps] : Ordered)
                {
                    if (DispId == 0 || DispId == Current->Info.Display)
                    {
                        Attempt.MainStreamThrottled = TargetFps > 0 && TargetFps < 60;
                        if (!Attempt.MainStreamThrottled && Attempt.Endpoint)
                        {
                            Attempt.Endpoint->Expose();
                        }
                    }
                    else if (const auto It = Attempt.Streams.find(DispId);
                        It != Attempt.Streams.end() && It->second.Endpoint &&
                        (TargetFps == 0 || TargetFps >= 60))
                    {
                        It->second.Endpoint->Expose();
                    }
                    Bytes Body{
                        static_cast<std::uint8_t>(DispId >> 8),
                        static_cast<std::uint8_t>(DispId & 0xFFu),
                        static_cast<std::uint8_t>(TargetFps >> 8),
                        static_cast<std::uint8_t>(TargetFps & 0xFFu)};
                    co_await Wire->Write(
                        Kind::DisplayStreamRate, std::move(Body), runtime::WireWait);
                    (void)co_await Wire->Read(runtime::WireWait);
                }
            }
            if (!Recovering && Current->VoiceMic)
            {
                std::deque<Bytes> VoiceBatch;
                {
                    std::scoped_lock VGuard(Current->VoiceQueueMutex);
                    VoiceBatch.swap(Current->PendingVoiceFrames);
                }
                for (auto& Frame : VoiceBatch)
                {
                    co_await Wire->Write(Kind::VoiceUplink, std::move(Frame), runtime::WireWait);
                }
            }
            if (!Recovering && Current->NextStreamPerf)
            {
                const auto Flags = *std::exchange(Current->NextStreamPerf, std::nullopt);
                co_await Wire->Write(Kind::StreamPerfControl, Bytes{Flags}, runtime::WireWait);
                (void)co_await Wire->Read(runtime::WireWait);
            }
            const bool HasPendingStreamWork = Current->Info.DisplayStreamsSupported &&
                (Current->RefreshDisplayStreams ||
                    std::ranges::any_of(Current->Info.DisplayStreams,
                        [&](const DisplayStreamInfo& Item)
                        {
                            return (Item.Error.empty() && !Attempt.Streams.contains(Item.Id)) ||
                                !Current->DisplaySurfaces.contains(Item.Id);
                        }));
            const bool HasImmediateWork = Attempt.LoadScreenModes || Attempt.LoadScreenScales ||
                HasPendingStreamWork || Current->NextQuality.has_value() ||
                Current->NextDisplay.has_value() || Current->NextDisplayCommand.has_value() ||
                Current->NextScreenSize.has_value() || Current->NextScreenScale.has_value() ||
                Current->NextScreenOptionsDisplay.has_value() ||
                Current->NextPrivacyBlank.has_value() || Current->NextStreamPerf.has_value() ||
                Current->ClipboardRequest.has_value() ||
                ((Current->ResumePaste || Clock::now() < Current->CopyUntil) &&
                    Clock::now() >= Current->NextClipboardWake) ||
                Current->SasPending || (Attempt.OffersFastInput && !Current->FastInputNegotiated);
            const auto LoopNow = Clock::now();
            if (!HasImmediateWork && !Recovering && LoopNow < NextPeriodicTick)
            {
                const bool Urgent = Current->ResumePaste || LoopNow < Current->CopyUntil;
                QualityWake.expires_at(Urgent ? std::min(NextPeriodicTick, Current->NextClipboardWake)
                                             : NextPeriodicTick);
                boost::system::error_code Cancelled;
                co_await QualityWake.async_wait(
                    asio::redirect_error(asio::use_awaitable, Cancelled));
                continue;
            }
            NextPeriodicTick = LoopNow + std::chrono::milliseconds(250);
            bool RestartVideo = false;
            co_await HandleViewerScreenOptionsAndSize(Loop, Attempt, Recovering, RestartVideo);
            if (auto Command = Recovering || RestartVideo
                    ? std::nullopt
                    : std::exchange(Current->NextDisplayCommand, std::nullopt))
            {
                co_await HandleViewerDisplayCommand(Loop, Attempt, *Command, RestartVideo);
            }
            if (auto Pending = Recovering || RestartVideo
                    ? std::nullopt
                    : std::exchange(Current->NextQuality, std::nullopt))
            {
                co_await HandleViewerQualityChange(Loop, Attempt, *Pending, RestartVideo);
            }
            if (auto Next = Recovering || RestartVideo
                    ? std::nullopt
                    : std::exchange(Current->NextDisplay, std::nullopt))
            {
                co_await HandleViewerSelectDisplay(Loop, Attempt, *Next, RestartVideo);
            }
            if (!Recovering && !RestartVideo && Current->Info.DisplayStreamsSupported &&
                !Current->Info.DisplayStreams.empty())
            {
                co_await ServiceViewerDisplayStreams(Loop, Attempt);
            }
            if (RestartVideo || (Current->RenewRelayAt && Clock::now() >= *Current->RenewRelayAt))
            {
                Attempt.Endpoint->Send({InputKind::Release});
                if (!RestartVideo)
                {
                    Status = runtime::RelayRenewal;
                }
                if (Loop.Window)
                {
                    Current->Info.TransitionStill = Attempt.Endpoint->CopyVideoStill();
                    Update();
                }
                Attempt.SwitchOnWire = Attempt.KnowsVideoSwitch;
                co_await Wire->Write(
                    Attempt.SwitchOnWire ? Kind::VideoSwitch : Kind::Restart, {},
                    runtime::WireWait);
                Attempt.SentRestart = true;
                Attempt.Retry = true;
                break;
            }
            // 粘贴按键与剪贴板走不同通道。等待同一控制通道上的下一次 Pong，
            // 保证对端已经处理完此前的剪贴板提交，再让窗口继续发送按键。
            const bool Paste = Current->ResumePaste && !Current->ClipboardRequest;
            if (Paste || Clock::now() < Current->CopyUntil)
            {
                Current->NextClipboardWake = Clock::now() + std::chrono::milliseconds(45);
            }
            if (!(co_await HandleViewerFastInputAndTools(Loop, Attempt, Recovering)))
            {
                break;
            }
            if (!(co_await HandleViewerHeartbeat(Loop, Attempt)))
            {
                break;
            }
            if (Paste && Current->ResumePaste)
            {
                const bool Valid = !Current->Stopped && !Recovering && Current->Info.ClipboardSync &&
                    Clock::now() < Current->PasteDeadline && ClipboardForeground(Loop.Window);
                if (!Valid || !Current->RichClipboardSupported ||
                    Current->LastClipboardSeq == ClipboardSequence() || Clock::now() < Current->CopyUntil)
                {
                    auto Resume = std::exchange(Current->ResumePaste, {});
                    Resume(Valid);
                }
            }
            if (Current->InputRecoverySince ||
                (!Current->NextQuality && !Current->NextDisplay && !Current->NextDisplayCommand))
            {
                const bool Urgent = !Recovering && (Current->ResumePaste || Clock::now() < Current->CopyUntil);
                const auto Next = Clock::now() + std::chrono::milliseconds(Current->Info.ClipboardSync ? 250 : 500);
                QualityWake.expires_at(Urgent ? std::min(Current->NextClipboardWake, Next) : Next);
                boost::system::error_code Cancelled;
                co_await QualityWake.async_wait(
                    asio::redirect_error(asio::use_awaitable, Cancelled));
            }
        }
    }
} // namespace lr::windows
