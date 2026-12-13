#pragma once

#include <LanRemote/Signaling/Hub.hpp>

#include <boost/asio.hpp>
#include <functional>
#include <memory>

namespace lr
{

    class ControlTransport
    {
    public:
        using lowest_layer_type = Tcp::socket::lowest_layer_type;
        using executor_type = Tcp::socket::executor_type;

        explicit ControlTransport(asio::any_io_executor Executor) : Direct(Executor)
        {
        }

        Tcp::socket& Socket()
        {
            return Hub ? Hub->Socket() : Direct;
        }

        lowest_layer_type& lowest_layer()
        {
            return Socket().lowest_layer();
        }

        executor_type get_executor()
        {
            return Socket().get_executor();
        }

        void Attach(std::shared_ptr<HubLink> Link)
        {
            Hub = std::move(Link);
        }

        bool ViaHub() const
        {
            return static_cast<bool>(Hub);
        }

        void Close();

        template <class Buffers, class Handler>
        void async_read_some(const Buffers& Data, Handler&& Completion)
        {
            if (Hub)
                Hub->Stream().async_read_some(Data, std::forward<Handler>(Completion));
            else
                Direct.async_read_some(Data, std::forward<Handler>(Completion));
        }

        template <class Buffers, class Handler>
        void async_write_some(const Buffers& Data, Handler&& Completion)
        {
            if (Hub)
                Hub->Stream().async_write_some(Data, std::forward<Handler>(Completion));
            else
                Direct.async_write_some(Data, std::forward<Handler>(Completion));
        }

    private:
        Tcp::socket Direct;
        std::shared_ptr<HubLink> Hub;
    };

    class ControlChannel : public std::enable_shared_from_this<ControlChannel>
    {
    public:
        using PeerCheck = std::function<bool(const Digest&)>;
        using Duration = std::chrono::milliseconds;
        ControlChannel(asio::any_io_executor Executor, TlsContext& Context, bool Server);

        Tcp::socket& Socket()
        {
            return Stream.next_layer().Socket();
        }

        void AttachHub(std::shared_ptr<HubLink> Hub)
        {
            Stream.next_layer().Attach(std::move(Hub));
        }

        bool ViaHub() const
        {
            return Stream.next_layer().ViaHub();
        }

        asio::awaitable<void> Connect(IPv4 Local, Address Remote, Duration Timeout);
        asio::awaitable<Digest> Handshake(PeerCheck Authorize, Duration Timeout);
        asio::awaitable<void> Write(Kind Kind, Bytes Body, Duration Timeout);
        asio::awaitable<void> WritePacket(std::span<const std::uint8_t> Packet, Duration Timeout);
        asio::awaitable<Message> Read(Duration Timeout);
        asio::awaitable<Kind> ReadInto(Bytes& Body, Duration Timeout);
        void Close();

        [[nodiscard]] bool Open()
        {
            return Socket().is_open();
        }

        [[nodiscard]] bool IdentityRejected() const
        {
            return RejectedIdentity;
        }

        [[nodiscard]] bool ExtendedSession() const
        {
            return CapabilitiesNegotiated;
        }

        [[nodiscard]] bool NativeSession() const
        {
            return NativeNegotiated;
        }

    private:
        class Deadline
        {
        public:
            Deadline(ControlChannel& Channel, Duration Timeout);
            ~Deadline();
            Deadline(const Deadline&) = delete;
            Deadline& operator=(const Deadline&) = delete;

        private:
            ControlChannel& Channel;
        };

        asio::ssl::stream<ControlTransport> Stream;
        asio::steady_timer Timer;
        std::uint64_t Operation = 0;
        bool Server;
        bool RejectedIdentity = false;
        bool CapabilitiesNegotiated = false, NativeNegotiated = false;
    };

} // namespace lr
