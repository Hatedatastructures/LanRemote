#include <LanRemote/Signaling/Hub.hpp>
#include <LanRemote/Signaling/HubWorkspace.hpp>
#include <boost/asio.hpp>
#include <algorithm>
#include <charconv>

namespace lr
{
    namespace
    {
        constexpr std::string_view LegacyAlpn = "lanremote-hub/1", WorkspaceAlpn = "lanremote-hub/2";
        constexpr std::string_view LegacyTurnPortAlpn = "lanremote-hub/1+turn-port";
        constexpr std::string_view WorkspaceTurnPortAlpn = "lanremote-hub/2+turn-port";
        constexpr std::size_t MaxFrame = 384;
        constexpr std::chrono::seconds MaxPairCodeTtl{120};

        bool ValidFrame(std::string_view Text)
        {
            return !Text.empty() && Text.size() <= MaxFrame &&
                std::ranges::all_of(Text, [](unsigned char C) { return C >= 32 && C <= 126; });
        }
    } // namespace

    bool ValidHubPairCode(std::string_view Code)
    {
        return Code.size() == 8 && std::ranges::all_of(Code, [](char C) { return C >= '0' && C <= '9'; });
    }

    HubLink::HubLink(asio::any_io_executor Executor, TlsContext& Credentials)
        : Outer(Executor, Credentials.Native()), Timer(Executor)
    {
    }

    HubLink::Deadline::Deadline(HubLink& Channel, Duration Timeout)
        : Deadline(Channel, Clock::now() + Timeout)
    {
    }

    HubLink::Deadline::Deadline(HubLink& Channel, Clock::time_point Expiry) : Link(Channel)
    {
        const auto CurrentSerial = ++Link.Serial;
        Link.Timer.expires_at(Expiry);
        Link.Timer.async_wait(
            [Weak = Link.weak_from_this(), CurrentSerial](const boost::system::error_code& Error)
            {
                if (!Error)
                    if (auto Owner = Weak.lock(); Owner && Owner->Serial == CurrentSerial)
                        Owner->Close();
            });
    }

    HubLink::Deadline::~Deadline()
    {
        ++Link.Serial;
        Link.Timer.cancel();
    }

    asio::awaitable<void> HubLink::Open(IPv4 Local, Address Service, Digest Pin, Duration Timeout,
        ProxySettings Proxy, HubProtocol Protocol, bool RequestTurnPort)
    try
    {
        if (Closed)
            throw std::runtime_error("self-hosted connection cancelled");
        const auto Expiry = Clock::now() + Timeout;
        const bool Proxied = Proxy.Type != ProxyType::None;
        if (Proxied)
            co_await Dial.Connect(Local, Service, std::move(Proxy), Expiry);
        Deadline Deadline(*this, Expiry);
        if (!Proxied)
        {
            Socket().open(Tcp::v4());
            Socket().bind({asio::ip::address_v4(Local.Value), 0});
            co_await Socket().async_connect({asio::ip::address_v4(Service.Ip.Value), Service.Port},
                asio::use_awaitable);
        }
        Socket().set_option(Tcp::no_delay(true));
        const auto Alpn = Protocol == HubProtocol::Workspace ? WorkspaceAlpn : LegacyAlpn;
        const auto WithTurnPort =
            Protocol == HubProtocol::Workspace ? WorkspaceTurnPortAlpn : LegacyTurnPortAlpn;
        std::array<unsigned char, LegacyAlpn.size() + LegacyTurnPortAlpn.size() + 2> Offered{};
        unsigned OfferedSize = 0;
        const auto Offer = [&](std::string_view Name)
        {
            Offered[OfferedSize++] = static_cast<unsigned char>(Name.size());
            std::ranges::copy(Name, Offered.begin() + OfferedSize);
            OfferedSize += static_cast<unsigned>(Name.size());
        };
        if (RequestTurnPort)
            Offer(WithTurnPort);
        Offer(Alpn);
        if (SSL_set_alpn_protos(Outer.native_handle(), Offered.data(), OfferedSize) != 0)
            throw ProtocolError("self-hosted ALPN setup failed");
        Outer.set_verify_callback(
            [this, Pin](bool, asio::ssl::verify_context& Ctx)
            {
                auto* Store = Ctx.native_handle();
                if (X509_STORE_CTX_get_error_depth(Store) != 0)
                    return true;
                auto* Leaf = X509_STORE_CTX_get_current_cert(Store);
                try
                {
                    if (Leaf && CertificateFingerprint(Leaf) == Pin &&
                        X509_cmp_current_time(X509_get0_notBefore(Leaf)) < 0 &&
                        X509_cmp_current_time(X509_get0_notAfter(Leaf)) > 0)
                        return true;
                }
                catch (...)
                {
                }
                RejectedCertificate = true;
                return false;
            });
        boost::system::error_code Error;
        co_await Outer.async_handshake(asio::ssl::stream_base::client,
            asio::redirect_error(asio::use_awaitable, Error));
        if (Error)
            throw ProtocolError("self-hosted TLS failed: verify the server certificate and device admission");
        const unsigned char* Selected = nullptr;
        unsigned Length = 0;
        SSL_get0_alpn_selected(Outer.native_handle(), &Selected, &Length);
        const auto SelectedAlpn =
            Length ? std::string_view(reinterpret_cast<const char*>(Selected), Length) : std::string_view{};
        TurnPortNegotiated = RequestTurnPort && SelectedAlpn == WithTurnPort;
        if (SelectedAlpn != Alpn && !TurnPortNegotiated)
        {
            throw ProtocolError("self-hosted service did not negotiate LanRemote");
        }
        PairCommandReady = Protocol == HubProtocol::Legacy;
    }
    catch (...)
    {
        Close();
        throw;
    }

    asio::awaitable<void> HubLink::Write(std::string Message, Duration Timeout)
    {
        if (!ValidFrame(Message))
            throw ProtocolError("invalid self-hosted command");
        PairCommandReady = false;
        const std::array<unsigned char, 2> Header{static_cast<unsigned char>(Message.size() >> 8),
            static_cast<unsigned char>(Message.size())};
        std::array<asio::const_buffer, 2> Buffers{asio::buffer(Header), asio::buffer(Message)};
        Deadline Deadline(*this, Timeout);
        co_await asio::async_write(Outer, Buffers, asio::use_awaitable);
    }

    asio::awaitable<std::string> HubLink::Read(Duration Timeout)
    {
        Deadline Deadline(*this, Timeout);
        std::array<unsigned char, 2> Header{};
        co_await asio::async_read(Outer, asio::buffer(Header), asio::use_awaitable);
        const auto Length = static_cast<std::size_t>(Header[0]) * 256 + Header[1];
        if (!Length || Length > MaxFrame)
            throw ProtocolError("invalid self-hosted frame length");
        std::string Value(Length, '\0');
        co_await asio::async_read(Outer, asio::buffer(Value), asio::use_awaitable);
        if (!ValidFrame(Value))
            throw ProtocolError("invalid self-hosted reply");
        co_return Value;
    }

    asio::awaitable<std::string> HubLink::PairCommand(std::string Command, Duration Timeout)
    {
        if (!PairCommandReady)
            throw ProtocolError("pairing code requires a fresh pinned relay connection");
        co_await Write(std::move(Command), Timeout);
        auto Reply = co_await Read(Timeout);
        if (Reply == "ERR denied" || Reply == "ERR timeout")
            throw ProtocolError("relay pairing code or request rejected");
        if (Reply.starts_with("ERR "))
            CheckHubReply(Reply, {});
        co_return Reply;
    }

    asio::awaitable<HubPairCode> HubLink::PublishPairCode(Digest Token, std::chrono::seconds Ttl,
        Duration Timeout)
    {
        if (Ttl.count() <= 0 || Ttl > MaxPairCodeTtl)
            throw ProtocolError("invalid relay pairing code lifetime");
        auto Reply =
            co_await PairCommand("PAIR-OFFER " + Hex(Token) + ' ' + std::to_string(Ttl.count()), Timeout);
        auto Fields = HubFields(Reply);
        if (Fields.size() != 3 || Fields[0] != "PAIR-CODE" || !ValidHubPairCode(Fields[1]))
            throw ProtocolError("invalid relay pairing code reply");
        const auto& Lifetime = Fields[2];
        unsigned Seconds = 0;
        const auto [End, Error] =
            std::from_chars(Lifetime.data(), Lifetime.data() + Lifetime.size(), Seconds);
        if (Error != std::errc{} || End != Lifetime.data() + Lifetime.size() || Seconds == 0 ||
            Seconds > Ttl.count())
            throw ProtocolError("invalid relay pairing code lifetime");
        co_return HubPairCode{std::move(Fields[1]), std::chrono::seconds(Seconds)};
    }

    asio::awaitable<void> HubLink::CancelPairCode(Digest Token, Duration Timeout)
    {
        CheckHubReply(co_await PairCommand("PAIR-CANCEL " + Hex(Token), Timeout), "OK");
    }

    asio::awaitable<HubPairTarget> HubLink::RedeemPairCode(std::string Code, Duration Timeout)
    try
    {
        if (!ValidHubPairCode(Code))
            throw ProtocolError("invalid relay pairing code");
        auto Reply = co_await PairCommand("PAIR-REDEEM " + Code, Timeout);
        const auto Fields = HubFields(Reply);
        if (Fields.size() != 3 || Fields[0] != "OK")
            throw ProtocolError("invalid relay pairing route reply");
        const auto Fingerprint = Unhex(Fields[1]), Token = Unhex(Fields[2]);
        if (!Fingerprint || !Token ||
            *Fingerprint == CertificateFingerprint(SSL_get_certificate(Outer.native_handle())))
            throw ProtocolError("invalid relay pairing route identity");
        co_return HubPairTarget{*Fingerprint, *Token};
    }
    catch (...)
    {
        Close();
        throw;
    }

    void HubLink::Close()
    {
        Closed = true;
        PairCommandReady = false;
        Dial.Cancel();
        Timer.cancel();
        boost::system::error_code Ignored;
        Socket().shutdown(Tcp::socket::shutdown_both, Ignored);
        Socket().close(Ignored);
    }

    void CheckHubReply(std::string_view Reply, std::string_view Expected)
    {
        if (Reply == Expected)
            return;
        if (Reply == "ERR offline")
            throw HubUnavailable("the device is offline on the self-hosted service");
        if (Reply == "ERR busy" || Reply == "ERR quota")
            throw HubUnavailable("the self-hosted service is busy");
        if (Reply == "ERR denied" || Reply == "ERR admission")
            throw ProtocolError("self-hosted service denied device admission");
        throw ProtocolError("self-hosted service declined the connection");
    }

} // namespace lr
