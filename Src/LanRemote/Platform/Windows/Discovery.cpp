#include <LanRemote/Platform/Windows/Discovery.hpp>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windns.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace lr::windows
{
    namespace
    {

        constexpr wchar_t ServiceType[] = L"_lanremote._tcp.local";
        constexpr std::uint32_t MulticastGroupIpv4 = 0xEFFF4C52u; // 239.255.76.82
        constexpr std::string_view ProbeMagic = "LRPROBE2\n";
        constexpr std::string_view BeaconMagic = "LRDISC2";

        auto EncodeAccountTag(const AccountTagDigest& Tag)
            -> std::string
        {
            constexpr std::string_view Alphabet = "0123456789abcdef";
            std::string Output;
            Output.reserve(Tag.size() * 2);
            for (const auto Byte : Tag)
            {
                Output.push_back(Alphabet[Byte >> 4]);
                Output.push_back(Alphabet[Byte & 15]);
            }
            return Output;
        }

        auto DecodeAccountTag(std::string_view Text)
            -> std::optional<AccountTagDigest>
        {
            AccountTagDigest Tag{};
            if (Text.size() != Tag.size() * 2)
            {
                return {};
            }
            for (auto& Octet : Tag)
            {
                unsigned Value = 0;
                const auto Parsed = std::from_chars(Text.data(), Text.data() + 2, Value, 16);
                if (Parsed.ec != std::errc{} || Parsed.ptr != Text.data() + 2)
                {
                    return {};
                }
                Octet = static_cast<std::uint8_t>(Value);
                Text.remove_prefix(2);
            }
            return Tag;
        }

        auto SubnetBroadcast(const Interface& Network)
            -> IPv4
        {
            if (Network.Prefix >= 32)
            {
                return Network.Address;
            }
            const auto HostMask = Network.Prefix == 0 ? 0xFFFFFFFFu : ((std::uint32_t{1} << (32 - Network.Prefix)) - 1u);
            return IPv4{Network.Address.Value | HostMask};
        }

        struct Seen
        {
            DiscoveredDevice Device;
            Clock::time_point Until;
        };

        struct Shared
        {
            std::function<void()> Changed;
            std::mutex Mutex;
            std::vector<Seen> Seen;
            std::string Status;
            std::uint64_t Generation = 0;
        };

        auto MergeDiscovered(const std::shared_ptr<Shared>& Target, DiscoveredDevice Device,
            std::chrono::seconds Ttl, std::optional<std::uint64_t> ExpectedGeneration = {})
            -> void
        {
            bool Notify = false;
            {
                std::scoped_lock Lock(Target->Mutex);
                if (ExpectedGeneration && *ExpectedGeneration != Target->Generation)
                {
                    return;
                }
                const auto Existing = std::ranges::find_if(Target->Seen,
                    [&](const auto& Item)
                    {
                        if (Device.Fingerprint && Item.Device.Fingerprint == Device.Fingerprint)
                        {
                            return true;
                        }
                        return Item.Device.Address == Device.Address;
                    });
                const auto Deadline = Clock::now() + Ttl;
                if (Existing != Target->Seen.end())
                {
                    if (!Device.AccountTag && Existing->Device.AccountTag)
                    {
                        Device.AccountTag = Existing->Device.AccountTag;
                    }
                    if (!Device.Fingerprint && Existing->Device.Fingerprint)
                    {
                        Device.Fingerprint = Existing->Device.Fingerprint;
                    }
                    const bool Changed = Existing->Device.Name != Device.Name ||
                        Existing->Device.System != Device.System ||
                        Existing->Device.MarketName != Device.MarketName ||
                        Existing->Device.Address != Device.Address ||
                        Existing->Device.Fingerprint != Device.Fingerprint ||
                        Existing->Device.AccountTag != Device.AccountTag ||
                        Existing->Device.TrustedLanDirect != Device.TrustedLanDirect ||
                        Existing->Device.LanShare != Device.LanShare;
                    Existing->Device = std::move(Device);
                    Existing->Until = Deadline;
                    Notify = Changed;
                }
                else if (Target->Seen.size() < 64)
                {
                    Target->Seen.push_back({std::move(Device), Deadline});
                    Notify = true;
                }
            }
            if (Notify && Target->Changed)
            {
                Target->Changed();
            }
        }

        struct Query
        {
            std::weak_ptr<Shared> Results;
            Interface Network;
            std::wstring Name;
            DNS_SERVICE_CANCEL Cancel{};
            std::uint64_t Generation = 0;
            bool Browse = false;
        };

        std::mutex QueriesMutex;
        std::map<UINT_PTR, std::shared_ptr<Query>> Queries;
        UINT_PTR NextId = 0;

        std::shared_ptr<Query> Get(PVOID Id, bool Remove)
        {
            std::scoped_lock Lock(QueriesMutex);
            auto Found = Queries.find(reinterpret_cast<UINT_PTR>(Id));
            if (Found == Queries.end())
                return {};
            auto Result = Found->second;
            if (Remove)
                Queries.erase(Found);
            return Result;
        }

        PVOID Track(const std::shared_ptr<Query>& Query)
        {
            std::scoped_lock Lock(QueriesMutex);
            const auto Owner = Query->Results.lock();
            if (!Owner)
                return nullptr;
            {
                std::scoped_lock StateLock(Owner->Mutex);
                if (Owner->Generation != Query->Generation)
                    return nullptr;
            }
            unsigned Count = 0;
            for (const auto& [Id, Existing] : Queries)
            {
                if (Existing->Results.lock() != Owner)
                    continue;
                if (!Query->Browse && Existing->Network.Index == Query->Network.Index &&
                    Existing->Name == Query->Name)
                    return nullptr;
                ++Count;
            }
            if (Count >= 32)
                return nullptr;
            const auto Id = ++NextId;
            Queries.emplace(Id, Query);
            return reinterpret_cast<PVOID>(Id);
        }

        void Cancel(const std::shared_ptr<Shared>& Shared)
        {
            std::vector<std::shared_ptr<Query>> Pending;
            {
                std::scoped_lock Lock(QueriesMutex, Shared->Mutex);
                ++Shared->Generation;
                for (auto I = Queries.begin(); I != Queries.end();)
                {
                    if (I->second->Results.lock() == Shared)
                    {
                        Pending.push_back(I->second);
                        I = Queries.erase(I);
                    }
                    else
                        ++I;
                }
            }
            for (auto& Lookup : Pending)
            {
                if (Lookup->Browse)
                    DnsServiceBrowseCancel(&Lookup->Cancel);
                else
                    DnsServiceResolveCancel(&Lookup->Cancel);
            }
        }

        void WINAPI Resolved(DWORD Status, PVOID Context, PDNS_SERVICE_INSTANCE Raw) noexcept
        {
            std::unique_ptr<DNS_SERVICE_INSTANCE, decltype(&DnsServiceFreeInstance)> Info(Raw,
                DnsServiceFreeInstance);
            try
            {
                auto Lookup = Get(Context, true);
                if (!Lookup || Status != ERROR_SUCCESS || !Info || !Info->ip4Address ||
                    Info->wPort != ControlPort)
                    return;
                IPv4 Ip{ntohl(*Info->ip4Address)};
                if (!Lookup->Network.Allows(Ip))
                    return;
                auto Shared = Lookup->Results.lock();
                if (!Shared)
                    return;
                DiscoveredDevice Device{"Windows", "Windows 11", {Ip, Info->wPort}, {}, {}};
                if (Info->dwPropertyCount <= 16)
                {
                    for (DWORD I = 0; I < Info->dwPropertyCount; ++I)
                    {
                        if (!Info->keys[I] || !Info->values[I])
                            continue;
                        const std::wstring_view Key(Info->keys[I]);
                        if (Key == L"name")
                            Device.Name = CleanName(Utf8(Info->values[I]));
                        if (Key == L"system")
                            Device.System = CleanName(Utf8(Info->values[I]));
                        if (Key == L"id")
                            Device.Fingerprint = Unhex(Utf8(Info->values[I]));
                        if (Key == L"acct")
                            Device.AccountTag = DecodeAccountTag(Utf8(Info->values[I]));
                        if (Key == L"lan_open")
                            Device.TrustedLanDirect = std::wstring_view(Info->values[I]) == L"1";
                    }
                }
                MergeDiscovered(Shared, std::move(Device), std::chrono::seconds(30), Lookup->Generation);
            }
            catch (...)
            {
            }
        }

        void WINAPI Browsed(DWORD Status, PVOID Context, PDNS_RECORD Records) noexcept
        {
            std::unique_ptr<DNS_RECORD, void (*)(PDNS_RECORD)> Owned(Records,
                [](PDNS_RECORD Value) { DnsRecordListFree(Value, DnsFreeRecordList); });
            try
            {
                const auto Browse = Get(Context, false);
                if (!Browse || Status != ERROR_SUCCESS)
                    return;
                for (auto* Record = Records; Record; Record = Record->pNext)
                {
                    if (Record->wType != DNS_TYPE_PTR || !Record->Data.PTR.pNameHost)
                        continue;
                    auto Lookup = std::make_shared<Query>();
                    Lookup->Results = Browse->Results;
                    Lookup->Network = Browse->Network;
                    Lookup->Generation = Browse->Generation;
                    const auto Charset = Record->Flags.S.CharSet;
                    if (Charset == DnsCharSetUnicode)
                        Lookup->Name = Record->Data.PTR.pNameHost;
                    else
                        Lookup->Name = Wide(reinterpret_cast<const char*>(Record->Data.PTR.pNameHost));
                    if (Lookup->Name.size() > 253 ||
                        (!Lookup->Name.ends_with(L"._lanremote._tcp.local") &&
                            !Lookup->Name.ends_with(L"._lanremote._tcp.local.")))
                        continue;
                    auto Id = Track(Lookup);
                    if (!Id)
                        continue;
                    DNS_SERVICE_RESOLVE_REQUEST Request{};
                    Request.Version = DNS_QUERY_REQUEST_VERSION1;
                    Request.InterfaceIndex = Lookup->Network.Index;
                    Request.QueryName = Lookup->Name.data();
                    Request.pResolveCompletionCallback = Resolved;
                    Request.pQueryContext = Id;
                    if (DnsServiceResolve(&Request, &Lookup->Cancel) != DNS_REQUEST_PENDING)
                        Get(Id, true);
                    else if (!Get(Id, false))
                        DnsServiceResolveCancel(&Lookup->Cancel);
                }
            }
            catch (...)
            {
            }
        }

        void WINAPI Registered(DWORD, PVOID, PDNS_SERVICE_INSTANCE Info) noexcept
        {
            if (Info)
                DnsServiceFreeInstance(Info);
        }

        auto BuildBeaconPacket(std::string_view Name, std::optional<Digest> Fingerprint,
            std::optional<AccountTagDigest> AccountTag, bool TrustedLanDirect = false)
            -> std::string
        {
            std::ostringstream Stream;
            Stream << BeaconMagic << '\n'
                   << ControlPort << '\n'
                   << (Fingerprint ? Hex(*Fingerprint) : "-") << '\n'
                   << (AccountTag ? EncodeAccountTag(*AccountTag) : "-") << '\n'
                   << "Windows 11\n"
                   << CleanName(Name) << '\n';
            if (TrustedLanDirect)
            {
                Stream << "lan_open=1\n";
            }
            return Stream.str();
        }

        auto ParseBeaconPacket(std::string_view Packet, IPv4 Sender)
            -> std::optional<DiscoveredDevice>
        {
            if (Packet.size() > 512)
            {
                return {};
            }
            std::istringstream Stream{std::string(Packet)};
            std::string Magic, PortText, IdText, TagText, System, Name;
            if (!std::getline(Stream, Magic) || Magic != BeaconMagic ||
                !std::getline(Stream, PortText) || !std::getline(Stream, IdText) ||
                !std::getline(Stream, TagText) || !std::getline(Stream, System) ||
                !std::getline(Stream, Name))
            {
                return {};
            }
            unsigned Port = 0;
            const auto Parsed = std::from_chars(PortText.data(), PortText.data() + PortText.size(), Port);
            if (Parsed.ec != std::errc{} || Parsed.ptr != PortText.data() + PortText.size() ||
                (Port != ControlPort && Port != 45865u))
            {
                return {};
            }
            DiscoveredDevice Device{CleanName(Name), CleanName(System),
                {Sender, static_cast<std::uint16_t>(Port)}, {}, {}, false, false, false};
            if (IdText != "-")
            {
                Device.Fingerprint = Unhex(IdText);
                if (!Device.Fingerprint)
                {
                    return {};
                }
            }
            if (TagText != "-")
            {
                Device.AccountTag = DecodeAccountTag(TagText);
                if (!Device.AccountTag)
                {
                    return {};
                }
            }
            std::string Flags;
            if (std::getline(Stream, Flags))
            {
                while (!Flags.empty() && (Flags.back() == '\r' || Flags.back() == ' '))
                {
                    Flags.pop_back();
                }
                Device.TrustedLanDirect = (Flags.find("lan_open=1") != std::string::npos || Flags == "1");
                Device.LanShare = Flags.find("lan_share=1") != std::string::npos || Device.TrustedLanDirect;
                Device.PhoneReady = Flags.find("phone_ready=1") != std::string::npos;
                std::string Extra;
                constexpr std::string_view Prefix = "market=";
                if (Port == 45865u && Device.System == "Android" && std::getline(Stream, Extra) &&
                    Extra.starts_with(Prefix))
                {
                    const auto Label = std::string_view(Extra).substr(Prefix.size());
                    if (!Label.empty() && Label.size() <= 96 && CleanName(Label) == Label)
                    {
                        Device.MarketName = Label;
                    }
                }
            }
            return Device;
        }

        auto SendDatagram(SOCKET Socket, IPv4 Destination, std::uint16_t Port, std::string_view Payload)
            -> void
        {
            if (Socket == INVALID_SOCKET || Payload.empty())
            {
                return;
            }
            sockaddr_in Target{};
            Target.sin_family = AF_INET;
            Target.sin_port = htons(Port);
            Target.sin_addr.S_un.S_addr = htonl(Destination.Value);
            sendto(Socket, Payload.data(), static_cast<int>(Payload.size()), 0,
                reinterpret_cast<const sockaddr*>(&Target), sizeof(Target));
        }

    } // namespace

    struct DiscoveryService::State
    {
        std::shared_ptr<Shared> Results = std::make_shared<Shared>();
        std::unique_ptr<DNS_SERVICE_INSTANCE, decltype(&DnsServiceFreeInstance)> Published{nullptr,
            DnsServiceFreeInstance};
        DNS_SERVICE_REGISTER_REQUEST Request{};

        std::mutex UdpMutex;
        std::vector<Interface> ActiveNetworks;
        std::optional<Interface> AdvertisedNetwork;
        std::string AdvertisedPacket;
        SOCKET UdpSocket = INVALID_SOCKET;
        bool WsaStarted = false;
        std::atomic<bool> Stopping{false};
        std::jthread UdpThread;

        auto EnsureUdpStarted()
            -> bool
        {
            std::scoped_lock Lock(UdpMutex);
            if (UdpSocket != INVALID_SOCKET)
            {
                return true;
            }
            WSADATA Wsa{};
            if (!WsaStarted && WSAStartup(MAKEWORD(2, 2), &Wsa) == 0)
            {
                WsaStarted = true;
            }
            const auto Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (Socket == INVALID_SOCKET)
            {
                return false;
            }
            BOOL Reuse = TRUE;
            BOOL Broadcast = TRUE;
            DWORD Ttl = 1;
            setsockopt(Socket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&Reuse), sizeof(Reuse));
            setsockopt(Socket, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&Broadcast),
                sizeof(Broadcast));
            setsockopt(Socket, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&Ttl), sizeof(Ttl));

            sockaddr_in BindAddress{};
            BindAddress.sin_family = AF_INET;
            BindAddress.sin_port = htons(DiscoveryPort);
            BindAddress.sin_addr.S_un.S_addr = INADDR_ANY;
            if (bind(Socket, reinterpret_cast<const sockaddr*>(&BindAddress), sizeof(BindAddress)) == SOCKET_ERROR)
            {
                // 端口已被同机另一进程独占时退化为临时端口，仍可发送探测并接收单播回复。
                BindAddress.sin_port = 0;
                if (bind(Socket, reinterpret_cast<const sockaddr*>(&BindAddress), sizeof(BindAddress)) ==
                    SOCKET_ERROR)
                {
                    closesocket(Socket);
                    return false;
                }
            }
            UdpSocket = Socket;
            Stopping.store(false, std::memory_order_release);
            UdpThread = std::jthread([this] { RunUdpLoop(); });
            return true;
        }

        auto JoinMulticastOn(const std::vector<Interface>& Networks)
            -> void
        {
            std::scoped_lock Lock(UdpMutex);
            if (UdpSocket == INVALID_SOCKET)
            {
                return;
            }
            for (const auto& Network : Networks)
            {
                ip_mreq RequestJoin{};
                RequestJoin.imr_multiaddr.S_un.S_addr = htonl(MulticastGroupIpv4);
                RequestJoin.imr_interface.S_un.S_addr = htonl(Network.Address.Value);
                setsockopt(UdpSocket, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                    reinterpret_cast<const char*>(&RequestJoin), sizeof(RequestJoin));
            }
        }

        auto SendOnNetworks(const std::vector<Interface>& Networks, std::string_view Payload)
            -> void
        {
            std::scoped_lock Lock(UdpMutex);
            if (UdpSocket == INVALID_SOCKET || Payload.empty())
            {
                return;
            }
            for (const auto& Network : Networks)
            {
                in_addr OutInterface{};
                OutInterface.S_un.S_addr = htonl(Network.Address.Value);
                setsockopt(UdpSocket, IPPROTO_IP, IP_MULTICAST_IF,
                    reinterpret_cast<const char*>(&OutInterface), sizeof(OutInterface));
                SendDatagram(UdpSocket, IPv4{MulticastGroupIpv4}, DiscoveryPort, Payload);
                const auto BroadcastIp = SubnetBroadcast(Network);
                if (BroadcastIp != Network.Address)
                {
                    SendDatagram(UdpSocket, BroadcastIp, DiscoveryPort, Payload);
                }
            }
            SendDatagram(UdpSocket, IPv4{0xFFFFFFFFu}, DiscoveryPort, Payload);
        }

        auto RunUdpLoop()
            -> void
        {
            auto NextBeacon = Clock::now();
            auto NextProbe = Clock::now() + std::chrono::seconds(3);
            while (!Stopping.load(std::memory_order_acquire))
            {
                SOCKET Current = INVALID_SOCKET;
                {
                    std::scoped_lock Lock(UdpMutex);
                    Current = UdpSocket;
                }
                if (Current == INVALID_SOCKET)
                {
                    break;
                }
                fd_set ReadSet{};
                FD_ZERO(&ReadSet);
                FD_SET(Current, &ReadSet);
                timeval Wait{0, 200000};
                const int Ready = select(0, &ReadSet, nullptr, nullptr, &Wait);
                if (Stopping.load(std::memory_order_acquire))
                {
                    break;
                }
                if (Ready > 0 && FD_ISSET(Current, &ReadSet))
                {
                    char Buffer[600]{};
                    sockaddr_in From{};
                    int FromLength = sizeof(From);
                    const int Received = recvfrom(Current, Buffer, sizeof(Buffer), 0,
                        reinterpret_cast<sockaddr*>(&From), &FromLength);
                    if (Received > 0 && From.sin_family == AF_INET)
                    {
                        const IPv4 Sender{ntohl(From.sin_addr.S_un.S_addr)};
                        const auto SenderPort = ntohs(From.sin_port);
                        std::string_view Payload(Buffer, static_cast<std::size_t>(Received));

                        std::vector<Interface> NetworksCopy;
                        std::optional<Interface> AdvertiseNetCopy;
                        std::string BeaconCopy;
                        {
                            std::scoped_lock Lock(UdpMutex);
                            NetworksCopy = ActiveNetworks;
                            AdvertiseNetCopy = AdvertisedNetwork;
                            BeaconCopy = AdvertisedPacket;
                        }
                        std::string_view Trimmed = Payload;
                        while (!Trimmed.empty() && (Trimmed.back() == '\n' || Trimmed.back() == '\r'))
                        {
                            Trimmed.remove_suffix(1);
                        }
                        const bool AllowedSender = std::ranges::any_of(NetworksCopy,
                            [&](const Interface& Net) { return Net.Allows(Sender); }) ||
                            (AdvertiseNetCopy && AdvertiseNetCopy->Allows(Sender));
                        if (Trimmed == "LRPROBE2")
                        {
                            if (!BeaconCopy.empty() && AllowedSender)
                            {
                                SendDatagram(Current, Sender, SenderPort ? SenderPort : DiscoveryPort, BeaconCopy);
                            }
                        }
                        else if (auto Device = ParseBeaconPacket(Payload, Sender))
                        {
                            if (AllowedSender)
                            {
                                MergeDiscovered(Results, std::move(*Device), std::chrono::seconds(15));
                            }
                        }
                    }
                }
                const auto Now = Clock::now();
                if (Now >= NextBeacon)
                {
                    NextBeacon = Now + std::chrono::milliseconds(2500);
                    std::optional<Interface> AdvertiseNetCopy;
                    std::vector<Interface> NetworksCopy;
                    std::string BeaconCopy;
                    {
                        std::scoped_lock Lock(UdpMutex);
                        AdvertiseNetCopy = AdvertisedNetwork;
                        NetworksCopy = ActiveNetworks;
                        BeaconCopy = AdvertisedPacket;
                    }
                    if (!BeaconCopy.empty())
                    {
                        std::vector<Interface> Targets;
                        if (AdvertiseNetCopy)
                        {
                            Targets.push_back(*AdvertiseNetCopy);
                        }
                        for (const auto& Net : NetworksCopy)
                        {
                            const bool Exists = std::ranges::any_of(Targets,
                                [&](const Interface& T) { return T.Address == Net.Address; });
                            if (!Exists)
                            {
                                Targets.push_back(Net);
                            }
                        }
                        if (!Targets.empty())
                        {
                            SendOnNetworks(Targets, BeaconCopy);
                        }
                    }
                }
                if (Now >= NextProbe)
                {
                    NextProbe = Now + std::chrono::seconds(4);
                    std::vector<Interface> NetworksCopy;
                    {
                        std::scoped_lock Lock(UdpMutex);
                        NetworksCopy = ActiveNetworks;
                    }
                    if (!NetworksCopy.empty())
                    {
                        SendOnNetworks(NetworksCopy, ProbeMagic);
                    }
                }
            }
        }

        auto StopUdp()
            -> void
        {
            Stopping.store(true, std::memory_order_release);
            {
                std::scoped_lock Lock(UdpMutex);
                if (UdpSocket != INVALID_SOCKET)
                {
                    closesocket(UdpSocket);
                    UdpSocket = INVALID_SOCKET;
                }
            }
            if (UdpThread.joinable())
            {
                UdpThread.join();
            }
            if (WsaStarted)
            {
                WSACleanup();
                WsaStarted = false;
            }
        }

        void StopAdvertise()
        {
            {
                std::scoped_lock Lock(UdpMutex);
                AdvertisedNetwork.reset();
                AdvertisedPacket.clear();
            }
            if (!Published)
                return;
            DnsServiceDeRegister(&Request, nullptr);
            Published.reset();
        }
    };

    DiscoveryService::DiscoveryService(std::function<void()> Changed)
        : Implementation(std::make_unique<State>())
    {
        Implementation->Results->Changed = std::move(Changed);
    }

    DiscoveryService::~DiscoveryService()
    {
        Implementation->StopAdvertise();
        Cancel(Implementation->Results);
        Implementation->StopUdp();
    }

    void DiscoveryService::Browse(const std::vector<Interface>& Networks)
    {
        Cancel(Implementation->Results);
        auto& Shared = *Implementation->Results;
        unsigned Started = 0;
        for (const auto& Network : Networks)
        {
            auto Lookup = std::make_shared<Query>();
            Lookup->Results = Implementation->Results;
            Lookup->Network = Network;
            Lookup->Name = ServiceType;
            Lookup->Generation = Shared.Generation;
            Lookup->Browse = true;
            auto Id = Track(Lookup);
            if (!Id)
                continue;
            DNS_SERVICE_BROWSE_REQUEST Request{};
            Request.Version = DNS_QUERY_REQUEST_VERSION1;
            Request.InterfaceIndex = Network.Index;
            Request.QueryName = Lookup->Name.c_str();
            Request.pBrowseCallback = Browsed;
            Request.pQueryContext = Id;
            if (DnsServiceBrowse(&Request, &Lookup->Cancel) == DNS_REQUEST_PENDING)
                ++Started;
            else
                Get(Id, true);
        }
        bool UdpReady = false;
        if (!Networks.empty() && Implementation->EnsureUdpStarted())
        {
            {
                std::scoped_lock Lock(Implementation->UdpMutex);
                Implementation->ActiveNetworks = Networks;
            }
            Implementation->JoinMulticastOn(Networks);
            Implementation->SendOnNetworks(Networks, ProbeMagic);
            UdpReady = true;
        }
        std::scoped_lock Lock(Shared.Mutex);
        Shared.Status = (Started || UdpReady) ? "" : "LAN discovery is unavailable on the active interfaces";
    }

    void DiscoveryService::Advertise(const std::optional<Interface>& Network, std::string_view Name,
        std::optional<Digest> Fingerprint, std::optional<AccountTagDigest> AccountTag,
        bool TrustedLanDirect)
    {
        Implementation->StopAdvertise();
        if (!Network)
            return;

        // 优先启用内置 UDP 局域网离线信标，确保专用网络与公用网络均能发现。
        if (Implementation->EnsureUdpStarted())
        {
            const auto Packet = BuildBeaconPacket(Name, Fingerprint, AccountTag, TrustedLanDirect);
            {
                std::scoped_lock Lock(Implementation->UdpMutex);
                Implementation->AdvertisedNetwork = *Network;
                Implementation->AdvertisedPacket = Packet;
            }
            Implementation->JoinMulticastOn({*Network});
            Implementation->SendOnNetworks({*Network}, Packet);
        }

        // 同时尝试注册 Windows mDNS（在公用网络可能被系统限制，失败时降级依赖 UDP 信标而不抛错）。
        const auto Host = L"lanremote-" + std::to_wstring(Network->Address.Value) + L".local";
        const auto Instance = L"LanRemote-" + std::to_wstring(Network->Address.Value) + L"." + ServiceType;
        const auto Display = Wide(CleanName(Name));
        const auto Id = Fingerprint ? Wide(Hex(*Fingerprint)) : std::wstring{};
        const auto Acct = AccountTag ? Wide(EncodeAccountTag(*AccountTag)) : std::wstring{};
        std::vector<PCWSTR> Keys{L"name", L"system", L"caps"};
        std::vector<PCWSTR> Values{Display.c_str(), L"Windows 11", L"h264,input"};
        if (Fingerprint)
        {
            Keys.push_back(L"id");
            Values.push_back(Id.c_str());
        }
        if (AccountTag)
        {
            Keys.push_back(L"acct");
            Values.push_back(Acct.c_str());
        }
        if (TrustedLanDirect)
        {
            Keys.push_back(L"lan_open");
            Values.push_back(L"1");
        }
        IP4_ADDRESS Ip = htonl(Network->Address.Value);
        Implementation->Published.reset(
            DnsServiceConstructInstance(Instance.c_str(), Host.c_str(), &Ip, nullptr, ControlPort, 0, 0,
                static_cast<DWORD>(Keys.size()), Keys.data(), Values.data()));
        if (!Implementation->Published)
            return;
        auto& Request = Implementation->Request;
        Request = {};
        Request.Version = DNS_QUERY_REQUEST_VERSION1;
        Request.InterfaceIndex = Network->Index;
        Request.pServiceInstance = Implementation->Published.get();
        Request.pRegisterCompletionCallback = Registered;
        if (DnsServiceRegister(&Request, nullptr) != DNS_REQUEST_PENDING)
        {
            Implementation->Published.reset();
        }
    }

    std::vector<DiscoveredDevice> DiscoveryService::Devices() const
    {
        auto& Shared = *Implementation->Results;
        std::scoped_lock Lock(Shared.Mutex);
        std::erase_if(Shared.Seen, [](const auto& Item) { return Item.Until <= Clock::now(); });
        std::vector<DiscoveredDevice> Result;
        for (const auto& Item : Shared.Seen)
            Result.push_back(Item.Device);
        return Result;
    }

    std::string DiscoveryService::Status() const
    {
        std::scoped_lock Lock(Implementation->Results->Mutex);
        return Implementation->Results->Status;
    }

} // namespace lr::windows
