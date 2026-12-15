#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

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
    auto DesktopService::State::Bind(const Interface& Network, std::uint16_t Port, bool PairingOnly)
        -> std::shared_ptr<Tcp::acceptor>
    {
        auto Socket = std::make_shared<Tcp::acceptor>(Io);
        Socket->open(Tcp::v4());
        using Exclusive = asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>;
        Socket->set_option(Exclusive(true));
        Socket->bind({asio::ip::address_v4(Network.Address.Value), Port});
        Socket->listen(6);
        asio::co_spawn(Io, Accept(Socket, Network, PairingOnly), asio::detached);
        return Socket;
    }

    auto DesktopService::State::Accept(std::shared_ptr<Tcp::acceptor> Socket, Interface Network,
        bool PairingOnly)
        -> asio::awaitable<void>
    {
        while (Socket->is_open() && !Closing)
        {
            auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Server, true);
            boost::system::error_code Error;
            co_await Socket->async_accept(
                Wire->Socket(), asio::redirect_error(asio::use_awaitable, Error));
            if (Error || !Socket->is_open() || Closing)
            {
                co_return;
            }
            const auto RemoteEp = Wire->Socket().remote_endpoint(Error);
            const auto Path = Error ? std::nullopt : Route(runtime::IpOf(RemoteEp));
            const bool Lan = Path && Path->Index == Network.Index &&
                Path->Address == Network.Address && !Options.TestInternet;
            const bool PublicLink = !Error && !Lan && InternetAddress(runtime::IpOf(RemoteEp)) &&
                Options.Internet.Address.Value &&
                (!PairingOnly || (Code && Code->Address.Ip == Options.Internet.Address));
            if (Incoming.size() >= 6 || (!Lan && !PublicLink))
            {
                Wire->Close();
                continue;
            }
            Incoming.push_back(Wire);
            asio::co_spawn(Io,
                Inbound(Wire, Network.Address, runtime::IpOf(RemoteEp), PairingOnly, PublicLink),
                asio::detached);
        }
    }

    auto DesktopService::State::Ask(const std::shared_ptr<ControlChannel>& Wire, Peer PeerInfo,
        bool Pairing, bool IncludeName, SessionTool Tool, std::string Directory)
        -> asio::awaitable<bool>
    {
        if (PendingConfirmation)
        {
            co_return false;
        }
        PendingConfirmation = Confirmation{++ConfirmationSequence, Pairing, std::move(PeerInfo)};
        PendingConfirmation->Tool = Tool;
        PendingConfirmation->Directory = std::move(Directory);
        Decision.reset();
        bool Allow = false;
        try
        {
            co_await Wire->Write(
                Kind::Pending, IncludeName ? ToBytes(Name) : Bytes{}, runtime::WireWait);
            Update();
            const auto Until = Clock::now() + runtime::ConfirmWait;
            while (Wire->Open() && !Decision && !Closing && Clock::now() < Until)
            {
                co_await runtime::Pause(std::chrono::milliseconds(40));
            }
            Allow = Wire->Open() && Decision.value_or(false) && !Closing &&
                (!Options.ManagedReceiver || Options.TestPattern || InputDesktopIsDefault());
        }
        catch (...)
        {
        }
        PendingConfirmation.reset();
        Decision.reset();
        Update();
        co_return Allow;
    }

    auto DesktopService::State::Reject(const std::shared_ptr<ControlChannel>& Wire, Rejection Reason)
        -> asio::awaitable<void>
    {
        if (!Wire->Open())
        {
            co_return;
        }
        try
        {
            Bytes Payload(1, static_cast<std::uint8_t>(Reason));
            co_await Wire->Write(Kind::Reject, std::move(Payload), std::chrono::seconds(1));
        }
        catch (...)
        {
        }
    }

    auto DesktopService::State::Inbound(std::shared_ptr<ControlChannel> Wire, IPv4 Local,
        IPv4 Remote, bool PairingOnly, bool PublicLink, std::optional<runtime::HubInvitation> Invite)
        -> asio::awaitable<void>
    {
        try
        {
            const bool WorkspaceRoute = Invite && Invite->WorkspaceRoute.has_value();
            const bool ShortPairing = Invite && Invite->Purpose == "pair-code";
            const bool ToolRoute = !PairingOnly && ((!PublicLink && !Invite) ||
                (Invite && !WorkspaceRoute && Invite->Purpose == "control"));
            const auto LinkAllowed = [&]
            {
                if (Invite)
                {
                    if (!UsingHub() || Invite->Generation != HubGeneration)
                    {
                        return false;
                    }
                    if (WorkspaceRoute && Invite->Purpose == "control")
                    {
                        const auto Receiver = Invite->ApprovedReceiver.lock();
                        const bool Guest = Invite->Origin == ConnectionOrigin::Assistance;
                        return Receiver && Receiver->Socket().is_open() &&
                            (Guest ? Receiver == AssistanceReceiver
                                   : AccountAuth && Receiver == AccountReceiver);
                    }
                    if (WorkspaceRoute && Invite->Origin == ConnectionOrigin::Assistance)
                    {
                        return static_cast<bool>(AssistanceReceiver);
                    }
                    if (WorkspaceRoute)
                    {
                        return AccountAuth.has_value() && AccountReceiver != nullptr;
                    }
                    return true;
                }
                return Listener &&
                    (!PublicLink ||
                        (InternetAddress(Remote) && Options.Internet.Address.Value && !UsingHub()));
            };
            const auto PairingAllowed = [&]
            {
                return Tokens.Active(Clock::now()) &&
                    (ShortPairing ? PairOfferSent && Invite->PairGeneration == PairGeneration
                                  : Code && Code->HubCertificate.has_value() == Invite.has_value());
            };
            const auto Fingerprint = co_await Wire->Handshake(
                [&](const Digest& Id)
                {
                    const bool AllowAccountLan = !PublicLink && !Invite && !PairingOnly &&
                        (AccountLanSecret_.has_value() || IsCachedAccountPeer(Id));
                    const bool AllowTrustedLan = !PublicLink && !Invite && !PairingOnly &&
                        !Wire->ViaHub() && TrustedLanDirectEnabled_ && ListenInterface &&
                        ListenInterface->Allows(Remote);
                    return Id != DeviceIdentity.Fingerprint && ListenInterface && LinkAllowed() &&
                        (!Invite || Id == Invite->Peer) &&
                        (PairingOnly ? PairingAllowed()
                                     : WorkspaceRoute || Trust.Find(Id) != nullptr ||
                                AllowAccountLan || AllowTrustedLan);
                },
                runtime::WireWait);
            auto First = co_await Wire->Read(runtime::WireWait);
            bool LanAccountAuthorized = false;
            if (!PairingOnly && !PublicLink && !Invite && First.Kind == Kind::AccountLanAuth)
            {
                if (!AccountLanSecret_ ||
                    !runtime::VerifyAccountLanProof(*AccountLanSecret_, Fingerprint,
                        DeviceIdentity.Fingerprint, First.Body))
                {
                    co_await Reject(Wire, Rejection::Untrusted);
                    Wire->Close();
                    std::erase(Incoming, Wire);
                    co_return;
                }
                LanAccountAuthorized = true;
                First = co_await Wire->Read(runtime::WireWait);
            }
            if (!PairingOnly && !PublicLink && !Invite && !LanAccountAuthorized &&
                IsCachedAccountPeer(Fingerprint))
            {
                LanAccountAuthorized = true;
            }
            if (!PairingOnly && !PublicLink && !Invite && !Wire->ViaHub() &&
                !LanAccountAuthorized && TrustedLanDirectEnabled_ && ListenInterface &&
                ListenInterface->Allows(Remote))
            {
                LanAccountAuthorized = true;
            }
            if (!PairingOnly && !WorkspaceRoute && !Trust.Find(Fingerprint) && !LanAccountAuthorized)
            {
                co_await Reject(Wire, Rejection::Untrusted);
                Wire->Close();
                std::erase(Incoming, Wire);
                co_return;
            }
            if (!LinkAllowed())
            {
                co_await Reject(Wire, Rejection::Internet);
            }
            else if (PairingOnly && (First.Kind == Kind::Pair || First.Kind == Kind::PairNamed))
            {
                auto PairRequest = ReadPairRequest(First.Body);
                auto PeerName = std::move(PairRequest.first);
                const auto Token = PairRequest.second;
                if (!PairingAllowed() || !Tokens.Consume(Token, Clock::now()))
                {
                    co_await Reject(Wire, Rejection::Expired);
                }
                else
                {
                    const bool KeepOpen = Tokens.Reusable();
                    if (!KeepOpen)
                    {
                        ClosePairing(Wire);
                    }
                    const auto ConfirmationGeneration = PairGeneration;
                    Update();
                    Peer PeerInfo{Fingerprint, std::move(PeerName), {Remote, Options.Control},
                        Options.AutoDirectNewPeers && !Options.ManagedReceiver,
                        Invite ? Options.Internet.HubCertificate : std::nullopt};
                    const bool Approved =
                        (Options.AutoApproveDirectSessions && !Options.RequireLocalConsent)
                        ? true
                        : co_await Ask(Wire, PeerInfo, true, First.Kind == Kind::PairNamed);
                    if (Approved && ListenInterface && Wire->Open() && !Closing && LinkAllowed() &&
                        (!ShortPairing || ConfirmationGeneration == PairGeneration))
                    {
                        Remember(std::move(PeerInfo));
                        Status = "paired";
                        co_await Wire->Write(
                            Kind::Paired, MakePaired(Name, Options.Control), runtime::WireWait);
                        Update();
                    }
                    else
                    {
                        co_await Reject(Wire, Rejection::Declined);
                    }
                }
            }
            else if (ToolRoute &&
                (co_await HandleInboundToolRequest(
                    Wire, Fingerprint, First, LanAccountAuthorized, LinkAllowed)))
            {
            }
            else if (!PairingOnly && First.Kind == Kind::FileLink &&
                (!Invite || Invite->Purpose == "file"))
            {
                auto Current = Active;
                auto FileChannel = Current ? Current->Files : nullptr;
                boost::system::error_code EndpointError;
                const auto Expected = Current && Current->Wire
                    ? Current->Wire->Socket().remote_endpoint(EndpointError)
                    : Tcp::endpoint{};
                const bool FileAuthorized = WorkspaceRoute
                    ? Current && Current->HubTicket == Invite->WorkspaceRoute &&
                        Current->Info.Origin == ConnectionOrigin::Account
                    : Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
                if (FileChannel && Current->Info.Tool == SessionTool::Desktop &&
                    !FileChannel->Running() && Current->Ready && !Current->Stopped &&
                    Current->Info.Hosting && Current->Peer == Fingerprint && FileAuthorized &&
                    (Invite || (!EndpointError && runtime::IpOf(Expected) == Remote)) &&
                    PublicLink == (Current->Info.Route != MediaRoute::Lan) &&
                    Current->Info.SignalingViaHub == Invite.has_value() && Current->MediaResume &&
                    std::ranges::equal(First.Body, *Current->MediaResume))
                {
                    co_await FileChannel->Run(Wire, true);
                }
                else
                {
                    co_await Reject(Wire, Rejection::Untrusted);
                }
            }
            else if (!PairingOnly && (!Invite || Invite->Purpose == "control"))
            {
                if (Wire->ExtendedSession() && First.Kind == Kind::SourceInfo && First.Body.empty())
                {
                    Bytes Reply;
                    if (!Active &&
                        ((Options.ManagedReceiver && Options.SecureDesktop) ||
                            UserDesktopActive()) &&
                        !Options.TestPattern)
                    {
                        const auto Available = ActiveDisplays();
                        if (const auto Screen = runtime::PreferredDisplay(Available);
                            Screen != Available.end())
                        {
                            Reply = SourceReply(*Screen, Wire->NativeSession());
                        }
                    }
                    co_await Wire->Write(Kind::SourceInfoReply, std::move(Reply), runtime::WireWait);
                    First = co_await Wire->Read(runtime::WireWait);
                    if (!LinkAllowed())
                    {
                        co_await Reject(Wire, Rejection::Internet);
                        Wire->Close();
                        std::erase(Incoming, Wire);
                        co_return;
                    }
                }
                runtime::HostControlSession ControlSession;
                ControlSession.ClipboardAllowed = true;
                ControlSession.LanAccountAuthorized = LanAccountAuthorized;
                bool CarryControl = false;
                for (;;)
                {
                    if (!LinkAllowed())
                    {
                        co_await Reject(Wire, Rejection::Internet);
                        break;
                    }
                    runtime::HostResult Result = runtime::HostResult::Closed;
                    const bool ViewOnly = First.Kind == Kind::MobileView;
                    const bool Mobile = (First.Kind == Kind::MobileDesktop || ViewOnly) && ToolRoute;
                    if (Mobile || First.Kind == Kind::Connect || First.Kind == Kind::ConnectAv1 ||
                        First.Kind == Kind::ConnectAdvanced || First.Kind == Kind::ConnectWorkspace)
                    {
                        // 临时锁定或独立安全访问密码二次验证（默认关闭时零开销、完全向后兼容）
                        if (AccessLocked_)
                        {
                            co_await Wire->Write(
                                Kind::AccessAuthReply, Bytes{3u}, runtime::WireWait);
                            co_await Reject(Wire, Rejection::Declined);
                            break;
                        }
                        if (AccessPasswordSet_)
                        {
                            std::array<std::uint8_t, 16> Nonce{};
                            if (RAND_bytes(Nonce.data(), static_cast<int>(Nonce.size())) != 1)
                            {
                                co_await Reject(Wire, Rejection::Unavailable);
                                break;
                            }
                            Bytes Challenge;
                            Challenge.reserve(33);
                            Challenge.push_back(1u); // Status=1: Challenge
                            Challenge.insert(Challenge.end(), AccessPasswordSalt_.begin(),
                                AccessPasswordSalt_.end());
                            Challenge.insert(Challenge.end(), Nonce.begin(), Nonce.end());
                            co_await Wire->Write(
                                Kind::AccessAuthReply, std::move(Challenge), runtime::WireWait);
                            const auto AuthResp = co_await Wire->Read(runtime::SetupWait);
                            bool PasswordOk = false;
                            if (AuthResp.Kind == Kind::AccessAuth &&
                                AuthResp.Body.size() == Digest{}.size())
                            {
                                Digest Expected{};
                                unsigned int Len = 0;
                                if (HMAC(EVP_sha256(), AccessPasswordHash_.data(),
                                        static_cast<int>(AccessPasswordHash_.size()), Nonce.data(),
                                        Nonce.size(), Expected.data(), &Len) &&
                                    Len == Expected.size())
                                {
                                    PasswordOk = CRYPTO_memcmp(Expected.data(),
                                                     AuthResp.Body.data(), Expected.size()) == 0;
                                }
                            }
                            if (!PasswordOk)
                            {
                                co_await Wire->Write(
                                    Kind::AccessAuthReply, Bytes{2u}, runtime::WireWait);
                                co_await Reject(Wire, Rejection::Untrusted);
                                break;
                            }
                            co_await Wire->Write(
                                Kind::AccessAuthReply, Bytes{0u}, runtime::WireWait);
                        }
                        const auto Codec =
                            First.Kind == Kind::ConnectAv1 ? VideoCodec::Av1 : VideoCodec::H264;
                        const bool Workspace = First.Kind == Kind::ConnectWorkspace;
                        const bool Extended = Workspace || First.Kind == Kind::ConnectAdvanced;
                        const std::span<const std::uint8_t> Body(First.Body);
                        const bool MobileExtended =
                            Mobile && !Body.empty() && (Body.front() & 0x80u) != 0;
                        const std::uint8_t MobileRouteByte = Mobile && !Body.empty()
                            ? static_cast<std::uint8_t>(Body.front() & 0x7Fu)
                            : 0u;
                        if (Mobile &&
                            (Body.empty() ||
                                (Invite ? MobileRouteByte != 2 && MobileRouteByte != 3
                                        : MobileRouteByte != 0)))
                        {
                            co_await Reject(Wire, Rejection::Internet);
                            break;
                        }
                        ConnectRequest Request{};
                        bool NativeDirect = false;
                        bool PreferHevc = false;
                        bool AllowPhysicalFallback = false;
                        bool ExtendSecondScreen = false;
                        if (MobileExtended)
                        {
                            const auto Ext = Body.subspan(1);
                            if (Ext.size() != 13 && Ext.size() != 45)
                            {
                                throw ProtocolError("invalid extended mobile desktop request");
                            }
                            const auto ReadU16 = [&](std::size_t Offset) -> unsigned
                            {
                                return (unsigned{Ext[Offset]} << 8) | Ext[Offset + 1];
                            };
                            const auto ReadU32 = [&](std::size_t Offset) -> unsigned
                            {
                                return (unsigned{Ext[Offset]} << 24) |
                                    (unsigned{Ext[Offset + 1]} << 16) |
                                    (unsigned{Ext[Offset + 2]} << 8) | Ext[Offset + 3];
                            };
                            VideoConfig MobileVideo{};
                            MobileVideo.MaxWidth = ReadU16(0);
                            MobileVideo.MaxHeight = ReadU16(2);
                            MobileVideo.Fps = Ext[4];
                            MobileVideo.Kbps = ReadU32(5);
                            MobileVideo.JitterMs = ReadU16(9);
                            const auto Flags = Ext[11];
                            MobileVideo.Software = (Flags & 0x01u) != 0;
                            MobileVideo.VirtualDisplay = (Flags & 0x02u) != 0;
                            AllowPhysicalFallback = (Flags & 0x04u) != 0;
                            NativeDirect =
                                (Flags & 0x08u) != 0 && !PublicLink && !Options.TestPattern;
                            PreferHevc = (Flags & 0x10u) != 0;
                            ExtendSecondScreen = (Flags & 0x20u) != 0;
                            const bool PreferHdr10 = (Flags & 0x40u) != 0;
                            if (ExtendSecondScreen)
                            {
                                MobileVideo.VirtualDisplay = true;
                            }
                            if (PreferHdr10 && PreferHevc && NativeDirect)
                            {
                                MobileVideo.Color = VideoColor::Hdr10;
                                Request.HdrSink = true;
                            }
                            MobileVideo.Codec = VideoCodec::H264;
                            const auto Pixels =
                                std::uint64_t{MobileVideo.MaxWidth} * MobileVideo.MaxHeight;
                            const unsigned MaxAllowedKbps = NativeDirect ? 500000u : MaxVideoKbps;
                            if (MobileVideo.MaxWidth < 320 || MobileVideo.MaxWidth > 3840 ||
                                MobileVideo.MaxHeight < 180 || MobileVideo.MaxHeight > 3840 ||
                                Pixels > 3840ull * 2160ull || MobileVideo.Fps < 15 ||
                                MobileVideo.Fps > 144 || MobileVideo.Kbps < 500 ||
                                MobileVideo.Kbps > MaxAllowedKbps || MobileVideo.JitterMs < 10 ||
                                MobileVideo.JitterMs > 300)
                            {
                                throw ProtocolError("invalid extended mobile video configuration");
                            }
                            // 仅在主机明确禁用或根本未安装 SudoVDA 驱动时提前回退；
                            // 若驱动短暂处于 DriverBusy（如移动端刚切换分辨率重连），交由 Host() 内 3 秒重试循环等待释放，绝不误杀虚拟屏。
                            if (!ExtendSecondScreen && MobileVideo.VirtualDisplay && AllowPhysicalFallback &&
                                (!Options.AllowVirtualDisplay ||
                                    ProbeVirtualDisplay() == DisplayStatus::DriverMissing))
                            {
                                MobileVideo.VirtualDisplay = false;
                            }
                            Request.Quality = MobileVideo;
                            if (Ext[12] == 1)
                            {
                                if (Ext.size() != 45)
                                {
                                    throw ProtocolError("missing mobile resume token");
                                }
                                Digest ResumeToken{};
                                std::ranges::copy(Ext.subspan(13, 32), ResumeToken.begin());
                                Request.Resume = ResumeToken;
                            }
                            else if (Ext[12] != 0 || Ext.size() != 13)
                            {
                                throw ProtocolError("unexpected mobile resume payload");
                            }
                            Request.Route = static_cast<MediaRoute>(MobileRouteByte);
                        }
                        else
                        {
                            Request = Extended ? ReadAdvancedConnect(First.Body, Workspace)
                                               : ReadConnect(Mobile ? Body.subspan(1) : Body, Codec);
                            if (Mobile)
                            {
                                Request.Route = static_cast<MediaRoute>(MobileRouteByte);
                            }
                        }
                        if (PublicLink != (Request.Route != MediaRoute::Lan) ||
                            !CanUseRoute(Request.Route, Invite.has_value()))
                        {
                            co_await Reject(Wire, Rejection::Internet);
                            Result = runtime::HostResult::Retry;
                        }
                        else
                        {
                            if (WorkspaceRoute)
                            {
                                Request.Resume.reset();
                                if (Invite->Origin == ConnectionOrigin::Assistance)
                                {
                                    Request.Clipboard = Request.Audio = Request.Files = false;
                                }
                            }
                            Result = co_await Host(Wire, Local, Remote, Fingerprint, Request,
                                Extended, Workspace, WorkspaceRoute ? &*Invite : nullptr,
                                ControlSession,
                                Mobile ? media::LanPorts::SystemAssigned
                                       : media::LanPorts::Application,
                                ViewOnly ? SessionTool::View : SessionTool::Desktop, NativeDirect,
                                PreferHevc, AllowPhysicalFallback, ExtendSecondScreen);
                        }
                    }
                    else if (WorkspaceRoute && First.Kind == Kind::Restart && First.Body.empty())
                    {
                        Result = runtime::HostResult::Restart;
                    }
                    else
                    {
                        co_await Reject(Wire, Rejection::Protocol);
                    }
                    if (Result == runtime::HostResult::Switching)
                    {
                        CarryControl = true;
                    }
                    if ((!WorkspaceRoute && !CarryControl) ||
                        Result == runtime::HostResult::Closed || !LinkAllowed() || !Wire->Open())
                    {
                        break;
                    }
                    if (Result == runtime::HostResult::Switching)
                    {
                        co_await Wire->Write(Kind::VideoSwitch, {}, runtime::WireWait);
                    }
                    else if (Result == runtime::HostResult::Restart)
                    {
                        co_await Wire->Write(Kind::Restart, {}, runtime::WireWait);
                    }
                    First = co_await Wire->Read(runtime::SetupWait);
                }
            }
            else
            {
                co_await Reject(Wire, Rejection::Protocol);
            }
        }
        catch (const std::exception&)
        {
            // Transport failures from unknown devices do not replace active session status.
        }
        Wire->Close();
        std::erase(Incoming, Wire);
    }
} // namespace lr::windows
