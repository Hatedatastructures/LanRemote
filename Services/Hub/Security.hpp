#pragma once

#include "Config.hpp"
#include <boost/asio/ssl/context.hpp>

namespace hub
{
    inline constexpr std::string_view HubAlpn = "lanremote-hub/1", HubV2Alpn = "lanremote-hub/2",
                                      TurnAlpn = "stun.turn";
    inline constexpr std::string_view HubTurnPortAlpn = "lanremote-hub/1+turn-port";
    inline constexpr std::string_view HubV2TurnPortAlpn = "lanremote-hub/2+turn-port";
    void ConfigureTls(boost::asio::ssl::context& Context, const Config& Config);
    std::string_view NegotiatedAlpn(SSL* Ssl);
    std::string DeviceId(SSL* Ssl);
    std::string NewTicket();
    std::string NewPairCode();
    std::string TurnCredentials(const Config& Config, std::string_view Principal, std::chrono::seconds Ttl);
} // namespace hub
