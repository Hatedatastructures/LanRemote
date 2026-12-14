#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Signaling/TurnTls.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::Route(IPv4 PeerIp)
        -> std::optional<Interface>
    {
        if (Options.TestInterface && Options.TestInterface->Allows(PeerIp))
        {
            return Options.TestInterface;
        }
        return RouteTo(PeerIp);
    }

    auto DesktopService::State::InternetAddress(IPv4 PeerIp) const
        -> bool
    {
        const auto Mode = Options.Internet.RouteMode;
        return Options.Internet.Enabled && Mode != RouteMode::Lan && Mode != RouteMode::Proxy &&
            (PeerIp.IsPublicUnicast() || (Options.TestInternet && PeerIp.Value == 0x7f000001));
    }

    auto DesktopService::State::UsingHub() const
        -> bool
    {
        return Options.Internet.Enabled && Options.Internet.UseHub &&
            Options.Internet.RouteMode != RouteMode::Lan;
    }

    auto DesktopService::State::UsingProxy() const
        -> bool
    {
        return Options.Internet.RouteMode == RouteMode::Proxy;
    }

    auto DesktopService::State::OutboundProxy() const
        -> ProxySettings
    {
        return UsingProxy() ? Options.Internet.Proxy : ProxySettings{};
    }

    auto DesktopService::State::HubAddress() const
        -> Address
    {
        return {Options.Internet.HubAddress, static_cast<std::uint16_t>(Options.Internet.HubPort)};
    }

    auto DesktopService::State::HubInterface(IPv4 Selected) const
        -> IPv4
    {
        if (UsingProxy())
        {
            return {};
        }
        return Options.Internet.HubAddress.Value == 0x7f000001 ? Options.Internet.HubAddress
                                                               : Selected;
    }

    auto DesktopService::State::CanUseRoute(MediaRoute Transport, bool ViaHub) const
        -> bool
    {
        switch (Options.Internet.RouteMode)
        {
        case RouteMode::Lan:
            return Transport == MediaRoute::Lan;
        case RouteMode::Direct:
            return Transport == MediaRoute::Lan || Transport == MediaRoute::Internet;
        case RouteMode::Relay:
            if (Transport == MediaRoute::Lan || Transport == MediaRoute::Internet)
            {
                return false;
            }
            break;
        case RouteMode::Proxy:
            return ViaHub && UsingHub() && Transport == MediaRoute::TurnTls;
        default:
            break;
        }
        if (Transport == MediaRoute::Lan || Transport == MediaRoute::Internet)
        {
            return true;
        }
        const auto& Internet = Options.Internet;
        if (ViaHub)
        {
            return UsingHub() && (Transport == MediaRoute::TurnTls || Internet.UdpPort != 0);
        }
        if (!Internet.Relay.Value || Internet.User.empty())
        {
            return false;
        }
        return Transport == MediaRoute::TurnUdp ? Internet.UdpPort != 0
                                                : Internet.TlsPort && Internet.RelayCertificate;
    }

    auto DesktopService::State::IceConfig(MediaRoute Transport,
        std::unique_ptr<TurnTlsBridge>& Bridge, IPv4& Local, runtime::Session& Current)
        -> asio::awaitable<media::IceConfig>
    {
        auto Internet = Options.Internet;
        const bool ViaHub = Current.Info.SignalingViaHub;
        if (ViaHub)
        {
            if (!UsingHub())
            {
                throw ProtocolError("self-hosted service is disabled");
            }
            Internet.Relay = Internet.HubAddress;
            Internet.TlsPort = Internet.HubPort;
            Internet.RelayCertificate = Internet.HubCertificate;
            Local = HubInterface(Local);
            if (Transport == MediaRoute::TurnUdp || Transport == MediaRoute::TurnTls)
            {
                auto Request = std::make_shared<HubLink>(Io.get_executor(), Client);
                Current.CredentialRequest = Request;
                const bool RequestTurnPort = Transport == MediaRoute::TurnUdp;
                if (Current.HubTicket)
                {
                    co_await OpenWorkspaceHub(Request, {}, RequestTurnPort);
                }
                else
                {
                    co_await Request->Open(Local, HubAddress(), *Internet.HubCertificate,
                        runtime::WireWait, OutboundProxy(), HubProtocol::Legacy, RequestTurnPort);
                }
                co_await Request->Write(
                    Current.HubTicket ? "CREDS " + Hex(*Current.HubTicket) : "CREDS",
                    runtime::WireWait);
                const auto Reply = co_await Request->Read(runtime::WireWait);
                Request->Close();
                Current.CredentialRequest.reset();
                std::istringstream Fields(Reply);
                std::string Command;
                std::string Trailing;
                unsigned ReportedPort = 0;
                if (!(Fields >> Command >> Internet.User >> Internet.Password) ||
                    Command != "TURN" || Internet.Password.size() != 28 ||
                    (Request->ReportsTurnPort() &&
                        (!(Fields >> ReportedPort) || ReportedPort > 65535)) ||
                    Fields >> Trailing)
                {
                    throw ProtocolError("self-hosted service refused TURN credentials");
                }
                if (ReportedPort)
                {
                    Internet.UdpPort = ReportedPort;
                }
                const auto Separator = Internet.User.find(':');
                const auto Principal = Separator == std::string::npos
                    ? std::nullopt
                    : Unhex(std::string_view(Internet.User).substr(Separator + 1));
                if (!Principal || (!Current.HubTicket && *Principal != DeviceIdentity.Fingerprint))
                {
                    throw ProtocolError("self-hosted service refused TURN credentials");
                }
                const auto End = Internet.User.data() + Separator;
                std::int64_t Expiry{};
                const auto Parsed = std::from_chars(Internet.User.data(), End, Expiry);
                const auto Now = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                                     .count();
                if (Parsed.ec != std::errc{} || Parsed.ptr != End || Expiry <= Now)
                {
                    throw ProtocolError("self-hosted TURN credentials expired");
                }
                const auto Lifetime = std::chrono::seconds(Expiry - Now);
                Current.RenewRelayAt =
                    Clock::now() + Lifetime - std::min(std::chrono::seconds(60), Lifetime / 4);
            }
        }
        media::IceConfig Result{Transport, Internet.Relay, {}, {},
            Options.TestInternet && !Options.TestPublicCandidatesOnly};
        if (Transport == MediaRoute::Internet && Internet.Relay.Value && Internet.UdpPort)
        {
            Result.StunUri = "stun://" + Internet.Relay.Str() + ':' + std::to_string(Internet.UdpPort);
        }
        else if (Transport == MediaRoute::TurnUdp)
        {
            Current.Info.TurnUdpPort = Internet.UdpPort;
            Result.TurnUri = TurnUri(Internet);
        }
        else if (Transport == MediaRoute::TurnTls)
        {
            Bridge = std::make_unique<TurnTlsBridge>(Io.get_executor(),
                Address{Internet.Relay, static_cast<std::uint16_t>(Internet.TlsPort)},
                *Internet.RelayCertificate, ViaHub, OutboundProxy());
            Local = {0x7f000001};
            Result.TurnUri = TurnUri(Internet, Bridge->Port());
        }
        co_return Result;
    }

    auto DesktopService::State::OpenHubTunnel(const std::shared_ptr<ControlChannel>& Wire,
        IPv4 Local, std::string Command)
        -> asio::awaitable<void>
    {
        if (!UsingHub())
        {
            throw ProtocolError("self-hosted service is disabled");
        }
        auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
        Wire->AttachHub(Link);
        co_await Link->Open(HubInterface(Local), HubAddress(), *Options.Internet.HubCertificate,
            runtime::WireWait, OutboundProxy());
        co_await Link->Write(std::move(Command), runtime::WireWait);
        CheckHubReply(co_await Link->Read(runtime::SetupWait), "OK");
    }

    auto DesktopService::State::JoinHub(std::shared_ptr<ControlChannel> Wire,
        runtime::HubInvitation Invite)
        -> asio::awaitable<void>
    {
        const bool ShortPairing = Invite.Purpose == "pair-code";
        const auto Current = [this, RegistrationGeneration = Invite.Generation,
                                 PairingGeneration = Invite.PairGeneration, ShortPairing]
        {
            return !Closing && ListenInterface && RegistrationGeneration == HubGeneration &&
                (!ShortPairing ||
                    (PairOfferSent && PairingGeneration == PairGeneration &&
                        Tokens.Active(Clock::now())));
        };
        try
        {
            if (!Current())
            {
                throw ProtocolError("registration changed");
            }
            const auto Local = ListenInterface->Address;
            const auto Remote = HubAddress().Ip;
            co_await OpenHubTunnel(Wire, Local, "JOIN " + Invite.Ticket);
            if (Current() && Wire->Open())
            {
                const bool Pairing = ShortPairing || Invite.Purpose == "pair";
                co_await Inbound(Wire, Local, Remote, Pairing, true, std::move(Invite));
                if (ShortPairing && Current())
                {
                    ClosePairing();
                    Update();
                }
            }
        }
        catch (const std::exception&)
        {
        }
        Wire->Close();
        if (ShortPairJoin == Wire)
        {
            ShortPairJoin.reset();
        }
        std::erase(Incoming, Wire);
    }

    auto DesktopService::State::RegisterHub(std::uint64_t Generation)
        -> asio::awaitable<void>
    {
        auto Delay = std::chrono::seconds(1);
        while (!Closing && ListenInterface && Generation == HubGeneration && UsingHub())
        {
            auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
            Registration = Link;
            try
            {
                co_await Link->Open(HubInterface(ListenInterface->Address), HubAddress(),
                    *Options.Internet.HubCertificate, runtime::WireWait, OutboundProxy());
                co_await Link->Write("LISTEN", runtime::WireWait);
                CheckHubReply(co_await Link->Read(runtime::WireWait), "READY");
                if (Generation != HubGeneration)
                {
                    co_return;
                }
                HubOnline = true;
                HubStatus.clear();
                Delay = std::chrono::seconds(1);
                Update();
                while (Generation == HubGeneration && !Closing)
                {
                    const auto Frame = co_await Link->Read(std::chrono::seconds(65));
                    if (Generation != HubGeneration || Closing)
                    {
                        break;
                    }
                    if (Frame == "PING")
                    {
                        co_await Link->Write("PONG", runtime::WireWait);
                        continue;
                    }
                    std::istringstream In(Frame);
                    std::string Command;
                    std::string Ticket;
                    std::string PeerHex;
                    std::string Purpose;
                    std::string Extra;
                    if (!(In >> Command >> Ticket >> PeerHex >> Purpose) || In >> Extra ||
                        Command != "IN" || !Unhex(Ticket) ||
                        (Purpose != "pair" && Purpose != "pair-code" && Purpose != "control" &&
                            Purpose != "file"))
                    {
                        throw ProtocolError("invalid self-hosted invitation");
                    }
                    const auto Id = Unhex(PeerHex);
                    if (!Id)
                    {
                        throw ProtocolError("invalid self-hosted peer identity");
                    }
                    const bool ShortPairing = Purpose == "pair-code";
                    const bool Pairing = ShortPairing || Purpose == "pair";
                    const bool Admitted = Pairing ? Tokens.Active(Clock::now()) &&
                            (ShortPairing ? PairOfferSent && !ShortPairJoin
                                          : Code && Code->HubCertificate)
                                                  : Trust.Find(*Id) != nullptr;
                    const bool FileSession = Active && Active->Ready && Active->Peer == *Id &&
                        Active->Info.SignalingViaHub;
                    if (!Admitted || Incoming.size() >= 6 || *Id == DeviceIdentity.Fingerprint ||
                        (Purpose == "file" && !FileSession))
                    {
                        co_await Link->Write("SKIP " + Ticket, runtime::WireWait);
                        continue;
                    }
                    auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Server, true);
                    if (ShortPairing)
                    {
                        ShortPairJoin = Wire;
                    }
                    Incoming.push_back(Wire);
                    runtime::HubInvitation Invite{*Id, std::move(Ticket), std::move(Purpose),
                        Generation};
                    Invite.PairGeneration = PairGeneration;
                    asio::co_spawn(Io, JoinHub(Wire, std::move(Invite)), asio::detached);
                }
            }
            catch (const std::exception& Error)
            {
                if (Generation == HubGeneration)
                {
                    HubStatus = Error.what();
                }
            }
            Link->Close();
            if (Generation != HubGeneration || Closing)
            {
                co_return;
            }
            Registration.reset();
            HubOnline = false;
            if (PairOfferLink)
            {
                PairOfferLink->Close();
            }
            if (PairOffer)
            {
                ClosePairing();
            }
            Update();
            if (std::exchange(RefreshHubRequested_, false))
            {
                Delay = std::chrono::seconds(1);
                continue;
            }
            HubRetry.expires_after(Delay);
            boost::system::error_code Ignored;
            co_await HubRetry.async_wait(asio::redirect_error(asio::use_awaitable, Ignored));
            Delay = std::min(std::chrono::seconds(10), Delay * 2);
        }
    }

    auto DesktopService::State::StopHubRegistration()
        -> void
    {
        ++HubGeneration;
        RefreshHubRequested_ = false;
        if (Registration)
        {
            Registration->Close();
        }
        if (PairOfferLink)
        {
            PairOfferLink->Close();
        }
        Registration.reset();
        HubRetry.cancel();
        HubOnline = false;
        HubStatus.clear();
        if (AccountReceiver)
        {
            AccountReceiver->Close();
        }
        AccountReceiver.reset();
        Account.Online = false;
        EndAssistance();
        for (auto& Wire : Incoming)
        {
            if (Wire->ViaHub())
            {
                Wire->Close();
            }
        }
    }

    auto DesktopService::State::StartHubRegistration()
        -> void
    {
        if (ListenInterface && UsingHub())
        {
            asio::co_spawn(Io, RegisterHub(HubGeneration), asio::detached);
        }
        StartAccountReceiver();
    }

    auto DesktopService::State::VerifyRelay(InternetSettings Settings,
        std::optional<Digest> Invitation)
        -> asio::awaitable<std::string>
    {
        if (EnrollmentLink || Closing)
        {
            co_return "已有中转登记正在进行，请稍候。";
        }
        auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
        EnrollmentLink = Link;
        std::string Error;
        try
        {
            const auto Proxy =
                Settings.RouteMode == RouteMode::Proxy ? Settings.Proxy : ProxySettings{};
            const Address TargetAddress{
                Settings.HubAddress, static_cast<std::uint16_t>(Settings.HubPort)};
            co_await Link->Open({}, TargetAddress, *Settings.HubCertificate, runtime::WireWait,
                Proxy);
            co_await Link->Write(Invitation ? "ENROLL " + Hex(*Invitation) : "CREDS",
                runtime::WireWait);
            const auto Reply = co_await Link->Read(runtime::WireWait);
            if (Reply == "ERR invite")
            {
                Error = "连接码已使用、过期或无效。请对方为这台电脑生成新码。";
            }
            else if (Reply == "ERR enrollment-off")
            {
                Error = "中转服务尚未开启设备登记。请服务提供者更新配置。";
            }
            else if (Reply == "ERR busy")
            {
                Error = "中转服务正忙。请用原连接码稍后重试。";
            }
            else if (!Invitation && Reply == "ERR denied")
            {
                Error = "这是旧版服务码，本机还未登记。请对方提供包含设备邀请的新连接码。";
            }
            else if (Invitation ? Reply != "ENROLLED" : !Reply.starts_with("TURN "))
            {
                Error = "中转服务未确认登记。请核对连接码和服务版本。";
            }
        }
        catch (const std::exception&)
        {
            Error = Link->CertificateRejected()
                ? "服务身份与连接码不符或证书已过期。请向服务提供者重新获取连接码。"
                : "无法连接中转服务。请检查网络或让服务提供者确认服务已启动。";
        }
        Link->Close();
        EnrollmentLink.reset();
        co_return Error;
    }
} // namespace lr::windows
