#include "Lan.hpp"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <memory>

namespace lanremote
{
    namespace
    {

        struct Interface
        {
            lr::IPv4 Address;
            std::uint32_t Mask;
        };

        std::vector<Interface> Interfaces()
        {
            ifaddrs* Raw = nullptr;
            if (getifaddrs(&Raw) != 0)
                return {};
            std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> List(Raw, freeifaddrs);
            std::vector<Interface> Result;
            for (auto* It = Raw; It; It = It->ifa_next)
            {
                if (!It->ifa_addr || It->ifa_addr->sa_family != AF_INET || !It->ifa_netmask ||
                    !(It->ifa_flags & IFF_UP) || !(It->ifa_flags & IFF_RUNNING) ||
                    (It->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT)))
                    continue;
                auto Ip = lr::IPv4{ntohl(reinterpret_cast<sockaddr_in*>(It->ifa_addr)->sin_addr.s_addr)};
                auto Mask = ntohl(reinterpret_cast<sockaddr_in*>(It->ifa_netmask)->sin_addr.s_addr);
                if (Ip.IsLocalRange() && Mask && std::has_single_bit(~Mask + 1u))
                    Result.push_back({Ip, Mask});
            }
            return Result;
        }

    } // namespace

    std::vector<lr::IPv4> LanAddresses()
    {
        std::vector<lr::IPv4> Result;
        for (const auto& Net : Interfaces())
            Result.push_back(Net.Address);
        std::ranges::sort(Result);
        Result.erase(std::unique(Result.begin(), Result.end()), Result.end());
        return Result;
    }

    std::optional<lr::IPv4> LocalAddress(lr::IPv4 Peer)
    {
        if (!Peer.IsLocalRange())
            return {};
        const auto Nets = Interfaces();
        if (std::ranges::find(Nets, Peer, &Interface::Address) != Nets.end())
            return {};

        // A UDP connect selects the kernel's source address without sending a datagram.
        const int Fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (Fd < 0)
            return {};
        sockaddr_in Remote{}, Local{};
        Remote.sin_family = AF_INET;
        Remote.sin_addr.s_addr = htonl(Peer.Value);
        Remote.sin_port = htons(lr::ControlPort);
        socklen_t Size = sizeof(Local);
        bool Routed = connect(Fd, reinterpret_cast<sockaddr*>(&Remote), sizeof(Remote)) == 0 &&
            getsockname(Fd, reinterpret_cast<sockaddr*>(&Local), &Size) == 0;
        close(Fd);
        if (!Routed)
            return {};
        const lr::IPv4 Source{ntohl(Local.sin_addr.s_addr)};
        for (const auto& Net : Nets)
        {
            if (Net.Address != Source || ((Peer.Value ^ Source.Value) & Net.Mask))
                continue;
            const auto Hosts = ~Net.Mask;
            if (Hosts > 1 && ((Peer.Value & Hosts) == 0 || (Peer.Value & Hosts) == Hosts))
                continue;
            return Source;
        }
        return {};
    }

} // namespace lanremote
