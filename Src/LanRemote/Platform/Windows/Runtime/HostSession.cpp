#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::CanSkipPairedConsent(const Peer& PeerInfo) const
        -> bool
    {
        if (Options.ManagedReceiver)
        {
            return UnattendedAccessEnabled_;
        }
        if (Options.RequireLocalConsent)
        {
            return false;
        }
        return Options.AutoApproveDirectSessions || PeerInfo.Direct;
    }

    auto DesktopService::State::PaceFiles(runtime::Session& Current) const
        -> void
    {
        if (!Current.Files)
        {
            return;
        }
        const auto& Info = Current.Info;
        const auto RouteBudget = Info.Route == MediaRoute::Lan ? MaxNetworkKbps
            : Info.Route == MediaRoute::TurnTls                ? 12000u
                                                               : 30000u;
        const auto Ceiling = Info.Requested.NetworkKbps
            ? std::min(RouteBudget, Info.Requested.NetworkKbps)
            : RouteBudget;
        const auto Assumed = Info.Route == MediaRoute::Lan ? 25000u : 8000u;
        const auto Budget = std::min(Ceiling, Info.AvailableKbps ? Info.AvailableKbps : Assumed);
        const auto Video = Info.Video.Frames
            ? static_cast<unsigned>(
                  std::clamp(Info.BitrateKbps * 1.35 + 512., 512., static_cast<double>(MaxNetworkKbps)))
            : Info.TargetKbps;
        const auto Reserved = std::min(Budget, Video + 192u);
        auto Rate = std::max(32u, (Budget - Reserved) / 2);
        if (Options.FileLimitKbps)
        {
            Rate = std::min(Rate, Options.FileLimitKbps);
        }
        Current.Files->SetRateLimit(Rate);
    }

    auto DesktopService::State::HostFiles(std::shared_ptr<ControlChannel> Wire, Digest Fingerprint,
        bool LanAccountAuthorized)
        -> asio::awaitable<void>
    {
        const auto* Saved = Trust.Find(Fingerprint);
        const bool Authorized = Saved != nullptr || LanAccountAuthorized;
        if (!Authorized || Options.ManagedReceiver || !Options.FileTransfer ||
            (!Options.TestPattern && !InputDesktopIsDefault()))
        {
            co_await Reject(Wire, Rejection::Unavailable);
            co_return;
        }
        if (Active || PairingClient || PendingConfirmation)
        {
            co_await Reject(Wire, Rejection::Busy);
            co_return;
        }
        const Peer PeerInfo =
            Saved ? *Saved : Peer{Fingerprint, "Same-Account Device", {}, true, std::nullopt};
        const bool Approved = (LanAccountAuthorized || CanSkipPairedConsent(PeerInfo))
            ? true
            : co_await Ask(Wire, PeerInfo, false, false, SessionTool::Files);
        if (!Approved || Closing || !ListenInterface ||
            (!Trust.Find(Fingerprint) && !LanAccountAuthorized) || Active || PairingClient ||
            (!Options.TestPattern && !UserDesktopActive()))
        {
            co_await Reject(Wire, Rejection::Declined);
            co_return;
        }
        auto Current = std::make_shared<runtime::Session>();
        Current->Wire = Wire;
        Current->Peer = Fingerprint;
        Current->Info.Peer = PeerInfo.Name;
        Current->Info.Generation = ++SessionSequence;
        Current->Info.Hosting = true;
        Current->Info.SignalingViaHub = Wire->ViaHub();
        Current->Info.Tool = SessionTool::Files;
        Current->Info.Phase = Phase::Streaming;
        Current->Ready = true;
        auto Files = CreateFileLink();
        Current->Files = Files;
        Active = Current;
        PaceFiles(*Current);
        co_await Files->Run(Wire, true);
        if (Active == Current)
        {
            Active.reset();
            Update();
        }
    }

    auto DesktopService::State::Host(std::shared_ptr<ControlChannel> Wire, IPv4 Local, IPv4 Remote,
        Digest Fingerprint, ConnectRequest Request, bool Extended, bool Workspace,
        runtime::HubInvitation* Grant, runtime::HostControlSession& ControlSession,
        media::LanPorts PeerPorts, SessionTool Tool, bool NativeDirect, bool PreferHevc,
        bool AllowPhysicalFallback, bool ExtendSecondScreen)
        -> asio::awaitable<runtime::HostResult>
    {
        auto& ScreenMode = ControlSession.ScreenMode;
        const auto* Saved = Trust.Find(Fingerprint);
        const bool SameAccount = (Grant && Grant->Origin == ConnectionOrigin::Account) ||
            ControlSession.LanAccountAuthorized;
        if ((!Saved && !Grant && !SameAccount) || !ListenInterface)
        {
            co_await Reject(Wire, Rejection::Untrusted);
            co_return runtime::HostResult::Closed;
        }
        if (Active || PairingClient || PendingConfirmation)
        {
            co_await Reject(Wire, Rejection::Busy);
            co_return runtime::HostResult::Retry;
        }
        const bool SecureDesktop =
            Options.ManagedReceiver && Options.SecureDesktop && Tool == SessionTool::Desktop;
        if (!Options.TestPattern && !SecureDesktop && !UserDesktopActive())
        {
            co_await Reject(Wire, Rejection::Unavailable);
            co_return runtime::HostResult::Retry;
        }
        const auto& RequestedVideo = Request.Quality;
        const bool Av1 = RequestedVideo.Codec == VideoCodec::Av1;
        if (RequestedVideo.VirtualDisplay && !Options.AllowVirtualDisplay)
        {
            co_await Reject(Wire, Rejection::VirtualDisplay);
            co_return runtime::HostResult::Retry;
        }
        if (Av1 && !media::SupportsAv1Video(true, RequestedVideo.MaxWidth, RequestedVideo.MaxHeight))
        {
            co_await Reject(Wire, Rejection::Codec);
            co_return runtime::HostResult::Retry;
        }
        const auto AccountPeer =
            std::ranges::find(Account.Devices, Fingerprint, &AccountDevice::Fingerprint);
        const lr::Peer PeerInfo = Grant ? lr::Peer{Fingerprint, Grant->Name, HubAddress()}
            : Saved                     ? *Saved
                                        : lr::Peer{Fingerprint,
                                              AccountPeer != Account.Devices.end()
                                                  ? AccountPeer->Name
                                                  : std::string("同账号设备 ") +
                                                      Hex(Fingerprint).substr(0, 12),
                                              {Remote, Options.Control}};
        const bool Resumed = Request.Resume && MediaResume && MediaResume->Until > Clock::now() &&
            MediaResume->Peer == Fingerprint && MediaResume->Token == *Request.Resume &&
            MediaResume->Tool == Tool;
        const bool CanReconnectDirectly =
            !Grant && (SameAccount || (Saved && CanSkipPairedConsent(*Saved)));
        if (Request.Resume && !Resumed && !CanReconnectDirectly)
        {
            co_await Reject(Wire, Rejection::Declined);
            co_return runtime::HostResult::Closed;
        }
        if (Grant && !ControlSession.WorkspaceAuthorized)
        {
            // The inbound tunnel validated the ticket and pinned the peer certificate.
            // Media restarts keep the authorization only on this authenticated control channel.
            if (!std::exchange(Grant->LocalApproval, false))
            {
                co_await Reject(Wire, Rejection::Declined);
                co_return runtime::HostResult::Closed;
            }
            ControlSession.WorkspaceAuthorized = true;
        }
        auto Current = std::make_shared<runtime::Session>();
        Current->Info.Hosting = true;
        Current->Info.ScreenModeChanged = ScreenMode.Changed();
        Current->Info.SignalingViaHub = Wire->ViaHub();
        Current->Info.Proxied = Wire->ViaHub() && UsingProxy();
        if (Grant)
        {
            Current->Info.Origin = Grant->Origin;
            Current->HubTicket = Grant->WorkspaceRoute;
        }
        else if (SameAccount)
        {
            Current->Info.Origin = ConnectionOrigin::Account;
        }
        Current->Info.Generation = ++SessionSequence;
        Current->Info.Peer = PeerInfo.Name;
        Current->Info.Requested = Request.Quality;
        Current->Info.MediaBufferMs = RequestedVideo.JitterMs;
        Current->Info.Route = Request.Route;
        Current->Peer = Fingerprint;
        Current->Wire = Wire;
        Current->Info.Tool = Tool;
        Current->SecureDesktop = SecureDesktop;
        Current->Info.SasAvailable = SecureDesktop && static_cast<bool>(Options.SendSas);
        Current->Permit = std::make_shared<runtime::InputPermit>(
            Options.TestInput, LocalInteraction, Tool, SecureDesktop);
        Active = Current;
        Status.clear();
        SetPhase(Current, Phase::Authenticating);
        bool Authorized = SameAccount ||
            (Grant ? ControlSession.WorkspaceAuthorized : Resumed || CanSkipPairedConsent(PeerInfo));
        if (!Authorized)
        {
            SetPhase(Current, Phase::Confirmation);
            Authorized = co_await Ask(Wire, PeerInfo, false, false, Tool);
        }
        if (!Authorized || Current->Stopped || !Wire->Open() || !ListenInterface ||
            (!Wire->ViaHub() && !Listener) ||
            (!Grant && !SameAccount && !Trust.Find(Fingerprint)))
        {
            co_await Reject(Wire, Rejection::Declined);
            if (Active == Current)
            {
                Active.reset();
            }
            Update();
            co_return runtime::HostResult::Closed;
        }
        // A rejected replacement profile must leave a valid grant for a compatible retry.
        if (!Resumed)
        {
            MediaResume.reset();
        }
        bool AllowRetry = true;
        bool Restart = false;
        bool SwitchOnWire = false;
        std::optional<Rejection> SetupFailure;
        std::unique_ptr<VirtualDisplay> VirtualScreen;
        std::unique_ptr<TurnTlsBridge> Bridge;
        std::unique_ptr<media::Endpoint> Endpoint;
        std::unique_ptr<media::MobileDirectHost> DirectHost;
        std::map<unsigned, runtime::DisplayStream> Streams;
        try
        {
            SetPhase(Current, Phase::Negotiating);
            auto Plan = co_await PrepareHostCapture(Current, Wire, Request, ControlSession,
                Extended, Workspace, NativeDirect, AllowPhysicalFallback, ExtendSecondScreen);
            VirtualScreen = std::move(Plan.VirtualScreen);
            auto& Screen = Current->Display;
            auto& Capture = Plan.Capture;
            if (NativeDirect && Request.Route == MediaRoute::Lan && !Options.TestPattern)
            {
                // Preserve VirtualScreen flag check inside DirectOffer while keeping ownership in Host.
                Plan.VirtualScreen = std::move(VirtualScreen);
                try
                {
                    co_await RunMobileDirectHost(Current, Wire, Local, ControlSession, Plan,
                        PreferHevc, ExtendSecondScreen, DirectHost, AllowRetry);
                }
                catch (...)
                {
                    VirtualScreen = std::move(Plan.VirtualScreen);
                    throw;
                }
                VirtualScreen = std::move(Plan.VirtualScreen);
            }
            else
            {
                auto Ice = co_await IceConfig(Request.Route, Bridge, Local, *Current);
                std::optional<Digest> DirectKey;
                if (Request.Route == MediaRoute::Lan && !Options.TestPattern &&
                    PeerPorts == media::LanPorts::Application && Wire->NativeSession())
                {
                    DirectKey = runtime::RandomDigest();
                }
                media::Options HostSetup{true, Capture, Local, Remote, nullptr, Screen.Monitor,
                    Options.TestPattern,
                    [Permit = Current->Permit](Input Event) { Permit->Handle(Event); },
                    [Permit = Current->Permit] { Permit->Release(); }, Ice, Plan.EncoderLimit,
                    Extended, false, Screen.Hdr, Screen.SdrWhiteNits, Plan.ShareAudio, false, false,
                    Options.TestPatternFps, false, false, PeerPorts};
                if (DirectKey)
                {
                    HostSetup.DirectLanKey = *DirectKey;
                }
                Endpoint = co_await StartDisplayCapture(
                    std::move(HostSetup), Current, Screen.IsVirtual, Plan.GatherEarly);
                const auto Backend = Endpoint->ReadStats().Backend;
                Accepted AcceptedInfo{Capture.MaxWidth, Capture.MaxHeight, Capture.Fps,
                    Capture.Kbps, runtime::RandomDigest(), Backend, Plan.EncoderLimit,
                    Capture.Color, Plan.ToneMapped,
                    Workspace && Request.Clipboard && HasClipboard(), Plan.ShareAudio,
                    Plan.Modes.empty() ? 0 : Screen.Id, std::move(Plan.Modes),
                    Workspace && Request.Files && Options.FileTransfer};
                Current->MediaResume = AcceptedInfo.Resume;
                Current->Info.Encoder = Backend;
                Current->Info.TargetKbps = AcceptedInfo.Kbps;
                Current->Info.TargetFps = AcceptedInfo.Fps;
                Current->Info.EncoderLimitKbps = Plan.EncoderLimit;
                Current->Info.Color = Capture.Color;
                Current->Info.ToneMapped = Plan.ToneMapped;
                Current->Info.ClipboardSupported = AcceptedInfo.Clipboard;
                Current->Info.ClipboardAllowed =
                    AcceptedInfo.Clipboard && ControlSession.ClipboardAllowed;
                Current->RichClipboardSupported = AcceptedInfo.Clipboard &&
                    Options.ClipboardOwner != nullptr && !Options.TestReadClipboard;
                if (Current->RichClipboardSupported)
                {
                    Current->LastClipboardSeq = ClipboardSequence();
                }
                Current->Info.Display = AcceptedInfo.Display;
                Current->Info.Displays = AcceptedInfo.Displays;
                co_await Wire->Write(Workspace ? Kind::AcceptedWorkspace
                        : Extended             ? Kind::AcceptedAdvanced
                        : Av1                  ? Kind::AcceptedAv1
                                               : Kind::Accepted,
                    Extended ? MakeAdvancedAccepted(AcceptedInfo, Capture.Codec, Workspace)
                             : MakeAccepted(AcceptedInfo, Capture.Codec),
                    runtime::WireWait);
                if (!Plan.GatherEarly)
                {
                    Endpoint->Offer();
                }
                auto Offer = co_await LocalSdp(*Endpoint, Wire, *Current, Local);
                if (DirectKey)
                {
                    if (const auto DirectPort = Endpoint->DirectLanLocalPort())
                    {
                        Offer += std::string(runtime::DirectVideoOfferPrefix) +
                            std::to_string(*DirectPort) + ":" + Hex(*DirectKey) + "\r\n";
                    }
                }
                const bool LiveVideo = Extended && Endpoint->CanChangeVideoFormat();
                const bool ScreenModesSupported = Wire->NativeSession() && Workspace &&
                    Request.ListDisplays && !Options.TestPattern;
                if (Current->Info.SasAvailable)
                {
                    Offer += runtime::SasAttribute;
                }
                if (Current->RichClipboardSupported)
                {
                    Offer += runtime::RichClipboardAttribute;
                }
                if (Wire->NativeSession())
                {
                    Offer += runtime::FastInputAttribute;
                }
                // Leave the existing suffix order intact for peers that do not parse this capability.
                if (Workspace && Wire->ExtendedSession())
                {
                    Offer += runtime::InputPermissionAttribute;
                }
                if (ScreenModesSupported)
                {
                    Offer += runtime::ScreenModesAttribute;
                    Offer += runtime::ScreenScalesAttribute;
                }
                // Keep the suffix order used by existing viewers.
                if (Workspace && Request.ListDisplays)
                {
                    Offer += runtime::DisplayRestartAttribute;
                }
                if (Workspace)
                {
                    Offer += runtime::InputStatusAttribute;
                    Offer += runtime::CaptureStatsAttribute;
                }
                if (Extended)
                {
                    Offer += runtime::ManagedDisplayAttribute;
                    Offer += media::SupportsAv1Video(true, 1280, 720) ? runtime::HostAv1Available
                                                                      : runtime::HostAv1Unavailable;
                }
                Offer += runtime::RelativePointerAttribute;
                if (Extended)
                {
                    Offer += runtime::VideoProbeAttribute;
                }
                if (LiveVideo)
                {
                    Offer += runtime::LiveVideoAttribute;
                }
                co_await Wire->Write(Kind::Offer, ToBytes(Offer), runtime::WireWait);
                auto Answer = co_await Wire->Read(runtime::SetupWait);
                if (Grant && Answer.Kind == Kind::Restart && Answer.Body.empty())
                {
                    throw runtime::RestartVideo{};
                }
                if (Extended && Answer.Kind == Kind::VideoSwitch && Answer.Body.empty())
                {
                    throw runtime::SwitchVideo{};
                }
                if (Answer.Kind != Kind::Answer)
                {
                    throw ProtocolError("expected WebRTC answer");
                }
                auto AnswerSdp = String(Answer.Body);
                if (const auto PeerDirectPort = runtime::StripDirectVideoAnswer(AnswerSdp))
                {
                    Endpoint->SetDirectLanPeer(Address{Remote, *PeerDirectPort});
                }
                const bool CaptureStats =
                    runtime::StripSdpSuffix(AnswerSdp, runtime::CaptureStatsAttribute, Workspace);
                const bool InputStatus =
                    runtime::StripSdpSuffix(AnswerSdp, runtime::InputStatusAttribute, Workspace);
                const bool DisplayRestart = runtime::StripSdpSuffix(
                    AnswerSdp, runtime::DisplayRestartAttribute, Workspace && Request.ListDisplays);
                const bool InputPermission = runtime::StripSdpSuffix(AnswerSdp,
                    runtime::InputPermissionAttribute, InputStatus && Wire->ExtendedSession());
                const std::size_t TotalCount = CaptureStats ? 6 : Extended ? 4 : 2;
                // Authorization is already complete. The viewer may send its first click as soon as SCTP opens.
                Current->Permit->Enable(Screen.Bounds);
                Endpoint->SetRemote(AnswerSdp);
                co_await WaitForMedia(*Endpoint, Wire, false);
                MediaResume.reset();
                Current->Ready = true;
                ControlSession.ChangingScreen = 0;
                if (AcceptedInfo.Files)
                {
                    Current->Files = CreateFileLink();
                    PaceFiles(*Current);
                }
                SetPhase(Current, Phase::Streaming);
                runtime::HostControlContext Ctx{Current, Wire, Local, Remote, Request, Extended,
                    Workspace, PeerPorts, ControlSession, Capture, Ice, Endpoint, Bridge, Streams,
                    Plan.EncoderLimit, LiveVideo, ScreenModesSupported, CaptureStats, InputStatus,
                    DisplayRestart, InputPermission, TotalCount, AcceptedInfo.Files, AllowRetry,
                    Restart, SwitchOnWire};
                co_await RunHostControlLoop(Ctx);
            }
        }
        catch (const runtime::SwitchVideo&)
        {
            SwitchOnWire = true;
        }
        catch (const runtime::RestartVideo&)
        {
            Restart = true;
        }
        catch (const runtime::Denied& Error)
        {
            Status = Error.what();
            SetupFailure = Error.Reason;
            AllowRetry = false;
        }
        catch (const ProtocolError& Error)
        {
            Status = Error.what();
            AllowRetry = false;
        }
        catch (const media::Av1EncoderOpenError& Error)
        {
            if (!Current->Stopped)
            {
                Status = Error.what();
            }
            if (!Current->Ready)
            {
                SetupFailure = Rejection::Codec;
            }
        }
        catch (const std::exception& Error)
        {
            if (!Current->Stopped)
            {
                Status = Error.what();
            }
            if (!Current->Ready)
            {
                SetupFailure = Rejection::Unavailable;
            }
            if (Bridge && Bridge->CertificateRejected())
            {
                Status = "the TURN TLS certificate is invalid or changed";
                SetupFailure = Rejection::RelayCertificate;
                AllowRetry = false;
            }
            else if (Bridge && Bridge->DialFailure() != ProxyFailure::None)
            {
                Status = ProxyFailureText(Bridge->DialFailure());
                AllowRetry = false;
            }
        }
        Current->Permit->Disable();
        Privacy_.EndSession();
        if (SetupFailure && Active == Current && !Current->Stopped)
        {
            Update();
        }
        if (Current->Revoked && Wire->Open())
        {
            co_await Reject(Wire, Rejection::Untrusted);
        }
        else if (Current->Stopped && Current->Ready && Wire->Open() && !Closing)
        {
            try
            {
                co_await Wire->Write(Kind::Close, {}, std::chrono::seconds(1));
            }
            catch (const std::exception&)
            {
                Wire->Close();
            }
        }
        StopFiles(*Current);
        if (Current->PortLease)
        {
            Current->PortLease->Close();
        }
        for (auto& [Id, Stream] : Streams)
        {
            co_await runtime::CloseEndpoint(Stream.Endpoint, static_cast<bool>(Bridge));
        }
        Streams.clear();
        if (DirectHost)
        {
            DirectHost->Close();
            DirectHost.reset();
        }
        co_await runtime::CloseMedia(Endpoint, Bridge);
        VirtualScreen.reset();
        if (!Current->Ready && SetupFailure && ControlSession.ChangingScreen)
        {
            (void)ScreenMode.Restore(std::exchange(ControlSession.ChangingScreen, 0u));
        }
        if ((SwitchOnWire || Restart) && !Current->Stopped && Current->Info.ClipboardSupported)
        {
            ControlSession.ClipboardAllowed = Current->Info.ClipboardAllowed;
        }
        if (!Grant && Current->MediaResume && AllowRetry && !Current->Stopped &&
            Trust.Find(Fingerprint) && ListenInterface)
        {
            MediaResume = runtime::Resume{Fingerprint, *Current->MediaResume,
                Clock::now() + runtime::RecoverWait + std::chrono::seconds(5), Tool};
        }
        if (SetupFailure && Wire->Open())
        {
            co_await Reject(Wire, *SetupFailure);
        }
        if (Active == Current)
        {
            Active.reset();
        }
        Update();
        co_return Current->Stopped ? runtime::HostResult::Closed
            : SwitchOnWire         ? runtime::HostResult::Switching
            : Restart              ? runtime::HostResult::Restart
            : SetupFailure         ? runtime::HostResult::Retry
                                   : runtime::HostResult::Closed;
    }
} // namespace lr::windows
