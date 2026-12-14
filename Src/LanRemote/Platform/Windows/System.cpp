#include <LanRemote/Platform/Windows/System.hpp>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netfw.h>
#include <netlistmgr.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <span>

namespace lr::windows
{
    namespace
    {

        struct AdapterNetworkFlags
        {
            std::vector<GUID> BlockedInbound;
            std::vector<GUID> PrivateOrDomain;
        };

        AdapterNetworkFlags QueryAdapterNetworkFlags(bool CheckInboundFirewall)
        {
            using Microsoft::WRL::ComPtr;
            AdapterNetworkFlags Flags;
            ComPtr<INetworkListManager> Manager;
            ComPtr<IEnumNetworkConnections> Connections;
            if (FAILED(CoCreateInstance(CLSID_NetworkListManager, nullptr, CLSCTX_ALL,
                    IID_PPV_ARGS(Manager.GetAddressOf()))) ||
                FAILED(Manager->GetNetworkConnections(Connections.GetAddressOf())))
                return Flags;

            ComPtr<INetFwPolicy2> Firewall;
            if (CheckInboundFirewall)
            {
                (void)CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER,
                    IID_PPV_ARGS(Firewall.GetAddressOf()));
            }

            ComPtr<INetworkConnection> Connection;
            while (Connections->Next(1, Connection.ReleaseAndGetAddressOf(), nullptr) == S_OK)
            {
                ComPtr<INetwork> Network;
                NLM_NETWORK_CATEGORY Category{};
                GUID Adapter{};
                if (FAILED(Connection->GetAdapterId(&Adapter)) ||
                    FAILED(Connection->GetNetwork(Network.GetAddressOf())) ||
                    FAILED(Network->GetCategory(&Category)))
                    continue;

                if (Category == NLM_NETWORK_CATEGORY_PRIVATE ||
                    Category == NLM_NETWORK_CATEGORY_DOMAIN_AUTHENTICATED)
                {
                    Flags.PrivateOrDomain.push_back(Adapter);
                }
                if (!Firewall)
                    continue;

                auto Profile = NET_FW_PROFILE2_PRIVATE;
                if (Category == NLM_NETWORK_CATEGORY_PUBLIC)
                    Profile = NET_FW_PROFILE2_PUBLIC;
                else if (Category == NLM_NETWORK_CATEGORY_DOMAIN_AUTHENTICATED)
                    Profile = NET_FW_PROFILE2_DOMAIN;

                VARIANT_BOOL Enabled = VARIANT_FALSE;
                VARIANT_BOOL Blocked = VARIANT_FALSE;
                if (SUCCEEDED(Firewall->get_FirewallEnabled(Profile, &Enabled)) && Enabled == VARIANT_TRUE &&
                    SUCCEEDED(Firewall->get_BlockAllInboundTraffic(Profile, &Blocked)) && Blocked == VARIANT_TRUE)
                {
                    Flags.BlockedInbound.push_back(Adapter);
                }
            }
            return Flags;
        }

        bool ContainsAnyLowerToken(const wchar_t* Raw, std::span<const std::wstring_view> Tokens)
        {
            if (!Raw || !*Raw)
                return false;
            std::wstring Lower(Raw);
            for (auto& Ch : Lower)
            {
                if (Ch >= L'A' && Ch <= L'Z')
                    Ch = static_cast<wchar_t>(Ch + (L'a' - L'A'));
            }
            for (const auto Token : Tokens)
            {
                if (Lower.find(Token) != std::wstring::npos)
                    return true;
            }
            return false;
        }

        bool IsMeshVpnAdapter(const wchar_t* Description, const wchar_t* FriendlyName)
        {
            static constexpr std::wstring_view Tokens[] = {
                L"tailscale", L"wireguard", L"zerotier", L"netbird", L"wintun", L"headscale", L"easytier"
            };
            return ContainsAnyLowerToken(Description, Tokens) ||
                ContainsAnyLowerToken(FriendlyName, Tokens);
        }

        bool IsSecondaryOrTetherAdapter(const wchar_t* Description, const wchar_t* FriendlyName)
        {
            static constexpr std::wstring_view Tokens[] = {
                L"remote ndis", L"rndis", L"usb", L"tether", L"cellular", L"mobile broadband",
                L"hyper-v", L"wsl", L"vmware", L"virtualbox", L"bluetooth", L"tap-windows"
            };
            // 降权手机 USB 共享网络 (Remote NDIS) 与本地虚拟化桥接网卡，防止其抢占真实家庭/办公局域网主网卡。
            return ContainsAnyLowerToken(Description, Tokens) ||
                ContainsAnyLowerToken(FriendlyName, Tokens);
        }

    } // namespace

    std::string Utf8(std::wstring_view Text)
    {
        if (Text.empty())
            return {};
        const auto Length = static_cast<int>(Text.size());
        const int Size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Text.data(), Length, nullptr, 0,
            nullptr, nullptr);
        if (Size <= 0)
            return {};
        std::string Result(static_cast<std::size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Text.data(), Length, Result.data(), Size, nullptr,
            nullptr);
        return Result;
    }

    std::wstring Wide(std::string_view Text)
    {
        if (Text.empty())
            return {};
        const auto Length = static_cast<int>(Text.size());
        const int Size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Text.data(), Length, nullptr, 0);
        if (Size <= 0)
            return {};
        std::wstring Result(static_cast<std::size_t>(Size), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Text.data(), Length, Result.data(), Size);
        return Result;
    }

    std::string ComputerName()
    {
        wchar_t Name[MAX_COMPUTERNAME_LENGTH + 1]{};
        DWORD Size = static_cast<DWORD>(std::size(Name));
        if (!GetComputerNameW(Name, &Size))
            return "Windows";
        return CleanName(Utf8(std::wstring_view(Name, Size)));
    }

    bool Interface::Allows(IPv4 Peer) const
    {
        if (Index == 0)
            return Address.Value == 0x7f000001 && Peer == Address;
        if (!Peer.IsLocalRange() || Peer == Address)
            return false;
        // 兼容 Tailscale/WireGuard Wintun 的 /32 点对点虚拟隧道：允许同为 100.64/10 CGNAT 或同 /16 私网对端直连。
        if (Prefix == 32)
        {
            if ((Address.Value >> 22) == 0x191 && (Peer.Value >> 22) == 0x191)
                return true;
            return Address.SharesPrefix(Peer, 16);
        }
        if (!Address.SharesPrefix(Peer, Prefix))
            return false;
        if (Prefix < 31)
        {
            const auto HostMask = (std::uint32_t{1} << (32 - Prefix)) - 1;
            const auto HostPart = Peer.Value & HostMask;
            if (HostPart == 0 || HostPart == HostMask)
                return false;
        }
        return true;
    }

    std::vector<Interface> LanInterfaces(bool CheckInboundFirewall)
    {
        constexpr auto Flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
        ULONG Size = 16384;
        std::vector<std::uint8_t> Storage(Size);
        DWORD Status = ERROR_BUFFER_OVERFLOW;
        for (int Attempt = 0; Attempt < 3 && Status == ERROR_BUFFER_OVERFLOW; ++Attempt)
        {
            Storage.resize(Size);
            Status = GetAdaptersAddresses(AF_INET, Flags, nullptr,
                reinterpret_cast<IP_ADAPTER_ADDRESSES*>(Storage.data()), &Size);
        }
        if (Status != NO_ERROR)
            return {};
        const auto NetFlags = QueryAdapterNetworkFlags(CheckInboundFirewall);
        struct RankedInterface
        {
            Interface Entry;
            int Rank = 0;
        };
        std::vector<RankedInterface> Ranked;
        for (auto* Adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(Storage.data()); Adapter;
            Adapter = Adapter->Next)
        {
            const bool PhysicalIfType =
                Adapter->IfType == IF_TYPE_ETHERNET_CSMACD || Adapter->IfType == IF_TYPE_IEEE80211;
            const bool TunnelIfType =
                Adapter->IfType == IF_TYPE_PROP_VIRTUAL || Adapter->IfType == IF_TYPE_TUNNEL;
            if (Adapter->OperStatus != IfOperStatusUp || (!PhysicalIfType && !TunnelIfType))
                continue;
            MIB_IF_ROW2 Record{};
            Record.InterfaceLuid = Adapter->Luid;
            if (GetIfEntry2(&Record) != NO_ERROR)
                continue;
            const bool IsHardware = Record.InterfaceAndOperStatusFlags.HardwareInterface != FALSE;
            const bool IsMeshVpn = IsMeshVpnAdapter(Adapter->Description, Adapter->FriendlyName);
            if (!IsHardware && !IsMeshVpn)
                continue;
            const auto InboundFirewallBlocked = std::ranges::any_of(NetFlags.BlockedInbound,
                [&](const GUID& Id) { return IsEqualGUID(Id, Record.InterfaceGuid); });
            const auto IsPrivateOrDomain = std::ranges::any_of(NetFlags.PrivateOrDomain,
                [&](const GUID& Id) { return IsEqualGUID(Id, Record.InterfaceGuid); });
            const auto IsSecondary = IsSecondaryOrTetherAdapter(Adapter->Description, Adapter->FriendlyName);
            const auto IsWired = Adapter->IfType == IF_TYPE_ETHERNET_CSMACD;
            // 物理有线/Wi-Fi 优先，Tailscale/WireGuard/ZeroTier 组网隧道 (+25) 次之，USB 共享/WSL (+40) 最低。
            const int Rank = (InboundFirewallBlocked ? 100 : 0) + (IsSecondary ? 40 : 0) +
                (IsMeshVpn ? 25 : 0) + (IsPrivateOrDomain ? 0 : 10) + (IsWired ? 0 : 2);
            for (auto* Address = Adapter->FirstUnicastAddress; Address; Address = Address->Next)
            {
                if (!Address->Address.lpSockaddr || Address->Address.lpSockaddr->sa_family != AF_INET ||
                    Address->DadState != IpDadStatePreferred || !Address->OnLinkPrefixLength ||
                    Address->OnLinkPrefixLength > 32)
                    continue;
                const auto* Ipv4 = reinterpret_cast<const sockaddr_in*>(Address->Address.lpSockaddr);
                IPv4 Ip{ntohl(Ipv4->sin_addr.S_un.S_addr)};
                const bool IsCgnat = (Ip.Value >> 22) == 0x191;
                if (Address->OnLinkPrefixLength == 32 && !IsMeshVpn && !IsCgnat)
                    continue;
                if (Ip.IsLocalRange())
                {
                    const unsigned EffectivePrefix =
                        (IsCgnat && Address->OnLinkPrefixLength == 32) ? 10u : Address->OnLinkPrefixLength;
                    Ranked.push_back({{Ip, EffectivePrefix, Adapter->IfIndex,
                        Utf8(Adapter->FriendlyName ? Adapter->FriendlyName : L"LAN"), InboundFirewallBlocked},
                        Rank});
                }
            }
        }
        std::stable_sort(Ranked.begin(), Ranked.end(),
            [](const RankedInterface& A, const RankedInterface& B) { return A.Rank < B.Rank; });
        std::vector<Interface> Result;
        Result.reserve(Ranked.size());
        for (auto& Item : Ranked)
            Result.push_back(std::move(Item.Entry));
        return Result;
    }

    std::optional<Interface> RouteTo(IPv4 Peer)
    {
        SOCKADDR_INET Target{};
        Target.Ipv4.sin_family = AF_INET;
        Target.Ipv4.sin_addr.S_un.S_addr = htonl(Peer.Value);
        MIB_IPFORWARD_ROW2 Route{};
        SOCKADDR_INET Source{};
        if (GetBestRoute2(nullptr, 0, nullptr, &Target, 0, &Route, &Source) != NO_ERROR ||
            Route.NextHop.si_family != AF_INET || Route.NextHop.Ipv4.sin_addr.S_un.S_addr != 0)
            return {};
        for (const auto& Network : LanInterfaces())
        {
            if (Network.Index == Route.InterfaceIndex &&
                Network.Address.Value == ntohl(Source.Ipv4.sin_addr.S_un.S_addr) && Network.Allows(Peer))
                return Network;
        }
        return {};
    }

    std::filesystem::path AppDataDirectory()
    {
        const auto Size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
        if (Size == 0)
            throw std::runtime_error("LOCALAPPDATA is unavailable");
        std::wstring Path(Size, L'\0');
        const auto Written = GetEnvironmentVariableW(L"LOCALAPPDATA", Path.data(), Size);
        if (!Written || Written >= Size)
            throw std::runtime_error("LOCALAPPDATA changed during startup");
        Path.resize(Written);
        return std::filesystem::path(Path) / L"LanRemote";
    }

    Rect PrimaryScreen()
    {
        MONITORINFO Info{};
        Info.cbSize = sizeof(Info);
        if (!GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &Info))
            return {};
        const auto& Rect = Info.rcMonitor;
        return {Rect.left, Rect.top, Rect.right - Rect.left, Rect.bottom - Rect.top};
    }

    auto ReadActiveDesktop() -> ActiveDesktop
    {
        const auto Desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
        if (!Desktop)
        {
            return ActiveDesktop::Unavailable;
        }
        wchar_t Name[64]{};
        const auto Available = GetUserObjectInformationW(Desktop, UOI_NAME, Name, sizeof(Name), nullptr);
        CloseDesktop(Desktop);
        if (Available)
        {
            const std::wstring_view DesktopName(Name);
            if (DesktopName == L"Default")
            {
                return ActiveDesktop::Default;
            }
            if (DesktopName == L"Winlogon")
            {
                return ActiveDesktop::Winlogon;
            }
        }
        return ActiveDesktop::Unavailable;
    }

    auto InputDesktopIsDefault() -> bool
    {
        return ReadActiveDesktop() == ActiveDesktop::Default;
    }

    bool UserDesktopActive()
    {
        // 热路径每次鼠标移动都会校验当前输入桌面；20ms 单调时钟缓存把每秒 1000+ 次内核对象开关压到 <=50 次。
        static std::atomic<std::int64_t> CachedTick{0};
        static std::atomic<bool> CachedResult{true};
        const auto NowTick = static_cast<std::int64_t>(GetTickCount64());
        const auto LastTick = CachedTick.load(std::memory_order_relaxed);
        if (LastTick != 0 && (NowTick - LastTick) >= 0 && (NowTick - LastTick) < 20)
        {
            return CachedResult.load(std::memory_order_relaxed);
        }
        const auto Active = InputDesktopIsDefault();
        CachedResult.store(Active, std::memory_order_relaxed);
        CachedTick.store(NowTick, std::memory_order_relaxed);
        return Active;
    }

} // namespace lr::windows
