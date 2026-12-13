#include <LanRemote/Signaling/Control.hpp>

#ifdef _WIN32
#include <mstcpip.h>
#endif

namespace lr
{

    ControlChannel::ControlChannel(asio::any_io_executor Executor, TlsContext& Context, bool Server)
        : Stream(Executor, Context.Native()), Timer(Executor), Server(Server)
    {
    }

    ControlChannel::Deadline::Deadline(ControlChannel& Channel, Duration Timeout) : Channel(Channel)
    {
        const auto Operation = ++Channel.Operation;
        Channel.Timer.expires_after(Timeout);
        Channel.Timer.async_wait(
            [Weak = Channel.weak_from_this(), Operation](boost::system::error_code Error)
            {
                if (Error)
                    return;
                if (auto Self = Weak.lock(); Self && Self->Operation == Operation)
                    Self->Close();
            });
    }

    ControlChannel::Deadline::~Deadline()
    {
        ++Channel.Operation;
        Channel.Timer.cancel();
    }

    asio::awaitable<void> ControlChannel::Connect(IPv4 Local, Address Remote, Duration Timeout)
    {
        Socket().open(Tcp::v4());
        Socket().bind({asio::ip::address_v4(Local.Value), 0});
        Deadline Deadline(*this, Timeout);
        co_await Socket().async_connect({asio::ip::address_v4(Remote.Ip.Value), Remote.Port},
            asio::use_awaitable);
    }

    asio::awaitable<Digest> ControlChannel::Handshake(PeerCheck Authorize, Duration Timeout)
    {
        if (!Server)
        {
            std::array<unsigned char, NativeSessionAlpn.size() + SessionCapabilitiesAlpn.size() + 2>
                Protocol{};
            auto Out = Protocol.begin();
            for (const auto Name : {NativeSessionAlpn, SessionCapabilitiesAlpn})
            {
                *Out++ = static_cast<unsigned char>(Name.size());
                Out = std::ranges::copy(Name, Out).out;
            }
            if (SSL_set_alpn_protos(Stream.native_handle(), Protocol.data(),
                    static_cast<unsigned>(Protocol.size())) != 0)
                throw ProtocolError("could not offer control capabilities");
        }
        Stream.set_verify_callback(
            [this, Authorize = std::move(Authorize)](bool Preverified, asio::ssl::verify_context& Ctx)
            {
                try
                {
                    if (VerifyDeviceCertificate(Preverified, Ctx) &&
                        Authorize(
                            CertificateFingerprint(X509_STORE_CTX_get_current_cert(Ctx.native_handle()))))
                        return true;
                }
                catch (...)
                {
                }
                RejectedIdentity = true;
                return false;
            });
        Deadline Deadline(*this, Timeout);
        Socket().set_option(Tcp::no_delay(true));
#ifdef _WIN32
        if (!ViaHub() && Socket().is_open())
        {
            tcp_keepalive KeepAlive{};
            KeepAlive.onoff = 1;
            KeepAlive.keepalivetime = 3000;
            KeepAlive.keepaliveinterval = 1000;
            DWORD Returned = 0;
            WSAIoctl(Socket().native_handle(), SIO_KEEPALIVE_VALS, &KeepAlive, sizeof(KeepAlive), nullptr, 0,
                &Returned, nullptr, nullptr);
            // 标记控制/心跳/热切屏信令为 DSCP EF (0xB8)，在 Wi-Fi WMM 硬件队列中优先于大流量视频包，压低 RTT 抖动
            const int DscpEf = 0xB8;
            setsockopt(Socket().native_handle(), IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&DscpEf),
                sizeof(DscpEf));
        }
#endif
        using Mode = asio::ssl::stream_base;
        co_await Stream.async_handshake(Server ? Mode::server : Mode::client, asio::use_awaitable);
        const unsigned char* Selected = nullptr;
        unsigned Length = 0;
        SSL_get0_alpn_selected(Stream.native_handle(), &Selected, &Length);
        const auto Protocol =
            Length ? std::string_view(reinterpret_cast<const char*>(Selected), Length) : std::string_view{};
        NativeNegotiated = Protocol == NativeSessionAlpn;
        CapabilitiesNegotiated = NativeNegotiated || Protocol == SessionCapabilitiesAlpn;
        co_return CertificateFingerprint(SSL_get0_peer_certificate(Stream.native_handle()));
    }

    asio::awaitable<void> ControlChannel::Write(Kind Kind, Bytes Body, Duration Timeout)
    {
        const auto Packet = Encode({Kind, std::move(Body)});
        co_await WritePacket(Packet, Timeout);
    }

    asio::awaitable<void> ControlChannel::WritePacket(std::span<const std::uint8_t> Packet, Duration Timeout)
    {
        if (Packet.size() < HeaderSize ||
            DecodeHeader(Packet.first<HeaderSize>()).second != Packet.size() - HeaderSize)
        {
            throw ProtocolError("invalid outgoing frame");
        }
        Deadline Deadline(*this, Timeout);
        co_await asio::async_write(Stream, asio::buffer(Packet.data(), Packet.size()), asio::use_awaitable);
    }

    asio::awaitable<Message> ControlChannel::Read(Duration Timeout)
    {
        Message Message{};
        Message.Kind = co_await ReadInto(Message.Body, Timeout);
        co_return Message;
    }

    asio::awaitable<Kind> ControlChannel::ReadInto(Bytes& Body, Duration Timeout)
    {
        Deadline Deadline(*this, Timeout);
        std::array<std::uint8_t, HeaderSize> Header{};
        co_await asio::async_read(Stream, asio::buffer(Header), asio::use_awaitable);
        const auto [MessageKind, Length] = DecodeHeader(Header);
        Body.resize(Length);
        if (Length != 0)
            co_await asio::async_read(Stream, asio::buffer(Body), asio::use_awaitable);
        co_return MessageKind;
    }

    void ControlChannel::Close()
    {
        Stream.next_layer().Close();
    }

    void ControlTransport::Close()
    {
        if (Hub)
        {
            Hub->Close();
            return;
        }
        boost::system::error_code Ignored;
        Direct.shutdown(Tcp::socket::shutdown_both, Ignored);
        Direct.close(Ignored);
    }

} // namespace lr
