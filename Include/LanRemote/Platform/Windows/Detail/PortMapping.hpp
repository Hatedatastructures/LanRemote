#pragma once

#include <LanRemote/Signaling/Tls.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/steady_timer.hpp>

namespace lr::windows
{

    // The caller holds the media socket and releases its mapping before closing it.
    class PortLease : public std::enable_shared_from_this<PortLease>
    {
    public:
        PortLease(asio::any_io_executor Executor, IPv4 Local, Address Gateway, std::uint16_t MediaPort);
        ~PortLease();
        asio::awaitable<std::optional<Address>> Start();
        void Close() noexcept;

    private:
        using Udp = asio::ip::udp;

        struct Reply
        {
            Address External;
            std::chrono::seconds Valid;
        };

        std::array<std::uint8_t, 60> Request(unsigned Lifetime) const;
        asio::awaitable<std::optional<Reply>> Exchange(unsigned Lifetime);
        asio::awaitable<void> Keep(std::shared_ptr<PortLease> Owner, std::chrono::seconds Duration);
        Udp::socket Socket;
        asio::steady_timer Timer;
        IPv4 Local;
        std::array<std::uint8_t, 12> Nonce;
        std::uint16_t Port;
        Address External{};
        bool Attempted = false, Closed = false;
    };

    std::optional<Address> PcpGateway(IPv4 Local);

} // namespace lr::windows
