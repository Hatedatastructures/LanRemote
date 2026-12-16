#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Display.hpp>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <memory>
#include <string>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::ViewFiles(std::shared_ptr<runtime::Session> Current,
        std::shared_ptr<FileLink> FileChannel, Address TargetAddress, IPv4 Local, Digest Token)
        -> asio::awaitable<void>
    {
        while (!Closing && !Current->Stopped && Current->Files == FileChannel)
        {
            auto Channel = std::make_shared<ControlChannel>(Io.get_executor(), Client, false);
            Current->FileDial = Channel;
            try
            {
                if (Current->HubTicket)
                {
                    co_await OpenWorkspaceTunnel(
                        Channel, "FILE " + Hex(*Current->HubTicket), Current->Peer);
                }
                else if (Current->Info.SignalingViaHub)
                {
                    co_await OpenHubTunnel(
                        Channel, Local, "DIAL " + Hex(Current->Peer) + " file");
                }
                else
                {
                    co_await Channel->Connect(Local, TargetAddress, runtime::WireWait);
                }
                co_await Channel->Handshake(
                    [PeerFp = Current->Peer](const Digest& Id) { return Id == PeerFp; },
                    runtime::WireWait);
                co_await Channel->Write(
                    Kind::FileLink, Bytes(Token.begin(), Token.end()), runtime::WireWait);
                const auto Reply = co_await Channel->Read(runtime::WireWait);
                if (Reply.Kind == Kind::FileLink && Reply.Body.empty() &&
                    Current->Files == FileChannel && !Current->Stopped)
                {
                    co_await FileChannel->Run(Channel, false);
                }
            }
            catch (const std::exception&)
            {
            }
            Channel->Close();
            if (Current->FileDial == Channel)
            {
                Current->FileDial.reset();
            }
            if (Current->Files != FileChannel || Current->Stopped || Closing ||
                (!Current->HubTicket && !Trust.Find(Current->Peer)))
            {
                co_return;
            }
            co_await runtime::Pause(std::chrono::seconds(1));
        }
    }

    auto DesktopService::State::ViewDisplayStream(runtime::Session& Main, unsigned Id, void* Window,
        VideoConfig Video, IPv4 Local, IPv4 Remote, const media::IceConfig& Ice,
        std::function<void()> OnFrameActivity)
        -> asio::awaitable<runtime::DisplayStream>
    {
        const auto& Wire = Main.Wire;
        const bool HdrSink = Options.TestHdr ||
            (Window && Video.Color != VideoColor::Sdr &&
                ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(MonitorFromWindow(
                                    static_cast<HWND>(Window), MONITOR_DEFAULTTONEAREST)))
                    .Hdr);
        Video = VideoForWire(Video);
        Video.NetworkKbps = Main.QualityPolicy.AdaptBitrate
            ? (Video.NetworkKbps ? Video.NetworkKbps : MaxNetworkKbps)
            : 0;
        Video.JitterMs = runtime::MediaJitter(
            Video.JitterMs, Ice.Route, Main.Info.LocalQualityPath, Main.QualityPolicy, Video.Chroma);
        const ConnectRequest Request{Video, {}, Ice.Route, HdrSink, false, false, true, Id};
        co_await Wire->Write(
            Kind::DisplayStreamOpen, MakeAdvancedConnect(Request, true), runtime::WireWait);
        auto PreparedDevice = media::PrepareReceiverDevice(Video);
        const auto Reply =
            co_await Wire->Read(runtime::DisplayCaptureWait + runtime::SetupWait + runtime::WireWait);
        if (Reply.Kind == Kind::Close)
        {
            throw runtime::PeerClosed{};
        }
        runtime::CheckReject(Reply);
        if (Reply.Kind != Kind::AcceptedWorkspace)
        {
            throw ProtocolError("invalid additional display response");
        }
        const auto AcceptedInfo = ReadAdvancedAccepted(Reply.Body, Video.Codec, true);
        if (AcceptedInfo.Display != Id || AcceptedInfo.Displays.size() != 1 ||
            AcceptedInfo.Clipboard || AcceptedInfo.Audio || AcceptedInfo.Files ||
            AcceptedInfo.Width > Video.MaxWidth || AcceptedInfo.Height > Video.MaxHeight ||
            AcceptedInfo.Fps > Video.Fps || AcceptedInfo.Kbps > Video.Kbps ||
            (Video.NetworkKbps && AcceptedInfo.EncoderLimitKbps > Video.NetworkKbps) ||
            (AcceptedInfo.Color == VideoColor::Hdr10 && (!HdrSink || Video.Color == VideoColor::Sdr)))
        {
            throw ProtocolError("invalid additional display configuration");
        }
        const auto Offer = co_await Wire->Read(runtime::SetupWait);
        if (Offer.Kind != Kind::Offer)
        {
            throw ProtocolError("expected additional display offer");
        }
        auto OfferSdp = String(Offer.Body);
        std::uint16_t DirectHostPort = 0;
        Digest DirectKey{};
        const bool UseDirectVideo =
            runtime::StripDirectVideoOffer(OfferSdp, DirectHostPort, DirectKey);
        Video.MaxWidth = AcceptedInfo.Width;
        Video.MaxHeight = AcceptedInfo.Height;
        Video.Fps = AcceptedInfo.Fps;
        Video.Kbps = AcceptedInfo.Kbps;
        Video.Color = AcceptedInfo.Color;
        runtime::DisplayStream Stream;
        runtime::Session Mapping;
        Mapping.Info.Route = Ice.Route;
        std::exception_ptr Failure;
        try
        {
            media::Options ViewSetup{false, Video, Local, Remote, Window, 0, false, {}, {}, Ice,
                AcceptedInfo.EncoderLimitKbps, true, HdrSink};
            ViewSetup.PreparedDevice = std::move(PreparedDevice);
            if (UseDirectVideo)
            {
                ViewSetup.DirectLanKey = DirectKey;
                ViewSetup.DirectLanPeer = Address{Remote, DirectHostPort};
            }
            if (OnFrameActivity)
            {
                ViewSetup.OnFrameActivity = std::move(OnFrameActivity);
            }
            Stream.Endpoint = std::make_unique<media::Endpoint>(std::move(ViewSetup));
            Stream.Endpoint->Start();
            Stream.Endpoint->SetRemote(OfferSdp);
            auto Answer = co_await LocalSdp(*Stream.Endpoint, Wire, Mapping, Local);
            if (const auto LocalDirectPort = Stream.Endpoint->DirectLanLocalPort())
            {
                Answer += std::string(runtime::DirectVideoAnswerPrefix) +
                    std::to_string(*LocalDirectPort) + "\r\n";
            }
            co_await Wire->Write(Kind::Answer, ToBytes(Answer), runtime::WireWait);
            co_await WaitForMedia(*Stream.Endpoint, Wire, true);
        }
        catch (const std::exception&)
        {
            Failure = std::current_exception();
        }
        if (Failure)
        {
            if (Wire->Open())
            {
                co_await Wire->Write(Kind::DisplayStreamClose, MakeDisplayId(Id), runtime::WireWait);
            }
            co_await runtime::CloseEndpoint(Stream.Endpoint, Ice.Route == MediaRoute::TurnTls);
            std::rethrow_exception(Failure);
        }
        Stream.Lease = std::move(Mapping.PortLease);
        Stream.RenderWindow = Window;
        co_return Stream;
    }

    auto DesktopService::State::ConfirmDisplayStreamClosed(runtime::Session& Main, unsigned Id)
        -> void
    {
        auto& Closed = Main.Info.ClosedDisplayStreams;
        if (std::ranges::find(Closed, Id) == Closed.end())
        {
            Closed.push_back(Id);
        }
    }

    auto DesktopService::State::RemoveClosedDisplayStreams(runtime::Session& Main)
        -> void
    {
        std::erase_if(Main.Info.DisplayStreams,
            [&](const DisplayStreamInfo& Item)
            {
                if (Main.DisplaySurfaces.contains(Item.Id))
                {
                    return false;
                }
                ConfirmDisplayStreamClosed(Main, Item.Id);
                return true;
            });
    }

    auto DesktopService::State::PollDisplayStreams(runtime::Session& Main,
        std::map<unsigned, runtime::DisplayStream>& Streams, bool Refresh)
        -> asio::awaitable<void>
    {
        for (auto Stream = Streams.begin(); Stream != Streams.end();)
        {
            const auto Id = Stream->first;
            const auto& Endpoint = Stream->second.Endpoint;
            const auto Info =
                std::ranges::find(Main.Info.DisplayStreams, Id, &DisplayStreamInfo::Id);
            const auto SurfaceIt = Main.DisplaySurfaces.find(Id);
            const bool SurfaceMissing = SurfaceIt == Main.DisplaySurfaces.end();
            const bool SurfaceChanged =
                !SurfaceMissing && Stream->second.RenderWindow != SurfaceIt->second;
            bool Close = Refresh || SurfaceMissing || SurfaceChanged;
            if (!Close)
            {
                try
                {
                    Endpoint->Poll();
                    if (Endpoint->Connected() && Endpoint->DataReady())
                    {
                        Stream->second.Interrupted.reset();
                        Info->Video = Endpoint->ReadStats();
                    }
                    else
                    {
                        const auto Now = Clock::now();
                        if (!Stream->second.Interrupted)
                        {
                            Stream->second.Interrupted = Now;
                        }
                        Close = Now - *Stream->second.Interrupted > runtime::HostMediaRecoveryWait;
                    }
                }
                catch (const std::exception&)
                {
                    Close = true;
                }
                if (Close)
                {
                    Info->Error = "副屏串流中断，可重新连接。";
                }
            }
            if (Close)
            {
                Main.DisplayEndpoints.erase(Id);
                Info->Video = {};
                co_await Main.Wire->Write(
                    Kind::DisplayStreamClose, MakeDisplayId(Id), runtime::WireWait);
                co_await runtime::CloseEndpoint(
                    Stream->second.Endpoint, Main.Info.Route == MediaRoute::TurnTls);
                Stream = Streams.erase(Stream);
            }
            else
            {
                ++Stream;
            }
        }
        RemoveClosedDisplayStreams(Main);
    }

    auto DesktopService::State::ServiceViewerDisplayStreams(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt)
        -> asio::awaitable<void>
    {
        auto& Current = Loop.ActiveSession;
        const bool Refresh = std::exchange(Current->RefreshDisplayStreams, false);
        co_await PollDisplayStreams(*Current, Attempt.Streams, Refresh);
        const auto Pending = std::ranges::find_if(Current->Info.DisplayStreams,
            [&](const DisplayStreamInfo& Item)
            { return Item.Error.empty() && !Attempt.Streams.contains(Item.Id); });
        if (Pending != Current->Info.DisplayStreams.end())
        {
            // UI commands can arrive during setup and change the state vector.
            const auto Id = Pending->Id;
            const auto Render = Current->DisplaySurfaces.at(Id);
            std::string Failure;
            try
            {
                const auto Next = co_await ResolveViewerDisplayQuality(
                    Loop, Attempt, Current->Info.ConfiguredVideo, Current->QualityPolicy, Id);
                auto Stream = co_await ViewDisplayStream(*Current, Id, Render, Next, Attempt.Local,
                    Loop.TargetAddress.Ip, Attempt.Ice, Attempt.MakeFrameActivityWake());
                auto* RawEndpoint = Stream.Endpoint.get();
                Attempt.Streams.emplace(Id, std::move(Stream));
                Current->DisplayEndpoints[Id] = RawEndpoint;
            }
            catch (const ProtocolError&)
            {
                throw;
            }
            catch (const runtime::Denied& Ex)
            {
                Failure = "被控端无法打开这块屏幕 (code=" +
                    std::to_string(static_cast<int>(Ex.Reason)) + ")。";
            }
            catch (const std::exception&)
            {
                Failure = "副屏未收到可呈现的画面。";
            }
            if (const auto Result =
                    std::ranges::find(Current->Info.DisplayStreams, Id, &DisplayStreamInfo::Id);
                Result != Current->Info.DisplayStreams.end())
            {
                Result->Error = std::move(Failure);
                if (Attempt.Streams.contains(Id))
                {
                    Result->Video = Attempt.Streams.at(Id).Endpoint->ReadStats();
                }
            }
            co_await PollDisplayStreams(*Current, Attempt.Streams, false);
        }
        Update();
    }

    auto DesktopService::State::HandleViewerDisplayCommand(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, DisplayCommand Command, bool& RestartVideo)
        -> asio::awaitable<void>
    {
        auto& Current = Loop.ActiveSession;
        const auto Started = Clock::now();
        co_await Attempt.Wire->Write(
            Kind::DisplayControl, MakeDisplayCommand(Command), runtime::WireWait);
        const auto DisplayReply = co_await Attempt.Wire->Read(Command.Action == DisplayAction::List
                ? runtime::WireWait
                : runtime::SetupWait + runtime::WireWait);
        if (DisplayReply.Kind == Kind::Close)
        {
            throw runtime::PeerClosed{};
        }
        runtime::CheckReject(DisplayReply);
        RestartVideo = Attempt.DisplayRestart && Command.Action != DisplayAction::List &&
            DisplayReply.Kind == Kind::DisplayControlRestart;
        if (!RestartVideo && DisplayReply.Kind != Kind::DisplayControlReply)
        {
            throw ProtocolError("invalid display control reply");
        }
        auto Inventory = ReadDisplayInventory(DisplayReply.Body);
        if (Command.Action == DisplayAction::Create &&
            (Inventory.Status == DisplayStatus::Available ||
                Inventory.Status == DisplayStatus::ModeRejected))
        {
            const auto Owned =
                std::ranges::find(Inventory.Modes, Inventory.OwnedId, &DisplayMode::Id);
            const bool RefreshMatches = Owned != Inventory.Modes.end() &&
                (Owned->Refresh == Command.Refresh ||
                    std::abs(static_cast<int>(Owned->Refresh) -
                             static_cast<int>(Command.Refresh)) <= 2);
            const bool Confirmed = Inventory.Status == DisplayStatus::Available &&
                Owned != Inventory.Modes.end() && Owned->Width == Command.Width &&
                Owned->Height == Command.Height && RefreshMatches;
            auto& Attempts = Current->Info.ExtensionAttempts;
            std::erase_if(Attempts,
                [&](const auto& Item)
                {
                    return Item.Mode.Width == Command.Width &&
                        Item.Mode.Height == Command.Height && Item.Mode.Refresh == Command.Refresh;
                });
            if (Attempts.size() >= 12)
            {
                Attempts.erase(Attempts.begin());
            }
            Attempts.push_back({Command, Confirmed});
            if (!Confirmed)
            {
                Inventory.Status = DisplayStatus::ModeRejected;
            }
        }
        if (Command.Action == DisplayAction::List && Loop.DisplayRestartFailure)
        {
            Inventory.Status = *Loop.DisplayRestartFailure;
            Loop.DisplayRestartFailure.reset();
        }
        else if (RestartVideo && Inventory.Status != DisplayStatus::Available)
        {
            Loop.DisplayRestartFailure = Inventory.Status;
        }
        const unsigned CreatedOwnedId = Command.Action == DisplayAction::Create &&
                Inventory.Status == DisplayStatus::Available
            ? Inventory.OwnedId
            : 0u;
        Current->Info.Displays = Inventory.Modes;
        Current->Info.DisplayDevices = std::move(Inventory);
        Current->Info.DisplayCommandPending = false;
        if (!RestartVideo && CreatedOwnedId && !Current->Info.DisplayStreamsSupported)
        {
            // 仅在不支持嵌入并行流时自动热切换主画面；支持嵌入并行流时保持主画面在原桌面，
            // 由控制端预热 OpenDisplayStream(CreatedOwnedId) 实现 0ms 瞬时并行任务切换，杜绝 code=13 冲突！
            Current->NextDisplay = CreatedOwnedId;
            Current->VideoChangeStarted = Started;
            Current->Info.VideoChangeMs.reset();
        }
        if (RestartVideo)
        {
            if (CreatedOwnedId)
            {
                Loop.SelectedDisplay = CreatedOwnedId;
            }
            else if (Command.Action == DisplayAction::Remove &&
                std::ranges::find(Current->Info.Displays, Current->Info.Display, &DisplayMode::Id) ==
                    Current->Info.Displays.end())
            {
                Loop.SelectedDisplay = 0;
                Current->Info.Display = 0;
            }
            else
            {
                Loop.SelectedDisplay = Current->Info.Display;
            }
            if (runtime::UsesSourceProfile(Current->QualityPolicy) && !Current->Info.Displays.empty())
            {
                const auto TargetMode = Loop.SelectedDisplay
                    ? std::ranges::find(
                          Current->Info.Displays, Loop.SelectedDisplay, &DisplayMode::Id)
                    : std::ranges::find_if(Current->Info.Displays,
                          [](const DisplayMode& D) { return D.Primary; });
                const auto& Picked = TargetMode != Current->Info.Displays.end()
                    ? *TargetMode
                    : Current->Info.Displays.front();
                if (Picked.Width >= 64 && Picked.Height >= 64)
                {
                    SourceCapabilities TargetSource{Picked.Width, Picked.Height, Picked.Refresh};
                    TargetSource.NativeH264 = true;
                    TargetSource.Av1 = Loop.StartupSource && Loop.StartupSource->Av1;
                    Loop.Quality = runtime::ResolveWindowQuality(Current->Info.ConfiguredVideo,
                        Current->QualityPolicy, TargetSource, Current->Info.LocalQualityPath, Loop.Window, Attempt.Local);
                    Loop.Adaptation.reset();
                }
            }
            Loop.Rollback = runtime::ViewerPreviousVideo{
                Loop.Quality, Current->QualityPolicy, Loop.SelectedDisplay};
            Current->VideoChangeStarted = Started;
            Current->Info.VideoChangeMs.reset();
            Current->Info.VideoTransition =
                CreatedOwnedId ? "正在切换至新建扩展桌面…" : "正在恢复主显示器画面…";
        }
        Update();
    }
} // namespace lr::windows
