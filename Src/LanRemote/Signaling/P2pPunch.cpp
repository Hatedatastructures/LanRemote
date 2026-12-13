#include <LanRemote/Signaling/P2pPunch.hpp>
#include <LanRemote/Core/DirectTransport.hpp>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <set>

namespace lr
{
    namespace
    {
        namespace asio = boost::asio;
        using asio::ip::udp;
        using namespace boost::asio::experimental::awaitable_operators;

        constexpr std::uint32_t StunMagicCookie = 0x2112A442u;
        constexpr std::uint16_t StunBindingRequest = 0x0001u;
        constexpr std::uint16_t StunBindingSuccess = 0x0101u;
        constexpr std::uint16_t StunAttrMappedAddress = 0x0001u;
        constexpr std::uint16_t StunAttrXorMappedAddress = 0x0020u;

        // 28 字节认证打洞探针: Magic(4="LRP2") + Kind(1: 1=Probe,2=Ack) + Flags(1) + Nonce(2) + SentUs(8) + Mac(8) + Pad(4)
        constexpr std::array<std::uint8_t, 4> PunchMagic{'L', 'R', 'P', '2'};
        constexpr std::size_t PunchPacketSize = 24;
        constexpr std::uint8_t PunchKindProbe = 1;
        constexpr std::uint8_t PunchKindAck = 2;

        auto ReadBe16(const std::uint8_t* P) noexcept -> std::uint16_t
        {
            return static_cast<std::uint16_t>((std::uint16_t{P[0]} << 8) | P[1]);
        }

        auto ReadBe32(const std::uint8_t* P) noexcept -> std::uint32_t
        {
            return (std::uint32_t{P[0]} << 24) | (std::uint32_t{P[1]} << 16) |
                (std::uint32_t{P[2]} << 8) | P[3];
        }

        auto ReadBe64(const std::uint8_t* P) noexcept -> std::uint64_t
        {
            std::uint64_t V = 0;
            for (std::size_t I = 0; I < 8; ++I)
                V = (V << 8) | P[I];
            return V;
        }

        void WriteBe16(std::uint8_t* P, std::uint16_t V) noexcept
        {
            P[0] = static_cast<std::uint8_t>(V >> 8);
            P[1] = static_cast<std::uint8_t>(V & 0xFFu);
        }

        void WriteBe32(std::uint8_t* P, std::uint32_t V) noexcept
        {
            P[0] = static_cast<std::uint8_t>(V >> 24);
            P[1] = static_cast<std::uint8_t>((V >> 16) & 0xFFu);
            P[2] = static_cast<std::uint8_t>((V >> 8) & 0xFFu);
            P[3] = static_cast<std::uint8_t>(V & 0xFFu);
        }

        void WriteBe64(std::uint8_t* P, std::uint64_t V) noexcept
        {
            for (std::size_t I = 0; I < 8; ++I)
                P[I] = static_cast<std::uint8_t>((V >> (56 - I * 8)) & 0xFFu);
        }

        auto ParseHostPort(std::string_view Spec) -> std::optional<std::pair<std::string, std::string>>
        {
            if (Spec.starts_with("stun:"))
                Spec.remove_prefix(5);
            if (Spec.starts_with("//"))
                Spec.remove_prefix(2);
            const auto Colon = Spec.rfind(':');
            if (Colon == std::string_view::npos)
            {
                if (Spec.empty())
                    return std::nullopt;
                return std::pair<std::string, std::string>{std::string(Spec), "3478"};
            }
            const auto Host = Spec.substr(0, Colon);
            const auto Port = Spec.substr(Colon + 1);
            if (Host.empty() || Port.empty())
                return std::nullopt;
            return std::pair<std::string, std::string>{std::string(Host), std::string(Port)};
        }

        auto ParseStunResponse(std::span<const std::uint8_t> Data,
            const std::array<std::uint8_t, 12>& TxId) -> std::optional<StunMappedEndpoint>
        {
            if (Data.size() < 20)
                return std::nullopt;
            if (ReadBe16(Data.data()) != StunBindingSuccess)
                return std::nullopt;
            const std::uint16_t BodyLen = ReadBe16(Data.data() + 2);
            if (ReadBe32(Data.data() + 4) != StunMagicCookie)
                return std::nullopt;
            if (std::memcmp(Data.data() + 8, TxId.data(), 12) != 0)
                return std::nullopt;
            if (20u + BodyLen > Data.size())
                return std::nullopt;

            std::optional<StunMappedEndpoint> FallbackMapped;
            std::size_t Pos = 20;
            const std::size_t End = 20u + BodyLen;
            while (Pos + 4 <= End)
            {
                const std::uint16_t AttrType = ReadBe16(Data.data() + Pos);
                const std::uint16_t AttrLen = ReadBe16(Data.data() + Pos + 2);
                Pos += 4;
                if (Pos + AttrLen > End)
                    break;
                if ((AttrType == StunAttrXorMappedAddress || AttrType == StunAttrMappedAddress) && AttrLen >= 8)
                {
                    const std::uint8_t Family = Data[Pos + 1];
                    if (Family == 0x01u) // IPv4
                    {
                        std::uint16_t Port = ReadBe16(Data.data() + Pos + 2);
                        std::uint32_t Addr = ReadBe32(Data.data() + Pos + 4);
                        if (AttrType == StunAttrXorMappedAddress)
                        {
                            Port ^= static_cast<std::uint16_t>(StunMagicCookie >> 16);
                            Addr ^= StunMagicCookie;
                        }
                        StunMappedEndpoint Result{};
                        Result.PublicIp = IPv4{Addr};
                        Result.PublicPort = Port;
                        if (AttrType == StunAttrXorMappedAddress)
                            return Result;
                        FallbackMapped = Result;
                    }
                }
                Pos += (static_cast<std::size_t>(AttrLen) + 3u) & ~std::size_t{3u};
            }
            return FallbackMapped;
        }

        auto EncodePunchPacket(std::uint8_t Kind, std::uint64_t SentUs,
            std::uint64_t Key0, std::uint64_t Key1) -> std::array<std::uint8_t, PunchPacketSize>
        {
            std::array<std::uint8_t, PunchPacketSize> Packet{};
            std::copy(PunchMagic.begin(), PunchMagic.end(), Packet.begin());
            Packet[4] = Kind;
            Packet[5] = 1; // version
            Packet[6] = 0;
            Packet[7] = 0;
            WriteBe64(Packet.data() + 8, SentUs);
            const std::uint64_t Mac = SipHash13(Key0, Key1, std::span<const std::uint8_t>(Packet.data(), 16));
            WriteBe64(Packet.data() + 16, Mac);
            return Packet;
        }

        auto DecodePunchPacket(std::span<const std::uint8_t> Data, std::uint64_t Key0, std::uint64_t Key1,
            std::uint8_t& OutKind, std::uint64_t& OutSentUs) -> bool
        {
            if (Data.size() != PunchPacketSize ||
                std::memcmp(Data.data(), PunchMagic.data(), PunchMagic.size()) != 0)
            {
                return false;
            }
            const std::uint64_t Expected = SipHash13(Key0, Key1, Data.subspan(0, 16));
            const std::uint64_t Actual = ReadBe64(Data.data() + 16);
            if (Expected != Actual)
                return false;
            OutKind = Data[4];
            OutSentUs = ReadBe64(Data.data() + 8);
            return OutKind == PunchKindProbe || OutKind == PunchKindAck;
        }

        auto ToUdpEndpoint(const Address& Addr) -> udp::endpoint
        {
            return udp::endpoint(asio::ip::address_v4(Addr.Ip.Value), Addr.Port);
        }

    } // namespace

    auto DiscoverPublicEndpoint(udp::socket& Socket, const std::vector<std::string>& CustomStunServers,
        std::chrono::milliseconds Timeout)
        -> asio::awaitable<std::optional<StunMappedEndpoint>>
    {
        auto Exec = co_await asio::this_coro::executor;
        std::vector<std::string> Servers = CustomStunServers;
        if (Servers.empty())
        {
            Servers = {
                "stun.cloudflare.com:3478",
                "stun.miwifi.com:3478",
                "stun.l.google.com:19302",
            };
        }

        std::array<std::uint8_t, 20> Request{};
        WriteBe16(Request.data(), StunBindingRequest);
        WriteBe16(Request.data() + 2, 0);
        WriteBe32(Request.data() + 4, StunMagicCookie);
        std::array<std::uint8_t, 12> TxId{};
        if (RAND_bytes(TxId.data(), static_cast<int>(TxId.size())) != 1)
            co_return std::nullopt;
        std::copy(TxId.begin(), TxId.end(), Request.begin() + 8);

        const auto Deadline = std::chrono::steady_clock::now() + Timeout;
        udp::resolver Resolver(Exec);
        std::vector<std::pair<udp::endpoint, std::string>> Targets;
        for (const auto& Spec : Servers)
        {
            if (std::chrono::steady_clock::now() >= Deadline || !Socket.is_open())
                break;
            const auto Parsed = ParseHostPort(Spec);
            if (!Parsed)
                continue;
            asio::steady_timer DnsTimer(Exec, std::min(Deadline,
                std::chrono::steady_clock::now() + std::chrono::milliseconds(350)));
            auto Res = co_await (
                Resolver.async_resolve(udp::v4(), Parsed->first, Parsed->second,
                    asio::as_tuple(asio::use_awaitable)) ||
                DnsTimer.async_wait(asio::as_tuple(asio::use_awaitable)));
            if (Res.index() == 1)
                continue;
            const auto& [Ec, Resolved] = std::get<0>(Res);
            if (Ec)
                continue;
            for (const auto& Entry : Resolved)
            {
                Targets.emplace_back(Entry.endpoint(), Spec);
                break;
            }
        }
        if (Targets.empty() || !Socket.is_open())
            co_return std::nullopt;

        for (const auto& [Endpoint, Name] : Targets)
        {
            (void)Name;
            co_await Socket.async_send_to(asio::buffer(Request), Endpoint,
                asio::as_tuple(asio::use_awaitable));
        }

        std::array<std::uint8_t, 512> RecvBuf{};
        udp::endpoint Sender;
        while (std::chrono::steady_clock::now() < Deadline && Socket.is_open())
        {
            asio::steady_timer Timer(Exec, Deadline);
            auto Waiter = co_await (
                Socket.async_receive_from(asio::buffer(RecvBuf), Sender, asio::as_tuple(asio::use_awaitable)) ||
                Timer.async_wait(asio::as_tuple(asio::use_awaitable)));
            if (Waiter.index() == 1)
                break;
            const auto [Ec, Bytes] = std::get<0>(Waiter);
            if (Ec == asio::error::operation_aborted || !Socket.is_open())
                break;
            if (Ec || Bytes < 20)
                continue;
            if (auto Mapped = ParseStunResponse(std::span<const std::uint8_t>(RecvBuf.data(), Bytes), TxId))
            {
                for (const auto& [Endpoint, Name] : Targets)
                {
                    if (Endpoint == Sender)
                    {
                        Mapped->ServerUsed = Name;
                        break;
                    }
                }
                co_return Mapped;
            }
        }
        co_return std::nullopt;
    }

    auto PunchUdpPeer(udp::socket& Socket, P2pPunchConfig Config)
        -> asio::awaitable<std::optional<P2pPunchResult>>
    {
        if (Config.PeerCandidates.empty())
            co_return std::nullopt;

        auto Exec = co_await asio::this_coro::executor;

        // 构造候选目标列表：原始局域网/公网反射端点 + 轻度对称 NAT 端口预测（±1..±2）
        std::vector<udp::endpoint> Targets;
        std::set<std::pair<std::uint32_t, std::uint16_t>> Seen;
        const auto AddTarget = [&](const Address& Addr)
        {
            if (Addr.Port == 0 || Addr.Ip.Value == 0)
                return;
            if (Seen.emplace(Addr.Ip.Value, Addr.Port).second)
                Targets.push_back(ToUdpEndpoint(Addr));
        };
        for (const auto& Candidate : Config.PeerCandidates)
        {
            AddTarget(Candidate);
            // 对非私网地址补充 ±1, ±2 端口步进预测，提升部分对称 NAT 穿透率
            if (Candidate.Ip.IsPublicUnicast())
            {
                for (int Delta : {1, -1, 2, -2})
                {
                    const int NextPort = static_cast<int>(Candidate.Port) + Delta;
                    if (NextPort > 1024 && NextPort < 65535)
                        AddTarget(Address{Candidate.Ip, static_cast<std::uint16_t>(NextPort)});
                }
            }
        }
        if (Targets.empty())
            co_return std::nullopt;

        const auto Start = std::chrono::steady_clock::now();
        const auto Deadline = Start + Config.Timeout;
        auto NextProbe = Start;
        std::array<std::uint8_t, 256> RecvBuf{};
        udp::endpoint Sender;
        std::optional<udp::endpoint> LearnedPeer;
        std::uint64_t LastPeerProbeTsUs = 0;

        while (std::chrono::steady_clock::now() < Deadline && Socket.is_open())
        {
            const auto Now = std::chrono::steady_clock::now();
            if (Now >= NextProbe)
            {
                const auto NowUs = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(Now - Start).count());
                const auto Probe = EncodePunchPacket(PunchKindProbe, NowUs, Config.Key0, Config.Key1);
                for (const auto& Target : Targets)
                {
                    co_await Socket.async_send_to(asio::buffer(Probe), Target,
                        asio::as_tuple(asio::use_awaitable));
                }
                if (LearnedPeer)
                {
                    co_await Socket.async_send_to(asio::buffer(Probe), *LearnedPeer,
                        asio::as_tuple(asio::use_awaitable));
                }
                NextProbe = Now + Config.ProbeInterval;
            }

            asio::steady_timer Timer(Exec, std::min(NextProbe, Deadline));
            auto Waiter = co_await (
                Socket.async_receive_from(asio::buffer(RecvBuf), Sender, asio::as_tuple(asio::use_awaitable)) ||
                Timer.async_wait(asio::as_tuple(asio::use_awaitable)));
            if (Waiter.index() == 1)
                continue;

            const auto [Ec, Bytes] = std::get<0>(Waiter);
            if (Ec == asio::error::operation_aborted || !Socket.is_open())
                break;
            if (Ec || Bytes != PunchPacketSize)
                continue;

            std::uint8_t Kind = 0;
            std::uint64_t SentUs = 0;
            if (!DecodePunchPacket(std::span<const std::uint8_t>(RecvBuf.data(), Bytes),
                    Config.Key0, Config.Key1, Kind, SentUs))
            {
                continue;
            }

            if (Kind == PunchKindProbe)
            {
                // 收到对端探针：立刻回发带原时间戳的 ACK 确认双向连通，并记住对端真实 NAT 映射端点
                LearnedPeer = Sender;
                LastPeerProbeTsUs = SentUs;
                const auto Ack = EncodePunchPacket(PunchKindAck, SentUs, Config.Key0, Config.Key1);
                co_await Socket.async_send_to(asio::buffer(Ack), Sender,
                    asio::as_tuple(asio::use_awaitable));
            }
            else if (Kind == PunchKindAck)
            {
                const auto NowUs = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - Start).count());
                const double RttMs = (SentUs > 0 && NowUs >= SentUs)
                    ? static_cast<double>(NowUs - SentUs) / 1000.0
                    : 0.1;
                // 补发一次回显对端探测时间戳（若未收到则填 0 避免跨机时钟差污染 RTT）的 ACK
                const auto FinalAck = EncodePunchPacket(PunchKindAck, LastPeerProbeTsUs, Config.Key0, Config.Key1);
                co_await Socket.async_send_to(asio::buffer(FinalAck), Sender,
                    asio::as_tuple(asio::use_awaitable));
                co_return P2pPunchResult{Sender, RttMs};
            }
        }
        co_return std::nullopt;
    }

} // namespace lr
