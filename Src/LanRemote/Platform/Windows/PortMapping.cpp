#include "PortMapping.hpp"
#include <LanRemote/Platform/Windows/System.hpp>

#include <iphlpapi.h>
#include <openssl/rand.h>
#include <boost/asio.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <algorithm>
#include <limits>
#include <ranges>

namespace lr::windows
{
    namespace
    {
        using namespace std::chrono_literals;

        void Put(std::span<std::uint8_t> Field, std::uint32_t Value)
        {
            for (auto& Byte : Field | std::views::reverse)
            {
                Byte = static_cast<std::uint8_t>(Value);
                Value >>= 8;
            }
        }

        std::uint32_t Get(std::span<const std::uint8_t> Field)
        {
            std::uint32_t Value{};
            for (const auto Byte : Field)
                Value = (Value << 8) | Byte;
            return Value;
        }
    } // namespace

    std::optional<Address> PcpGateway(IPv4 Local)
    {
        const auto Interfaces = LanInterfaces();
        const auto Selected = std::ranges::find(Interfaces, Local, &Interface::Address);
        if (Selected == Interfaces.end())
            return {};
        PMIB_IPFORWARD_TABLE2 Routes = nullptr;
        if (GetIpForwardTable2(AF_INET, &Routes) != NO_ERROR)
            return {};
        std::unique_ptr<MIB_IPFORWARD_TABLE2, decltype(&FreeMibTable)> Owned(Routes, FreeMibTable);
        std::optional<Address> Gateway;
        ULONG Metric = std::numeric_limits<ULONG>::max();
        for (ULONG I = 0; I < Routes->NumEntries; ++I)
        {
            const auto& Route = Routes->Table[I];
            if (Route.InterfaceIndex != Selected->Index || Route.DestinationPrefix.PrefixLength != 0 ||
                Route.NextHop.si_family != AF_INET || Route.Metric > Metric)
                continue;
            const IPv4 Ip{ntohl(Route.NextHop.Ipv4.sin_addr.S_un.S_addr)};
            if (!Selected->Allows(Ip))
                continue;
            Metric = Route.Metric;
            Gateway = Address{Ip, 5351};
        }
        return Gateway;
    }

    PortLease::PortLease(asio::any_io_executor Executor, IPv4 Local, Address Gateway, std::uint16_t MediaPort)
        : Socket(Executor), Timer(Executor), Local(Local), Port(MediaPort)
    {
        if (!Port || RAND_bytes(Nonce.data(), static_cast<int>(Nonce.size())) != 1)
            throw std::runtime_error("could not initialize PCP lease");
        Socket.open(Udp::v4());
        Socket.bind({asio::ip::address_v4(Local.Value), 0});
        Socket.connect({asio::ip::address_v4(Gateway.Ip.Value), Gateway.Port});
    }

    PortLease::~PortLease()
    {
        Close();
    }

    std::array<std::uint8_t, 60> PortLease::Request(unsigned Lifetime) const
    {
        std::array<std::uint8_t, 60> Packet{};
        auto Wire = std::span(Packet);
        Packet[0] = 2;
        Packet[1] = 1; // PCP MAP
        Put(Wire.subspan(4, 4), Lifetime);
        Packet[18] = Packet[19] = 0xff;
        Put(Wire.subspan(20, 4), Local.Value);
        std::ranges::copy(Nonce, Packet.begin() + 24);
        Packet[36] = IPPROTO_UDP;
        Put(Wire.subspan(40, 2), Port);
        Put(Wire.subspan(42, 2), External.Ip.Value ? External.Port : Port);
        if (External.Ip.Value)
        {
            Packet[54] = Packet[55] = 0xff;
            Put(Wire.subspan(56, 4), External.Ip.Value);
        }
        return Packet;
    }

    asio::awaitable<std::optional<PortLease::Reply>> PortLease::Exchange(unsigned Lifetime)
    {
        const auto Packet = Request(Lifetime);
        boost::system::error_code Error;
        Attempted = true;
        co_await Socket.async_send(asio::buffer(Packet), asio::redirect_error(asio::use_awaitable, Error));
        if (Error || Closed)
            co_return std::nullopt;
        std::array<std::uint8_t, 256> Incoming{};
        asio::steady_timer Timeout(Socket.get_executor(), 850ms);
        using namespace asio::experimental::awaitable_operators;
        const auto Result =
            co_await (Socket.async_receive(asio::buffer(Incoming), asio::as_tuple(asio::use_awaitable)) ||
                Timeout.async_wait(asio::as_tuple(asio::use_awaitable)));
        if (Closed || Result.index() != 0)
            co_return std::nullopt;
        const auto& [ReceiveError, Count] = std::get<0>(Result);
        if (ReceiveError || Count < 60 || Incoming[0] != 2 || Incoming[1] != 0x81 || Incoming[3] != 0 ||
            !std::equal(Nonce.begin(), Nonce.end(), Incoming.begin() + 24) || Incoming[36] != IPPROTO_UDP ||
            Incoming[54] != 0xff || Incoming[55] != 0xff ||
            std::ranges::any_of(std::span(Incoming).subspan(44, 10), [](auto Byte) { return Byte != 0; }))
            co_return std::nullopt;
        auto Wire = std::span(Incoming);
        const auto Internal = Get(Wire.subspan(40, 2));
        const auto ExternalPort = Get(Wire.subspan(42, 2));
        const auto Seconds = Get(Wire.subspan(4, 4));
        const IPv4 ExternalIp{Get(Wire.subspan(56, 4))};
        if (Internal != Port || ExternalPort < 1024 || Seconds < 10 || !ExternalIp.IsPublicUnicast())
            co_return std::nullopt;
        co_return Reply{{ExternalIp, static_cast<std::uint16_t>(ExternalPort)},
            std::chrono::seconds(Seconds)};
    }

    asio::awaitable<std::optional<Address>> PortLease::Start()
    {
        const auto Reply = co_await Exchange(120);
        if (!Reply)
        {
            Close();
            co_return std::nullopt;
        }
        External = Reply->External;
        asio::co_spawn(Socket.get_executor(), Keep(shared_from_this(), Reply->Valid), asio::detached);
        co_return External;
    }

    asio::awaitable<void> PortLease::Keep(std::shared_ptr<PortLease> Owner, std::chrono::seconds Duration)
    {
        while (!Owner->Closed)
        {
            Timer.expires_after(std::min(Duration / 2, 60s));
            boost::system::error_code Error;
            co_await Timer.async_wait(asio::redirect_error(asio::use_awaitable, Error));
            if (Error || Closed)
                co_return;
            const auto Reply = co_await Exchange(120);
            if (!Reply || Reply->External != External)
            {
                Close();
                co_return;
            }
            Duration = Reply->Valid;
        }
    }

    void PortLease::Close() noexcept
    {
        if (Closed)
            return;
        Closed = true;
        boost::system::error_code Ignored;
        try
        {
            Timer.cancel();
        }
        catch (const boost::system::system_error&)
        {
        }
        if (Attempted && Socket.is_open())
        {
            Socket.non_blocking(true, Ignored);
            const auto Packet = Request(0);
            Socket.send(asio::buffer(Packet), 0, Ignored);
        }
        Socket.close(Ignored);
    }
} // namespace lr::windows
