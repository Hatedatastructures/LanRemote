#include "Runtime/State.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::CleanupViewerAttempt(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt)
        -> asio::awaitable<bool>
    {
        auto& Current = Loop.ActiveSession;
        if (Attempt.Bridge && Attempt.Bridge->CertificateRejected() && !Current->Stopped)
        {
            Status = "the TURN TLS certificate is invalid or changed";
            Attempt.Retry = false;
        }
        else if (Attempt.Bridge && Attempt.Bridge->DialFailure() != ProxyFailure::None &&
            !Current->Stopped)
        {
            Status = ProxyFailureText(Attempt.Bridge->DialFailure());
            Attempt.Retry = false;
        }
        if (Attempt.TelemetryAlive &&
            Attempt.TelemetryAlive->exchange(false, std::memory_order_acq_rel))
        {
            try
            {
                Attempt.TelemetryWake->cancel();
            }
            catch (...)
            {
            }
        }
        InputGeneration.store(0, std::memory_order_release);
        {
            std::scoped_lock FastGuard(FastInputMutex);
            if (FastInputActiveGen == Current->Info.Generation)
            {
                FastInputActiveSender.reset();
                FastInputActiveGen = 0;
            }
            if (LastFastMoveGen_ == Current->Info.Generation)
            {
                LastFastMove_.reset();
                LastFastMoveGen_ = 0;
            }
        }
        if (Current->FastInputSend)
        {
            Current->FastInputSend->Close();
            Current->FastInputSend.reset();
        }
        Current->FastInputNegotiated = false;
        Current->Info.FastInputActive = false;
        Current->Info.InputRttMs = -1;
        InputBackpressureSince.reset();
        Current->InputRecoverySince.reset();
        Current->Info.MediaRecovering = false;
        Current->QualityWake.reset();
        Current->NextDisplayCommand.reset();
        Current->NextScreenSize.reset();
        Current->NextScreenScale.reset();
        Current->NextScreenOptionsDisplay.reset();
        Current->Info.DisplayCommandPending = false;
        Current->Info.ManagedDisplays = false;
        Current->Info.DisplayStreamsSupported = false;
        Current->Info.ScreenModeOptions.reset();
        Current->Info.ScreenScaleOptions.reset();
        if (Current->CredentialRequest)
        {
            Current->CredentialRequest->Close();
        }
        Current->CredentialRequest.reset();
        Current->RenewRelayAt.reset();
        Current->Media = nullptr;
        Current->DisplayEndpoints.clear();
        StopFiles(*Current);
        Current->ClipboardRequest.reset();
        StopClipboardSync(*Current);
        Current->Info.ClipboardPending = false;
        Current->Info.ClipboardSupported = false;
        Current->Info.ClipboardResult.reset();
        Current->Info.AudioShared = false;
        // 主屏分辨率/格式过渡重连期间保留 Displays 列表，避免顶栏标签闪烁与独立副屏窗口被误关；
        // 新一轮 Accepted 抵达后原子替换为最新显示器清单。
        if (Current->Info.VideoTransition.empty())
        {
            Current->Info.Display = 0;
            Current->Info.Displays.clear();
        }
        Current->Info.DisplayDevices.reset();
        if (Current->PortLease)
        {
            Current->PortLease->Close();
        }
        Current->PortLease.reset();
        for (auto& [Id, Stream] : Attempt.Streams)
        {
            co_await runtime::CloseEndpoint(Stream.Endpoint, static_cast<bool>(Attempt.Bridge));
        }
        Attempt.Streams.clear();
        for (auto& Item : Current->Info.DisplayStreams)
        {
            Item.Video = {};
        }
        RemoveClosedDisplayStreams(*Current);
        co_await runtime::CloseMedia(Attempt.Endpoint, Attempt.Bridge);
        const bool RestoreOnWire = (!Loop.RestoreReason.empty() || Attempt.PresentationFailed) &&
            (Attempt.Reuse || Attempt.KnowsVideoSwitch);
        if ((Loop.WorkspaceRoute || Attempt.SwitchOnWire || RestoreOnWire) && Attempt.Retry &&
            Attempt.Authenticated && Attempt.Wire->Open() && !Current->Stopped && !Closing)
        {
            try
            {
                const auto RestartKind =
                    Attempt.SwitchOnWire || (!Loop.WorkspaceRoute && RestoreOnWire)
                    ? Kind::VideoSwitch
                    : Kind::Restart;
                if (!Attempt.ReceivedRejection || Attempt.SentRestart)
                {
                    if (!Attempt.SentRestart)
                    {
                        co_await Attempt.Wire->Write(RestartKind, {}, runtime::WireWait);
                    }
                    bool Acknowledged = false;
                    for (unsigned Count = 0; Count < 3; ++Count)
                    {
                        auto Ack = co_await Attempt.Wire->Read(
                            runtime::SetupWait + runtime::WireWait);
                        if (Ack.Kind == RestartKind && Ack.Body.empty())
                        {
                            Acknowledged = true;
                            break;
                        }
                        if (Ack.Kind != Kind::Offer && Ack.Kind != Kind::Reject)
                        {
                            break;
                        }
                    }
                    if (!Acknowledged)
                    {
                        throw ProtocolError("the peer did not acknowledge video restart");
                    }
                }
                Loop.CarriedWire = Attempt.Wire;
            }
            catch (const std::exception&)
            {
            }
        }
        if (!Loop.CarriedWire)
        {
            Loop.DisplayRestartFailure.reset();
            Current->Info.DisplayDevices.reset();
            Attempt.Wire->Close();
            Current->HubTicket.reset();
            if (Loop.WorkspaceRoute)
            {
                Current->MediaResume.reset();
            }
        }
        if (!Attempt.Retry || Current->Stopped || Closing || (Loop.Guest && !Loop.CarriedWire) ||
            (!Loop.WorkspaceRoute && !Loop.LanAccount && !Loop.TrustedLan &&
                !Trust.Find(Current->Peer)) ||
            (Loop.LanAccount && !AccountLanSecret_) ||
            (Loop.WorkspaceRoute && Loop.Origin == ConnectionOrigin::Account && !AccountAuth))
        {
            co_return false;
        }
        if (Loop.RetryUntil == Clock::time_point{})
        {
            Loop.RetryUntil = Clock::now() + runtime::RecoverWait;
        }
        if (Clock::now() >= Loop.RetryUntil)
        {
            co_return false;
        }
        if (Attempt.AdvanceRoute)
        {
            ++Loop.RouteIndex;
            Loop.Adaptation.reset();
        }
        Current->Machine.Restart();
        Current->Info.Phase = Phase::Reconnecting;
        Current->Ready = false;
        Current->Info.Video = {};
        Current->Info.ReceiveFps = Current->Info.SendFps = Current->Info.BitrateKbps = 0;
        Update();
        // Acknowledged switches are already on a live authenticated channel.
        if (!Loop.CarriedWire || !Attempt.SentRestart || !Attempt.SwitchOnWire)
        {
            co_await runtime::Pause(std::chrono::milliseconds(500));
        }
        co_return true;
    }

    auto DesktopService::State::ViewPeer(std::shared_ptr<runtime::Session> Current,
        Address TargetAddress, VideoConfig Quality, void* Window)
        -> asio::awaitable<void>
    {
        runtime::ViewerLoopState Loop;
        Loop.ActiveSession = Current;
        Loop.TargetAddress = TargetAddress;
        Loop.Window = Window;
        Loop.Origin = Current->Info.Origin;
        Loop.LanAccount = Current->LanAccountAuth;
        Loop.TrustedLan = Current->TrustedLanAuth;
        Loop.WorkspaceRoute = Loop.Origin != ConnectionOrigin::Paired && !Loop.LanAccount;
        Loop.Guest = Loop.Origin == ConnectionOrigin::Assistance;
        Current->Info.ConfiguredVideo = Quality;
        Current->Info.ConfiguredPolicy = Current->QualityPolicy;
        Loop.Quality = runtime::ViewerQuality(Quality, Current->QualityPolicy, Window);
        Loop.FollowSource = runtime::UsesSourceProfile(Current->QualityPolicy) &&
            !Loop.Quality.Software && !Loop.Quality.VirtualDisplay;
        Loop.Audio = !Loop.Guest && Options.ReceiveAudio && media::SupportsSystemAudio(false);
        Loop.Clipboard = !Loop.Guest && HasClipboard();
        Loop.Files = !Loop.Guest && Options.FileTransfer;
        Loop.Workspace = Loop.Clipboard || Loop.Audio || Options.ListDisplays || Loop.Files;
        Current->Info.AudioMuted = Options.MuteAudio;
        const auto* Trusted = Trust.Find(Current->Peer);
        const bool SavedHub = !Loop.WorkspaceRoute && Trusted && Trusted->HubCertificate &&
            Trusted->Address == TargetAddress &&
            (TargetAddress.Ip == Options.Internet.HubAddress || TargetAddress.Ip.IsPublicUnicast());
        if (SavedHub && (!UsingHub() || Trusted->HubCertificate != Options.Internet.HubCertificate))
        {
            Status = "the paired device requires its original self-hosted service";
            if (Active == Current)
            {
                Active.reset();
            }
            Update();
            co_return;
        }
        const bool HasLan = !Loop.WorkspaceRoute && !SavedHub && CanUseRoute(MediaRoute::Lan) &&
            Route(TargetAddress.Ip) && !Options.TestInternet;
        Loop.Hub = UsingHub();
        if (HasLan)
        {
            Loop.Routes.push_back(MediaRoute::Lan);
        }
        if (Loop.Hub || (!Loop.WorkspaceRoute && !HasLan && InternetAddress(TargetAddress.Ip)))
        {
            for (const auto Link : {MediaRoute::Internet, MediaRoute::TurnUdp, MediaRoute::TurnTls})
            {
                if (CanUseRoute(Link, Loop.Hub) &&
                    (!Options.TestInternet || Link >= Options.TestFirstRoute))
                {
                    Loop.Routes.push_back(Link);
                }
            }
        }
        if (Loop.Routes.empty() || TargetAddress.Port != Options.Control)
        {
            Status = "address not on an active LAN interface; Internet mode requires an authorized "
                     "public address";
            if (Active == Current)
            {
                Active.reset();
            }
            Update();
            co_return;
        }
        while (!Current->Stopped && !Closing)
        {
            runtime::ViewerAttemptContext Attempt;
            Attempt.Transport = Loop.Routes[Loop.RouteIndex];
            Attempt.Lan = Attempt.Transport == MediaRoute::Lan;
            Attempt.ViaHub = !Attempt.Lan && Loop.Hub;
            Attempt.NextRoute = Loop.RouteIndex + 1 < Loop.Routes.size();
            Attempt.Extended = Loop.Workspace || Attempt.Transport != MediaRoute::Lan ||
                UsesAdvancedVideo(Loop.Quality) || Current->QualityPolicy.AdaptBitrate;
            Current->Info.Requested = Loop.Quality;
            Current->Info.Capture = {};
            Current->Info.Route = Attempt.Transport;
            const auto HubIp = HubAddress().Ip;
            Current->Info.LocalQualityPath = Attempt.Lan ||
                (Attempt.Transport == MediaRoute::TurnUdp && Attempt.ViaHub && !UsingProxy() &&
                    HubIp.IsLocalRange() &&
                    (Route(HubIp).has_value() ||
                        std::ranges::any_of(LanInterfaces(),
                            [HubIp](const Interface& Network)
                            { return Network.Address == HubIp; })));
            Current->Info.TurnUdpPort = 0;
            Current->Info.SignalingViaHub = Attempt.ViaHub;
            Current->Info.Proxied = Attempt.ViaHub && UsingProxy();
            Current->Info.Generation = ++SessionSequence;
            Current->Info.MappingStatus.clear();
            SetPhase(Current, Phase::Authenticating);
            Attempt.Reuse = static_cast<bool>(Loop.CarriedWire);
            Attempt.Wire = Attempt.Reuse
                ? std::exchange(Loop.CarriedWire, nullptr)
                : std::make_shared<ControlChannel>(Io.get_executor(), Client, false);
            Current->Wire = Attempt.Wire;
            Attempt.TelemetryWake = std::make_shared<asio::steady_timer>(Io);
            Attempt.TelemetryAlive = std::make_shared<std::atomic_bool>(true);
            const auto StopTelemetry =
                [TelemetryWake = Attempt.TelemetryWake, TelemetryAlive = Attempt.TelemetryAlive]() noexcept
            {
                if (TelemetryAlive->exchange(false, std::memory_order_acq_rel))
                {
                    try
                    {
                        TelemetryWake->cancel();
                    }
                    catch (...)
                    {
                    }
                }
            };
            struct TelemetryGuard
            {
                const decltype(StopTelemetry)& Stop;
                ~TelemetryGuard()
                {
                    Stop();
                }
            } StopTelemetryOnExit{StopTelemetry};
            Attempt.MakeFrameActivityWake = [Exec = Io.get_executor(),
                                                TelemetryWake = Attempt.TelemetryWake,
                                                TelemetryAlive = Attempt.TelemetryAlive]()
                -> std::function<void()>
            {
                return [Exec, TelemetryWake, TelemetryAlive]() noexcept
                {
                    if (!TelemetryAlive->load(std::memory_order_acquire))
                    {
                        return;
                    }
                    asio::post(Exec,
                        [TelemetryWake, TelemetryAlive]() noexcept
                        {
                            if (!TelemetryAlive->load(std::memory_order_acquire))
                            {
                                return;
                            }
                            try
                            {
                                TelemetryWake->cancel();
                            }
                            catch (...)
                            {
                            }
                        });
                };
            };
            Attempt.AttemptStart = Clock::now();
            try
            {
                if (Loop.Quality.Codec == VideoCodec::Av1 &&
                    !media::SupportsAv1Video(false, Loop.Quality.MaxWidth, Loop.Quality.MaxHeight))
                {
                    if (LowerViewerQuality(Loop, "local AV1 hardware decoder is unavailable"))
                    {
                        if (Attempt.Reuse)
                        {
                            Loop.CarriedWire = Attempt.Wire;
                        }
                        Current->Machine.Restart();
                        continue;
                    }
                    throw std::runtime_error("the local AV1 hardware decoder is unavailable");
                }
                co_await NegotiateViewerAttempt(Loop, Attempt);
                co_await RunViewerControlLoop(Loop, Attempt);
            }
            catch (const runtime::PeerClosed&)
            {
                if (!Current->Stopped)
                {
                    Status = runtime::RemoteClosed;
                }
                Current->Stopped = true;
            }
            catch (const runtime::Denied& Error)
            {
                Status = !Attempt.AccessAuthError.empty() ? Attempt.AccessAuthError : Error.what();
                Attempt.VideoFailure = Error.Reason;
                Attempt.AuthorizationLost = Error.Reason == Rejection::Declined ||
                    Error.Reason == Rejection::Untrusted;
                if (Loop.Workspace && Attempt.Authenticated && !Attempt.SessionReply &&
                    Error.Reason == Rejection::Protocol)
                {
                    Loop.Workspace = false;
                    Attempt.Retry = true;
                }
                if (Error.Reason == Rejection::Busy && Loop.RetryUntil != Clock::time_point{})
                {
                    Attempt.Retry = true;
                }
                const bool Unsupported = Error.Reason == Rejection::VirtualDisplay ||
                    Error.Reason == Rejection::Hdr || Error.Reason == Rejection::Display ||
                    Error.Reason == Rejection::Codec;
                if (Attempt.Authenticated && Error.Reason == Rejection::Monitor &&
                    Loop.SelectedDisplay && !Loop.Rollback)
                {
                    Loop.SelectedDisplay = 0;
                    Loop.RestoreReason = "先前选择的显示器已不可用，已切回默认显示器。";
                    Current->Info.VideoTransition = "正在切回默认显示器…";
                    Loop.Adaptation.reset();
                    Attempt.Retry = true;
                }
                else if (Attempt.Authenticated && Unsupported &&
                    LowerViewerQuality(Loop, Error.what()))
                {
                    Attempt.Retry = true;
                    Loop.SelectedDisplay = 0;
                }
                else if ((Error.Reason == Rejection::Unavailable ||
                             (Loop.WorkspaceRoute && Error.Reason == Rejection::Internet)) &&
                    (Current->MediaResume || Loop.WorkspaceRoute) && Attempt.NextRoute)
                {
                    Attempt.Retry = Attempt.AdvanceRoute = true;
                }
                else if (Attempt.Authenticated && Error.Reason == Rejection::Unavailable &&
                    LowerViewerQuality(Loop, Error.what()))
                {
                    Attempt.Retry = true;
                }
                else if (Attempt.Lan && Error.Reason == Rejection::Unavailable &&
                    Current->MediaResume && !Loop.Quality.Software && !Loop.Fallback &&
                    !Loop.Quality.VirtualDisplay && Loop.Quality.Color == VideoColor::Sdr)
                {
                    Loop.Quality = Compatible;
                    Attempt.Retry = Loop.Fallback = true;
                }
            }
            catch (const HubUnavailable& Error)
            {
                Status = Error.what();
                Attempt.Retry = Current->MediaResume.has_value() && !Current->Stopped;
            }
            catch (const ProtocolError& Error)
            {
                Status = Error.what();
                Attempt.KnowsVideoSwitch = false;
            }
            catch (const boost::system::system_error& Error)
            {
                const auto ProtocolClosed = Error.code() == asio::error::eof ||
                    Error.code() == asio::error::connection_reset ||
                    Error.code() == asio::ssl::error::stream_truncated;
                if (Loop.Workspace && Attempt.Authenticated && !Attempt.SessionReply &&
                    ProtocolClosed && !Current->Stopped)
                {
                    Loop.Workspace = false;
                    Attempt.Retry = true;
                    Status.clear();
                }
                else if (Attempt.Wire->IdentityRejected() ||
                    Error.code().category() == asio::error::get_ssl_category())
                {
                    Status = "the other device certificate changed or trust was revoked";
                    Attempt.AuthorizationLost = true;
                }
                else if (!Current->Stopped)
                {
                    Status = "the signaling connection was interrupted";
                    const bool LanUnavailable =
                        Attempt.Lan && Loop.Hub && !Attempt.Authenticated && Attempt.NextRoute;
                    Attempt.Retry = Current->MediaResume.has_value() || LanUnavailable;
                    Attempt.AdvanceRoute = Attempt.Retry && !Current->Ready && Attempt.NextRoute;
                    if (Attempt.Extended && !Attempt.Retry && Error.code() == asio::error::eof)
                    {
                        Status = "the device requires a compatible advanced protocol version";
                    }
                }
            }
            catch (const media::VideoPresentationError& Error)
            {
                if (!Current->Stopped)
                {
                    Status = Error.what();
                    Attempt.PresentationFailed = true;
                    // A running session can try to restore the local renderer once on its existing route.
                    Attempt.Retry = Current->Ready ||
                        (Loop.StartupAv1 && Loop.Quality.Codec == VideoCodec::Av1 &&
                            LowerViewerQuality(Loop, Status));
                }
            }
            catch (const std::exception& Error)
            {
                if (!Current->Stopped)
                {
                    Status = Error.what();
                    Attempt.Retry = Current->MediaResume.has_value() ||
                        (Loop.WorkspaceRoute && Attempt.Authenticated && Attempt.Wire->Open() &&
                            Attempt.NextRoute);
                    Attempt.AdvanceRoute = Attempt.Retry && !Current->Ready && Attempt.NextRoute;
                    if (Attempt.Authenticated && Attempt.SessionReply && !Current->Ready &&
                        !Attempt.AdvanceRoute && LowerViewerQuality(Loop, Status))
                    {
                        Attempt.Retry = true;
                    }
                    else if (Attempt.Lan && !Current->Ready && Attempt.Retry &&
                        !Loop.Quality.Software && !Loop.Fallback &&
                        !Loop.Quality.VirtualDisplay && Loop.Quality.Color == VideoColor::Sdr)
                    {
                        Loop.Quality = Compatible;
                        Loop.Fallback = true;
                    }
                }
            }
            HandleViewerRollback(Loop, Attempt);
            if (!(co_await CleanupViewerAttempt(Loop, Attempt)))
            {
                break;
            }
        }
        if (Loop.CarriedWire)
        {
            Loop.CarriedWire->Close();
        }
        if (Active == Current)
        {
            Active.reset();
        }
        Update();
    }
} // namespace lr::windows
