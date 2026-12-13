#pragma once

#include <LanRemote/Core/Protocol.hpp>

namespace lanremote
{

    std::vector<lr::IPv4> LanAddresses();
    std::optional<lr::IPv4> LocalAddress(lr::IPv4 Peer);

} // namespace lanremote
