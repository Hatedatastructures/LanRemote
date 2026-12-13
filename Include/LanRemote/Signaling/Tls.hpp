#pragma once

#include <LanRemote/Signaling/Identity.hpp>

#include <boost/asio/ssl.hpp>
#include <boost/asio/ip/tcp.hpp>

namespace lr
{

    namespace asio = boost::asio;
    using Tcp = asio::ip::tcp;
    inline constexpr std::string_view SessionCapabilitiesAlpn = "lanremote-control/1+capabilities";
    inline constexpr std::string_view NativeSessionAlpn = "lanremote-control/2";

    class TlsContext
    {
    public:
        TlsContext(const Identity& Identity, bool Server);

        asio::ssl::context& Native()
        {
            return Context;
        }

    private:
        asio::ssl::context Context;
    };

    bool VerifyDeviceCertificate(bool Preverified, asio::ssl::verify_context& Context);

} // namespace lr
