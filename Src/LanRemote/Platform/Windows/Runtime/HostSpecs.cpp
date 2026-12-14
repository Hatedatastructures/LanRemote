#include "Runtime/Helpers.hpp"

#include <LanRemote/Platform/Windows/Display.hpp>
#include <LanRemote/Platform/Windows/System.hpp>

#include <windows.h>
#include <dxgi.h>
#include <iphlpapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lr::windows::runtime
{
    namespace
    {
        auto CleanHardwareText(std::string_view Raw)
            -> std::string
        {
            std::string Out;
            Out.reserve(Raw.size());
            bool PendingSpace = false;
            for (const unsigned char Ch : Raw)
            {
                if (Ch == 0 || Ch == '\r' || Ch == '\n' || Ch == '\t' || Ch == ' ')
                {
                    if (!Out.empty())
                    {
                        PendingSpace = true;
                    }
                    continue;
                }
                if (Ch < 0x20)
                {
                    continue;
                }
                if (PendingSpace)
                {
                    Out.push_back(' ');
                    PendingSpace = false;
                }
                Out.push_back(static_cast<char>(Ch));
            }
            return Out;
        }

        auto IsPlaceholderOem(std::string_view Text)
            -> bool
        {
            if (Text.empty())
            {
                return true;
            }
            std::string Lower;
            Lower.reserve(Text.size());
            for (const unsigned char Ch : Text)
            {
                Lower.push_back(static_cast<char>(std::tolower(Ch)));
            }
            return Lower.find("to be filled") != std::string::npos ||
                Lower == "default string" || Lower == "none" || Lower == "n/a" ||
                Lower == "system manufacturer" || Lower == "system product name" ||
                Lower == "base board product name";
        }

        auto ReadRegistryString(HKEY Root, const wchar_t* SubKey, const wchar_t* ValueName)
            -> std::string
        {
            DWORD ByteCount = 0;
            if (RegGetValueW(Root, SubKey, ValueName, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                    nullptr, nullptr, &ByteCount) != ERROR_SUCCESS || ByteCount < sizeof(wchar_t))
            {
                return {};
            }
            std::wstring Buffer(ByteCount / sizeof(wchar_t), L'\0');
            if (RegGetValueW(Root, SubKey, ValueName, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                    nullptr, Buffer.data(), &ByteCount) != ERROR_SUCCESS)
            {
                return {};
            }
            while (!Buffer.empty() && Buffer.back() == L'\0')
            {
                Buffer.pop_back();
            }
            return CleanHardwareText(Utf8(Buffer));
        }

        auto ReadRegistryDword(HKEY Root, const wchar_t* SubKey, const wchar_t* ValueName)
            -> std::optional<DWORD>
        {
            DWORD Value = 0;
            DWORD ByteCount = sizeof(Value);
            if (RegGetValueW(Root, SubKey, ValueName, RRF_RT_REG_DWORD,
                    nullptr, &Value, &ByteCount) != ERROR_SUCCESS)
            {
                return std::nullopt;
            }
            return Value;
        }

        auto EscapeJsonString(std::string_view Text)
            -> std::string
        {
            std::string Out;
            Out.reserve(Text.size() + 8);
            for (const unsigned char Ch : Text)
            {
                switch (Ch)
                {
                case '"': Out += "\\\""; break;
                case '\\': Out += "\\\\"; break;
                case '\b': Out += "\\b"; break;
                case '\f': Out += "\\f"; break;
                case '\n': Out += "\\n"; break;
                case '\r': Out += "\\r"; break;
                case '\t': Out += "\\t"; break;
                default:
                    if (Ch >= 0x20)
                    {
                        Out.push_back(static_cast<char>(Ch));
                    }
                    break;
                }
            }
            return Out;
        }

        auto CollectOsSpec()
            -> std::string
        {
            constexpr auto* Key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
            auto Product = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"ProductName");
            const auto DisplayVersion = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"DisplayVersion");
            const auto BuildStr = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"CurrentBuildNumber");
            const auto Ubr = ReadRegistryDword(HKEY_LOCAL_MACHINE, Key, L"UBR");
            int BuildNum = 0;
            if (!BuildStr.empty())
            {
                std::from_chars(BuildStr.data(), BuildStr.data() + BuildStr.size(), BuildNum);
            }
            if (BuildNum >= 22000 && Product.starts_with("Windows 10"))
            {
                Product.replace(0, 10, "Windows 11");
            }
            if (Product.empty())
            {
                Product = BuildNum >= 22000 ? "Windows 11" : "Windows";
            }
            std::string Out = Product;
            if (!DisplayVersion.empty())
            {
                Out += " ";
                Out += DisplayVersion;
            }
            if (!BuildStr.empty())
            {
                Out += " (Build ";
                Out += BuildStr;
                if (Ubr)
                {
                    Out += ".";
                    Out += std::to_string(*Ubr);
                }
                Out += ")";
            }
            return Out;
        }

        auto CollectCpuSpec()
            -> std::string
        {
            auto Model = ReadRegistryString(HKEY_LOCAL_MACHINE,
                L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
            SYSTEM_INFO SysInfo{};
            GetNativeSystemInfo(&SysInfo);
            const unsigned Logical = SysInfo.dwNumberOfProcessors;
            unsigned Cores = 0;
            DWORD Size = 0;
            GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &Size);
            if (Size > 0)
            {
                std::vector<std::uint8_t> Buffer(Size);
                if (GetLogicalProcessorInformationEx(RelationProcessorCore,
                        reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(Buffer.data()),
                        &Size))
                {
                    std::size_t Offset = 0;
                    while (Offset < Size)
                    {
                        const auto* Entry =
                            reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
                                Buffer.data() + Offset);
                        if (Entry->Size == 0)
                        {
                            break;
                        }
                        if (Entry->Relationship == RelationProcessorCore)
                        {
                            ++Cores;
                        }
                        Offset += Entry->Size;
                    }
                }
            }
            std::string Topology;
            if (Cores > 0 && Logical > 0)
            {
                Topology = std::to_string(Cores) + " 核 " + std::to_string(Logical) + " 线程";
            }
            else if (Logical > 0)
            {
                Topology = std::to_string(Logical) + " 线程";
            }
            if (!Model.empty() && !Topology.empty())
            {
                return Model + " · " + Topology;
            }
            return !Model.empty() ? Model : Topology;
        }

        auto CollectGpuSpec()
            -> std::string
        {
            using Microsoft::WRL::ComPtr;
            ComPtr<IDXGIFactory1> Factory;
            if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                    reinterpret_cast<void**>(Factory.GetAddressOf()))))
            {
                return {};
            }
            struct AdapterItem
            {
                std::string Name;
                std::uint64_t VramBytes = 0;
            };
            std::vector<AdapterItem> Adapters;
            for (UINT Index = 0;; ++Index)
            {
                ComPtr<IDXGIAdapter1> Adapter;
                if (Factory->EnumAdapters1(Index, Adapter.GetAddressOf()) == DXGI_ERROR_NOT_FOUND)
                {
                    break;
                }
                DXGI_ADAPTER_DESC1 Desc{};
                if (FAILED(Adapter->GetDesc1(&Desc)))
                {
                    continue;
                }
                if ((Desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
                {
                    continue;
                }
                auto Name = CleanHardwareText(Utf8(Desc.Description));
                if (Name.empty())
                {
                    continue;
                }
                const auto Existing = std::find_if(Adapters.begin(), Adapters.end(),
                    [&](const AdapterItem& Item) { return Item.Name == Name; });
                if (Existing == Adapters.end())
                {
                    Adapters.push_back(
                        {std::move(Name), static_cast<std::uint64_t>(Desc.DedicatedVideoMemory)});
                }
            }
            std::stable_sort(Adapters.begin(), Adapters.end(),
                [](const AdapterItem& A, const AdapterItem& B) { return A.VramBytes > B.VramBytes; });
            std::string Out;
            const std::size_t Limit = std::min<std::size_t>(Adapters.size(), 2);
            for (std::size_t I = 0; I < Limit; ++I)
            {
                if (I > 0)
                {
                    Out += " / ";
                }
                Out += Adapters[I].Name;
            }
            return Out;
        }

        auto CollectRamSpec()
            -> std::string
        {
            ULONGLONG InstalledKb = 0;
            if (GetPhysicallyInstalledSystemMemory(&InstalledKb) && InstalledKb > 0)
            {
                const double Gb = static_cast<double>(InstalledKb) / (1024.0 * 1024.0);
                char Buf[32]{};
                if (Gb >= 1.0 && std::abs(Gb - std::round(Gb)) < 0.1)
                {
                    std::snprintf(Buf, sizeof(Buf), "%.0f GB", std::round(Gb));
                }
                else
                {
                    std::snprintf(Buf, sizeof(Buf), "%.1f GB", Gb);
                }
                return Buf;
            }
            MEMORYSTATUSEX Mem{};
            Mem.dwLength = sizeof(Mem);
            if (!GlobalMemoryStatusEx(&Mem) || Mem.ullTotalPhys == 0)
            {
                return {};
            }
            const double TotalGb = static_cast<double>(Mem.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
            char Buf[32]{};
            if (TotalGb >= 1.0 && std::abs(TotalGb - std::round(TotalGb)) < 0.35)
            {
                std::snprintf(Buf, sizeof(Buf), "%.0f GB", std::round(TotalGb));
            }
            else
            {
                std::snprintf(Buf, sizeof(Buf), "%.1f GB", TotalGb);
            }
            return Buf;
        }

        auto CollectBoardSpec()
            -> std::string
        {
            constexpr auto* Key = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
            auto Vendor = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"BaseBoardManufacturer");
            auto Product = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"BaseBoardProduct");
            if (IsPlaceholderOem(Vendor))
            {
                Vendor.clear();
            }
            if (IsPlaceholderOem(Product))
            {
                Product.clear();
            }
            if (Vendor.empty() && Product.empty())
            {
                Vendor = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"SystemManufacturer");
                Product = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"SystemProductName");
                if (IsPlaceholderOem(Vendor))
                {
                    Vendor.clear();
                }
                if (IsPlaceholderOem(Product))
                {
                    Product.clear();
                }
            }
            if (!Vendor.empty() && !Product.empty())
            {
                if (Product.starts_with(Vendor))
                {
                    return Product;
                }
                return Vendor + " " + Product;
            }
            return !Product.empty() ? Product : Vendor;
        }

        auto CollectNicSpec(std::optional<IPv4> ActiveAddress)
            -> std::string
        {
            const ULONG Flags =
                GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
            ULONG Size = 0;
            if (GetAdaptersAddresses(AF_INET, Flags, nullptr, nullptr, &Size) != ERROR_BUFFER_OVERFLOW ||
                Size == 0)
            {
                return {};
            }
            std::vector<std::uint8_t> Buffer(Size);
            auto* Head = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(Buffer.data());
            if (GetAdaptersAddresses(AF_INET, Flags, nullptr, Head, &Size) != NO_ERROR)
            {
                return {};
            }

            const IP_ADAPTER_ADDRESSES* Best = nullptr;
            int BestScore = -1;
            for (const auto* Cur = Head; Cur != nullptr; Cur = Cur->Next)
            {
                if (Cur->OperStatus != IfOperStatusUp || Cur->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
                {
                    continue;
                }
                bool MatchesActive = false;
                bool HasIpv4 = false;
                for (const auto* Addr = Cur->FirstUnicastAddress; Addr != nullptr; Addr = Addr->Next)
                {
                    if (!Addr->Address.lpSockaddr || Addr->Address.lpSockaddr->sa_family != AF_INET)
                    {
                        continue;
                    }
                    const auto* Sin = reinterpret_cast<const sockaddr_in*>(Addr->Address.lpSockaddr);
                    const std::uint32_t HostOrder = ntohl(Sin->sin_addr.s_addr);
                    if (HostOrder == 0 || (HostOrder >> 24) == 127)
                    {
                        continue;
                    }
                    HasIpv4 = true;
                    if (ActiveAddress && ActiveAddress->Value == HostOrder)
                    {
                        MatchesActive = true;
                    }
                }
                if (!HasIpv4)
                {
                    continue;
                }
                int Score = 1;
                if (Cur->IfType == IF_TYPE_ETHERNET_CSMACD || Cur->IfType == IF_TYPE_IEEE80211)
                {
                    Score += 2;
                }
                if (MatchesActive)
                {
                    Score += 10;
                }
                if (Score > BestScore)
                {
                    BestScore = Score;
                    Best = Cur;
                }
            }
            if (!Best)
            {
                return {};
            }
            auto Desc = CleanHardwareText(Utf8(Best->Description ? Best->Description : L""));
            if (Desc.empty() && Best->FriendlyName)
            {
                Desc = CleanHardwareText(Utf8(Best->FriendlyName));
            }
            if (Desc.empty())
            {
                return {};
            }
            const auto SpeedBps = Best->TransmitLinkSpeed;
            if (SpeedBps > 0 && SpeedBps != ~0ULL)
            {
                char Buf[48]{};
                if (SpeedBps >= 1'000'000'000ULL)
                {
                    const double Gbps = static_cast<double>(SpeedBps) / 1e9;
                    if (std::abs(Gbps - std::round(Gbps)) < 0.05)
                    {
                        std::snprintf(Buf, sizeof(Buf), " · %.0f Gbps", std::round(Gbps));
                    }
                    else
                    {
                        std::snprintf(Buf, sizeof(Buf), " · %.1f Gbps", Gbps);
                    }
                    Desc += Buf;
                }
                else if (SpeedBps >= 1'000'000ULL)
                {
                    std::snprintf(Buf, sizeof(Buf), " · %llu Mbps",
                        static_cast<unsigned long long>(SpeedBps / 1'000'000ULL));
                    Desc += Buf;
                }
            }
            return Desc;
        }

        auto CollectUptimeSpec()
            -> std::string
        {
            const auto TotalSec = GetTickCount64() / 1000ULL;
            const auto Days = TotalSec / 86400ULL;
            const auto Hours = (TotalSec % 86400ULL) / 3600ULL;
            const auto Minutes = (TotalSec % 3600ULL) / 60ULL;
            if (Days > 0)
            {
                return std::to_string(Days) + " 天 " + std::to_string(Hours) + " 小时";
            }
            if (Hours > 0)
            {
                return std::to_string(Hours) + " 小时 " + std::to_string(Minutes) + " 分钟";
            }
            return std::to_string(std::max<std::uint64_t>(1, Minutes)) + " 分钟";
        }
    } // namespace

    auto CollectHostSpecsJson(std::optional<IPv4> ActiveAddress, bool VirtualActiveNow)
        -> Bytes
    {
        const std::pair<const char*, std::string> Fields[] = {
            {"os", CollectOsSpec()},
            {"cpu", CollectCpuSpec()},
            {"gpu", CollectGpuSpec()},
            {"ram", CollectRamSpec()},
            {"board", CollectBoardSpec()},
            {"nic", CollectNicSpec(ActiveAddress)},
            {"uptime", CollectUptimeSpec()},
        };
        std::string Json = "{";
        bool First = true;
        for (const auto& [Key, Value] : Fields)
        {
            if (Value.empty())
            {
                continue;
            }
            if (!First)
            {
                Json.push_back(',');
            }
            First = false;
            Json.push_back('"');
            Json += Key;
            Json += "\":\"";
            Json += EscapeJsonString(Value);
            Json.push_back('"');
        }
        const auto VdStatus = VirtualActiveNow ? DisplayStatus::Available : ProbeVirtualDisplay();
        if (!First)
        {
            Json.push_back(',');
        }
        Json += "\"virtualDisplayStatus\":";
        Json += std::to_string(static_cast<int>(VdStatus));
        Json += ",\"virtualDisplayReady\":";
        Json += (VdStatus == DisplayStatus::Available ? "true" : "false");
        Json.push_back('}');
        return ToBytes(Json);
    }
} // namespace lr::windows::runtime
