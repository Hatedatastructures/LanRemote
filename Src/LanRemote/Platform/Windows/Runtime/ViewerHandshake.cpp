#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Display.hpp>

#include <windows.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::RunViewerTelemetry(std::shared_ptr<runtime::Session> Current,
        std::unique_ptr<media::Endpoint>* Endpoint,
        std::map<unsigned, runtime::DisplayStream>* Streams,
        std::shared_ptr<asio::steady_timer> TelemetryWake,
        std::shared_ptr<std::atomic_bool> TelemetryAlive)
        -> asio::awaitable<void>
    {
        auto LocalBytesStamp = Clock::now();
        std::uint64_t LocalPrevBytes = *Endpoint ? (*Endpoint)->ReadStats().RtpBytes : 0;
        bool WasActiveBurst = false;
        while (TelemetryAlive->load(std::memory_order_acquire) && !Closing && !Current->Stopped)
        {
            TelemetryWake->expires_after(
                WasActiveBurst ? std::chrono::milliseconds(100) : std::chrono::milliseconds(200));
            boost::system::error_code WaitEc;
            co_await TelemetryWake->async_wait(asio::redirect_error(asio::use_awaitable, WaitEc));
            if (!TelemetryAlive->load(std::memory_order_acquire) || Closing || Current->Stopped ||
                !*Endpoint)
            {
                co_return;
            }
            const auto LocalNow = Clock::now();
            const auto LocalStats = (*Endpoint)->ReadStats();
            WasActiveBurst = LocalStats.ActiveFps > 15.0;
            Current->Info.Video = LocalStats;
            Current->Info.ReceiveFps = LocalStats.ActiveFps;
            if (LocalStats.RtpBytes < LocalPrevBytes)
            {
                LocalPrevBytes = LocalStats.RtpBytes;
                LocalBytesStamp = LocalNow;
            }
            else if (const auto DtMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         LocalNow - LocalBytesStamp);
                     DtMs >= std::chrono::milliseconds(250))
            {
                const double DtSec =
                    std::chrono::duration<double>(LocalNow - LocalBytesStamp).count();
                Current->Info.BitrateKbps =
                    static_cast<double>(LocalStats.RtpBytes - LocalPrevBytes) / DtSec * 0.008;
                LocalPrevBytes = LocalStats.RtpBytes;
                LocalBytesStamp = LocalNow;
            }
            if (Current->FastInputSend)
            {
                Current->Info.FastInputActive = Current->FastInputSend->Ready();
                Current->Info.InputRttMs = Current->FastInputSend->InputRttMs();
            }
            for (auto& Item : Current->Info.DisplayStreams)
            {
                if (const auto It = Streams->find(Item.Id);
                    It != Streams->end() && It->second.Endpoint)
                {
                    Item.Video = It->second.Endpoint->ReadStats();
                }
            }
            Update();
        }
    }

    auto DesktopService::State::NegotiateViewerAttempt(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt)
        -> asio::awaitable<void>
    {
        auto& Current = Loop.ActiveSession;
        auto& Wire = Attempt.Wire;
        const auto LocalRoute = Attempt.Lan ? Route(Loop.TargetAddress.Ip) : std::nullopt;
        if (Attempt.Lan && !LocalRoute)
        {
            throw std::runtime_error("active LAN interface became unavailable");
        }
        if (!Attempt.Reuse)
        {
            if (Loop.WorkspaceRoute)
            {
                if (!Loop.Guest && !AccountAuth)
                {
                    throw ProtocolError("sign in to the account service first");
                }
                const auto Request = Loop.Guest
                    ? "REQUEST " + Hex(*Current->AssistanceKey) + ' ' + Hex(Current->Peer)
                    : "DIAL " + Hex(AccountAuth->Access) + ' ' + Hex(Current->Peer);
                SetPhase(Current, Phase::Confirmation);
                Current->HubTicket = co_await OpenWorkspaceTunnel(Wire, Request, Current->Peer);
            }
            else if (Attempt.ViaHub)
            {
                co_await OpenHubTunnel(Wire, {}, "DIAL " + Hex(Current->Peer) + " control");
            }
            else
            {
                co_await Wire->Connect(
                    LocalRoute ? LocalRoute->Address : IPv4{}, Loop.TargetAddress,
                    runtime::WireWait);
            }
            co_await Wire->Handshake(
                [Fingerprint = Current->Peer](const Digest& Got) { return Fingerprint == Got; },
                runtime::WireWait);
            if (Loop.LanAccount)
            {
                if (!AccountLanSecret_)
                {
                    throw ProtocolError("account credentials unavailable for LAN connection");
                }
                const auto Proof = runtime::ComputeAccountLanProof(
                    *AccountLanSecret_, DeviceIdentity.Fingerprint, Current->Peer);
                co_await Wire->Write(
                    Kind::AccountLanAuth, Bytes(Proof.begin(), Proof.end()), runtime::WireWait);
            }
            ++Current->Info.ControlConnections;
        }
        Attempt.Authenticated = true;
        Current->Info.SetupMs.Authenticated = Attempt.ElapsedMs();
        if (Loop.FollowSource && !Loop.SourceChecked && Wire->ExtendedSession() && !Attempt.Reuse)
        {
            Loop.SourceChecked = true;
            co_await Wire->Write(Kind::SourceInfo, {}, runtime::WireWait);
            const auto SourceInfoMsg = co_await Wire->Read(runtime::WireWait);
            if (SourceInfoMsg.Kind != Kind::SourceInfoReply)
            {
                throw ProtocolError("invalid source capabilities reply");
            }
            if (!SourceInfoMsg.Body.empty())
            {
                const auto Source =
                    ReadSourceCapabilities(SourceInfoMsg.Body, Wire->NativeSession());
                Loop.StartupSource = Source;
                const auto Local = Current->Info.LocalQualityPath && Current->QualityPolicy.AdaptBitrate
                    ? runtime::IpOf(Wire->Socket().local_endpoint())
                    : IPv4{};
                const auto Preferred = runtime::ResolveWindowQuality(Loop.Quality, Current->QualityPolicy,
                    Source, Current->Info.LocalQualityPath, Loop.Window, Local);
                if (Preferred.MaxWidth >= 64 && Preferred.MaxHeight >= 64)
                {
                    Loop.Quality = Preferred;
                    Loop.StartupAv1 = Loop.Quality.Codec == VideoCodec::Av1;
                    Current->Info.Requested = Loop.Quality;
                    if (Loop.Quality.MaxWidth != (Source.Width & ~1u) ||
                        Loop.Quality.MaxHeight != (Source.Height & ~1u))
                    {
                        Current->Info.AutomaticAdjustment =
                            "已按远端屏幕比例使用两端支持的画面尺寸。";
                    }
                }
            }
        }
        const bool Av1 = Loop.Quality.Codec == VideoCodec::Av1;
        Attempt.Selected = VideoForWire(Loop.Quality);
        if (Loop.Workspace)
        {
            Attempt.Selected.MaxWidth &= ~1u;
            Attempt.Selected.MaxHeight &= ~1u;
        }
        Attempt.Selected.JitterMs = runtime::MediaJitter(Attempt.Selected.JitterMs,
            Attempt.Transport, Current->Info.LocalQualityPath, Current->QualityPolicy,
            Attempt.Selected.Chroma);
        Current->Info.MediaBufferMs = Attempt.Selected.JitterMs;
        // The wire's nonzero budget enables congestion feedback, including in unlimited mode.
        Attempt.Selected.NetworkKbps = Current->QualityPolicy.AdaptBitrate
            ? (Attempt.Selected.NetworkKbps ? Attempt.Selected.NetworkKbps : MaxNetworkKbps)
            : 0;
        const bool HdrSink = Options.TestHdr ||
            (Loop.Window && (Loop.Quality.Color != VideoColor::Sdr) &&
                ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(MonitorFromWindow(
                                    static_cast<HWND>(Loop.Window), MONITOR_DEFAULTTONEAREST)))
                    .Hdr);
        const bool ListDisplays =
            Loop.Workspace && Options.ListDisplays && !Attempt.Selected.VirtualDisplay;
        const ConnectRequest Request{Attempt.Selected,
            Loop.WorkspaceRoute ? std::nullopt : Current->MediaResume, Attempt.Transport, HdrSink,
            Loop.Workspace && Loop.Clipboard, Loop.Workspace && Loop.Audio, ListDisplays,
            ListDisplays ? Loop.SelectedDisplay : 0, Loop.Workspace && Loop.Files};
        co_await Wire->Write(Loop.Workspace ? Kind::ConnectWorkspace
                : Attempt.Extended          ? Kind::ConnectAdvanced
                : Av1                       ? Kind::ConnectAv1
                                            : Kind::Connect,
            Attempt.Extended ? MakeAdvancedConnect(Request, Loop.Workspace) : MakeConnect(Request),
            runtime::WireWait);
        auto PreparedDevice = media::PrepareReceiverDevice(Attempt.Selected);
        const auto PrepareWait = runtime::SetupWait +
            (Request.Display            ? runtime::DisplayCaptureWait
                    : Attempt.Extended  ? runtime::CaptureFrameWait
                                        : std::chrono::seconds(0));
        auto Reply = co_await Wire->Read(PrepareWait);
        if (Reply.Kind == Kind::AccessAuthReply && !Reply.Body.empty() && Reply.Body[0] == 3u)
        {
            Attempt.AccessAuthError = "被控端已临时锁定，暂不允许远控连接。";
            throw runtime::Denied{Rejection::Declined};
        }
        if (Reply.Kind == Kind::AccessAuthReply && Reply.Body.size() == 33 && Reply.Body[0] == 1u)
        {
            // 被控端启用了独立安全访问密码：使用 Salt+Password 派生密钥并计算 Nonce 的 HMAC-SHA256 应答
            const auto PwHash = runtime::Sha256Concat(
                {std::span<const std::uint8_t>(Reply.Body.data() + 1, 16),
                    runtime::BytesView(ClientAccessPassword_)});
            Digest Proof{};
            unsigned int Len = 0;
            HMAC(EVP_sha256(), PwHash.data(), static_cast<int>(PwHash.size()),
                Reply.Body.data() + 17, 16, Proof.data(), &Len);
            Bytes ProofBytes(Proof.begin(), Proof.end());
            co_await Wire->Write(Kind::AccessAuth, std::move(ProofBytes), runtime::WireWait);
            auto AuthStatus = co_await Wire->Read(runtime::WireWait);
            if (AuthStatus.Kind != Kind::AccessAuthReply || AuthStatus.Body.empty() ||
                AuthStatus.Body[0] != 0u)
            {
                Attempt.AccessAuthError = "被控端安全访问密码错误，请重新输入。";
                throw runtime::Denied{Rejection::Untrusted};
            }
            Reply = co_await Wire->Read(PrepareWait);
        }
        if (Reply.Kind == Kind::Pending && Reply.Body.empty())
        {
            Attempt.SessionReply = true;
            SetPhase(Current, Phase::Confirmation);
            Reply = co_await Wire->Read(runtime::ConfirmWait + PrepareWait);
        }
        Attempt.ReceivedRejection = Reply.Kind == Kind::Reject;
        runtime::CheckReject(Reply);
        if (Reply.Kind != (Loop.Workspace ? Kind::AcceptedWorkspace
                : Attempt.Extended        ? Kind::AcceptedAdvanced
                : Av1                     ? Kind::AcceptedAv1
                                          : Kind::Accepted))
        {
            throw ProtocolError("invalid connection response");
        }
        Attempt.SessionReply = true;
        Attempt.Accepted = Attempt.Extended
            ? ReadAdvancedAccepted(Reply.Body, Loop.Quality.Codec, Loop.Workspace)
            : ReadAccepted(Reply.Body, Loop.Quality.Codec);
        const auto& AcceptedInfo = Attempt.Accepted;
        Current->Info.SetupMs.HostReady = Attempt.ElapsedMs();
        if ((Attempt.Extended || Av1) &&
            (AcceptedInfo.Width > Attempt.Selected.MaxWidth ||
                AcceptedInfo.Height > Attempt.Selected.MaxHeight ||
                AcceptedInfo.Fps > Attempt.Selected.Fps ||
                AcceptedInfo.Kbps > Attempt.Selected.Kbps ||
                (AcceptedInfo.Color == VideoColor::Hdr10 &&
                    (!HdrSink || Attempt.Selected.Color == VideoColor::Sdr)) ||
                (Attempt.Selected.NetworkKbps &&
                    AcceptedInfo.EncoderLimitKbps > Attempt.Selected.NetworkKbps)))
        {
            throw ProtocolError("the negotiated video profile exceeds the requested settings");
        }
        if ((AcceptedInfo.Clipboard && !Request.Clipboard) ||
            (AcceptedInfo.Audio && !Request.Audio) || (AcceptedInfo.Files && !Request.Files))
        {
            throw ProtocolError("the peer offered a workspace feature that was not requested");
        }
        if ((!Request.ListDisplays && AcceptedInfo.Display) ||
            (Request.Display && AcceptedInfo.Display != Request.Display))
        {
            throw ProtocolError("unexpected display selection");
        }
        if (Attempt.Extended)
        {
            Attempt.Selected.MaxWidth = AcceptedInfo.Width;
            Attempt.Selected.MaxHeight = AcceptedInfo.Height;
            Attempt.Selected.Fps = AcceptedInfo.Fps;
            Attempt.Selected.Kbps = AcceptedInfo.Kbps;
            Attempt.Selected.Color = AcceptedInfo.Color;
        }
        BeginViewerAdaptation(Loop, Attempt.Selected);
        Current->MediaResume = AcceptedInfo.Resume;
        Current->Info.Encoder = AcceptedInfo.Encoder;
        Current->Info.TargetKbps = AcceptedInfo.Kbps;
        Current->Info.TargetFps = AcceptedInfo.Fps;
        Current->Info.EncoderLimitKbps = AcceptedInfo.EncoderLimitKbps;
        Current->Info.Color = AcceptedInfo.Color;
        Current->Info.ToneMapped = AcceptedInfo.ToneMapped;
        Current->Info.HdrOutput = HdrSink && AcceptedInfo.Color == VideoColor::Hdr10;
        Current->Info.ClipboardSupported = AcceptedInfo.Clipboard;
        Current->Info.AudioShared = AcceptedInfo.Audio;
        Current->Info.Display = AcceptedInfo.Display;
        Current->Info.Displays = AcceptedInfo.Displays;
        const auto Display =
            std::ranges::find(AcceptedInfo.Displays, AcceptedInfo.Display, &DisplayMode::Id);
        Current->Info.SourceWidth =
            Display == AcceptedInfo.Displays.end() ? AcceptedInfo.Width : Display->Width;
        Current->Info.SourceHeight =
            Display == AcceptedInfo.Displays.end() ? AcceptedInfo.Height : Display->Height;
        Current->Info.SourceRefresh =
            Display == AcceptedInfo.Displays.end() ? 0 : Display->Refresh;
        Current->Info.SourceHdr = Display != AcceptedInfo.Displays.end() && Display->Hdr;
        SetPhase(Current, Phase::Negotiating);
        Attempt.Local = runtime::IpOf(Wire->Socket().local_endpoint());
        Attempt.Ice = co_await IceConfig(Attempt.Transport, Attempt.Bridge, Attempt.Local, *Current);
        auto Offer = co_await Wire->Read(runtime::SetupWait);
        Attempt.ReceivedRejection = Offer.Kind == Kind::Reject;
        runtime::CheckReject(Offer);
        if (Offer.Kind != Kind::Offer)
        {
            throw ProtocolError("expected WebRTC offer");
        }
        auto Sdp = String(Offer.Body);
        std::uint16_t DirectHostPort = 0;
        Digest DirectKey{};
        const bool UseDirectVideo = runtime::StripDirectVideoOffer(Sdp, DirectHostPort, DirectKey);
        media::Options ViewSetup{false, Attempt.Selected, Attempt.Local, Loop.TargetAddress.Ip,
            Loop.Window, 0, false, {}, {}, Attempt.Ice, AcceptedInfo.EncoderLimitKbps,
            Attempt.Extended, HdrSink, false, 80.f, AcceptedInfo.Audio, Current->Info.AudioMuted};
        ViewSetup.OnFrameActivity = Attempt.MakeFrameActivityWake();
        ViewSetup.PreparedDevice = std::move(PreparedDevice);
        if (UseDirectVideo)
        {
            ViewSetup.DirectLanKey = DirectKey;
            ViewSetup.DirectLanPeer = lr::Address{Loop.TargetAddress.Ip, DirectHostPort};
        }
        Attempt.Endpoint = std::make_unique<media::Endpoint>(std::move(ViewSetup));
        Attempt.Endpoint->Start();
        Current->Info.SetupMs.ReceiverReady = Attempt.ElapsedMs();
        const auto RemoveAttribute = [&](std::string_view Attribute)
        {
            const auto Position = Sdp.find(Attribute);
            if (Position == std::string::npos)
            {
                return false;
            }
            Sdp.erase(Position, Attribute.size());
            return true;
        };
        Attempt.ScreenModesSupported =
            Wire->NativeSession() && RemoveAttribute(runtime::ScreenModesAttribute);
        Attempt.ScreenScalesSupported =
            Wire->NativeSession() && RemoveAttribute(runtime::ScreenScalesAttribute);
        const bool OffersInputPermission =
            Wire->ExtendedSession() && RemoveAttribute(runtime::InputPermissionAttribute);
        const bool OffersRichClipboard = RemoveAttribute(runtime::RichClipboardAttribute);
        Attempt.OffersFastInput =
            Wire->NativeSession() && RemoveAttribute(runtime::FastInputAttribute);
        Current->Info.SasAvailable = RemoveAttribute(runtime::SasAttribute);
        Current->RichClipboardSupported = AcceptedInfo.Clipboard && OffersRichClipboard &&
            Options.ClipboardOwner != nullptr && !Options.TestReadClipboard;
        Attempt.LiveVideo =
            runtime::StripSdpSuffix(Sdp, runtime::LiveVideoAttribute, Attempt.Extended);
        Attempt.CanProbeVideo =
            runtime::StripSdpSuffix(Sdp, runtime::VideoProbeAttribute, Attempt.Extended);
        Current->Info.RelativePointer =
            runtime::StripSdpSuffix(Sdp, runtime::RelativePointerAttribute);
        Current->Info.HostAv1.reset();
        if (runtime::StripSdpSuffix(Sdp, runtime::HostAv1Available))
        {
            Current->Info.HostAv1 = true;
        }
        else if (runtime::StripSdpSuffix(Sdp, runtime::HostAv1Unavailable))
        {
            Current->Info.HostAv1 = false;
        }
        Attempt.KnowsVideoSwitch = runtime::StripSdpSuffix(Sdp, runtime::ManagedDisplayAttribute);
        Current->Info.ManagedDisplays = Attempt.KnowsVideoSwitch && ListDisplays;
        Current->Info.DisplayStreamsSupported =
            Current->Info.ManagedDisplays && Wire->NativeSession();
        Attempt.CaptureStats =
            runtime::StripSdpSuffix(Sdp, runtime::CaptureStatsAttribute, Loop.Workspace);
        Attempt.InputStatus =
            runtime::StripSdpSuffix(Sdp, runtime::InputStatusAttribute, Loop.Workspace);
        Attempt.InputPermission =
            Attempt.InputStatus && Wire->ExtendedSession() && OffersInputPermission;
        Attempt.DisplayRestart = runtime::StripSdpSuffix(
            Sdp, runtime::DisplayRestartAttribute, Attempt.KnowsVideoSwitch && ListDisplays);
        Attempt.TotalCount = Attempt.CaptureStats ? 6 : Attempt.Extended ? 4 : 2;
        Attempt.Endpoint->SetRemote(Sdp);
        auto Answer = co_await LocalSdp(*Attempt.Endpoint, Wire, *Current, Attempt.Local);
        if (Attempt.InputPermission)
        {
            Answer += runtime::InputPermissionAttribute;
        }
        if (Attempt.DisplayRestart)
        {
            Answer += runtime::DisplayRestartAttribute;
        }
        if (Attempt.InputStatus)
        {
            Answer += runtime::InputStatusAttribute;
        }
        if (Attempt.CaptureStats)
        {
            Answer += runtime::CaptureStatsAttribute;
        }
        if (const auto LocalDirectPort = Attempt.Endpoint->DirectLanLocalPort())
        {
            Answer += std::string(runtime::DirectVideoAnswerPrefix) +
                std::to_string(*LocalDirectPort) + "\r\n";
        }
        co_await Wire->Write(Kind::Answer, ToBytes(Answer), runtime::WireWait);
        Current->Info.SetupMs.AnswerSent = Attempt.ElapsedMs();
        co_await WaitForMedia(*Attempt.Endpoint, Wire, true);
        Current->Info.TransitionStill.reset();
        Current->Info.InputCovered = false;
        Current->Info.InputPaused = false;
        Current->Info.InputBlocked = false;
        Current->Info.InputIntegrityBlocked = false;
        Current->Info.ManagedReceiverInput.reset();
        if (Loop.Rebuilding)
        {
            Current->Info.ConfiguredVideo = Loop.Rebuilding->first;
            Current->Info.ConfiguredPolicy = Loop.Rebuilding->second;
            Loop.Rebuilding.reset();
        }
        if (Loop.Rollback || !Loop.RestoreReason.empty())
        {
            if (!Loop.RestoreReason.empty())
            {
                Current->Info.QualityFallback = Loop.RestoreReason;
            }
            FinishViewerVideoChange(Loop, Loop.RestoreReason.empty());
            Loop.RestoreReason.clear();
            Loop.Rollback.reset();
        }
        Current->Media = Attempt.Endpoint.get();
        Current->Ready = true;
        Current->InputTarget = 0;
        if (!Current->CaptureCursorVisible)
        {
            Attempt.Endpoint->Send({InputKind::CaptureCursor, 0});
        }
        InputGeneration.store(Current->Info.Generation, std::memory_order_release);
        if (AcceptedInfo.Files)
        {
            Current->Files = CreateFileLink();
            PaceFiles(*Current);
            asio::co_spawn(Io,
                ViewFiles(Current, Current->Files, Loop.TargetAddress,
                    runtime::IpOf(Wire->Socket().local_endpoint()), AcceptedInfo.Resume),
                asio::detached);
        }
        Current->Info.Video = Attempt.Endpoint->ReadStats();
        if (!Current->Info.FirstVideoMs && Current->Info.Video.FirstFrame)
        {
            Current->Info.FirstVideoMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                *Current->Info.Video.FirstFrame - Current->Clicked)
                                             .count();
        }
        Status.clear();
        if (const auto* Known = Trust.Find(Current->Peer);
            !Attempt.ViaHub && Known && Known->Address != Loop.TargetAddress)
        {
            try
            {
                auto Updated = *Known;
                Updated.Address = Loop.TargetAddress;
                Remember(std::move(Updated));
            }
            catch (const std::exception&)
            {
                Status = "connected but the updated address could not be saved";
            }
        }
        // SetPhase 会同步发布第一份传输快照，必须先完成已协商的本地状态初始化。
        if (!Current->Stopped && AcceptedInfo.Clipboard && Options.DefaultClipboardShare)
        {
            Current->Info.ClipboardSync = true;
            Current->LastClipboardSeq = ClipboardSequence();
            Current->NextRichClipboardPoll = Clock::now();
            if (!Current->RichClipboardSupported)
            {
                Current->ObservedLocal = InspectTextClipboard();
                Current->ObservedRemote.reset();
                Current->NextClipboardSample = Clock::now();
            }
        }
        if (Current->Info.ManagedDisplays)
        {
            Current->NextDisplayCommand = DisplayCommand{};
        }
        Loop.RetryUntil = {};
        SetPhase(Current, Phase::Streaming);
        asio::co_spawn(Io,
            RunViewerTelemetry(Current, &Attempt.Endpoint, &Attempt.Streams, Attempt.TelemetryWake,
                Attempt.TelemetryAlive),
            asio::detached);
    }
} // namespace lr::windows
