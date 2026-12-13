#pragma once

#include <LanRemote/Signaling/Hub.hpp>

namespace lr
{

    struct HubAuth
    {
        Digest Access, Refresh;
        Clock::time_point RenewAt;
    };

    struct AccountDevice
    {
        Digest Fingerprint{};
        std::string Name;
        bool Online = false;
    };

    bool ValidAccountName(std::string_view Name);
    std::string WireHex(std::string_view Value);
    std::string DecodeWireHex(std::string_view Value);
    std::vector<std::string> HubFields(std::string_view Frame);
    HubAuth DecodeHubAuth(std::string_view Frame);
    AccountDevice DecodeHubDevice(std::string_view Frame);
    Digest DecodeHubRoute(std::string_view Frame, const Digest& Peer, std::optional<Digest> Ticket = {});

} // namespace lr
