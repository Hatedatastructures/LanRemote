#pragma once

#include <LanRemote/Core/Protocol.hpp>

#include <functional>
#include <memory>

namespace lanremote
{

    struct DiscoveredDevice
    {
        lr::Address Address;
        std::string Name, System;
    };

    class LanDiscovery
    {
    public:
        explicit LanDiscovery(std::function<void()> Changed);
        ~LanDiscovery();
        void Refresh();
        std::vector<DiscoveredDevice> Devices() const;

    private:
        struct State;
        std::unique_ptr<State> Implementation;
    };

} // namespace lanremote
