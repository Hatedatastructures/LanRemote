#include <LanRemote/Signaling/TurnTls.hpp>

#include <algorithm>
#include <atomic>

namespace lr
{
    namespace
    {

        struct RelayStatus
        {
            std::atomic_bool CertificateRejected{false};
            std::atomic<ProxyFailure> DialFailure{ProxyFailure::None};
        };

        struct RelayConnection : std::enable_shared_from_this<RelayConnection>
        {
            RelayConnection(Tcp::socket Socket, asio::ssl::context& Context,
                std::shared_ptr<RelayStatus> Status)
                : Local(std::move(Socket)), Remote(Local.get_executor(), Context),
                  Deadline(Local.get_executor()), Status(std::move(Status))
            {
            }

            void Close()
            {
                Stopped = true;
                boost::system::error_code Ignored;
                Dial.Cancel();
                Local.close(Ignored);
                Remote.next_layer().close(Ignored);
                Deadline.cancel();
            }

            template <class InputStream, class OutputStream>
            asio::awaitable<void> Copy(InputStream& Source, OutputStream& Destination)
            {
                std::array<std::uint8_t, 16 * 1024> Data{};
                try
                {
                    for (;;)
                    {
                        const auto Size =
                            co_await Source.async_read_some(asio::buffer(Data), asio::use_awaitable);
                        if (Size == 0)
                            break;
                        co_await asio::async_write(Destination, asio::buffer(Data.data(), Size),
                            asio::use_awaitable);
                    }
                }
                catch (const boost::system::system_error&)
                {
                }
                Close();
            }

            asio::awaitable<void> Start(Address Address, Digest Pin, bool SharedPort, ProxySettings Proxy)
            {
                if (Stopped)
                    co_return;
                const auto Expiry = Clock::now() + std::chrono::seconds(4);
                try
                {
                    const bool Proxied = Proxy.Type != ProxyType::None;
                    if (Proxied)
                    {
                        co_await Dial.Connect({}, Address, std::move(Proxy), Expiry);
                        Status->DialFailure = ProxyFailure::None;
                    }
                    Deadline.expires_at(Expiry);
                    Deadline.async_wait(
                        [Weak = weak_from_this()](boost::system::error_code Error)
                        {
                            if (!Error)
                                if (auto Connection = Weak.lock())
                                    Connection->Close();
                        });
                    constexpr unsigned char Alpn[] = "\x09"
                                                     "stun.turn";
                    if (SharedPort &&
                        SSL_set_alpn_protos(Remote.native_handle(), Alpn, sizeof(Alpn) - 1) != 0)
                        throw ProtocolError("TURN TLS ALPN setup failed");
                    Remote.set_verify_callback(
                        [Pin, Status = Status](bool, asio::ssl::verify_context& Context)
                        {
                            const auto Ctx = Context.native_handle();
                            if (X509_STORE_CTX_get_error_depth(Ctx) != 0)
                                return true;
                            auto* Cert = X509_STORE_CTX_get_current_cert(Ctx);
                            try
                            {
                                if (Cert && CertificateFingerprint(Cert) == Pin &&
                                    X509_cmp_current_time(X509_get0_notBefore(Cert)) < 0 &&
                                    X509_cmp_current_time(X509_get0_notAfter(Cert)) > 0)
                                    return true;
                            }
                            catch (...)
                            {
                            }
                            Status->CertificateRejected = true;
                            return false;
                        });
                    if (!Proxied)
                        co_await Remote.next_layer().async_connect(
                            {asio::ip::address_v4(Address.Ip.Value), Address.Port}, asio::use_awaitable);
                    Remote.next_layer().set_option(Tcp::no_delay(true));
                    Local.set_option(Tcp::no_delay(true));
                    co_await Remote.async_handshake(asio::ssl::stream_base::client, asio::use_awaitable);
                    if (SharedPort)
                    {
                        const unsigned char* Selected = nullptr;
                        unsigned Length = 0;
                        SSL_get0_alpn_selected(Remote.native_handle(), &Selected, &Length);
                        if (Length != sizeof(Alpn) - 2 || !std::equal(Selected, Selected + Length, Alpn + 1))
                            throw ProtocolError("TURN TLS ALPN mismatch");
                    }
                    Deadline.cancel();
                    asio::co_spawn(
                        Local.get_executor(), [Self = shared_from_this()]() -> asio::awaitable<void>
                        { co_await Self->Copy(Self->Remote, Self->Local); }, asio::detached);
                    co_await Copy(Local, Remote);
                }
                catch (const ProxyError& Error)
                {
                    Status->DialFailure = Error.Failure();
                    Close();
                }
                catch (const std::exception&)
                {
                    Close();
                }
            }

            Tcp::socket Local;
            asio::ssl::stream<Tcp::socket> Remote;
            ProxyDial Dial{Remote.next_layer()};
            asio::steady_timer Deadline;
            const std::shared_ptr<RelayStatus> Status;
            bool Stopped = false;
        };

    } // namespace

    struct TurnTlsBridge::BridgeState
    {
        BridgeState(asio::any_io_executor Executor, lr::Address Address, Digest Pin, bool SharedPort,
            ProxySettings Proxy)
            : Context(asio::ssl::context::tls_client),
              Listener(Executor, {asio::ip::address_v4::loopback(), 0}, false), Address(Address), Pin(Pin),
              SharedPort(SharedPort), Proxy(std::move(Proxy))
        {
            ValidateProxy(this->Proxy);
            if (!SSL_CTX_set_min_proto_version(Context.native_handle(), TLS1_2_VERSION))
            {
                throw std::runtime_error("could not initialize TURN TLS");
            }
            Context.set_verify_mode(asio::ssl::verify_peer);
        }

        asio::awaitable<void> Accept()
        {
            while (Listener.is_open())
            {
                boost::system::error_code Error;
                auto Socket =
                    co_await Listener.async_accept(asio::redirect_error(asio::use_awaitable, Error));
                if (Error || !Listener.is_open())
                    break;
                std::erase_if(Connections, [](const auto& Connection) { return Connection.expired(); });
                if (Connections.size() >= 4)
                    continue;
                auto Connection = std::make_shared<RelayConnection>(std::move(Socket), Context, Status);
                Connections.push_back(Connection);
                asio::co_spawn(
                    Listener.get_executor(),
                    [Connection, Address = Address, Pin = Pin, Shared = SharedPort,
                        Proxy = Proxy]() mutable -> asio::awaitable<void>
                    { co_await Connection->Start(Address, Pin, Shared, std::move(Proxy)); },
                    asio::detached);
            }
        }

        asio::ssl::context Context;
        Tcp::acceptor Listener;
        const lr::Address Address;
        const Digest Pin;
        const bool SharedPort;
        const ProxySettings Proxy;
        const std::shared_ptr<RelayStatus> Status = std::make_shared<RelayStatus>();
        std::vector<std::weak_ptr<RelayConnection>> Connections;
    };

    TurnTlsBridge::TurnTlsBridge(asio::any_io_executor Executor, Address Server, Digest Certificate,
        bool SharedPort, ProxySettings Proxy)
        : State(std::make_shared<BridgeState>(Executor, Server, Certificate, SharedPort, std::move(Proxy)))
    {
        asio::co_spawn(
            Executor, [State = State]() -> asio::awaitable<void> { co_await State->Accept(); },
            asio::detached);
    }

    TurnTlsBridge::~TurnTlsBridge()
    {
        boost::system::error_code Ignored;
        State->Listener.close(Ignored);
        for (const auto& Entry : State->Connections)
            if (auto Connection = Entry.lock())
                Connection->Close();
    }

    std::uint16_t TurnTlsBridge::Port() const
    {
        return State->Listener.local_endpoint().port();
    }

    bool TurnTlsBridge::CertificateRejected() const
    {
        return State->Status->CertificateRejected;
    }

    ProxyFailure TurnTlsBridge::DialFailure() const
    {
        return State->Status->DialFailure;
    }

} // namespace lr
