#pragma once

#include <LanRemote/Signaling/Proxy.hpp>
#include <LanRemote/Signaling/Tls.hpp>
#include <boost/asio/awaitable.hpp>

namespace lr
{

    // One outbound proxy negotiation at a time, on the socket's serialized executor.
    // The owner keeps the dial and socket alive through completion. A successful dial
    // leaves the first tunnel byte unread for the owner's TLS handshake.
    class ProxyDial
    {
    public:
        explicit ProxyDial(Tcp::socket& Socket) : Socket(Socket)
        {
        }

        ProxyDial(const ProxyDial&) = delete;
        ProxyDial& operator=(const ProxyDial&) = delete;
        asio::awaitable<void> Connect(std::optional<IPv4> Local, Address Target, ProxySettings Proxy,
            Clock::time_point Deadline);
        void Cancel();

    private:
        struct Attempt;
        Tcp::socket& Socket;
        std::weak_ptr<Attempt> Active;
    };

} // namespace lr
