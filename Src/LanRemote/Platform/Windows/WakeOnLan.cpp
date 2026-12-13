#include <LanRemote/Platform/Windows/Detail/WakeOnLan.hpp>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

#include <algorithm>
#include <charconv>
#include <vector>

namespace lr::windows
{

    auto ParseMacAddress(std::string_view Text)
        -> std::optional<MacAddress>
    {
        if (Text.size() != 17)
        {
            return {};
        }
        const char Sep = Text[2];
        if (Sep != ':' && Sep != '-')
        {
            return {};
        }
        MacAddress Mac{};
        for (std::size_t Index = 0; Index < 6; ++Index)
        {
            const std::size_t Pos = Index * 3;
            if (Index > 0 && Text[Pos - 1] != Sep)
            {
                return {};
            }
            unsigned Value = 0;
            const auto Parsed = std::from_chars(Text.data() + Pos, Text.data() + Pos + 2, Value, 16);
            if (Parsed.ec != std::errc{} || Parsed.ptr != Text.data() + Pos + 2 || Value > 255)
            {
                return {};
            }
            Mac[Index] = static_cast<std::uint8_t>(Value);
        }
        return Mac;
    }

    auto FormatMacAddress(const MacAddress& Mac)
        -> std::string
    {
        constexpr std::string_view HexChars = "0123456789ABCDEF";
        std::string Out;
        Out.reserve(17);
        for (std::size_t Index = 0; Index < Mac.size(); ++Index)
        {
            if (Index > 0)
            {
                Out.push_back(':');
            }
            Out.push_back(HexChars[Mac[Index] >> 4]);
            Out.push_back(HexChars[Mac[Index] & 15]);
        }
        return Out;
    }

    auto BuildMagicPacket(const MacAddress& Mac) noexcept
        -> MagicPacket
    {
        MagicPacket Packet{};
        std::fill_n(Packet.begin(), 6, static_cast<std::uint8_t>(0xFF));
        for (std::size_t Repeat = 0; Repeat < 16; ++Repeat)
        {
            std::ranges::copy(Mac, Packet.begin() + static_cast<std::ptrdiff_t>(6 + Repeat * 6));
        }
        return Packet;
    }

    auto LocalAdapterMac(IPv4 LocalAddress)
        -> std::optional<MacAddress>
    {
        ULONG Size = 16384;
        std::vector<std::uint8_t> Buffer(Size);
        DWORD Status = ERROR_BUFFER_OVERFLOW;
        for (int Try = 0; Try < 3 && Status == ERROR_BUFFER_OVERFLOW; ++Try)
        {
            Buffer.resize(Size);
            Status = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST,
                nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(Buffer.data()), &Size);
        }
        if (Status != NO_ERROR)
        {
            return {};
        }
        for (auto* Adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(Buffer.data()); Adapter;
            Adapter = Adapter->Next)
        {
            if (Adapter->PhysicalAddressLength != 6)
            {
                continue;
            }
            for (auto* Addr = Adapter->FirstUnicastAddress; Addr; Addr = Addr->Next)
            {
                if (!Addr->Address.lpSockaddr || Addr->Address.lpSockaddr->sa_family != AF_INET)
                {
                    continue;
                }
                const auto* Sin = reinterpret_cast<const sockaddr_in*>(Addr->Address.lpSockaddr);
                if (IPv4{ntohl(Sin->sin_addr.S_un.S_addr)} == LocalAddress)
                {
                    MacAddress Mac{};
                    std::copy_n(Adapter->PhysicalAddress, 6, Mac.begin());
                    return Mac;
                }
            }
        }
        return {};
    }

    auto SendWakeOnLan(const MacAddress& Mac, IPv4 BroadcastIp, std::uint16_t Port)
        -> bool
    {
        WSADATA Wsa{};
        const bool Started = WSAStartup(MAKEWORD(2, 2), &Wsa) == 0;
        const SOCKET Sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (Sock == INVALID_SOCKET)
        {
            if (Started)
            {
                WSACleanup();
            }
            return false;
        }
        BOOL Broadcast = TRUE;
        setsockopt(Sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&Broadcast),
            sizeof(Broadcast));
        const auto Packet = BuildMagicPacket(Mac);
        sockaddr_in Target{};
        Target.sin_family = AF_INET;
        Target.sin_port = htons(Port);
        Target.sin_addr.S_un.S_addr = htonl(BroadcastIp.Value);
        const int Sent = sendto(Sock, reinterpret_cast<const char*>(Packet.data()),
            static_cast<int>(Packet.size()), 0, reinterpret_cast<const sockaddr*>(&Target), sizeof(Target));
        closesocket(Sock);
        if (Started)
        {
            WSACleanup();
        }
        return Sent == static_cast<int>(Packet.size());
    }

} // namespace lr::windows
