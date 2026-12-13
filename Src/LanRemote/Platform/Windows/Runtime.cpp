#include <LanRemote/Platform/Windows/Runtime.hpp>
#include <LanRemote/Platform/Windows/Credentials.hpp>

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>
#include "FileTransfer.hpp"
#include "RichClipboard.hpp"
#include "DevPreviewHost.hpp"
#include "GameLibrary.hpp"
#include "GamepadHost.hpp"
#include "PreviewSnapshot.hpp"
#include "PrivacyScreen.hpp"
#include <LanRemote/Core/AsyncRuntime.hpp>
#include <LanRemote/Core/Capabilities.hpp>
#include <LanRemote/Media/FastInputChannel.hpp>
#include <LanRemote/Media/MobileDirectHost.hpp>
#include <LanRemote/Platform/Windows/VoiceChannel.hpp>
#include <LanRemote/Terminal/Terminal.hpp>
#include <LanRemote/Terminal/TerminalHost.hpp>
#include "PortMapping.hpp"
#include "TurnTls.hpp"
#include <LanRemote/Core/Authorization.hpp>
#include <LanRemote/Signaling/Control.hpp>

#include <windows.h>
#include <shlobj.h>
#include <dxgi.h>
#include <iphlpapi.h>
#include <wrl/client.h>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <deque>
#include <sstream>
#include <fstream>
#include <future>
#include <iomanip>
#include <map>
#include <mutex>
#include <thread>
#include <variant>

namespace lr::windows
{
    namespace
    {

        using namespace std::chrono_literals;
        constexpr auto WireWait = 4s;
        constexpr auto SetupWait = 9s;
        constexpr auto CaptureFrameWait = 6s;
        constexpr auto DisplayCaptureWait = 20s;
        constexpr auto ConfirmWait = 35s;
        constexpr auto RecoverWait = 25s;
        constexpr auto MinimumStatsInterval = 250ms;
        constexpr auto InputRecoveryWait = 3s;
        constexpr auto InputRetryDelay = 8ms;
        constexpr auto InputBackpressureWait = 120ms;
        constexpr auto InputRejectionNotice = 2s;
        constexpr std::size_t MaxQueuedInput = 1024;
        constexpr std::size_t MaxDetachedDisplays = 4;
        constexpr auto HostMediaRecoveryWait = 8s;
        constexpr std::string_view MediaInterrupted = "WebRTC media link was interrupted";
        constexpr std::string_view InputBackedUp = "the input channel is recovering";
        constexpr std::string_view MediaRecoveryTimeout = "WebRTC media link recovery timed out";
        constexpr std::string_view InputRecoveryTimeout = "the input channel recovery timed out";
        constexpr std::string_view RelayRenewal = "renewing media relay credentials";
        constexpr std::string_view RemoteClosed = "the remote device ended the session";
        constexpr std::string_view PresentationFault = "local video presentation failed ";
        constexpr char FormatRestoreFailure[] = "media format could not be restored";

        Digest RandomDigest()
        {
            Digest Digest{};
            if (RAND_bytes(Digest.data(), static_cast<int>(Digest.size())) != 1)
                throw std::runtime_error("random generator failed");
            return Digest;
        }

        std::string CleanHardwareText(std::string_view Raw)
        {
            std::string Out;
            Out.reserve(Raw.size());
            bool PendingSpace = false;
            for (const unsigned char Ch : Raw)
            {
                if (Ch == 0 || Ch == '\r' || Ch == '\n' || Ch == '\t' || Ch == ' ')
                {
                    if (!Out.empty())
                        PendingSpace = true;
                    continue;
                }
                if (Ch < 0x20)
                    continue;
                if (PendingSpace)
                {
                    Out.push_back(' ');
                    PendingSpace = false;
                }
                Out.push_back(static_cast<char>(Ch));
            }
            return Out;
        }

        bool IsPlaceholderOem(std::string_view Text)
        {
            if (Text.empty())
                return true;
            std::string Lower;
            Lower.reserve(Text.size());
            for (const unsigned char Ch : Text)
                Lower.push_back(static_cast<char>(std::tolower(Ch)));
            return Lower.find("to be filled") != std::string::npos ||
                Lower == "default string" || Lower == "none" || Lower == "n/a" ||
                Lower == "system manufacturer" || Lower == "system product name" ||
                Lower == "base board product name";
        }

        std::string ReadRegistryString(HKEY Root, const wchar_t* SubKey, const wchar_t* ValueName)
        {
            DWORD Bytes = 0;
            if (RegGetValueW(Root, SubKey, ValueName, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                    nullptr, nullptr, &Bytes) != ERROR_SUCCESS || Bytes < sizeof(wchar_t))
            {
                return {};
            }
            std::wstring Buffer(Bytes / sizeof(wchar_t), L'\0');
            if (RegGetValueW(Root, SubKey, ValueName, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                    nullptr, Buffer.data(), &Bytes) != ERROR_SUCCESS)
            {
                return {};
            }
            while (!Buffer.empty() && Buffer.back() == L'\0')
                Buffer.pop_back();
            return CleanHardwareText(Utf8(Buffer));
        }

        std::optional<DWORD> ReadRegistryDword(HKEY Root, const wchar_t* SubKey, const wchar_t* ValueName)
        {
            DWORD Value = 0;
            DWORD Bytes = sizeof(Value);
            if (RegGetValueW(Root, SubKey, ValueName, RRF_RT_REG_DWORD,
                    nullptr, &Value, &Bytes) != ERROR_SUCCESS)
            {
                return std::nullopt;
            }
            return Value;
        }

        std::string EscapeJsonString(std::string_view Text)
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
                        Out.push_back(static_cast<char>(Ch));
                    break;
                }
            }
            return Out;
        }

        std::string CollectOsSpec()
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
                Product = BuildNum >= 22000 ? "Windows 11" : "Windows";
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

        std::string CollectCpuSpec()
        {
            auto Model = ReadRegistryString(
                HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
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
                        reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(Buffer.data()), &Size))
                {
                    std::size_t Offset = 0;
                    while (Offset < Size)
                    {
                        const auto* Entry = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
                            Buffer.data() + Offset);
                        if (Entry->Size == 0)
                            break;
                        if (Entry->Relationship == RelationProcessorCore)
                            ++Cores;
                        Offset += Entry->Size;
                    }
                }
            }
            std::string Topology;
            if (Cores > 0 && Logical > 0)
                Topology = std::to_string(Cores) + " 核 " + std::to_string(Logical) + " 线程";
            else if (Logical > 0)
                Topology = std::to_string(Logical) + " 线程";
            if (!Model.empty() && !Topology.empty())
                return Model + " · " + Topology;
            return !Model.empty() ? Model : Topology;
        }

        std::string CollectGpuSpec()
        {
            using Microsoft::WRL::ComPtr;
            ComPtr<IDXGIFactory1> Factory;
            if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(Factory.GetAddressOf()))))
                return {};
            struct AdapterItem
            {
                std::string Name;
                std::uint64_t VramBytes = 0;
            };
            std::vector<AdapterItem> Adapters;
            for (UINT Index = 0; ; ++Index)
            {
                ComPtr<IDXGIAdapter1> Adapter;
                if (Factory->EnumAdapters1(Index, Adapter.GetAddressOf()) == DXGI_ERROR_NOT_FOUND)
                    break;
                DXGI_ADAPTER_DESC1 Desc{};
                if (FAILED(Adapter->GetDesc1(&Desc)))
                    continue;
                if ((Desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
                    continue;
                auto Name = CleanHardwareText(Utf8(Desc.Description));
                if (Name.empty())
                    continue;
                const auto Existing = std::find_if(Adapters.begin(), Adapters.end(),
                    [&](const AdapterItem& Item) { return Item.Name == Name; });
                if (Existing == Adapters.end())
                    Adapters.push_back({std::move(Name), static_cast<std::uint64_t>(Desc.DedicatedVideoMemory)});
            }
            std::stable_sort(Adapters.begin(), Adapters.end(),
                [](const AdapterItem& A, const AdapterItem& B) { return A.VramBytes > B.VramBytes; });
            std::string Out;
            const std::size_t Limit = std::min<std::size_t>(Adapters.size(), 2);
            for (std::size_t I = 0; I < Limit; ++I)
            {
                if (I > 0)
                    Out += " / ";
                Out += Adapters[I].Name;
            }
            return Out;
        }

        std::string CollectRamSpec()
        {
            ULONGLONG InstalledKb = 0;
            if (GetPhysicallyInstalledSystemMemory(&InstalledKb) && InstalledKb > 0)
            {
                const double Gb = static_cast<double>(InstalledKb) / (1024.0 * 1024.0);
                char Buf[32]{};
                if (Gb >= 1.0 && std::abs(Gb - std::round(Gb)) < 0.1)
                    std::snprintf(Buf, sizeof(Buf), "%.0f GB", std::round(Gb));
                else
                    std::snprintf(Buf, sizeof(Buf), "%.1f GB", Gb);
                return Buf;
            }
            MEMORYSTATUSEX Mem{};
            Mem.dwLength = sizeof(Mem);
            if (!GlobalMemoryStatusEx(&Mem) || Mem.ullTotalPhys == 0)
                return {};
            const double TotalGb = static_cast<double>(Mem.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
            char Buf[32]{};
            if (TotalGb >= 1.0 && std::abs(TotalGb - std::round(TotalGb)) < 0.35)
                std::snprintf(Buf, sizeof(Buf), "%.0f GB", std::round(TotalGb));
            else
                std::snprintf(Buf, sizeof(Buf), "%.1f GB", TotalGb);
            return Buf;
        }

        std::string CollectBoardSpec()
        {
            constexpr auto* Key = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
            auto Vendor = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"BaseBoardManufacturer");
            auto Product = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"BaseBoardProduct");
            if (IsPlaceholderOem(Vendor))
                Vendor.clear();
            if (IsPlaceholderOem(Product))
                Product.clear();
            if (Vendor.empty() && Product.empty())
            {
                Vendor = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"SystemManufacturer");
                Product = ReadRegistryString(HKEY_LOCAL_MACHINE, Key, L"SystemProductName");
                if (IsPlaceholderOem(Vendor))
                    Vendor.clear();
                if (IsPlaceholderOem(Product))
                    Product.clear();
            }
            if (!Vendor.empty() && !Product.empty())
            {
                if (Product.starts_with(Vendor))
                    return Product;
                return Vendor + " " + Product;
            }
            return !Product.empty() ? Product : Vendor;
        }

        std::string CollectNicSpec(std::optional<IPv4> ActiveAddress)
        {
            ULONG Flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
            ULONG Size = 0;
            if (GetAdaptersAddresses(AF_INET, Flags, nullptr, nullptr, &Size) != ERROR_BUFFER_OVERFLOW || Size == 0)
                return {};
            std::vector<std::uint8_t> Buffer(Size);
            auto* Head = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(Buffer.data());
            if (GetAdaptersAddresses(AF_INET, Flags, nullptr, Head, &Size) != NO_ERROR)
                return {};

            const IP_ADAPTER_ADDRESSES* Best = nullptr;
            int BestScore = -1;
            for (const auto* Cur = Head; Cur != nullptr; Cur = Cur->Next)
            {
                if (Cur->OperStatus != IfOperStatusUp || Cur->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
                    continue;
                bool MatchesActive = false;
                bool HasIpv4 = false;
                for (const auto* Addr = Cur->FirstUnicastAddress; Addr != nullptr; Addr = Addr->Next)
                {
                    if (!Addr->Address.lpSockaddr || Addr->Address.lpSockaddr->sa_family != AF_INET)
                        continue;
                    const auto* Sin = reinterpret_cast<const sockaddr_in*>(Addr->Address.lpSockaddr);
                    const std::uint32_t HostOrder = ntohl(Sin->sin_addr.s_addr);
                    if (HostOrder == 0 || (HostOrder >> 24) == 127)
                        continue;
                    HasIpv4 = true;
                    if (ActiveAddress && ActiveAddress->Value == HostOrder)
                        MatchesActive = true;
                }
                if (!HasIpv4)
                    continue;
                int Score = 1;
                if (Cur->IfType == IF_TYPE_ETHERNET_CSMACD || Cur->IfType == IF_TYPE_IEEE80211)
                    Score += 2;
                if (MatchesActive)
                    Score += 10;
                if (Score > BestScore)
                {
                    BestScore = Score;
                    Best = Cur;
                }
            }
            if (!Best)
                return {};
            auto Desc = CleanHardwareText(Utf8(Best->Description ? Best->Description : L""));
            if (Desc.empty() && Best->FriendlyName)
                Desc = CleanHardwareText(Utf8(Best->FriendlyName));
            if (Desc.empty())
                return {};
            const auto SpeedBps = Best->TransmitLinkSpeed;
            if (SpeedBps > 0 && SpeedBps != ~0ULL)
            {
                char Buf[48]{};
                if (SpeedBps >= 1'000'000'000ULL)
                {
                    const double Gbps = static_cast<double>(SpeedBps) / 1e9;
                    if (std::abs(Gbps - std::round(Gbps)) < 0.05)
                        std::snprintf(Buf, sizeof(Buf), " · %.0f Gbps", std::round(Gbps));
                    else
                        std::snprintf(Buf, sizeof(Buf), " · %.1f Gbps", Gbps);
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

        std::string CollectUptimeSpec()
        {
            const auto TotalSec = GetTickCount64() / 1000ULL;
            const auto Days = TotalSec / 86400ULL;
            const auto Hours = (TotalSec % 86400ULL) / 3600ULL;
            const auto Minutes = (TotalSec % 3600ULL) / 60ULL;
            if (Days > 0)
                return std::to_string(Days) + " 天 " + std::to_string(Hours) + " 小时";
            if (Hours > 0)
                return std::to_string(Hours) + " 小时 " + std::to_string(Minutes) + " 分钟";
            return std::to_string(std::max<std::uint64_t>(1, Minutes)) + " 分钟";
        }

        Bytes CollectHostSpecsJson(std::optional<IPv4> ActiveAddress, bool VirtualActiveNow = false)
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
                    continue;
                if (!First)
                    Json.push_back(',');
                First = false;
                Json.push_back('"');
                Json += Key;
                Json += "\":\"";
                Json += EscapeJsonString(Value);
                Json.push_back('"');
            }
            const auto VdStatus = VirtualActiveNow ? DisplayStatus::Available : ProbeVirtualDisplay();
            if (!First)
                Json.push_back(',');
            Json += "\"virtualDisplayStatus\":";
            Json += std::to_string(static_cast<int>(VdStatus));
            Json += ",\"virtualDisplayReady\":";
            Json += (VdStatus == DisplayStatus::Available ? "true" : "false");
            Json.push_back('}');
            return ToBytes(Json);
        }

        std::shared_ptr<void> LockStore(const std::filesystem::path& Directory)
        {
            std::filesystem::create_directories(Directory);
            auto Handle = CreateFileW((Directory / "running.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (Handle == INVALID_HANDLE_VALUE)
                throw std::runtime_error("device profile is already open or inaccessible");
            return std::shared_ptr<void>(Handle, [](void* Handle) { CloseHandle(Handle); });
        }

        asio::awaitable<void> Pause(std::chrono::milliseconds Duration)
        {
            asio::steady_timer Timer(co_await asio::this_coro::executor);
            Timer.expires_after(Duration);
            co_await Timer.async_wait(asio::use_awaitable);
        }

        asio::awaitable<void> CloseEndpoint(std::unique_ptr<media::Endpoint>& Endpoint, bool WaitForRelay)
        {
            if (Endpoint && WaitForRelay)
            {
                Endpoint->BeginClose();
                const auto Until = Clock::now() + 600ms;
                while (!Endpoint->CloseComplete() && Clock::now() < Until)
                    co_await Pause(20ms);
            }
            Endpoint.reset();
        }

        asio::awaitable<void> CloseMedia(std::unique_ptr<media::Endpoint>& Endpoint,
            std::unique_ptr<TurnTlsBridge>& Bridge)
        {
            // Keep the TURN bridge alive to forward the ICE allocation release.
            co_await CloseEndpoint(Endpoint, static_cast<bool>(Bridge));
            Bridge.reset();
        }

        IPv4 IpOf(const Tcp::endpoint& Endpoint)
        {
            return Endpoint.address().is_v4() ? IPv4{Endpoint.address().to_v4().to_uint()} : IPv4{};
        }

        const char* StatusCategory(std::string_view Status)
        {
            if (Status.empty())
                return "ok";
            if (Status == "paired")
                return "paired";
            if (Status.starts_with("waiting for local confirmation"))
                return "pairing-confirmation";
            if (Status == "pairing cancelled")
                return "pairing-cancelled";
            if (Status == "pairing code already used")
                return "pairing-replayed";
            if (Status.find("pairing code expired") != Status.npos ||
                Status == "pairing code passed its advertised deadline")
                return "pairing-expired";
            if (Status == "self-hosted device is offline")
                return "peer-offline";
            if (Status == "the other desktop or its media backend is unavailable")
                return "peer-unavailable";
            if (Status == MediaInterrupted)
                return "media-interrupted";
            if (Status == InputBackedUp)
                return "input-recovering";
            if (Status == MediaRecoveryTimeout)
                return "media-recovery-timeout";
            if (Status == InputRecoveryTimeout)
                return "input-recovery-timeout";
            if (Status == RelayRenewal)
                return "relay-renewal";
            if (Status == RemoteClosed)
                return "remote-closed";
            if (Status == FormatRestoreFailure)
                return "media-format-restore";
            if (Status.starts_with(PresentationFault))
                return "media-presentation";
            if (Status == "the signaling connection was interrupted")
                return "signaling-interrupted";
            if (Status == "media packets stopped while the sender was active")
                return "media-packets-stalled";
            if (Status.find("certificate") != Status.npos || Status.find("trust") != Status.npos)
                return "trust";
            if (Status.find("pairing") != Status.npos || Status.find("declined") != Status.npos)
                return "authorization";
            if (Status.find("desktop") != Status.npos || Status.find("display") != Status.npos)
                return "desktop";
            if (Status.find("WebRTC") != Status.npos || Status.find("media") != Status.npos ||
                Status.find("encoder") != Status.npos || Status.find("video") != Status.npos)
                return "media";
            if (Status.find("connection") != Status.npos || Status.find("interface") != Status.npos ||
                Status.find("timed out") != Status.npos)
                return "network";
            return "operation";
        }

        Bytes Totals(const media::Stats& Stats, std::size_t Count)
        {
            Bytes Output;
            const std::array Values{Stats.Frames, Stats.RtpBytes, std::uint64_t{Stats.TargetKbps},
                std::uint64_t{Stats.AvailableKbps}, Stats.CaptureFrames,
                (std::uint64_t{Stats.CaptureWidth} << 32) | Stats.CaptureHeight};
            for (auto Value : std::span(Values).first(Count))
            {
                for (int Shift = 56; Shift >= 0; Shift -= 8)
                    Output.push_back(static_cast<std::uint8_t>(Value >> Shift));
            }
            return Output;
        }

        std::array<std::uint64_t, 6> ReadTotals(std::span<const std::uint8_t> Input, std::size_t Count)
        {
            if (Input.size() != Count * 8)
                throw ProtocolError("invalid heartbeat statistics");
            std::array<std::uint64_t, 6> Values{};
            for (auto& Value : std::span(Values).first(Count))
            {
                for (auto Octet : Input.first(8))
                    Value = (Value << 8) | Octet;
                Input = Input.subspan(8);
            }
            return Values;
        }

        class Denied : public std::runtime_error
        {
        public:
            explicit Denied(Rejection Reason) : std::runtime_error(Message(Reason)), Reason(Reason)
            {
            }

            Rejection Reason;

        private:
            static const char* Message(Rejection Value)
            {
                switch (Value)
                {
                case Rejection::Declined:
                    return "connection declined or confirmation timed out";
                case Rejection::Expired:
                    return "pairing code expired or already used";
                case Rejection::Busy:
                    return "the other device is busy";
                case Rejection::Unavailable:
                    return "the other desktop or its media backend is unavailable";
                case Rejection::Untrusted:
                    return "the other device revoked trust";
                case Rejection::Display:
                    return "the host needs a native 7680x4320 display for AV1";
                case Rejection::Monitor:
                    return "the selected capture display is no longer available";
                case Rejection::Codec:
                    return "the host AV1 hardware encoder is unavailable";
                case Rejection::VirtualDisplay:
                    return "the host virtual display is disabled or unavailable";
                case Rejection::Hdr:
                    return "the host display does not have active HDR";
                case Rejection::Internet:
                    return "the Internet transport is disabled or unavailable";
                case Rejection::RelayCertificate:
                    return "the TURN TLS certificate is invalid or changed";
                default:
                    return "the other device rejected the request";
                }
            }
        };

        void CheckReject(const Message& Message)
        {
            if (Message.Kind == Kind::Reject)
            {
                if (Message.Body.size() != 1)
                    throw ProtocolError("invalid rejection");
                throw Denied(static_cast<Rejection>(Message.Body[0]));
            }
        }

        const char* VideoSwitchFailure(std::optional<Rejection> Reason)
        {
            if (Reason == Rejection::Unavailable)
                return "被控端未能启动所选画面的采集或编码。";
            if (Reason == Rejection::Codec)
                return "被控端未能启动所选编码。";
            if (Reason == Rejection::Monitor)
                return "所选显示器已不可用。";
            if (Reason == Rejection::Display)
                return "显示源无法提供所选尺寸或刷新率。";
            if (Reason == Rejection::Hdr)
                return "所选显示器无法提供当前 HDR 设置。";
            if (Reason == Rejection::VirtualDisplay)
                return "被控端未能启用所选虚拟屏模式。";
            return "切换时未能收到新的可用画面。";
        }

        class InputPermit
        {
        public:
            struct Status
            {
                bool Blocked, Covered, Paused, IntegrityBlocked;
                std::uint64_t Moves, Buttons;
            };

            InputPermit(std::function<void(Input)> Observer, const std::atomic_bool& LocalInteraction,
                SessionTool Tool = SessionTool::Desktop, bool SecureDesktop = false)
                : Injector(SecureDesktop ? InputDesktopScope::AuthorizedConsoleDesktop : InputDesktopScope::Default),
                  Observer(std::move(Observer)), LocalInteraction(LocalInteraction), Tool_(Tool),
                  SecureDesktop_(SecureDesktop)
            {
            }

            void Enable(Rect Bounds)
            {
                std::scoped_lock Lock(Mutex);
                Active = Tool_ == SessionTool::Desktop;
                Screen = Bounds;
                MoveBlocked = false;
                RejectedActionUntil = {};
            }

            void SetDisplay(unsigned Id, Rect Bounds)
            {
                std::scoped_lock Lock(Mutex);
                Displays.insert_or_assign(Id, Bounds);
            }

            void RemoveDisplay(unsigned Id)
            {
                std::scoped_lock Lock(Mutex);
                Displays.erase(Id);
                if (Target == Id)
                    Injector.ReleaseAll();
            }

            void HandleForDisplay(Input Input, unsigned DisplayId)
            {
                std::scoped_lock Lock(Mutex);
                if (!Active)
                    return;
                if (Target != DisplayId)
                {
                    Injector.ReleaseAll();
                    if (Observer)
                        Observer({InputKind::Release});
                    Target = DisplayId;
                    MoveBlocked = false;
                    RejectedActionUntil = {};
                }
                HandleLocked(Input);
            }

            void Handle(Input Input)
            {
                std::scoped_lock Lock(Mutex);
                if (!Active)
                    return;
                if (Input.Kind == InputKind::DisplayTarget)
                {
                    if (Target != Input.A)
                    {
                        Injector.ReleaseAll();
                        if (Observer)
                            Observer({InputKind::Release});
                        Target = Input.A;
                        MoveBlocked = false;
                        RejectedActionUntil = {};
                    }
                    return;
                }
                HandleLocked(Input);
            }

            void HandleLocked(Input Input)
            {
                const auto Display = Displays.find(Target);
                if (Target && Display == Displays.end() && Input.Kind != InputKind::Release)
                    return;
                if (Input.Kind == InputKind::Move || Input.Kind == InputKind::RelativeMove ||
                    Input.Kind == InputKind::RawRelativeMove || Input.Kind == InputKind::Touch)
                    ++Moves;
                if (Input.Kind == InputKind::Button)
                    ++Buttons;
                if (Input.Kind == InputKind::Gamepad)
                {
                    if (!LocalInteraction)
                        Gamepads.Apply(Input);
                    return;
                }
                if (LocalInteraction)
                {
                    Injector.ReleaseAll();
                    Gamepads.ReleaseAll();
                    return;
                }
                if (Observer)
                {
                    Observer(Input);
                    return;
                }
                bool IntegrityBlocked = false;
                const bool Applied = Injector.Apply(Input,
                    Display == Displays.end() ? Screen : Display->second, &IntegrityBlocked);
                if (Input.Kind == InputKind::Move || Input.Kind == InputKind::RelativeMove ||
                    Input.Kind == InputKind::RawRelativeMove)
                {
                    MoveBlocked = !Applied;
                }
                else if ((Input.Kind == InputKind::Button && (Input.B || !Applied)) ||
                    (Input.Kind == InputKind::Key && (Input.B & 1)) || Input.Kind == InputKind::Wheel ||
                    Input.Kind == InputKind::Text)
                {
                    RejectedActionUntil = Applied ? Clock::time_point{} : Clock::now() + InputRejectionNotice;
                    LastActionIntegrityBlocked = IntegrityBlocked;
                }
            }

            void Release()
            {
                std::scoped_lock Lock(Mutex);
                if (Observer && Active)
                    Observer({InputKind::Release});
                else
                    Injector.ReleaseAll();
                Gamepads.ReleaseAll();
            }

            void Disable()
            {
                std::scoped_lock Lock(Mutex);
                if (Observer && Active)
                    Observer({InputKind::Release});
                Active = false;
                Injector.ReleaseAll();
                Gamepads.ReleaseAll();
            }

            Status ReadStatus()
            {
                bool IsActive = false;
                bool HasObserver = false;
                bool IsMoveBlocked = false;
                bool IsRejectedAction = false;
                bool IsIntegrityBlocked = false;
                std::uint64_t MoveCount = 0;
                std::uint64_t ButtonCount = 0;
                {
                    std::scoped_lock Lock(Mutex);
                    IsActive = Active;
                    HasObserver = static_cast<bool>(Observer);
                    IsMoveBlocked = MoveBlocked;
                    IsRejectedAction = Active && RejectedActionUntil > Clock::now();
                    IsIntegrityBlocked = LastActionIntegrityBlocked;
                    MoveCount = Moves;
                    ButtonCount = Buttons;
                }
                // 在锁外检测桌面状态与系统弹窗（OpenInputDesktop/GetForegroundWindow/WindowFromPoint），
                // 避免心跳轮询阻塞高频 FastInputReceiver 线程获取 Permit->Mutex。
                const auto DesktopUnavailable = IsActive && !HasObserver && (SecureDesktop_
                    ? ReadActiveDesktop() == ActiveDesktop::Unavailable : !UserDesktopActive());
                const bool Covered = IsActive && Injector.CoveredBySystemPrompt();
                return {IsActive && (IsMoveBlocked || IsRejectedAction || DesktopUnavailable),
                    Covered, IsActive && LocalInteraction,
                    IsRejectedAction && IsIntegrityBlocked, MoveCount, ButtonCount};
            }

        private:
            std::mutex Mutex;
            InputInjector Injector;
            GamepadHost Gamepads;
            std::function<void(Input)> Observer;
            const std::atomic_bool& LocalInteraction;
            const SessionTool Tool_;
            const bool SecureDesktop_;
            Rect Screen{};
            std::map<unsigned, Rect> Displays;
            unsigned Target = 0;
            bool Active = false;
            bool MoveBlocked = false;
            bool LastActionIntegrityBlocked = false;
            Clock::time_point RejectedActionUntil{};
            std::uint64_t Moves = 0, Buttons = 0;
        };

        struct ClipboardRequest
        {
            bool ReadRemote;
            ClipboardContent Outgoing;
            std::uint64_t SyncRevision = 0;
            std::optional<Bytes> LocalAtRequest;
            void* Surface = nullptr;
        };

        struct DisplayStream
        {
            std::unique_ptr<media::Endpoint> Endpoint;
            std::shared_ptr<PortLease> Lease;
            DisplayInfo Display;
            std::optional<Clock::time_point> Interrupted;
            void* RenderWindow = nullptr;
        };

        struct Session
        {
            SessionStateMachine Machine;
            SessionInfo Info;
            Digest Peer{};
            std::shared_ptr<ControlChannel> Wire;
            std::shared_ptr<InputPermit> Permit;
            media::Endpoint* Media = nullptr;
            std::optional<std::pair<VideoConfig, QualityPolicy>> NextQuality;
            std::optional<Clock::time_point> VideoChangeStarted;
            std::optional<asio::steady_timer> QualityWake;
            std::optional<Clock::time_point> InputRecoverySince;
            QualityPolicy QualityPolicy;
            std::optional<unsigned> NextDisplay;
            std::optional<DisplayCommand> NextDisplayCommand;
            std::optional<std::pair<ScreenSize, unsigned>> NextScreenSize;
            std::optional<std::pair<unsigned, unsigned>> NextScreenScale;
            std::optional<unsigned> NextScreenOptionsDisplay;
            std::optional<Digest> MediaResume;
            Clock::time_point Clicked = Clock::now();
            bool Stopped = false;
            bool Revoked = false;
            bool Ready = false;
            bool UpdatingDisplay = false;
            bool SecureDesktop = false;
            bool SasPending = false;
            std::optional<bool> NextPrivacyBlank;
            Clock::time_point LastSas{};
            DisplayInfo Display;
            std::optional<ClipboardRequest> ClipboardRequest;
            std::optional<Bytes> ObservedLocal, ObservedRemote;
            std::uint64_t SyncRevision = 1;
            Clock::time_point NextClipboardSample{};
            bool LanAccountAuth = false;
            bool TrustedLanAuth = false;
            bool RichClipboardSupported = false;
            std::uint32_t LastClipboardSeq = 0;
            std::optional<Digest> LastSyncedClipboardHash;
            std::optional<ClipboardSnapshot> PendingHostRichClipboard;
            Clock::time_point NextRichClipboardPoll{};
            std::shared_ptr<FileLink> Files;
            std::shared_ptr<ControlChannel> FileDial;
            std::shared_ptr<HubLink> CredentialRequest;
            std::optional<Clock::time_point> RenewRelayAt;
            bool CaptureCursorVisible = true;
            std::optional<Digest> AssistanceKey, HubTicket;
            std::shared_ptr<PortLease> PortLease;
            std::map<unsigned, void*> DisplaySurfaces;
            unsigned InputTarget = 0;
            bool RefreshDisplayStreams = false;
            std::vector<std::pair<unsigned, unsigned>> PendingDisplayRates;
            std::unique_ptr<VoiceMicSender> VoiceMic;
            std::mutex VoiceQueueMutex;
            std::deque<Bytes> PendingVoiceFrames;
            std::unique_ptr<VoiceOutputRouter> VoiceRouter;
            std::unique_ptr<media::FastInputReceiver> FastInputRecv;
            std::shared_ptr<media::FastInputSender> FastInputSend;
            bool FastInputNegotiated = false;
            Clock::time_point SuppressDisplayChangeUntil{};
        };

        bool RefreshCaptureDisplay(DisplayInfo& Display, bool TestHdr = false)
        {
            auto Current = ReadDisplayInfo(Display.Monitor);
            if (!Current.Monitor || Current.Id != Display.Id)
            {
                const auto Displays = ActiveDisplays();
                const auto Match = std::ranges::find(Displays, Display.Id, &DisplayInfo::Id);
                if (Match == Displays.end())
                    return false;
                Current = *Match;
            }
            if (Current.Bounds != Display.Bounds || Current.IsVirtual != Display.IsVirtual ||
                Current.Primary != Display.Primary || Current.Refresh != Display.Refresh ||
                (!TestHdr && Current.Hdr != Display.Hdr))
                return false;
            // Adding or removing another monitor can replace this display's Win32 handle.
            Display.Monitor = Current.Monitor;
            return true;
        }

        VideoConfig ViewerQuality(VideoConfig Video, QualityPolicy Policy, void* Window)
        {
            if (!Window || Policy.SizeMode != VideoSizeMode::Viewport)
                return Video;
            MONITORINFO Monitor{sizeof(Monitor)};
            if (!GetMonitorInfoW(MonitorFromWindow(static_cast<HWND>(Window), MONITOR_DEFAULTTONEAREST),
                    &Monitor))
                return Video;
            const auto Width = static_cast<unsigned>(Monitor.rcMonitor.right - Monitor.rcMonitor.left);
            const auto Height = static_cast<unsigned>(Monitor.rcMonitor.bottom - Monitor.rcMonitor.top);
            if (Video.VirtualDisplay && (Width > Height) != (Video.MaxWidth > Video.MaxHeight))
            {
                std::swap(Video.MaxWidth, Video.MaxHeight);
            }
            return FitQuality(Video, Width, Height);
        }

        bool UsesSourceProfile(QualityPolicy Policy)
        {
            return Policy.SizeMode == VideoSizeMode::Source && Policy.Mode != QualityMode::Custom;
        }

        unsigned LocalMonitorRefresh(void* Window)
        {
            const auto Monitor = Window
                ? MonitorFromWindow(static_cast<HWND>(Window), MONITOR_DEFAULTTONEAREST)
                : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
            const auto Info = ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(Monitor));
            return Info.Refresh >= 15 ? std::clamp(Info.Refresh, 30u, 240u) : 60u;
        }

        unsigned LocalLinkSpeedKbps(IPv4 LocalIp)
        {
            if (LocalIp.Value == 0)
                return 0;
            ULONG Size = 16 * 1024;
            std::vector<std::uint8_t> Buffer(Size);
            for (int Attempt = 0; Attempt < 3; ++Attempt)
            {
                const ULONG Ret = GetAdaptersAddresses(AF_INET,
                    GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                    nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(Buffer.data()), &Size);
                if (Ret == ERROR_BUFFER_OVERFLOW)
                {
                    Buffer.resize(Size);
                    continue;
                }
                if (Ret != NO_ERROR)
                    return 0;
                for (auto* Adapter = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(Buffer.data());
                     Adapter != nullptr; Adapter = Adapter->Next)
                {
                    if (Adapter->OperStatus != IfOperStatusUp)
                        continue;
                    for (auto* Unicast = Adapter->FirstUnicastAddress; Unicast != nullptr; Unicast = Unicast->Next)
                    {
                        if (!Unicast->Address.lpSockaddr || Unicast->Address.lpSockaddr->sa_family != AF_INET)
                            continue;
                        const auto* Sin = reinterpret_cast<const sockaddr_in*>(Unicast->Address.lpSockaddr);
                        if (ntohl(Sin->sin_addr.s_addr) == LocalIp.Value)
                        {
                            const std::uint64_t Rx = Adapter->ReceiveLinkSpeed;
                            const std::uint64_t Tx = Adapter->TransmitLinkSpeed;
                            const std::uint64_t SpeedBps =
                                (Rx > 0 && Rx < ~0ull && Tx > 0 && Tx < ~0ull) ? std::min(Rx, Tx)
                                : (Rx > 0 && Rx < ~0ull)                       ? Rx
                                : (Tx > 0 && Tx < ~0ull)                       ? Tx
                                                                               : 0ull;
                            if (SpeedBps >= 10'000'000ull && SpeedBps <= 100'000'000'000ull)
                                return static_cast<unsigned>(std::min<std::uint64_t>(SpeedBps / 1000ull, 10'000'000ull));
                        }
                    }
                }
                break;
            }
            return 0;
        }

        VideoConfig ResolveSourceQuality(VideoConfig Video, QualityPolicy Policy,
            const SourceCapabilities& Source, bool Local, unsigned LocalRefresh = 0,
            unsigned LocalLinkKbps = 0)
        {
            if (Policy.FollowRefresh)
            {
                // 帧率跟随主控端显示器刷新率（与 UU 远程一致）；未传入主控刷新率时回退远端刷新率。
                const unsigned TargetRefresh = LocalRefresh ? LocalRefresh : (Source.Refresh ? Source.Refresh : 60u);
                Video.Fps = std::clamp(TargetRefresh, 15u, 240u);
            }
            const auto Fit = [&](VideoConfig Candidate, VideoCodec Codec, bool NativeH264 = false)
            {
                auto Result = InitialSourceQuality(Candidate, Source, Codec, Local, NativeH264);
                if (!Policy.AdaptBitrate)
                {
                    Result.Kbps = Candidate.Kbps;
                }
                else if (Local && LocalLinkKbps >= 10000u)
                {
                    // 自动码率感知本机物理网卡协商速率：保留 20% 头部余量（百兆网口自动封顶 80 Mbps 防路由器排队膨胀，
                    // 千兆/2.5G/Wi-Fi 6 则继续畅享 200~500 Mbps）。
                    const unsigned SafeAutoCap = std::max(15000u, (LocalLinkKbps * 80u) / 100u);
                    Result.Kbps = std::min(Result.Kbps, SafeAutoCap);
                }
                return Result;
            };
            // 默认优先硬解/硬编 H.265（HEVC）：延迟更低、GPU 占用远低于 AV1，且 60/120/144/165Hz 与 2K/4K 统一不跳编码器。
            if (Source.NativeH264 || Source.Av1)
            {
                auto Hevc = Fit(Video, VideoCodec::Hevc);
                const bool Want444 = Hevc.Chroma == VideoChroma::Yuv444;
                if (media::SupportsHevcVideo(false, Hevc.MaxWidth, Hevc.MaxHeight, Want444))
                    return Hevc;
                if (Want444)
                {
                    Hevc.Chroma = VideoChroma::Yuv420;
                    if (media::SupportsHevcVideo(false, Hevc.MaxWidth, Hevc.MaxHeight, false))
                        return Hevc;
                }
            }
            auto H264 = Video;
            H264.Fps = std::min(60u, H264.Fps);
            const auto Hd = Fit(H264, VideoCodec::H264);
            if (Video.Fps <= 60 && Hd.MaxWidth == (Source.Width & ~1u) &&
                Hd.MaxHeight == (Source.Height & ~1u))
                return Hd;
            if (Source.NativeH264)
            {
                const auto Native = Fit(H264, VideoCodec::H264, true);
                if (media::SupportsVideoFormat(false, Native))
                    return Native;
            }
            if (Policy.Mode == QualityMode::Performance && Source.Av1)
            {
                const auto Native = Fit(Video, VideoCodec::Av1);
                if (media::SupportsAv1Video(false, Native.MaxWidth, Native.MaxHeight))
                    return Native;
            }
            return Hd;
        }

        unsigned MediaJitter(unsigned Configured, MediaRoute Route, bool Local, QualityPolicy Policy,
            VideoChroma Chroma = VideoChroma::Yuv420)
        {
            if (Local && Route != MediaRoute::TurnTls && Policy.Mode != QualityMode::Custom)
            {
                // 局域网直连（RTT < 1ms）：标准 4:2:0 压至 2ms 极限延迟；真彩 4:4:4 单帧体积翻倍，保留 12ms 防止 Wi-Fi 突发截断。
                const unsigned LanTarget = Chroma == VideoChroma::Yuv444 ? 12u : 2u;
                return std::min(Configured, Route == MediaRoute::Lan ? LanTarget : 16u);
            }
            if (Route == MediaRoute::Lan)
                return Chroma == VideoChroma::Yuv444 ? std::max(Configured, 12u) : Configured;
            return std::max(Configured, Route == MediaRoute::TurnTls ? 100u : 65u);
        }

        // The offer is authenticated by the control channel. Old clients ignore this SDP attribute.
        constexpr std::string_view LiveVideoAttribute = "a=x-lanremote-video-format:1\r\n";
        constexpr std::string_view VideoProbeAttribute = "a=x-lanremote-video-probe:1\r\n";
        constexpr std::string_view DisplayRestartAttribute = "a=x-lanremote-display-restart:1\r\n";
        constexpr std::string_view DirectVideoOfferPrefix = "a=x-lanremote-direct-video:";
        constexpr std::string_view DirectVideoAnswerPrefix = "a=x-lanremote-direct-video-port:";

        bool StripDirectVideoOffer(std::string& Sdp, std::uint16_t& Port, Digest& Key)
        {
            const auto Pos = Sdp.find(DirectVideoOfferPrefix);
            if (Pos == std::string::npos)
                return false;
            const auto End = Sdp.find("\r\n", Pos);
            if (End == std::string::npos)
                return false;
            const auto Value = std::string_view(Sdp).substr(
                Pos + DirectVideoOfferPrefix.size(), End - (Pos + DirectVideoOfferPrefix.size()));
            const auto Colon = Value.find(':');
            if (Colon == std::string_view::npos)
                return false;
            unsigned ParsedPort = 0;
            const auto PortStr = Value.substr(0, Colon);
            const auto KeyStr = Value.substr(Colon + 1);
            if (PortStr.empty() || KeyStr.size() != 64)
                return false;
            for (char C : PortStr)
            {
                if (C < '0' || C > '9')
                    return false;
                ParsedPort = ParsedPort * 10u + static_cast<unsigned>(C - '0');
            }
            if (ParsedPort == 0 || ParsedPort > 65535u)
                return false;
            auto HexVal = [](char C) -> int
            {
                if (C >= '0' && C <= '9') return C - '0';
                if (C >= 'a' && C <= 'f') return 10 + (C - 'a');
                if (C >= 'A' && C <= 'F') return 10 + (C - 'A');
                return -1;
            };
            for (std::size_t I = 0; I < 32; ++I)
            {
                const int Hi = HexVal(KeyStr[I * 2]);
                const int Lo = HexVal(KeyStr[I * 2 + 1]);
                if (Hi < 0 || Lo < 0)
                    return false;
                Key[I] = static_cast<std::uint8_t>((Hi << 4) | Lo);
            }
            Port = static_cast<std::uint16_t>(ParsedPort);
            Sdp.erase(Pos, (End + 2) - Pos);
            return true;
        }

        std::optional<std::uint16_t> StripDirectVideoAnswer(std::string& Sdp)
        {
            const auto Pos = Sdp.find(DirectVideoAnswerPrefix);
            if (Pos == std::string::npos)
                return {};
            const auto End = Sdp.find("\r\n", Pos);
            if (End == std::string::npos)
                return {};
            const auto PortStr = std::string_view(Sdp).substr(
                Pos + DirectVideoAnswerPrefix.size(), End - (Pos + DirectVideoAnswerPrefix.size()));
            if (PortStr.empty())
                return {};
            unsigned ParsedPort = 0;
            for (char C : PortStr)
            {
                if (C < '0' || C > '9')
                    return {};
                ParsedPort = ParsedPort * 10u + static_cast<unsigned>(C - '0');
            }
            if (ParsedPort == 0 || ParsedPort > 65535u)
                return {};
            Sdp.erase(Pos, (End + 2) - Pos);
            return static_cast<std::uint16_t>(ParsedPort);
        }
        constexpr std::string_view RelativePointerAttribute = "a=x-lanremote-relative-pointer:1\r\n";
        constexpr std::string_view HostAv1Available = "a=x-lanremote-av1-encoder:1\r\n";
        constexpr std::string_view HostAv1Unavailable = "a=x-lanremote-av1-encoder:0\r\n";
        constexpr std::string_view ManagedDisplayAttribute = "a=x-lanremote-display-control:1\r\n";
        constexpr std::string_view ScreenModesAttribute = "a=x-lanremote-screen-modes:1\r\n";
        constexpr std::string_view ScreenScalesAttribute = "a=x-lanremote-screen-scales:1\r\n";
        constexpr std::string_view CaptureStatsAttribute = "a=x-lanremote-capture-stats:1\r\n";
        constexpr std::string_view InputStatusAttribute = "a=x-lanremote-input-status:1\r\n";
        constexpr std::string_view InputPermissionAttribute = "a=x-lanremote-input-permission:1\r\n";
        constexpr std::string_view SasAttribute = "a=x-lanremote-sas:1\r\n";
        constexpr std::string_view RichClipboardAttribute = "a=x-lanremote-rich-clipboard:1\r\n";
        constexpr std::string_view FastInputAttribute = "a=x-lanremote-fast-input:1\r\n";

        auto DeriveAccountLanSecret(std::string_view User, std::string_view Password)
            -> Digest
        {
            SHA256_CTX Context{};
            SHA256_Init(&Context);
            constexpr std::string_view Prefix = "LanRemote-AccountSecret-v1|";
            SHA256_Update(&Context, Prefix.data(), Prefix.size());
            SHA256_Update(&Context, User.data(), User.size());
            const char Separator = '|';
            SHA256_Update(&Context, &Separator, 1);
            SHA256_Update(&Context, Password.data(), Password.size());
            Digest Result{};
            SHA256_Final(Result.data(), &Context);
            return Result;
        }

        auto DeriveAccountLanTag(const Digest& Secret)
            -> std::array<std::uint8_t, 16>
        {
            SHA256_CTX Context{};
            SHA256_Init(&Context);
            constexpr std::string_view Prefix = "LanRemote-BeaconTag-v1|";
            SHA256_Update(&Context, Prefix.data(), Prefix.size());
            SHA256_Update(&Context, Secret.data(), Secret.size());
            Digest Full{};
            SHA256_Final(Full.data(), &Context);
            std::array<std::uint8_t, 16> Tag{};
            std::ranges::copy_n(Full.begin(), Tag.size(), Tag.begin());
            return Tag;
        }

        auto ComputeAccountLanProof(const Digest& Secret, const Digest& ClientFp, const Digest& ServerFp)
            -> Digest
        {
            constexpr std::string_view Prefix = "LanRemote-LanAccountAuth-v1";
            Bytes Input;
            Input.reserve(Prefix.size() + ClientFp.size() + ServerFp.size());
            Input.insert(Input.end(), Prefix.begin(), Prefix.end());
            Input.insert(Input.end(), ClientFp.begin(), ClientFp.end());
            Input.insert(Input.end(), ServerFp.begin(), ServerFp.end());
            Digest Result{};
            unsigned int Length = 0;
            if (!HMAC(EVP_sha256(), Secret.data(), static_cast<int>(Secret.size()), Input.data(),
                    Input.size(), Result.data(), &Length) ||
                Length != Result.size())
            {
                throw std::runtime_error("account LAN authentication failed");
            }
            return Result;
        }

        auto VerifyAccountLanProof(const Digest& Secret, const Digest& ClientFp, const Digest& ServerFp,
            std::span<const std::uint8_t> Received)
            -> bool
        {
            if (Received.size() != Digest{}.size())
            {
                return false;
            }
            const auto Expected = ComputeAccountLanProof(Secret, ClientFp, ServerFp);
            return CRYPTO_memcmp(Expected.data(), Received.data(), Expected.size()) == 0;
        }

        auto DefaultClipboardStagingRoot(const std::filesystem::path& ProfileDir, bool ManagedReceiver)
            -> std::filesystem::path
        {
            if (ManagedReceiver)
            {
                PWSTR Raw = nullptr;
                if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &Raw)) && Raw)
                {
                    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> Guard(Raw, CoTaskMemFree);
                    return std::filesystem::path(Guard.get()) / L"LanRemote" / L"ClipboardCache";
                }
            }
            return ProfileDir / L"ClipboardCache";
        }
        constexpr unsigned InputIntegrityBlockedFlag = 8u, ManagedReceiverInputFlag = 16u;

        bool StripSdpSuffix(std::string& Sdp, std::string_view Suffix, bool Allowed = true)
        {
            if (!Allowed || !Sdp.ends_with(Suffix))
                return false;
            Sdp.resize(Sdp.size() - Suffix.size());
            return true;
        }

        bool SameVideoPipeline(const VideoConfig& Current, const VideoConfig& Next)
        {
            return Current.Codec == Next.Codec && Current.Color == Next.Color &&
                Current.Chroma == Next.Chroma && Current.Software == Next.Software &&
                !Current.VirtualDisplay && !Next.VirtualDisplay &&
                Current.JitterMs == Next.JitterMs && Current.NetworkKbps == Next.NetworkKbps;
        }

        bool HubOnlyReceiving(const InternetSettings& Settings)
        {
            return Settings.Enabled && Settings.UseHub &&
                (Settings.RouteMode == RouteMode::Relay || Settings.RouteMode == RouteMode::Proxy);
        }

        std::optional<Rejection> CheckVideoSource(const VideoConfig& Video, const DisplayInfo& Screen)
        {
            if (Video.Codec == VideoCodec::Av1 && Video.MaxWidth == 7680 && Video.MaxHeight == 4320 &&
                (Screen.Bounds.Width != 7680 || Screen.Bounds.Height != 4320 || Screen.Refresh < 30))
                return Rejection::Display;
            if (Video.Color == VideoColor::Hdr10 && !Screen.Hdr)
                return Rejection::Hdr;
            // 不再因主控端刷新率高于被控实体屏而硬拒绝，由 FitVideoConfigToSource 按实体屏上限平滑适配，
            // 开启虚拟屏后则按主控端目标帧率满刷输出。
            return {};
        }

        VideoConfig FitVideoConfigToSource(VideoConfig Video, unsigned Width, unsigned Height,
            unsigned Refresh)
        {
            const auto Size =
                FitStreamToSource({Video.MaxWidth, Video.MaxHeight, Video.Fps, Video.Kbps}, Width, Height);
            Video.MaxWidth = Size.Width;
            Video.MaxHeight = Size.Height;
            if (Refresh >= 15)
                Video.Fps = std::min(Video.Fps, Refresh);
            return Video;
        }

        auto PreferredDisplay(const std::vector<DisplayInfo>& Displays)
        {
            return std::ranges::min_element(Displays, {}, [](const DisplayInfo& Display)
                { return (Display.IsVirtual ? 2 : 0) + (Display.Primary ? 0 : 1); });
        }

        struct HubInvitation
        {
            Digest Peer;
            std::string Ticket, Purpose;
            std::uint64_t Generation;
            std::optional<Digest> WorkspaceRoute;
            ConnectionOrigin Origin = ConnectionOrigin::Paired;
            std::string Name;
            std::uint64_t PairGeneration = 0;
            std::weak_ptr<HubLink> ApprovedReceiver{};
            bool LocalApproval = false;
        };
        enum class HostResult
        {
            Closed,
            Retry,
            Restart,
            Switching
        };

        struct RestartVideo
        {
        };

        struct SwitchVideo
        {
        };

        struct PeerClosed
        {
        };

        struct DisplayLease
        {
            std::unique_ptr<DisplayExtension> Extension;
            unsigned Id = 0;
        };

        struct HostControlSession
        {
            DisplayLease Display;
            std::unique_ptr<VirtualDisplay> PrimaryVirtual;
            ScreenModeLease ScreenMode;
            unsigned ChangingScreen = 0;
            bool ClipboardAllowed = true;
            bool WorkspaceAuthorized = false;
            bool LanAccountAuthorized = false;
        };

        struct Resume
        {
            Digest Peer;
            Digest Token;
            Clock::time_point Until;
            SessionTool Tool = SessionTool::Desktop;
        };
    } // namespace

    struct DesktopService::State
    {
        State(std::filesystem::path Directory, std::string DeviceName, DesktopOptions Config)
            : Options(std::move(Config)), Lock(LockStore(Directory)), Name(CleanName(DeviceName)),
              DeviceIdentity(Options.MachineIdentity
                  ? *Options.MachineIdentity : IdentityStore(Directory).LoadOrCreate("LanRemote Device")),
              Store(Directory / "trust.bin"),
              Trust(Options.MachineIdentity ? std::move(Options.MachinePeers) : Store.Load()),
              Server(DeviceIdentity, true),
              Client(DeviceIdentity, false), DiagnosticPath(Directory / "diagnostics.log"),
              KeepAlive(asio::make_work_guard(Io))
        {
            ValidateInternet(Options.Internet, Options.TestInternet);
            LoadAccountLanCache();
            if (!Trust.Peers().empty())
                PrepareVideo(false);
            Update();
            asio::co_spawn(Io, MaintainAccount(), asio::detached);
            asio::co_spawn(Io, MaintainPairOffers(), asio::detached);
            Worker = std::thread([this] { Io.run(); });
        }

        DesktopOptions Options;

        /** @brief 由运行时线程管理的安装版接收端无人值守设置。 */
        bool UnattendedAccessEnabled_ = false;
        /** @brief 是否允许同局域网未配对设备免本机批准直连（默认关闭，防公共 Wi-Fi 越权）。 */
        bool TrustedLanDirectEnabled_ = false;

        std::shared_ptr<void> Lock;
        std::string Name;
        Identity DeviceIdentity;
        TrustStore Store;
        TrustRegistry Trust;
        TlsContext Server;
        TlsContext Client;
        std::filesystem::path DiagnosticPath;
        Bytes PairReceipts;
        asio::io_context Io;
        asio::executor_work_guard<asio::io_context::executor_type> KeepAlive;
        asio::steady_timer PairTimer{Io};
        std::thread Worker;
        std::jthread CapturePreparation, DisplayPreparation;
        std::shared_ptr<Tcp::acceptor> Listener, PairListener;
        std::optional<Interface> ListenInterface;
        std::vector<std::shared_ptr<ControlChannel>> Incoming;
        std::shared_ptr<ControlChannel> PairingClient;
        bool PairingCancelled = false;
        std::string PairedDevice;
        std::shared_ptr<HubLink> Registration;
        std::shared_ptr<HubLink> EnrollmentLink;
        asio::steady_timer HubRetry{Io};
        std::uint64_t HubGeneration = 0;
        bool RefreshHubRequested_ = false;
        bool HubOnline = false;
        std::string HubStatus;
        AccountState Account;
        AssistanceState Assistance;
        std::optional<HubAuth> AccountAuth;
        mutable std::mutex AccountLanMutex_;
        std::optional<Digest> AccountLanSecret_;
        std::string AccountLanUser_;
        std::shared_ptr<HubLink> AccountRequest, AccountReceiver, AssistanceReceiver;
        asio::steady_timer AccountTimer{Io};
        std::uint64_t AccountGeneration = 0;
        bool RestoreAccount = true;
        std::optional<Bytes> PendingAccountSave_;
        std::optional<Confirmation> PendingConfirmation;
        std::optional<bool> Decision;
        std::uint64_t ConfirmationSequence = 0;
        std::uint64_t SessionSequence = 0;
        terminal::TerminalHost Terminals{[this] { Update(); }, InputDesktopIsDefault};
        PrivacyController Privacy_;
        PreviewSampler Preview_;
        DevPreviewHost DevPreview_;
        GameLibrary Games_;
        PairingWindow Tokens;
        std::optional<PairCode> Code;
        std::shared_ptr<const PairCode> PairOffer;
        std::shared_ptr<HubLink> PairOfferLink;
        std::shared_ptr<ControlChannel> ShortPairJoin;
        asio::steady_timer PairOfferChanged{Io};
        std::string ShortPairingCode;
        bool PairOfferSent = false;
        std::uint64_t PairGeneration = 0;
        Clock::time_point PairUntil{};
        std::shared_ptr<Session> Active;
        std::optional<Resume> MediaResume;
        std::string Status;
        bool Closing = false;
        std::atomic_bool LocalInteraction{false};
        std::atomic<std::uint64_t> InputGeneration{0};
        mutable std::mutex FastInputMutex;
        std::shared_ptr<media::FastInputSender> FastInputActiveSender;
        std::uint64_t FastInputActiveGen = 0;
        std::optional<std::pair<Input, unsigned>> LastFastMove_;
        std::uint64_t LastFastMoveGen_ = 0;
        std::shared_ptr<std::mutex> DiagnosticLogMutex_ = std::make_shared<std::mutex>();
        bool AccessLocked_ = false;
        bool AccessPasswordSet_ = false;
        std::array<std::uint8_t, 16> AccessPasswordSalt_{};
        Digest AccessPasswordHash_{};
        std::string ClientAccessPassword_;
        std::mutex InputMutex;

        struct QueuedInput
        {
            Input Event;
            unsigned Display;
        };

        std::deque<QueuedInput> PendingInput;
        std::uint64_t QueuedGeneration = 0;
        bool InputScheduled = false, InputOverflow = false;
        asio::steady_timer InputRetry{Io};
        std::optional<Clock::time_point> InputBackpressureSince;
        mutable std::mutex ViewMutex;
        DesktopState View;
        std::string LoggedStatus;
        Phase LoggedPhase = Phase::Disconnected;
        std::array<bool, 4> LoggedInputState{};
        bool LoggedAccepting = false;
        bool Logged = false;
        Clock::time_point NextStats{};

        void LogState(const DesktopState& Latest) noexcept
        {
            try
            {
                const auto Now = Clock::now();
                const auto& Session = Latest.Session;
                const bool Streaming = Session.Phase == Phase::Streaming;
                const std::array InputState{Session.InputBlocked, Session.InputCovered, Session.InputPaused,
                    Session.InputIntegrityBlocked};
                if (Logged && Latest.Accepting == LoggedAccepting && Session.Phase == LoggedPhase &&
                    Latest.Status == LoggedStatus && InputState == LoggedInputState &&
                    (!Streaming || Now < NextStats))
                    return;
                Logged = true;
                LoggedAccepting = Latest.Accepting;
                LoggedPhase = Session.Phase;
                LoggedStatus = Latest.Status;
                LoggedInputState = InputState;
                NextStats = Now + 5s;
                SYSTEMTIME Utc{};
                GetSystemTime(&Utc);
                std::ostringstream Log;
                const auto* Category = StatusCategory(Latest.Status);
                Log << std::setfill('0') << std::setw(4) << Utc.wYear << '-' << std::setw(2) << Utc.wMonth
                    << '-' << std::setw(2) << Utc.wDay << 'T' << std::setw(2) << Utc.wHour << ':'
                    << std::setw(2) << Utc.wMinute << ':' << std::setw(2) << Utc.wSecond << 'Z'
                    << " receiving=" << Latest.Accepting << " phase=" << static_cast<unsigned>(Session.Phase)
                    << " host=" << Session.Hosting << " generation=" << Session.Generation
                    << " status=" << Category;
                if (!Latest.Status.empty() && std::string_view(Category) == "operation")
                {
                    std::string Sanitized;
                    Sanitized.reserve(std::min<std::size_t>(Latest.Status.size(), 96));
                    for (unsigned char Ch : Latest.Status)
                    {
                        if (Sanitized.size() >= 96)
                            break;
                        if (Ch == ' ' || Ch == '\t' || Ch == '\r' || Ch == '\n')
                            Sanitized.push_back('_');
                        else if (Ch >= 33 && Ch <= 126)
                            Sanitized.push_back(static_cast<char>(Ch));
                    }
                    if (!Sanitized.empty())
                        Log << " detail=" << Sanitized;
                }
                constexpr std::string_view MediaFault = "TURN media pipeline error ";
                if (Latest.Status.starts_with(MediaFault))
                    Log << " media_fault=" << std::string_view(Latest.Status).substr(MediaFault.size());
                else if (Latest.Status.starts_with(PresentationFault))
                    Log << " media_fault="
                        << std::string_view(Latest.Status).substr(PresentationFault.size());
                if (Streaming)
                {
                    Log << std::fixed << std::setprecision(1) << " width=" << Session.Video.Width
                        << " height=" << Session.Video.Height << " send_fps=" << Session.SendFps
                        << " receive_fps=" << Session.ReceiveFps << " rtp_kbps=" << Session.BitrateKbps
                        << " signaling_rtt_ms=" << Session.SignalingRttMs
                        << " render_dropped=" << Session.Video.Dropped
                        << " input_blocked=" << Session.InputBlocked
                        << " input_covered=" << Session.InputCovered
                        << " input_paused=" << Session.InputPaused << " input_moves=" << Session.InputMoves
                        << " input_buttons=" << Session.InputButtons
                        << " fast_pointer=" << Session.Video.FastPointer
                        << " video_frames=" << Session.Video.Frames
                        << " rtp_bytes=" << Session.Video.RtpBytes;
                    Log << " input_integrity_blocked=" << Session.InputIntegrityBlocked;
                    if (Session.ManagedReceiverInput)
                        Log << " managed_receiver_input=" << *Session.ManagedReceiverInput;
                    if (Session.Video.FirstFrame)
                        Log << " stream_ms="
                            << std::chrono::duration_cast<std::chrono::milliseconds>(
                                   Now - *Session.Video.FirstFrame)
                                   .count();
                    if (Session.Capture.Frames)
                    {
                        Log << " capture_width=" << Session.Capture.Width
                            << " capture_height=" << Session.Capture.Height
                            << " capture_frames=" << Session.Capture.Frames
                            << " capture_fps=" << Session.Capture.Fps;
                    }
                    if (Session.Hosting && Session.Video.Backend.starts_with("DXGI / "))
                        Log << " capture_api=dxgi";
                    if (Session.Hosting && Session.Video.Backend.starts_with("WGC"))
                        Log << " capture_api=wgc";
                    Log << " fps_limit=" << Session.TargetFps;
                    if (Session.MediaBufferMs)
                        Log << " playout_buffer_ms=" << Session.MediaBufferMs;
                    Log << " target_kbps=" << Session.TargetKbps
                        << " available_kbps=" << Session.AvailableKbps
                        << " encoder_limit_kbps=" << Session.EncoderLimitKbps;
                    if (!Session.Hosting)
                        Log << " control_connections=" << Session.ControlConnections;
                    if (Session.FirstVideoMs)
                        Log << " first_sink_ms=" << *Session.FirstVideoMs;
                    if (Session.VideoChangeMs)
                        Log << " video_change_ms=" << *Session.VideoChangeMs;
                    Log << " auth_ms=" << Session.SetupMs.Authenticated
                        << " host_ready_ms=" << Session.SetupMs.HostReady
                        << " receiver_ready_ms=" << Session.SetupMs.ReceiverReady
                        << " answer_sent_ms=" << Session.SetupMs.AnswerSent;
                    if (Active)
                    {
                        const auto SetupStage = [&](const char* Label, const auto& Time)
                        {
                            if (Time)
                                Log << ' ' << Label << '='
                                    << std::chrono::duration_cast<std::chrono::milliseconds>(
                                           *Time - Active->Clicked)
                                           .count();
                        };
                        SetupStage("capture_frame_ms", Session.Video.FirstCapture);
                        SetupStage("encoded_keyframe_ms", Session.Video.FirstKeyframe);
                        SetupStage("first_rtp_ms", Session.Video.FirstRtp);
                        SetupStage("decoded_frame_ms", Session.Video.FirstDecode);
                    }
                    Log << (Session.Hosting ? " encoder_in_frames=" : " decoder_out_frames=")
                        << Session.Video.CodecFrames << " media_rtt_ms=" << Session.Video.MediaRttMs
                        << " media_jitter_ms=" << Session.Video.JitterMs
                        << " packets_received=" << Session.Video.PacketsReceived
                        << " packets_lost=" << Session.Video.PacketsLost;
                }
                constexpr std::string_view Routes[]{"lan", "internet", "turn-udp", "turn-tls"};
                if (Session.Video.CaptureCursor)
                    Log << " capture_cursor=" << *Session.Video.CaptureCursor;
                if (Session.Generation)
                    Log << " route=" << Routes[static_cast<unsigned>(Session.Route)];
                if (Session.TurnUdpPort)
                    Log << " turn_udp_port=" << Session.TurnUdpPort;
                Log << '\n';
                // 将磁盘文件轮转与追加写入下沉至后台计算池，杜绝单线程 Runtime.Io 因杀毒/磁盘 IO 停顿。
                asio::post(AsyncRuntime::Shared().ComputePool(),
                    [Path = DiagnosticPath, Line = Log.str(), FileMutex = DiagnosticLogMutex_]() noexcept
                    {
                        try
                        {
                            std::scoped_lock Guard(*FileMutex);
                            std::error_code Error;
                            const auto Size = std::filesystem::file_size(Path, Error);
                            if (!Error && Size >= 256 * 1024)
                            {
                                auto Older = Path;
                                Older += L".previous";
                                if (!MoveFileExW(Path.c_str(), Older.c_str(), MOVEFILE_REPLACE_EXISTING))
                                    return;
                            }
                            std::ofstream Out(Path, std::ios::app);
                            Out << Line;
                        }
                        catch (...)
                        {
                        }
                    });
            }
            catch (...)
            {
            }
        }

        void Update()
        {
            DesktopState Latest;
            Latest.Accepting = ListenInterface.has_value();
            Latest.LanListening = static_cast<bool>(Listener);
            Latest.HubOnline = HubOnline;
            Latest.HubStatus = HubStatus;
            Latest.Network = ListenInterface;
            Latest.Pairing = Code;
            Latest.ShortPairingCode = ShortPairingCode;
            Latest.PublishingShortPairingCode = PairOffer && ShortPairingCode.empty();
            Latest.PairUntil = PairUntil;
            Latest.PairingPermanent = (PairUntil == Clock::time_point::max()) && (Code.has_value() || !ShortPairingCode.empty());
            Latest.PairingReusable = Tokens.Reusable();
            Latest.Confirmation = PendingConfirmation;
            Latest.Terminals = Terminals.Inventory();
            Latest.Peers = Trust.Peers();
            Latest.Account = Account;
            Latest.Assistance = Assistance;
            Latest.UnattendedAccessEnabled = UnattendedAccessEnabled_;
            Latest.SecureDesktopEnabled = Options.SecureDesktop;
            Latest.TrustedLanDirectEnabled = TrustedLanDirectEnabled_;
            Latest.AccessPasswordEnabled = AccessPasswordSet_;
            Latest.AccessLocked = AccessLocked_;
            if (Active)
            {
                Latest.Session = Active->Info;
                if (Active->Files)
                    Latest.Session.File = Active->Files->Progress();
            }
            Latest.Status = Status;
            Latest.Adding = PairingClient && !PairingCancelled;
            Latest.StatusCode = StatusCategory(Status);
            if (Latest.Adding || Status == "paired")
                Latest.PairedDevice = PairedDevice;
            LogState(Latest);
            {
                std::scoped_lock Guard(ViewMutex);
                View = std::move(Latest);
            }
            if (Options.StateChanged)
                Options.StateChanged();
        }

        void Post(std::function<void()> Task)
        {
            asio::post(Io,
                [this, Task = std::move(Task)]
                {
                    if (Closing)
                        return;
                    try
                    {
                        Task();
                    }
                    catch (const std::exception& Error)
                    {
                        Status = Error.what();
                        Update();
                    }
                });
        }

        void EnqueueInput(Input Event, std::uint64_t Generation, unsigned Display,
            std::optional<Input> PrecedingMove = std::nullopt)
        {
            if (!Generation || Generation != InputGeneration.load(std::memory_order_acquire))
                return;
            {
                std::scoped_lock Guard(InputMutex);
                if (Generation != InputGeneration.load(std::memory_order_acquire))
                    return;
                if (QueuedGeneration != Generation)
                {
                    PendingInput.clear();
                    InputOverflow = false;
                    QueuedGeneration = Generation;
                }
                if (InputOverflow)
                    return;
                const auto PushOne = [&](Input Item)
                {
                    if (!PendingInput.empty() && PendingInput.back().Display == Display)
                    {
                        if (MergePointerMove(PendingInput.back().Event, Item))
                            return;
                        if (Item.Kind == InputKind::Release && PendingInput.back().Event.Kind == InputKind::Move)
                            PendingInput.pop_back();
                    }
                    if (PendingInput.size() >= MaxQueuedInput)
                        InputOverflow = true;
                    else
                        PendingInput.push_back({Item, Display});
                };
                if (PrecedingMove)
                    PushOne(*PrecedingMove);
                if (!InputOverflow)
                    PushOne(Event);
                if (InputScheduled)
                    return;
                InputScheduled = true;
            }
            Post([this] { DrainInput(); });
        }

        void DrainInput()
        {
            const auto Generation = InputGeneration.load(std::memory_order_acquire);
            if (!Generation || !Active || !Active->Media || Active->Stopped ||
                Active->Info.Generation != Generation)
            {
                std::scoped_lock Guard(InputMutex);
                PendingInput.clear();
                InputOverflow = false;
                InputScheduled = false;
                InputBackpressureSince.reset();
                return;
            }
            // Yield to signaling and other work even if the viewer keeps producing input.
            for (unsigned Sent = 0;; ++Sent)
            {
                if (Sent == 64)
                {
                    Post([this] { DrainInput(); });
                    return;
                }
                QueuedInput Next{};
                {
                    std::scoped_lock Guard(InputMutex);
                    if (QueuedGeneration != Generation || (PendingInput.empty() && !InputOverflow))
                    {
                        InputScheduled = false;
                        InputBackpressureSince.reset();
                        return;
                    }
                    if (InputOverflow)
                        break;
                    Next = PendingInput.front();
                    PendingInput.pop_front();
                }
                const auto& [Event, Display] = Next;
                if (Display)
                {
                    if (Event.Kind == InputKind::CaptureCursor)
                        continue;
                    const auto Stream =
                        std::ranges::find(Active->Info.DisplayStreams, Display, &DisplayStreamInfo::Id);
                    if (!Active->DisplaySurfaces.contains(Display) ||
                        Stream == Active->Info.DisplayStreams.end() || !Stream->Video.Frames ||
                        !Stream->Error.empty())
                        continue;
                }
                auto Result = media::InputSendResult::Sent;
                if (Active->InputTarget != Display)
                {
                    Result =
                        Active->Media->Send({InputKind::DisplayTarget, static_cast<std::uint16_t>(Display)});
                    if (Result == media::InputSendResult::Sent)
                        Active->InputTarget = Display;
                }
                if (Result == media::InputSendResult::Sent)
                    Result = Active->Media->Send(Event);
                if (Result == media::InputSendResult::Sent)
                {
                    InputBackpressureSince.reset();
                    if (Event.Kind == InputKind::CaptureCursor)
                        Active->CaptureCursorVisible = Event.A != 0;
                    continue;
                }
                if (Result != media::InputSendResult::Backpressured)
                    break;
                const auto Now = Clock::now();
                if (!InputBackpressureSince)
                    InputBackpressureSince = Now;
                if (Now - *InputBackpressureSince >= InputBackpressureWait)
                    break;
                {
                    std::scoped_lock Guard(InputMutex);
                    auto Combined = Event;
                    if (!PendingInput.empty() && PendingInput.front().Display == Display &&
                        MergePointerMove(Combined, PendingInput.front().Event))
                        PendingInput.front().Event = Combined;
                    else if (PendingInput.size() < MaxQueuedInput)
                        PendingInput.push_front(Next);
                    else
                        InputOverflow = true;
                }
                InputRetry.expires_after(InputRetryDelay);
                InputRetry.async_wait(
                    [this](const boost::system::error_code& Error)
                    {
                        if (!Error)
                            Post([this] { DrainInput(); });
                    });
                return;
            }
            BeginInputRecovery(*Active, InputBackedUp);
            std::scoped_lock Guard(InputMutex);
            InputScheduled = false;
        }

        void BeginInputRecovery(Session& Current, std::string_view Reason)
        {
            if (Current.InputRecoverySince)
                return;
            Current.InputRecoverySince = Clock::now();
            Current.Info.MediaRecovering = true;
            InputGeneration.store(0, std::memory_order_release);
            InputBackpressureSince.reset();
            {
                std::scoped_lock Guard(InputMutex);
                PendingInput.clear();
                InputOverflow = false;
            }
            Status = Reason;
            if (Current.QualityWake)
                Current.QualityWake->cancel();
            Update();
        }

        void Commit(TrustRegistry Next)
        {
            if (!Options.MachineIdentity)
            {
                Store.Save(Next.Peers());
            }
            Trust = std::move(Next);
        }

        void Remember(Peer Peer)
        {
            auto Next = Trust;
            if (const auto* Existing = Next.Find(Peer.Fingerprint))
            {
                Peer.Direct = Existing->Direct;
                Next.Revoke(Peer.Fingerprint);
            }
            if (Options.MachineIdentity && (!Options.StoreMachinePeer || !Options.StoreMachinePeer(Peer)))
            {
                throw std::runtime_error("machine receiver could not save the paired device");
            }
            Next.Add(std::move(Peer));
            Commit(std::move(Next));
        }

        void SetPhase(const std::shared_ptr<Session>& Session, Phase Next)
        {
            if (Session->Stopped)
                throw std::runtime_error("session cancelled");
            if (!Session->Machine.Transition(Next))
                throw std::logic_error("invalid session transition");
            Session->Info.Phase = Next;
            Update();
        }

        std::optional<Interface> Route(IPv4 Peer)
        {
            if (Options.TestInterface && Options.TestInterface->Allows(Peer))
                return Options.TestInterface;
            return RouteTo(Peer);
        }

        bool InternetAddress(IPv4 Peer) const
        {
            const auto Mode = Options.Internet.RouteMode;
            return Options.Internet.Enabled && Mode != RouteMode::Lan && Mode != RouteMode::Proxy &&
                (Peer.IsPublicUnicast() || (Options.TestInternet && Peer.Value == 0x7f000001));
        }

        bool UsingHub() const
        {
            return Options.Internet.Enabled && Options.Internet.UseHub &&
                Options.Internet.RouteMode != RouteMode::Lan;
        }

        bool UsingProxy() const
        {
            return Options.Internet.RouteMode == RouteMode::Proxy;
        }

        ProxySettings OutboundProxy() const
        {
            return UsingProxy() ? Options.Internet.Proxy : ProxySettings{};
        }

        Address HubAddress() const
        {
            return {Options.Internet.HubAddress, static_cast<std::uint16_t>(Options.Internet.HubPort)};
        }

        IPv4 HubInterface(IPv4 Selected) const
        {
            if (UsingProxy())
                return {};
            return Options.Internet.HubAddress.Value == 0x7f000001 ? Options.Internet.HubAddress : Selected;
        }

        bool CanUseRoute(MediaRoute Transport, bool ViaHub = false) const
        {
            switch (Options.Internet.RouteMode)
            {
            case RouteMode::Lan:
                return Transport == MediaRoute::Lan;
            case RouteMode::Direct:
                return Transport == MediaRoute::Lan || Transport == MediaRoute::Internet;
            case RouteMode::Relay:
                if (Transport == MediaRoute::Lan || Transport == MediaRoute::Internet)
                    return false;
                break;
            case RouteMode::Proxy:
                return ViaHub && UsingHub() && Transport == MediaRoute::TurnTls;
            default:
                break;
            }
            if (Transport == MediaRoute::Lan || Transport == MediaRoute::Internet)
                return true;
            const auto& Internet = Options.Internet;
            if (ViaHub)
                return UsingHub() && (Transport == MediaRoute::TurnTls || Internet.UdpPort != 0);
            if (!Internet.Relay.Value || Internet.User.empty())
                return false;
            return Transport == MediaRoute::TurnUdp ? Internet.UdpPort != 0
                                                    : Internet.TlsPort && Internet.RelayCertificate;
        }

        asio::awaitable<void> OpenWorkspaceHub(const std::shared_ptr<HubLink>& Link, IPv4 Local = {},
            bool RequestTurnPort = false)
        {
            if (!UsingHub())
                throw ProtocolError("self-hosted service is disabled");
            co_await Link->Open(HubInterface(Local), HubAddress(), *Options.Internet.HubCertificate, WireWait,
                OutboundProxy(), HubProtocol::Workspace, RequestTurnPort);
        }

        asio::awaitable<std::vector<std::string>> AccountCommand(std::string Command, bool Directory = false)
        {
            if (AccountRequest)
                throw ProtocolError("another account operation is in progress");
            auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
            AccountRequest = Link;

            struct Finish
            {
                State& State;
                std::shared_ptr<HubLink> Link;

                ~Finish()
                {
                    Link->Close();
                    if (State.AccountRequest == Link)
                        State.AccountRequest.reset();
                }
            } Finish{*this, Link};

            const auto Generation = AccountGeneration;
            co_await OpenWorkspaceHub(Link);
            if (Generation != AccountGeneration || Closing)
            {
                throw ProtocolError("account settings changed");
            }
            co_await Link->Write(std::move(Command), WireWait);
            std::vector<std::string> Replies;
            const auto Deadline = Clock::now() + WireWait;
            while (Replies.size() < 33 && Clock::now() < Deadline)
            {
                auto Frame = co_await Link->Read(
                    std::chrono::ceil<std::chrono::milliseconds>(Deadline - Clock::now()));
                if (Generation != AccountGeneration || Closing)
                    throw ProtocolError("account settings changed");
                Replies.push_back(std::move(Frame));
                if (!Directory || Replies.back() == "END" || Replies.back().starts_with("ERR "))
                    co_return Replies;
            }
            throw ProtocolError("invalid account device directory");
        }

        void PersistAccount()
        {
            if (!PendingAccountSave_)
            {
                return;
            }
            const auto Directory = DiagnosticPath.parent_path();
            const auto Path = Directory / L"account.bin";
            const auto SignedOut = Directory / L"account-signed-out.bin";
            const bool SigningOut = String(*PendingAccountSave_) == "signed-out";
            const auto Failure = SigningOut ? "account sign-out could not clear the saved token"
                                            : "the latest account credentials could not be saved";
            try
            {
                if (SigningOut)
                {
                    try
                    {
                        SaveUserSettings(Path, *PendingAccountSave_);
                    }
                    catch (const std::exception&)
                    {
                        // An open account.bin can prevent replacement while the profile is still writable.
                        SaveUserSettings(SignedOut, *PendingAccountSave_);
                    }
                }
                else
                {
                    SaveUserSettings(Path, *PendingAccountSave_);
                    // Publish the new token before making it eligible for restoration.
                    std::filesystem::remove(SignedOut);
                }
                PendingAccountSave_.reset();
                if (Account.Status == Failure)
                {
                    Account.Status.clear();
                    Update();
                }
            }
            catch (const std::exception&)
            {
                Account.Status = Failure;
                Update();
            }
        }

        void AcceptAccount(std::string User, HubAuth Auth)
        {
            std::ostringstream Output;
            Output << "LRACCOUNT1 " << HubAddress().Ip.Str() << ' ' << HubAddress().Port << ' '
                   << Hex(*Options.Internet.HubCertificate) << ' ' << User << ' ' << Hex(Auth.Refresh);
            PendingAccountSave_ = ToBytes(Output.str());
            AccountAuth = Auth;
            Account.User = std::move(User);
            RestoreAccount = false;
            PersistAccount();
        }

        std::pair<std::string, std::optional<Digest>> SavedAccount() const
        {
            const auto Directory = DiagnosticPath.parent_path();
            if (!LoadUserSettings(Directory / L"account-signed-out.bin").empty())
            {
                return {};
            }
            const auto Data = LoadUserSettings(Directory / L"account.bin");
            if (Data.empty() || String(Data) == "signed-out")
                return {};
            const auto Fields = HubFields(String(Data));
            if (Fields.size() != 6 || Fields[0] != "LRACCOUNT1" || !ValidAccountName(Fields[4]))
                throw ProtocolError("the saved account profile is invalid");
            if (Fields[1] != HubAddress().Ip.Str() || Fields[2] != std::to_string(HubAddress().Port) ||
                Unhex(Fields[3]) != Options.Internet.HubCertificate)
                return {};
            const auto Refresh = Unhex(Fields[5]);
            if (!Refresh)
            {
                throw ProtocolError("the saved account profile is invalid");
            }
            return {Fields[4], Refresh};
        }

        asio::awaitable<void> RefreshAccount(std::string User, Digest Refresh, std::uint64_t Generation)
        {
            auto Replies = co_await AccountCommand("REFRESH-RETRY " + Hex(Refresh));
            if (Generation != AccountGeneration || Closing)
            {
                co_return;
            }
            if (Replies.front() == "ERR protocol" || Replies.front() == "ERR denied")
            {
                Replies = co_await AccountCommand("REFRESH " + Hex(Refresh));
                if (Generation != AccountGeneration || Closing)
                {
                    co_return;
                }
            }
            if (Replies.front() == "ERR denied")
            {
                RestoreAccount = false;
            }
            AcceptAccount(std::move(User), DecodeHubAuth(Replies.front()));
        }

        asio::awaitable<void> ReadAccountDirectory(std::uint64_t Generation)
        {
            if (!AccountAuth)
                co_return;
            auto Replies = co_await AccountCommand("DIR " + Hex(AccountAuth->Access), true);
            if (Generation != AccountGeneration || Closing)
            {
                co_return;
            }
            CheckHubReply(Replies.back(), "END");
            std::vector<AccountDevice> Devices;
            for (auto I = Replies.begin(); I != Replies.end() - 1; ++I)
            {
                auto Device = DecodeHubDevice(*I);
                if (std::ranges::find(Devices, Device.Fingerprint, &AccountDevice::Fingerprint) !=
                    Devices.end())
                    throw ProtocolError("duplicate account device identity");
                Devices.push_back(std::move(Device));
            }
            Account.Devices = std::move(Devices);
        }

        asio::awaitable<void> MaintainAccount()
        {
            while (!Closing)
            {
                const auto Generation = AccountGeneration;
                PersistAccount();
                if (UsingHub() && !Account.Busy && !AccountRequest)
                {
                    try
                    {
                        if (RestoreAccount && !PendingAccountSave_)
                        {
                            const auto [User, Refresh] = SavedAccount();
                            if (Refresh)
                            {
                                Account.Busy = true;
                                Update();
                                co_await RefreshAccount(User, *Refresh, Generation);
                                if (Generation != AccountGeneration || Closing)
                                {
                                    continue;
                                }
                                Account.Busy = false;
                            }
                            else
                            {
                                RestoreAccount = false;
                                Account.Status.clear();
                                Update();
                            }
                        }
                        if (AccountAuth && Clock::now() >= AccountAuth->RenewAt)
                        {
                            co_await RefreshAccount(Account.User, AccountAuth->Refresh, Generation);
                            if (Generation != AccountGeneration || Closing)
                            {
                                continue;
                            }
                        }
                        if (AccountAuth)
                        {
                            StartAccountReceiver();
                            co_await ReadAccountDirectory(Generation);
                            if (Generation != AccountGeneration || Closing)
                            {
                                continue;
                            }
                            if (!PendingAccountSave_)
                            {
                                Account.Status.clear();
                            }
                            Update();
                        }
                    }
                    catch (const std::exception& Error)
                    {
                        if (Generation == AccountGeneration && !Closing)
                        {
                            Account.Busy = false;
                            Account.Status = Error.what();
                            for (auto& Device : Account.Devices)
                                Device.Online = false;
                            Update();
                        }
                    }
                }
                if (Closing || Generation != AccountGeneration)
                {
                    continue;
                }
                const bool Retrying = PendingAccountSave_ || (UsingHub() && (AccountAuth || RestoreAccount));
                AccountTimer.expires_after(Retrying ? 8s : 60s);
                boost::system::error_code Ignored;
                co_await AccountTimer.async_wait(asio::redirect_error(asio::use_awaitable, Ignored));
            }
        }

        asio::awaitable<void> ChangeAccount(std::uint64_t Generation, std::string User, std::string Command,
            std::optional<Digest> Remove = {}, std::optional<Digest> LanSecret = {})
        {
            while (AccountRequest && Generation == AccountGeneration && !Closing)
                co_await Pause(20ms);
            if (Generation != AccountGeneration || Closing)
                co_return;
            const bool SigningIn = !User.empty();
            try
            {
                if (SigningIn)
                {
                    auto Replies = co_await AccountCommand(std::move(Command));
                    const auto Auth = DecodeHubAuth(Replies.front());
                    auto Label = Name;
                    if (Label.size() > 48)
                    {
                        std::size_t End = 48;
                        while (End && (static_cast<unsigned char>(Label[End]) & 0xc0u) == 0x80u)
                            --End;
                        Label.resize(End);
                        Label = CleanName(Label);
                    }
                    auto Bound = co_await AccountCommand("BIND " + Hex(Auth.Access) + ' ' + WireHex(Label));
                    CheckHubReply(Bound.front(), "OK");
                    if (Generation != AccountGeneration || Closing)
                    {
                        co_return;
                    }
                    Account.Status.clear();
                    Account.Devices.clear();
                    if (LanSecret)
                    {
                        ApplyAccountLanCredentials(User, *LanSecret);
                    }
                    AcceptAccount(std::move(User), Auth);
                }
                else if (!Command.empty())
                {
                    const auto Reply = co_await AccountCommand(std::move(Command));
                    CheckHubReply(Reply.front(), "OK");
                }
            }
            catch (const std::exception& Error)
            {
                if (Generation == AccountGeneration)
                    Account.Status = Error.what();
            }
            if (Generation != AccountGeneration || Closing)
                co_return;
            if (Remove && *Remove == DeviceIdentity.Fingerprint && Account.Status.empty())
            {
                ClearAccount();
            }
            else if (Remove && Account.Status.empty())
            {
                std::erase_if(Account.Devices,
                    [&](const auto& Device) { return Device.Fingerprint == *Remove; });
                if (Active && Active->Info.Origin == ConnectionOrigin::Account && Active->Peer == *Remove)
                    CloseSession();
            }
            Account.Busy = false;
            Update();
            AccountTimer.cancel();
        }

        void LoadAccountLanCache()
        {
            try
            {
                const auto Data = LoadUserSettings(DiagnosticPath.parent_path() / L"account-lan.bin");
                if (Data.empty() || String(Data) == "signed-out")
                {
                    return;
                }
                const auto Fields = HubFields(String(Data));
                if (Fields.size() != 3 || Fields[0] != "LRLANACCT1" || !ValidAccountName(Fields[1]))
                {
                    return;
                }
                const auto Secret = Unhex(Fields[2]);
                if (!Secret)
                {
                    return;
                }
                {
                    std::scoped_lock Lock(AccountLanMutex_);
                    AccountLanUser_ = Fields[1];
                    AccountLanSecret_ = *Secret;
                }
                if (Account.User.empty())
                {
                    Account.User = Fields[1];
                }
                Account.LanTag = DeriveAccountLanTag(*Secret);
                if (!UsingHub())
                {
                    Account.Online = true;
                }
            }
            catch (const std::exception&)
            {
            }
        }

        void SaveAccountLanCache(std::string_view User, std::optional<Digest> Secret)
        {
            try
            {
                const auto Path = DiagnosticPath.parent_path() / L"account-lan.bin";
                if (!Secret || User.empty())
                {
                    SaveUserSettings(Path, ToBytes("signed-out"));
                }
                else
                {
                    SaveUserSettings(Path,
                        ToBytes("LRLANACCT1 " + std::string(User) + ' ' + Hex(*Secret)));
                }
            }
            catch (const std::exception&)
            {
            }
        }

        void ApplyAccountLanCredentials(std::string User, std::optional<Digest> Secret)
        {
            {
                std::scoped_lock Lock(AccountLanMutex_);
                AccountLanUser_ = Secret ? User : std::string{};
                AccountLanSecret_ = Secret;
            }
            SaveAccountLanCache(User, Secret);
            if (Secret)
            {
                Account.User = std::move(User);
                Account.LanTag = DeriveAccountLanTag(*Secret);
                if (!UsingHub())
                {
                    Account.Online = true;
                }
            }
            else
            {
                Account.LanTag.reset();
                if (!AccountAuth)
                {
                    Account.User.clear();
                    Account.Online = false;
                }
            }
        }

        [[nodiscard]] bool IsCachedAccountPeer(const Digest& Peer) const
        {
            return std::ranges::find(Account.Devices, Peer, &AccountDevice::Fingerprint) != Account.Devices.end();
        }

        [[nodiscard]] std::filesystem::path ClipboardStagingRoot() const
        {
            if (!Options.ClipboardStagingRoot.empty())
            {
                return Options.ClipboardStagingRoot;
            }
            return DefaultClipboardStagingRoot(DiagnosticPath.parent_path(), Options.ManagedReceiver);
        }

        void ClearAccount()
        {
            RestoreAccount = false;
            AccountAuth.reset();
            {
                std::scoped_lock Lock(AccountLanMutex_);
                AccountLanUser_.clear();
                AccountLanSecret_.reset();
            }
            SaveAccountLanCache({}, std::nullopt);
            Account.User.clear();
            Account.LanTag.reset();
            Account.Devices.clear();
            if (AccountReceiver)
            {
                AccountReceiver->Close();
                AccountReceiver.reset();
            }
            Account.Online = false;
            if (Active && Active->Info.Origin == ConnectionOrigin::Account)
            {
                CloseSession();
            }
            PendingAccountSave_ = ToBytes("signed-out");
            PersistAccount();
        }

        bool HasClipboard() const
        {
            return Options.ClipboardOwner || (Options.TestReadClipboard && Options.TestWriteClipboard);
        }

        ClipboardContent ReadClipboard() const
        {
            return Options.TestReadClipboard ? Options.TestReadClipboard()
                                             : ReadTextClipboard(Options.ClipboardOwner);
        }

        ClipboardResult WriteClipboard(std::span<const std::uint8_t> Text, bool ProtectMedia = false) const
        {
            return Options.TestWriteClipboard
                ? Options.TestWriteClipboard(Text)
                : WriteTextClipboard(Options.ClipboardOwner, Text, ProtectMedia);
        }

        std::optional<Bytes> InspectTextClipboard() const
        {
            auto Content = ReadClipboard();
            if (Content.Result == ClipboardResult::Empty)
                return Bytes{};
            if (Content.Result != ClipboardResult::Success)
                return {};
            return std::move(Content.Text);
        }

        void StopClipboardSync(Session& Session)
        {
            ++Session.SyncRevision;
            Session.Info.ClipboardSync = false;
            Session.ObservedLocal.reset();
            Session.ObservedRemote.reset();
        }

        bool ClipboardForeground(void* Surface) const
        {
            if (LocalInteraction)
                return false;
            if (Options.TestReadClipboard)
                return true;
            const auto Viewer = Surface ? GetAncestor(static_cast<HWND>(Surface), GA_ROOT) : nullptr;
            return Viewer && GetForegroundWindow() == Viewer && UserDesktopActive();
        }

        std::optional<ClipboardRequest> AutomaticClipboard(Session& Session, void* Surface) const
        {
            const auto Now = Clock::now();
            if (!Session.Info.ClipboardSync || Now < Session.NextClipboardSample ||
                !ClipboardForeground(Surface))
                return {};
            Session.NextClipboardSample = Now + 2s;
            auto Local = InspectTextClipboard();
            if (!Local)
                return {};
            const bool Changed = Session.ObservedLocal && *Session.ObservedLocal != *Local;
            Session.ObservedLocal = *Local;
            if (Changed && !Local->empty())
                return ClipboardRequest{false, {ClipboardResult::Success, std::move(*Local)},
                    Session.SyncRevision, {}};
            return ClipboardRequest{true, {ClipboardResult::Success, {}}, Session.SyncRevision,
                std::move(Local), Surface};
        }

        asio::awaitable<void> HandleClipboard(Session& Session, const Message& Request)
        {
            if (!Session.Info.ClipboardSupported ||
                (Request.Kind == Kind::ClipboardRead ? !Request.Body.empty()
                                                     : !ValidClipboardText(Request.Body)))
            {
                throw ProtocolError("invalid clipboard request");
            }
            ClipboardContent Reply{ClipboardResult::Denied, {}};
            if (Session.Ready && !Session.Stopped && Session.Info.ClipboardAllowed &&
                (Options.TestReadClipboard || InputDesktopIsDefault()))
            {
                if (Request.Kind == Kind::ClipboardRead)
                    Reply = ReadClipboard();
                else
                    Reply.Result = WriteClipboard(Request.Body, true);
            }
            Bytes Payload{static_cast<std::uint8_t>(Reply.Result)};
            Payload.insert(Payload.end(), Reply.Text.begin(), Reply.Text.end());
            co_await Session.Wire->Write(Kind::ClipboardReply, std::move(Payload), WireWait);
        }

        asio::awaitable<void> HandleRichClipboardPoll(Session& Session, const Message& Request)
        {
            if (!Session.RichClipboardSupported || !Session.Info.ClipboardAllowed ||
                !Session.Ready || Session.Stopped ||
                (!Options.TestReadClipboard && !InputDesktopIsDefault()))
            {
                co_await Session.Wire->Write(Kind::ClipboardMeta, Bytes{0}, WireWait);
                co_return;
            }
            std::optional<Digest> PeerKnownHash;
            if (Request.Body.size() == Digest{}.size())
            {
                Digest Hash{};
                std::ranges::copy(Request.Body, Hash.begin());
                PeerKnownHash = Hash;
            }
            else if (!Request.Body.empty())
            {
                throw ProtocolError("invalid clipboard poll request");
            }
            const auto Seq = ClipboardSequence();
            if (Seq != Session.LastClipboardSeq)
            {
                // 卸载到独立计算池执行目录遍历与 SHA-256，严禁阻塞网络 I/O 线程
                auto* Owner = Options.ClipboardOwner;
                auto Captured = co_await AsyncRuntime::CoRunCompute(
                    AsyncRuntime::Shared().ComputePool(),
                    [Owner] { return CaptureRichClipboard(Owner); });
                if (!Captured.Busy)
                {
                    Session.LastClipboardSeq = Seq;
                    Session.PendingHostRichClipboard = std::move(Captured);
                }
            }
            if (!Session.PendingHostRichClipboard ||
                Session.PendingHostRichClipboard->Kind == ClipboardPayloadKind::Empty ||
                (PeerKnownHash && Session.PendingHostRichClipboard->Hash == *PeerKnownHash) ||
                Session.LastSyncedClipboardHash == Session.PendingHostRichClipboard->Hash)
            {
                co_await Session.Wire->Write(Kind::ClipboardMeta, Bytes{0}, WireWait);
                co_return;
            }
            const auto Snapshot = *Session.PendingHostRichClipboard;
            co_await Session.Wire->Write(Kind::ClipboardMeta, EncodeClipboardMeta(Snapshot), WireWait);
            const auto Ack = co_await Session.Wire->Read(WireWait);
            if (Ack.Kind != Kind::ClipboardAck || Ack.Body.size() != 1 || Ack.Body[0] > 1)
            {
                throw ProtocolError("invalid clipboard ack");
            }
            if (Ack.Body[0] == 1)
            {
                co_await SendRichClipboard(*Session.Wire, Snapshot, WireWait);
                Session.LastSyncedClipboardHash = Snapshot.Hash;
            }
        }

        asio::awaitable<void> HandleRichClipboardMeta(Session& Session, const Message& Request)
        {
            const auto Meta = DecodeClipboardMeta(Request.Body);
            if (!Session.RichClipboardSupported || !Session.Info.ClipboardAllowed ||
                !Session.Ready || Session.Stopped || Meta.Kind == ClipboardPayloadKind::Empty ||
                (!Options.TestReadClipboard && !InputDesktopIsDefault()) ||
                Session.LastSyncedClipboardHash == Meta.Hash)
            {
                co_await Session.Wire->Write(Kind::ClipboardAck, Bytes{0}, WireWait);
                co_return;
            }
            co_await Session.Wire->Write(Kind::ClipboardAck, Bytes{1}, WireWait);
            const bool Applied = co_await ReceiveRichClipboard(*Session.Wire, Meta, ClipboardStagingRoot(),
                Options.ManagedReceiver, Options.ClipboardOwner, WireWait);
            if (Applied)
            {
                Session.LastClipboardSeq = ClipboardSequence();
                Session.LastSyncedClipboardHash = Meta.Hash;
                Session.PendingHostRichClipboard.reset();
            }
        }

        asio::awaitable<void> SyncRichClipboard(Session& Session, void* Surface)
        {
            const auto Now = Clock::now();
            if (!Session.RichClipboardSupported || !Session.Info.ClipboardSync ||
                Now < Session.NextRichClipboardPoll || !ClipboardForeground(Surface))
            {
                co_return;
            }
            Session.NextRichClipboardPoll = Now + 250ms;

            // 1) 检测主控端本地剪贴板变化（零开销序列号对比），自动推送文本、图片或文件至被控端。
            if (Options.ClipboardOwner && InputDesktopIsDefault())
            {
                const auto Seq = ClipboardSequence();
                if (Seq != Session.LastClipboardSeq)
                {
                    auto* Owner = Options.ClipboardOwner;
                    const auto Local = co_await AsyncRuntime::CoRunCompute(
                        AsyncRuntime::Shared().ComputePool(),
                        [Owner] { return CaptureRichClipboard(Owner); });
                    if (!Local.Busy)
                        Session.LastClipboardSeq = Seq;
                    if (!Local.Busy && Local.Kind != ClipboardPayloadKind::Empty &&
                        Session.LastSyncedClipboardHash != Local.Hash)
                    {
                        co_await Session.Wire->Write(Kind::ClipboardMeta, EncodeClipboardMeta(Local), WireWait);
                        const auto Ack = co_await Session.Wire->Read(WireWait);
                        if (Ack.Kind != Kind::ClipboardAck || Ack.Body.size() != 1 || Ack.Body[0] > 1)
                        {
                            throw ProtocolError("invalid clipboard push ack");
                        }
                        if (Ack.Body[0] == 1)
                        {
                            co_await SendRichClipboard(*Session.Wire, Local, WireWait);
                            Session.LastSyncedClipboardHash = Local.Hash;
                        }
                        co_return;
                    }
                }
            }

            // 2) 轮询被控端富剪贴板最新摘要；有更新时自动拉取并写入主控端剪贴板（支持直接 Ctrl+V 粘贴文件/图片/文本）。
            Bytes PollBody;
            if (Session.LastSyncedClipboardHash)
            {
                PollBody.assign(Session.LastSyncedClipboardHash->begin(),
                    Session.LastSyncedClipboardHash->end());
            }
            co_await Session.Wire->Write(Kind::ClipboardPoll, std::move(PollBody), WireWait);
            const auto MetaFrame = co_await Session.Wire->Read(WireWait);
            if (MetaFrame.Kind != Kind::ClipboardMeta)
            {
                throw ProtocolError("expected clipboard metadata");
            }
            const auto Meta = DecodeClipboardMeta(MetaFrame.Body);
            if (Meta.Kind == ClipboardPayloadKind::Empty)
            {
                co_return;
            }
            if (Session.LastSyncedClipboardHash == Meta.Hash || !Options.ClipboardOwner ||
                !InputDesktopIsDefault())
            {
                co_await Session.Wire->Write(Kind::ClipboardAck, Bytes{0}, WireWait);
                co_return;
            }
            co_await Session.Wire->Write(Kind::ClipboardAck, Bytes{1}, WireWait);
            const bool Applied = co_await ReceiveRichClipboard(*Session.Wire, Meta, ClipboardStagingRoot(),
                false, Options.ClipboardOwner, WireWait);
            if (Applied)
            {
                Session.LastClipboardSeq = ClipboardSequence();
                Session.LastSyncedClipboardHash = Meta.Hash;
                Session.Info.ClipboardResult = ClipboardResult::Success;
                ++Session.Info.ClipboardRevision;
                Update();
            }
        }

        asio::awaitable<void> ExchangeClipboard(Session& Session, ClipboardRequest Request)
        {
            auto Result = Request.Outgoing.Result;
            if (Result == ClipboardResult::Success)
            {
                co_await Session.Wire->Write(Request.ReadRemote ? Kind::ClipboardRead : Kind::ClipboardWrite,
                    std::move(Request.Outgoing.Text), WireWait);
                const auto Reply = co_await Session.Wire->Read(WireWait);
                if (Session.Stopped)
                    co_return;
                if (Request.SyncRevision &&
                    (!Session.Info.ClipboardSync || Request.SyncRevision != Session.SyncRevision))
                    co_return;
                if (Reply.Kind != Kind::ClipboardReply || Reply.Body.empty() ||
                    Reply.Body.front() > static_cast<std::uint8_t>(ClipboardResult::Unavailable))
                {
                    throw ProtocolError("invalid clipboard response");
                }
                Result = static_cast<ClipboardResult>(Reply.Body.front());
                const auto Content = std::span(Reply.Body).subspan(1);
                if (Request.ReadRemote && Result == ClipboardResult::Success)
                {
                    if (!ValidClipboardText(Content))
                        throw ProtocolError("invalid clipboard response text");
                    if (Request.SyncRevision)
                    {
                        if (Session.ObservedRemote && !std::ranges::equal(*Session.ObservedRemote, Content) &&
                            ClipboardForeground(Request.Surface) &&
                            InspectTextClipboard() == Request.LocalAtRequest &&
                            WriteClipboard(Content, true) == ClipboardResult::Success)
                        {
                            Session.ObservedLocal = Bytes(Content.begin(), Content.end());
                        }
                        Session.ObservedRemote = Bytes(Content.begin(), Content.end());
                    }
                    else
                    {
                        Result = Options.TestWriteClipboard || InputDesktopIsDefault()
                            ? WriteClipboard(Content)
                            : ClipboardResult::Unavailable;
                    }
                }
                else if (!Content.empty())
                    throw ProtocolError("unexpected clipboard response text");
            }
            if (Request.SyncRevision)
            {
                if (Result == ClipboardResult::Empty && Request.ReadRemote)
                    Session.ObservedRemote = Bytes{};
                if (Result == ClipboardResult::Denied)
                {
                    StopClipboardSync(Session);
                    Session.Info.ClipboardResult = Result;
                    ++Session.Info.ClipboardRevision;
                    Update();
                }
                co_return;
            }
            Session.Info.ClipboardPending = false;
            Session.Info.ClipboardResult = Result;
            ++Session.Info.ClipboardRevision;
            Update();
        }

        asio::awaitable<media::IceConfig> IceConfig(MediaRoute Transport,
            std::unique_ptr<TurnTlsBridge>& Bridge, IPv4& Local, Session& Session)
        {
            auto Internet = Options.Internet;
            const bool ViaHub = Session.Info.SignalingViaHub;
            if (ViaHub)
            {
                if (!UsingHub())
                    throw ProtocolError("self-hosted service is disabled");
                Internet.Relay = Internet.HubAddress;
                Internet.TlsPort = Internet.HubPort;
                Internet.RelayCertificate = Internet.HubCertificate;
                Local = HubInterface(Local);
                if (Transport == MediaRoute::TurnUdp || Transport == MediaRoute::TurnTls)
                {
                    auto Request = std::make_shared<HubLink>(Io.get_executor(), Client);
                    Session.CredentialRequest = Request;
                    const bool RequestTurnPort = Transport == MediaRoute::TurnUdp;
                    if (Session.HubTicket)
                        co_await OpenWorkspaceHub(Request, {}, RequestTurnPort);
                    else
                        co_await Request->Open(Local, HubAddress(), *Internet.HubCertificate, WireWait,
                            OutboundProxy(), HubProtocol::Legacy, RequestTurnPort);
                    co_await Request->Write(Session.HubTicket ? "CREDS " + Hex(*Session.HubTicket) : "CREDS",
                        WireWait);
                    const auto Reply = co_await Request->Read(WireWait);
                    Request->Close();
                    Session.CredentialRequest.reset();
                    std::istringstream Fields(Reply);
                    std::string Command, Trailing;
                    unsigned ReportedPort = 0;
                    if (!(Fields >> Command >> Internet.User >> Internet.Password) || Command != "TURN" ||
                        Internet.Password.size() != 28 ||
                        (Request->ReportsTurnPort() && (!(Fields >> ReportedPort) || ReportedPort > 65535)) ||
                        Fields >> Trailing)
                    {
                        throw ProtocolError("self-hosted service refused TURN credentials");
                    }
                    if (ReportedPort)
                        Internet.UdpPort = ReportedPort;
                    const auto Separator = Internet.User.find(':');
                    const auto Principal = Separator == std::string::npos
                        ? std::nullopt
                        : Unhex(std::string_view(Internet.User).substr(Separator + 1));
                    if (!Principal || (!Session.HubTicket && *Principal != DeviceIdentity.Fingerprint))
                        throw ProtocolError("self-hosted service refused TURN credentials");
                    const auto End = Internet.User.data() + Separator;
                    std::int64_t Expiry{};
                    const auto Parsed = std::from_chars(Internet.User.data(), End, Expiry);
                    const auto Now = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                                         .count();
                    if (Parsed.ec != std::errc{} || Parsed.ptr != End || Expiry <= Now)
                        throw ProtocolError("self-hosted TURN credentials expired");
                    const auto Lifetime = std::chrono::seconds(Expiry - Now);
                    Session.RenewRelayAt = Clock::now() + Lifetime - std::min(60s, Lifetime / 4);
                }
            }
            media::IceConfig Result{Transport, Internet.Relay, {}, {},
                Options.TestInternet && !Options.TestPublicCandidatesOnly};
            if (Transport == MediaRoute::Internet && Internet.Relay.Value && Internet.UdpPort)
            {
                Result.StunUri = "stun://" + Internet.Relay.Str() + ':' + std::to_string(Internet.UdpPort);
            }
            else if (Transport == MediaRoute::TurnUdp)
            {
                Session.Info.TurnUdpPort = Internet.UdpPort;
                Result.TurnUri = TurnUri(Internet);
            }
            else if (Transport == MediaRoute::TurnTls)
            {
                Bridge = std::make_unique<TurnTlsBridge>(Io.get_executor(),
                    Address{Internet.Relay, static_cast<std::uint16_t>(Internet.TlsPort)},
                    *Internet.RelayCertificate, ViaHub, OutboundProxy());
                Local = {0x7f000001};
                Result.TurnUri = TurnUri(Internet, Bridge->Port());
            }
            co_return Result;
        }

        void ClosePairing(const std::shared_ptr<ControlChannel>& ConsumedBy = {})
        {
            ++PairGeneration;
            Tokens.Close();
            if (ShortPairJoin && ShortPairJoin != ConsumedBy)
                ShortPairJoin->Close();
            ShortPairJoin.reset();
            Code.reset();
            PairOffer.reset();
            PairOfferSent = false;
            PairOfferChanged.cancel();
            ShortPairingCode.clear();
            PairUntil = {};
            PairTimer.cancel();
            if (PairListener)
            {
                boost::system::error_code Ignored;
                PairListener->close(Ignored);
                PairListener.reset();
            }
        }

        void ArmPairing(const Digest& Token, Clock::time_point Deadline, bool Reusable = false)
        {
            PairUntil = Deadline;
            Tokens.Open(Token, Deadline, Reusable);
            if (Deadline == Clock::time_point::max())
            {
                PairTimer.cancel();
                return;
            }
            PairTimer.expires_at(Deadline);
            PairTimer.async_wait(
                [this, Generation = PairGeneration](boost::system::error_code Error)
                {
                    if (Error || Closing || Generation != PairGeneration)
                        return;
                    ClosePairing();
                    Update();
                });
        }

        asio::awaitable<void> WaitForPairOfferChange()
        {
            PairOfferChanged.expires_at(Clock::time_point::max());
            boost::system::error_code Ignored;
            co_await PairOfferChanged.async_wait(asio::redirect_error(asio::use_awaitable, Ignored));
        }

        asio::awaitable<void> MaintainPairOffers()
        {
            while (!Closing)
            {
                const auto Offer = PairOffer;
                if (!Offer)
                {
                    co_await WaitForPairOfferChange();
                    continue;
                }
                const auto Local = HubInterface(ListenInterface->Address);
                const auto Proxy = OutboundProxy();
                const auto SameRelay = [&]
                {
                    return !Closing && UsingHub() && Offer->Address == HubAddress() &&
                        Offer->HubCertificate == Options.Internet.HubCertificate;
                };
                auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
                PairOfferLink = Link;
                Clock::time_point SentAt{};
                std::optional<HubPairCode> Published;
                std::string Failure;
                bool Legacy = false;
                try
                {
                    co_await Link->Open(Local, Offer->Address, *Offer->HubCertificate, WireWait, Proxy);
                    const auto Now = Clock::now();
                    if (PairOffer == Offer && Tokens.Active(Now) && !Closing)
                    {
                        SentAt = Now;
                        PairOfferSent = true;
                        Published = co_await Link->PublishPairCode(Offer->Token,
                            std::chrono::ceil<std::chrono::seconds>(PairUntil - SentAt), WireWait);
                    }
                }
                catch (const ProtocolError& Error)
                {
                    // Older pinned relays reject PAIR-OFFER as an unknown command.
                    Legacy = SentAt != Clock::time_point{} &&
                        std::string_view(Error.what()) == "self-hosted service declined the connection";
                    Failure = Error.what();
                }
                catch (const std::exception& Error)
                {
                    Failure = Error.what();
                }
                Link->Close();
                PairOfferLink.reset();
                if (Closing)
                    co_return;
                if (PairOffer == Offer)
                {
                    const auto Deadline =
                        Published ? std::min(PairUntil, SentAt + Published->Ttl) : PairUntil;
                    if (Deadline <= Clock::now() || (!Published && !Legacy))
                    {
                        ClosePairing();
                        if (!Failure.empty())
                            Status = std::move(Failure);
                    }
                    else if (Legacy)
                    {
                        Code = *Offer;
                        PairOffer.reset();
                        PairOfferSent = false;
                    }
                    else
                    {
                        if (Deadline < PairUntil)
                            ArmPairing(Offer->Token, Deadline);
                        ShortPairingCode = std::move(Published->Code);
                    }
                    Update();
                    if (PairOffer == Offer)
                        co_await WaitForPairOfferChange();
                }
                // Let an in-flight offer finish before cancelling its token or sending the next offer.
                // Switching relays closes the old registration, which also retires its offers.
                if (SameRelay() && SentAt != Clock::time_point{} && !Legacy)
                {
                    Link = std::make_shared<HubLink>(Io.get_executor(), Client);
                    PairOfferLink = Link;
                    try
                    {
                        co_await Link->Open(HubInterface({}), Offer->Address, *Offer->HubCertificate,
                            WireWait, OutboundProxy());
                        if (SameRelay())
                            co_await Link->CancelPairCode(Offer->Token, WireWait);
                    }
                    catch (const std::exception&)
                    {
                    }
                    Link->Close();
                    PairOfferLink.reset();
                }
            }
        }

        void CloseSession(bool Revoking = false)
        {
            InputGeneration.store(0, std::memory_order_release);
            {
                std::scoped_lock FastGuard(FastInputMutex);
                FastInputActiveSender.reset();
                FastInputActiveGen = 0;
            }
            MediaResume.reset();
            if (!Active)
                return;
            Active->Revoked = Revoking && Active->Info.Hosting && Active->Ready;
            Active->Stopped = true;
            if (Active->FastInputSend)
            {
                Active->FastInputSend->Close();
                Active->FastInputSend.reset();
            }
            if (Active->FastInputRecv)
            {
                Active->FastInputRecv->Close();
                Active->FastInputRecv.reset();
            }
            if (Active->VoiceMic)
            {
                Active->VoiceMic->Close();
                Active->VoiceMic.reset();
            }
            if (Active->VoiceRouter)
            {
                Active->VoiceRouter->Close();
                Active->VoiceRouter.reset();
            }
            if (Active->PortLease)
                Active->PortLease->Close();
            if (Active->CredentialRequest)
                Active->CredentialRequest->Close();
            if (Active->Permit)
                Active->Permit->Disable();
            StopFiles(*Active);
            // A streaming host replies on its next control read after blocking input.
            const bool NotifyViewer = Active->Info.Hosting && Active->Ready && !Closing;
            if (!NotifyViewer && Active->Wire)
                Active->Wire->Close();
            Active->Machine.Disconnect();
        }

        void StopFiles(Session& Session)
        {
            if (Session.Files)
                Session.Files->Close();
            Session.Files.reset();
            if (Session.FileDial)
                Session.FileDial->Close();
            Session.FileDial.reset();
        }

        auto CreateFileLink() -> std::shared_ptr<FileLink>
        {
            return std::make_shared<FileLink>([this] { Update(); },
                [TestPattern = Options.TestPattern] { return TestPattern || InputDesktopIsDefault(); });
        }

        asio::awaitable<void> OpenHubTunnel(const std::shared_ptr<ControlChannel>& Wire, IPv4 Local,
            std::string Command)
        {
            if (!UsingHub())
                throw ProtocolError("self-hosted service is disabled");
            auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
            Wire->AttachHub(Link);
            co_await Link->Open(HubInterface(Local), HubAddress(), *Options.Internet.HubCertificate, WireWait,
                OutboundProxy());
            co_await Link->Write(std::move(Command), WireWait);
            CheckHubReply(co_await Link->Read(SetupWait), "OK");
        }

        asio::awaitable<Digest> OpenWorkspaceTunnel(const std::shared_ptr<ControlChannel>& Wire,
            std::string Command, Digest Peer, std::optional<Digest> Ticket = {})
        {
            const bool IsAssistance = std::string_view(Command).starts_with("REQUEST ");
            auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
            Wire->AttachHub(Link);
            co_await OpenWorkspaceHub(Link);
            co_await Link->Write(std::move(Command), WireWait);
            const auto Response = co_await Link->Read(Ticket ? SetupWait : ConfirmWait + SetupWait);
            if (IsAssistance && (Response == "ERR denied" || Response == "ERR timeout"))
                throw ProtocolError("assistance key or request rejected");
            co_return DecodeHubRoute(Response, Peer, Ticket);
        }

        asio::awaitable<void> JoinWorkspace(std::shared_ptr<ControlChannel> Wire, HubInvitation Invite)
        {
            try
            {
                const bool File = Invite.Purpose == "file";
                co_await OpenWorkspaceTunnel(Wire, std::string(File ? "JOINFILE " : "JOIN ") + Invite.Ticket,
                    Invite.Peer, Unhex(Invite.Ticket));
                if (ListenInterface && Invite.Generation == HubGeneration && Wire->Open())
                {
                    co_await Inbound(Wire, ListenInterface->Address, HubAddress().Ip, false, true,
                        std::move(Invite));
                    co_return;
                }
            }
            catch (const std::exception&)
            {
            }
            Wire->Close();
            std::erase(Incoming, Wire);
        }

        asio::awaitable<bool> ApproveWorkspace(const std::shared_ptr<HubLink>& Link,
            const HubInvitation& Invite)
        {
            if (PendingConfirmation || Active || PairingClient || !ListenInterface ||
                (!Options.TestPattern && !UserDesktopActive()))
                co_return false;
            PendingConfirmation = Confirmation{++ConfirmationSequence, false,
                {Invite.Peer, Invite.Name, HubAddress()}, Invite.Origin};
            Decision.reset();
            Update();
            const auto Deadline = Clock::now() + 25s;
            while (Invite.Generation == HubGeneration && Link->Socket().is_open() && !Decision && !Closing &&
                Clock::now() < Deadline)
                co_await Pause(40ms);
            const bool Allow = Invite.Generation == HubGeneration && Link->Socket().is_open() &&
                Decision.value_or(false) && !Closing && !Active && !PairingClient && ListenInterface;
            PendingConfirmation.reset();
            Decision.reset();
            Update();
            co_return Allow;
        }

        asio::awaitable<void> ReceiveWorkspace(std::shared_ptr<HubLink> Link, std::uint64_t Generation,
            std::string Command, bool IsAssistance)
        {
            auto& Receiver = IsAssistance ? AssistanceReceiver : AccountReceiver;
            const auto Current = [&] { return Receiver == Link && Generation == HubGeneration && !Closing; };
            try
            {
                co_await OpenWorkspaceHub(Link);
                co_await Link->Write(std::move(Command), WireWait);
                const auto Initial = co_await Link->Read(WireWait);
                if (!Current())
                    co_return;
                if (IsAssistance)
                {
                    if (Initial.starts_with("ERR "))
                        CheckHubReply(Initial, "OFFER");
                    const auto Fields = HubFields(Initial);
                    if (Fields.size() != 3 || Fields[0] != "OFFER")
                        throw ProtocolError("invalid assistance offer");
                    const auto Key = Unhex(Fields[1]);
                    unsigned Seconds{};
                    const auto Parsed =
                        std::from_chars(Fields[2].data(), Fields[2].data() + Fields[2].size(), Seconds);
                    if (!Key || Parsed.ec != std::errc{} ||
                        Parsed.ptr != Fields[2].data() + Fields[2].size() || !Seconds || Seconds > 3600)
                        throw ProtocolError("invalid assistance offer");
                    Assistance.Key = Key;
                    Assistance.Until = Clock::now() + std::chrono::seconds(Seconds);
                    Assistance.Enabled = true;
                    Assistance.Busy = false;
                }
                else
                {
                    CheckHubReply(Initial, "READY");
                    Account.Online = true;
                }
                Update();
                while (Current())
                {
                    const auto Frame = co_await Link->Read(65s);
                    if (!Current())
                        break;
                    if (Frame == "PING")
                    {
                        co_await Link->Write("PONG", WireWait);
                        continue;
                    }
                    if (Frame.starts_with("ERR "))
                        CheckHubReply(Frame, "READY");
                    const auto Fields = HubFields(Frame);
                    if (Fields.size() != 4)
                        throw ProtocolError("invalid account service invitation");
                    if (Fields[0] == "FILE" && !IsAssistance)
                    {
                        const auto Parent = Unhex(Fields[1]), File = Unhex(Fields[2]),
                                   Peer = Unhex(Fields[3]);
                        if (Parent && File && Peer && Active && Active->Ready && Active->Info.Hosting &&
                            Active->HubTicket == Parent && Active->Peer == *Peer && Active->Files &&
                            !Active->Files->Running() && Incoming.size() < 6)
                        {
                            auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Server, true);
                            Incoming.push_back(Wire);
                            asio::co_spawn(Io,
                                JoinWorkspace(Wire,
                                    {*Peer, Fields[2], "file", Generation, Parent, ConnectionOrigin::Account,
                                        {}}),
                                asio::detached);
                        }
                        continue;
                    }
                    const auto Ticket = Unhex(Fields[1]), Peer = Unhex(Fields[2]);
                    if (Fields[0] != "IN" || Fields[3] != (IsAssistance ? "support" : "account") || !Ticket ||
                        !Peer || *Peer == DeviceIdentity.Fingerprint)
                        throw ProtocolError("invalid account service invitation");
                    const auto Device =
                        std::ranges::find(Account.Devices, *Peer, &AccountDevice::Fingerprint);
                    auto Origin = IsAssistance ? ConnectionOrigin::Assistance : ConnectionOrigin::Account;
                    auto PeerName = IsAssistance ? std::string("协助者 ") + Fields[2].substr(0, 12)
                        : Device != Account.Devices.end()
                        ? Device->Name
                        : std::string("账号设备 ") + Fields[2].substr(0, 12);
                    HubInvitation Invite{*Peer, Fields[1], "control", Generation, Ticket, Origin,
                        std::move(PeerName)};
                    const bool SameAccountAutoApprove = !IsAssistance && Origin == ConnectionOrigin::Account &&
                        !PendingConfirmation && !Active && !PairingClient && ListenInterface &&
                        (Options.TestPattern || Options.SecureDesktop || UserDesktopActive());
                    const bool Allowed = Incoming.size() < 6 &&
                        (SameAccountAutoApprove || (IsAssistance && co_await ApproveWorkspace(Link, Invite)));
                    if (!Current())
                        break;
                    co_await Link->Write(std::string(Allowed ? "APPROVE " : "SKIP ") + Invite.Ticket,
                        WireWait);
                    std::string Reply;
                    do
                    {
                        Reply = co_await Link->Read(WireWait);
                        if (Reply == "PING")
                            co_await Link->Write("PONG", WireWait);
                    }
                    while (Reply == "PING" && Current());
                    if (!Current())
                        break;
                    if (Reply == "ERR denied")
                        continue;
                    CheckHubReply(Reply, std::string(Allowed ? "APPROVED " : "SKIPPED ") + Invite.Ticket);
                    if (!Allowed)
                        continue;
                    if (IsAssistance && !Assistance.Fixed)
                    {
                        Assistance.Key.reset();
                        Update();
                    }
                    Invite.ApprovedReceiver = Link;
                    Invite.LocalApproval = true;
                    auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Server, true);
                    Incoming.push_back(Wire);
                    asio::co_spawn(Io, JoinWorkspace(Wire, std::move(Invite)), asio::detached);
                }
            }
            catch (const std::exception& Error)
            {
                if (Current())
                {
                    if (IsAssistance)
                        Assistance.Status = Error.what();
                    else
                        Account.Status = Error.what();
                }
            }
            Link->Close();
            if (!Current())
                co_return;
            Receiver.reset();
            if (IsAssistance)
            {
                Assistance.Enabled = Assistance.Busy = false;
                Assistance.Key.reset();
            }
            else
                Account.Online = false;
            Update();
        }

        void StartAccountReceiver()
        {
            if (!UsingHub() || !ListenInterface || !AccountAuth || AccountReceiver)
                return;
            AccountReceiver = std::make_shared<HubLink>(Io.get_executor(), Client);
            asio::co_spawn(Io,
                ReceiveWorkspace(AccountReceiver, HubGeneration, "LISTEN " + Hex(AccountAuth->Access), false),
                asio::detached);
        }

        void EndAssistance()
        {
            if (AssistanceReceiver)
                AssistanceReceiver->Close();
            AssistanceReceiver.reset();
            Assistance = {};
            if (Active && Active->Info.Hosting && Active->Info.Origin == ConnectionOrigin::Assistance)
                CloseSession();
        }

        asio::awaitable<void> JoinHub(std::shared_ptr<ControlChannel> Wire, HubInvitation Invite)
        {
            const bool ShortPairing = Invite.Purpose == "pair-code";
            const auto Current = [this, RegistrationGeneration = Invite.Generation,
                                     PairingGeneration = Invite.PairGeneration, ShortPairing]
            {
                return !Closing && ListenInterface && RegistrationGeneration == HubGeneration &&
                    (!ShortPairing ||
                        (PairOfferSent && PairingGeneration == PairGeneration &&
                            Tokens.Active(Clock::now())));
            };
            try
            {
                if (!Current())
                    throw ProtocolError("registration changed");
                const auto Local = ListenInterface->Address;
                const auto Remote = HubAddress().Ip;
                co_await OpenHubTunnel(Wire, Local, "JOIN " + Invite.Ticket);
                if (Current() && Wire->Open())
                {
                    const bool Pairing = ShortPairing || Invite.Purpose == "pair";
                    co_await Inbound(Wire, Local, Remote, Pairing, true, std::move(Invite));
                    if (ShortPairing && Current())
                    {
                        ClosePairing();
                        Update();
                    }
                }
            }
            catch (const std::exception&)
            {
            }
            Wire->Close();
            if (ShortPairJoin == Wire)
                ShortPairJoin.reset();
            std::erase(Incoming, Wire);
        }

        asio::awaitable<void> RegisterHub(std::uint64_t Generation)
        {
            auto Delay = 1s;
            while (!Closing && ListenInterface && Generation == HubGeneration && UsingHub())
            {
                auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
                Registration = Link;
                try
                {
                    co_await Link->Open(HubInterface(ListenInterface->Address), HubAddress(),
                        *Options.Internet.HubCertificate, WireWait, OutboundProxy());
                    co_await Link->Write("LISTEN", WireWait);
                    CheckHubReply(co_await Link->Read(WireWait), "READY");
                    if (Generation != HubGeneration)
                        co_return;
                    HubOnline = true;
                    HubStatus.clear();
                    Delay = 1s;
                    Update();
                    while (Generation == HubGeneration && !Closing)
                    {
                        const auto Message = co_await Link->Read(65s);
                        if (Generation != HubGeneration || Closing)
                            break;
                        if (Message == "PING")
                        {
                            co_await Link->Write("PONG", WireWait);
                            continue;
                        }
                        std::istringstream In(Message);
                        std::string Command, Ticket, Peer, Purpose, Extra;
                        if (!(In >> Command >> Ticket >> Peer >> Purpose) || In >> Extra || Command != "IN" ||
                            !Unhex(Ticket) ||
                            (Purpose != "pair" && Purpose != "pair-code" && Purpose != "control" &&
                                Purpose != "file"))
                            throw ProtocolError("invalid self-hosted invitation");
                        const auto Id = Unhex(Peer);
                        if (!Id)
                            throw ProtocolError("invalid self-hosted peer identity");
                        const bool ShortPairing = Purpose == "pair-code";
                        const bool Pairing = ShortPairing || Purpose == "pair";
                        const bool Admitted = Pairing ? Tokens.Active(Clock::now()) &&
                                (ShortPairing ? PairOfferSent && !ShortPairJoin
                                              : Code && Code->HubCertificate)
                                                      : Trust.Find(*Id) != nullptr;
                        const bool FileSession =
                            Active && Active->Ready && Active->Peer == *Id && Active->Info.SignalingViaHub;
                        if (!Admitted || Incoming.size() >= 6 || *Id == DeviceIdentity.Fingerprint ||
                            (Purpose == "file" && !FileSession))
                        {
                            co_await Link->Write("SKIP " + Ticket, WireWait);
                            continue;
                        }
                        auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Server, true);
                        if (ShortPairing)
                            ShortPairJoin = Wire;
                        Incoming.push_back(Wire);
                        HubInvitation Invite{*Id, std::move(Ticket), std::move(Purpose), Generation};
                        Invite.PairGeneration = PairGeneration;
                        asio::co_spawn(Io, JoinHub(Wire, std::move(Invite)), asio::detached);
                    }
                }
                catch (const std::exception& Error)
                {
                    if (Generation == HubGeneration)
                        HubStatus = Error.what();
                }
                Link->Close();
                if (Generation != HubGeneration || Closing)
                    co_return;
                Registration.reset();
                HubOnline = false;
                if (PairOfferLink)
                    PairOfferLink->Close();
                if (PairOffer)
                    ClosePairing();
                Update();
                if (std::exchange(RefreshHubRequested_, false))
                {
                    Delay = 1s;
                    continue;
                }
                HubRetry.expires_after(Delay);
                boost::system::error_code Ignored;
                co_await HubRetry.async_wait(asio::redirect_error(asio::use_awaitable, Ignored));
                Delay = std::min(10s, Delay * 2);
            }
        }

        void StopHubRegistration()
        {
            ++HubGeneration;
            RefreshHubRequested_ = false;
            if (Registration)
                Registration->Close();
            if (PairOfferLink)
                PairOfferLink->Close();
            Registration.reset();
            HubRetry.cancel();
            HubOnline = false;
            HubStatus.clear();
            if (AccountReceiver)
                AccountReceiver->Close();
            AccountReceiver.reset();
            Account.Online = false;
            EndAssistance();
            for (auto& Wire : Incoming)
                if (Wire->ViaHub())
                    Wire->Close();
        }

        void StartHubRegistration()
        {
            if (ListenInterface && UsingHub())
                asio::co_spawn(Io, RegisterHub(HubGeneration), asio::detached);
            StartAccountReceiver();
        }

        asio::awaitable<std::string> VerifyRelay(InternetSettings Settings, std::optional<Digest> Invitation)
        {
            if (EnrollmentLink || Closing)
                co_return "已有中转登记正在进行，请稍候。";
            auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
            EnrollmentLink = Link;
            std::string Error;
            try
            {
                const auto Proxy = Settings.RouteMode == RouteMode::Proxy ? Settings.Proxy : ProxySettings{};
                const Address Address{Settings.HubAddress, static_cast<std::uint16_t>(Settings.HubPort)};
                co_await Link->Open({}, Address, *Settings.HubCertificate, WireWait, Proxy);
                co_await Link->Write(Invitation ? "ENROLL " + Hex(*Invitation) : "CREDS", WireWait);
                const auto Reply = co_await Link->Read(WireWait);
                if (Reply == "ERR invite")
                    Error = "连接码已使用、过期或无效。请对方为这台电脑生成新码。";
                else if (Reply == "ERR enrollment-off")
                    Error = "中转服务尚未开启设备登记。请服务提供者更新配置。";
                else if (Reply == "ERR busy")
                    Error = "中转服务正忙。请用原连接码稍后重试。";
                else if (!Invitation && Reply == "ERR denied")
                    Error = "这是旧版服务码，本机还未登记。请对方提供包含设备邀请的新连接码。";
                else if (Invitation ? Reply != "ENROLLED" : !Reply.starts_with("TURN "))
                    Error = "中转服务未确认登记。请核对连接码和服务版本。";
            }
            catch (const std::exception&)
            {
                Error = Link->CertificateRejected()
                    ? "服务身份与连接码不符或证书已过期。请向服务提供者重新获取连接码。"
                    : "无法连接中转服务。请检查网络或让服务提供者确认服务已启动。";
            }
            Link->Close();
            EnrollmentLink.reset();
            co_return Error;
        }

        void CloseDirectListener()
        {
            if (Listener)
            {
                boost::system::error_code Ignored;
                Listener->close(Ignored);
                Listener.reset();
            }
        }

        void StopListening()
        {
            Terminals.Clear();
            StopHubRegistration();
            ClosePairing();
            CloseDirectListener();
            for (const auto& Channel : Incoming)
                Channel->Close();
            if (Active && Active->Info.Hosting)
                CloseSession();
            MediaResume.reset();
            ListenInterface.reset();
        }

        void PrepareVideo(bool Sending)
        {
            auto& Task = Sending ? CapturePreparation : DisplayPreparation;
            if (Task.joinable() || Closing)
                return;
            try
            {
                Task = std::jthread(
                    [Sending](std::stop_token Stop)
                    {
                        try
                        {
                            media::PreloadVideoPlugins(Sending, Stop);
                        }
                        catch (const std::exception&)
                        { /* Session startup reports any missing backend. */
                        }
                    });
            }
            catch (const std::system_error&)
            { /* The session can still load its plugins on demand. */
            }
        }

        void Shutdown()
        {
            asio::post(Io,
                [this]
                {
                    Closing = true;
                    if (EnrollmentLink)
                        EnrollmentLink->Close();
                    ++AccountGeneration;
                    if (AccountRequest)
                        AccountRequest->Close();
                    AccountTimer.cancel();
                    CapturePreparation.request_stop();
                    DisplayPreparation.request_stop();
                    StopListening();
                    CloseSession();
                    if (PairingClient)
                        PairingClient->Close();
                    KeepAlive.reset();
                });
            Worker.join();
        }

        std::shared_ptr<Tcp::acceptor> Bind(const Interface& Network, std::uint16_t Port, bool PairingOnly)
        {
            auto Socket = std::make_shared<Tcp::acceptor>(Io);
            Socket->open(Tcp::v4());
            using Exclusive = asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>;
            Socket->set_option(Exclusive(true));
            Socket->bind({asio::ip::address_v4(Network.Address.Value), Port});
            Socket->listen(6);
            asio::co_spawn(Io, Accept(Socket, Network, PairingOnly), asio::detached);
            return Socket;
        }

        asio::awaitable<void> Accept(std::shared_ptr<Tcp::acceptor> Socket, Interface Network,
            bool PairingOnly)
        {
            while (Socket->is_open() && !Closing)
            {
                auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Server, true);
                boost::system::error_code Error;
                co_await Socket->async_accept(Wire->Socket(),
                    asio::redirect_error(asio::use_awaitable, Error));
                if (Error || !Socket->is_open() || Closing)
                    co_return;
                auto Peer = Wire->Socket().remote_endpoint(Error);
                const auto Path = Error ? std::nullopt : Route(IpOf(Peer));
                const bool Lan = Path && Path->Index == Network.Index && Path->Address == Network.Address &&
                    !Options.TestInternet;
                const bool PublicLink = !Error && !Lan && InternetAddress(IpOf(Peer)) &&
                    Options.Internet.Address.Value &&
                    (!PairingOnly || (Code && Code->Address.Ip == Options.Internet.Address));
                if (Incoming.size() >= 6 || (!Lan && !PublicLink))
                {
                    Wire->Close();
                    continue;
                }
                Incoming.push_back(Wire);
                asio::co_spawn(Io, Inbound(Wire, Network.Address, IpOf(Peer), PairingOnly, PublicLink),
                    asio::detached);
            }
        }

        asio::awaitable<bool> Ask(const std::shared_ptr<ControlChannel>& Wire, Peer Peer, bool Pairing,
            bool IncludeName = false, SessionTool Tool = SessionTool::Desktop, std::string Directory = {})
        {
            if (PendingConfirmation)
                co_return false;
            PendingConfirmation = Confirmation{++ConfirmationSequence, Pairing, std::move(Peer)};
            PendingConfirmation->Tool = Tool;
            PendingConfirmation->Directory = std::move(Directory);
            Decision.reset();
            bool Allow = false;
            try
            {
                co_await Wire->Write(Kind::Pending, IncludeName ? ToBytes(Name) : Bytes{}, WireWait);
                Update();
                const auto Until = Clock::now() + ConfirmWait;
                while (Wire->Open() && !Decision && !Closing && Clock::now() < Until)
                    co_await Pause(40ms);
                Allow = Wire->Open() && Decision.value_or(false) && !Closing &&
                    (!Options.ManagedReceiver || Options.TestPattern || InputDesktopIsDefault());
            }
            catch (...)
            {
            }
            PendingConfirmation.reset();
            Decision.reset();
            Update();
            co_return Allow;
        }

        asio::awaitable<void> Reject(const std::shared_ptr<ControlChannel>& Wire, Rejection Reason)
        {
            if (!Wire->Open())
                co_return;
            try
            {
                Bytes Payload(1, static_cast<std::uint8_t>(Reason));
                co_await Wire->Write(Kind::Reject, std::move(Payload), 1s);
            }
            catch (...)
            {
            }
        }

        asio::awaitable<void> Inbound(std::shared_ptr<ControlChannel> Wire, IPv4 Local, IPv4 Remote,
            bool PairingOnly, bool PublicLink, std::optional<HubInvitation> Invite = {})
        {
            try
            {
                const bool WorkspaceRoute = Invite && Invite->WorkspaceRoute.has_value();
                const bool ShortPairing = Invite && Invite->Purpose == "pair-code";
                const bool ToolRoute = !PairingOnly && ((!PublicLink && !Invite) ||
                    (Invite && !WorkspaceRoute && Invite->Purpose == "control"));
                const auto LinkAllowed = [&]
                {
                    if (Invite)
                    {
                        if (!UsingHub() || Invite->Generation != HubGeneration)
                            return false;
                        if (WorkspaceRoute && Invite->Purpose == "control")
                        {
                            const auto Receiver = Invite->ApprovedReceiver.lock();
                            const bool Guest = Invite->Origin == ConnectionOrigin::Assistance;
                            return Receiver && Receiver->Socket().is_open() &&
                                (Guest ? Receiver == AssistanceReceiver
                                       : AccountAuth && Receiver == AccountReceiver);
                        }
                        if (WorkspaceRoute && Invite->Origin == ConnectionOrigin::Assistance)
                            return static_cast<bool>(AssistanceReceiver);
                        if (WorkspaceRoute)
                            return AccountAuth.has_value() && AccountReceiver != nullptr;
                        return true;
                    }
                    return Listener &&
                        (!PublicLink ||
                            (InternetAddress(Remote) && Options.Internet.Address.Value && !UsingHub()));
                };
                const auto PairingAllowed = [&]
                {
                    return Tokens.Active(Clock::now()) &&
                        (ShortPairing ? PairOfferSent && Invite->PairGeneration == PairGeneration
                                      : Code && Code->HubCertificate.has_value() == Invite.has_value());
                };
                const auto Fingerprint = co_await Wire->Handshake(
                    [&](const Digest& Id)
                    {
                        const bool AllowAccountLan = !PublicLink && !Invite && !PairingOnly &&
                            (AccountLanSecret_.has_value() || IsCachedAccountPeer(Id));
                        const bool AllowTrustedLan = !PublicLink && !Invite && !PairingOnly && !Wire->ViaHub() &&
                            TrustedLanDirectEnabled_ && ListenInterface && ListenInterface->Allows(Remote);
                        return Id != DeviceIdentity.Fingerprint && ListenInterface && LinkAllowed() &&
                            (!Invite || Id == Invite->Peer) &&
                            (PairingOnly ? PairingAllowed()
                                         : WorkspaceRoute || Trust.Find(Id) != nullptr || AllowAccountLan || AllowTrustedLan);
                    },
                    WireWait);
                auto First = co_await Wire->Read(WireWait);
                bool LanAccountAuthorized = false;
                if (!PairingOnly && !PublicLink && !Invite && First.Kind == Kind::AccountLanAuth)
                {
                    if (!AccountLanSecret_ || !VerifyAccountLanProof(*AccountLanSecret_, Fingerprint,
                            DeviceIdentity.Fingerprint, First.Body))
                    {
                        co_await Reject(Wire, Rejection::Untrusted);
                        Wire->Close();
                        std::erase(Incoming, Wire);
                        co_return;
                    }
                    LanAccountAuthorized = true;
                    First = co_await Wire->Read(WireWait);
                }
                if (!PairingOnly && !PublicLink && !Invite && !LanAccountAuthorized &&
                    IsCachedAccountPeer(Fingerprint))
                {
                    LanAccountAuthorized = true;
                }
                if (!PairingOnly && !PublicLink && !Invite && !Wire->ViaHub() && !LanAccountAuthorized &&
                    TrustedLanDirectEnabled_ && ListenInterface && ListenInterface->Allows(Remote))
                {
                    LanAccountAuthorized = true;
                }
                if (!PairingOnly && !WorkspaceRoute && !Trust.Find(Fingerprint) && !LanAccountAuthorized)
                {
                    co_await Reject(Wire, Rejection::Untrusted);
                    Wire->Close();
                    std::erase(Incoming, Wire);
                    co_return;
                }
                if (!LinkAllowed())
                {
                    co_await Reject(Wire, Rejection::Internet);
                }
                else if (PairingOnly && (First.Kind == Kind::Pair || First.Kind == Kind::PairNamed))
                {
                    auto PairRequest = ReadPairRequest(First.Body);
                    auto PeerName = std::move(PairRequest.first);
                    const auto Token = PairRequest.second;
                    if (!PairingAllowed() || !Tokens.Consume(Token, Clock::now()))
                    {
                        co_await Reject(Wire, Rejection::Expired);
                    }
                    else
                    {
                        const bool KeepOpen = Tokens.Reusable();
                        if (!KeepOpen)
                            ClosePairing(Wire);
                        const auto ConfirmationGeneration = PairGeneration;
                        Update();
                        Peer Peer{Fingerprint, std::move(PeerName), {Remote, Options.Control},
                            Options.AutoDirectNewPeers && !Options.ManagedReceiver,
                            Invite ? Options.Internet.HubCertificate : std::nullopt};
                        const bool Approved = (Options.AutoApproveDirectSessions && !Options.RequireLocalConsent)
                            ? true
                            : co_await Ask(Wire, Peer, true, First.Kind == Kind::PairNamed);
                        if (Approved && ListenInterface && Wire->Open() && !Closing && LinkAllowed() &&
                            (!ShortPairing || ConfirmationGeneration == PairGeneration))
                        {
                            Remember(std::move(Peer));
                            Status = "paired";
                            co_await Wire->Write(Kind::Paired, MakePaired(Name, Options.Control), WireWait);
                            Update();
                        }
                        else
                        {
                            co_await Reject(Wire, Rejection::Declined);
                        }
                    }
                }
                else if (ToolRoute && (First.Body.empty() || (First.Body.size() == 1 && First.Body[0] == 2)) &&
                    First.Kind == Kind::ToolCapabilities)
                {
                    const bool Shell = !Options.ManagedReceiver && terminal::Terminal::Available();
                    const bool Clipboard = !Options.ManagedReceiver && HasClipboard();
                    const std::uint8_t LegacyMask = static_cast<std::uint8_t>(
                        (Options.FileTransfer && !Options.ManagedReceiver ? 1 : 0) |
                        (Shell ? 2 : 0) | 4 | (Clipboard ? 16 : 0));
                    Bytes Capabilities{LegacyMask};
                    if (!First.Body.empty())
                    {
                        using Cap = CapabilityFlag;
                        CapabilityFlag Extended = Cap::DesktopControl | Cap::ViewOnly | Cap::MultiDisplay |
                            Cap::PrivacyScreen | Cap::WakeOnLan | Cap::Gamepad | Cap::GameLibrary |
                            Cap::PreviewWall | Cap::DevPreview;
                        if (Options.FileTransfer && !Options.ManagedReceiver)
                            Extended = Extended | Cap::Files | Cap::FileResume;
                        if (Shell)
                            Extended = Extended | Cap::Terminal | Cap::TerminalSpectator;
                        if (Clipboard)
                            Extended = Extended | Cap::RichClipboard;
                        if (Options.AllowVirtualDisplay)
                            Extended = Extended | Cap::VirtualDisplay;
                        const auto Bits = static_cast<std::uint64_t>(Extended);
                        for (int Shift = 56; Shift >= 0; Shift -= 8)
                            Capabilities.push_back(static_cast<std::uint8_t>((Bits >> Shift) & 0xffu));
                    }
                    co_await Wire->Write(Kind::ToolCapabilitiesReply, std::move(Capabilities), WireWait);
                }
                else if (ToolRoute && First.Kind == Kind::TerminalList && First.Body.empty())
                {
                    const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
                    if (!Authorized || Options.ManagedReceiver)
                    {
                        co_await Reject(Wire, Rejection::Untrusted);
                    }
                    else
                    {
                        co_await Wire->Write(Kind::TerminalListReply,
                            terminal::EncodeTerminalInventory(Terminals.Inventory()), WireWait);
                    }
                }
                else if (ToolRoute && First.Kind == Kind::PreviewSnapshotReq &&
                    (First.Body.empty() || (First.Body.size() == 1 && First.Body[0] == 1)))
                {
                    const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
                    const bool WallpaperOnly = First.Body.size() == 1 && First.Body[0] == 1;
                    if (!Authorized || (!WallpaperOnly && Options.ManagedReceiver))
                    {
                        co_await Reject(Wire, Rejection::Untrusted);
                    }
                    else
                    {
                        const auto Frame = WallpaperOnly
                            ? Preview_.CaptureWallpaper()
                            : Preview_.Capture(Privacy_.State().BlankDisplayActive, UserDesktopActive());
                        co_await Wire->Write(Kind::PreviewSnapshotData,
                            Frame ? EncodePreviewFrame(*Frame) : Bytes{}, WireWait);
                    }
                }
                else if (ToolRoute && First.Kind == Kind::HostInfoReq && First.Body.empty())
                {
                    const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
                    if (!Authorized)
                    {
                        co_await Reject(Wire, Rejection::Untrusted);
                    }
                    else
                    {
                        const std::optional<IPv4> ActiveIp = ListenInterface
                            ? std::optional<IPv4>(ListenInterface->Address)
                            : std::nullopt;
                        co_await Wire->Write(Kind::HostInfoReply,
                            CollectHostSpecsJson(ActiveIp, Active && Active->Display.IsVirtual), WireWait);
                    }
                }
                else if (ToolRoute && First.Kind == Kind::GameLibraryReq && First.Body.empty())
                {
                    const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
                    if (!Authorized || Options.ManagedReceiver)
                    {
                        co_await Reject(Wire, Rejection::Untrusted);
                    }
                    else
                    {
                        Games_.RefreshInstalled();
                        co_await Wire->Write(Kind::GameLibraryReply, Games_.EncodeReply(), WireWait);
                    }
                }
                else if (ToolRoute && First.Kind == Kind::DevPreviewOpen && First.Body.size() >= 4)
                {
                    const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
                    if (!Authorized || Options.ManagedReceiver)
                    {
                        co_await Reject(Wire, Rejection::Untrusted);
                    }
                    else
                    {
                        const auto Port = static_cast<std::uint16_t>(
                            (static_cast<std::uint16_t>(First.Body[0]) << 8) | First.Body[1]);
                        const auto TtlSec = static_cast<std::uint16_t>(
                            (static_cast<std::uint16_t>(First.Body[2]) << 8) | First.Body[3]);
                        const auto LabelBytes = std::min<std::size_t>(First.Body.size() - 4, 128);
                        const std::string Label(First.Body.begin() + 4, First.Body.begin() + 4 + LabelBytes);
                        const auto Now = std::chrono::steady_clock::now();
                        const auto Lease = DevPreview_.OpenLease(Hex(Fingerprint), Label, Port,
                            std::chrono::seconds(TtlSec), Now);
                        if (!Lease)
                            co_await Reject(Wire, Rejection::Unavailable);
                        else
                            co_await Wire->Write(Kind::DevPreviewData, EncodeDevPreviewReply(*Lease, Now), WireWait);
                    }
                }
                else if (ToolRoute && First.Kind == Kind::DevPreviewClose)
                {
                    const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
                    if (Authorized)
                    {
                        const std::string LeaseId(First.Body.begin(), First.Body.end());
                        if (LeaseId.empty())
                            DevPreview_.RevokePeer(Hex(Fingerprint));
                        else
                            DevPreview_.RevokeLease(LeaseId);
                    }
                    co_await Wire->Write(Kind::DevPreviewClose, {}, WireWait);
                }
                else if (ToolRoute && First.Body.empty() &&
                    First.Kind == Kind::OpenFiles)
                {
                    co_await HostFiles(Wire, Fingerprint, LanAccountAuthorized);
                }
                else if (ToolRoute && First.Kind == Kind::ToolRequest && !First.Body.empty())
                {
                    const auto* Saved = Trust.Find(Fingerprint);
                    const bool Authorized = Saved != nullptr || LanAccountAuthorized;
                    const bool Read = First.Body.front() == 1;
                    const auto Text = std::span<const std::uint8_t>(First.Body).subspan(1);
                    if (!Authorized || Options.ManagedReceiver || !HasClipboard() || !InputDesktopIsDefault() ||
                        (Read ? !Text.empty() : First.Body.front() != 2 || !ValidClipboardText(Text)))
                    {
                        co_await Reject(Wire, Rejection::Unavailable);
                    }
                    else
                    {
                        // 剪贴板强制默认双向自动同步，无需逐次审批弹窗，且支持在活跃远控会话中随时同步。
                        ClipboardContent Value{ClipboardResult::Unavailable, {}};
                        if (LinkAllowed() && InputDesktopIsDefault())
                        {
                            if (Read) Value = ReadClipboard();
                            else Value.Result = WriteClipboard(Text);
                        }
                        Value.Text.insert(Value.Text.begin(), static_cast<std::uint8_t>(Value.Result));
                        co_await Wire->Write(Kind::ClipboardReply, std::move(Value.Text), WireWait);
                    }
                }
                else if (ToolRoute && (First.Kind == Kind::OpenTerminal || First.Kind == Kind::OpenProjectTerminal))
                {
                    const auto* Saved = Trust.Find(Fingerprint);
                    const bool Authorized = Saved != nullptr || LanAccountAuthorized;
                    const bool SessionCompatible = !Active || Active->Peer == Fingerprint;
                    if (Authorized && SessionCompatible && !PairingClient && !Options.ManagedReceiver &&
                        terminal::Terminal::Available() && InputDesktopIsDefault())
                    {
                        const Peer Owner = Saved ? *Saved : Peer{Fingerprint, "Same-Account Device", {}, true, std::nullopt};
                        auto Request = terminal::ReadOpenRequest(First);
                        const bool Approved = (LanAccountAuthorized || CanSkipPairedConsent(Owner))
                            ? true
                            : co_await Ask(Wire, Owner, false, false, SessionTool::Terminal, Request.DirectoryLabel);
                        if (Approved && !PairingClient && LinkAllowed() &&
                            (Trust.Find(Fingerprint) || LanAccountAuthorized) && InputDesktopIsDefault())
                        {
                            co_await Terminals.Run(Wire, Owner, std::move(Request));
                        }
                        else
                        {
                            co_await Reject(Wire, Rejection::Declined);
                        }
                    }
                    else
                    {
                        co_await Reject(Wire, Rejection::Unavailable);
                    }
                }
                else if (!PairingOnly && First.Kind == Kind::FileLink &&
                    (!Invite || Invite->Purpose == "file"))
                {
                    auto Session = Active;
                    auto FileLink = Session ? Session->Files : nullptr;
                    boost::system::error_code EndpointError;
                    const auto Expected = Session && Session->Wire
                        ? Session->Wire->Socket().remote_endpoint(EndpointError)
                        : Tcp::endpoint{};
                    const bool FileAuthorized = WorkspaceRoute
                        ? Session && Session->HubTicket == Invite->WorkspaceRoute &&
                            Session->Info.Origin == ConnectionOrigin::Account
                        : Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
                    if (FileLink && Session->Info.Tool == SessionTool::Desktop && !FileLink->Running() &&
                        Session->Ready && !Session->Stopped &&
                        Session->Info.Hosting && Session->Peer == Fingerprint && FileAuthorized &&
                        (Invite || (!EndpointError && IpOf(Expected) == Remote)) &&
                        PublicLink == (Session->Info.Route != MediaRoute::Lan) &&
                        Session->Info.SignalingViaHub == Invite.has_value() && Session->MediaResume &&
                        std::ranges::equal(First.Body, *Session->MediaResume))
                    {
                        co_await FileLink->Run(Wire, true);
                    }
                    else
                        co_await Reject(Wire, Rejection::Untrusted);
                }
                else if (!PairingOnly && (!Invite || Invite->Purpose == "control"))
                {
                    if (Wire->ExtendedSession() && First.Kind == Kind::SourceInfo && First.Body.empty())
                    {
                        Bytes Reply;
                        if (!Active && ((Options.ManagedReceiver && Options.SecureDesktop) || UserDesktopActive()) &&
                            !Options.TestPattern)
                        {
                            const auto Available = ActiveDisplays();
                            if (const auto Screen = PreferredDisplay(Available); Screen != Available.end())
                            {
                                Reply = SourceReply(*Screen, Wire->NativeSession());
                            }
                        }
                        co_await Wire->Write(Kind::SourceInfoReply, std::move(Reply), WireWait);
                        First = co_await Wire->Read(WireWait);
                        if (!LinkAllowed())
                        {
                            co_await Reject(Wire, Rejection::Internet);
                            Wire->Close();
                            std::erase(Incoming, Wire);
                            co_return;
                        }
                    }
                    HostControlSession ControlSession;
                    ControlSession.ClipboardAllowed = true;
                    ControlSession.LanAccountAuthorized = LanAccountAuthorized;
                    bool CarryControl = false;
                    for (;;)
                    {
                        if (!LinkAllowed())
                        {
                            co_await Reject(Wire, Rejection::Internet);
                            break;
                        }
                        HostResult Result = HostResult::Closed;
                        const bool ViewOnly = First.Kind == Kind::MobileView;
                        const bool Mobile = (First.Kind == Kind::MobileDesktop || ViewOnly) && ToolRoute;
                        if (Mobile || First.Kind == Kind::Connect || First.Kind == Kind::ConnectAv1 ||
                            First.Kind == Kind::ConnectAdvanced || First.Kind == Kind::ConnectWorkspace)
                        {
                            // 临时锁定或独立安全访问密码二次验证（默认关闭时零开销、完全向后兼容）
                            if (AccessLocked_)
                            {
                                co_await Wire->Write(Kind::AccessAuthReply, Bytes{3u}, WireWait);
                                co_await Reject(Wire, Rejection::Declined);
                                break;
                            }
                            if (AccessPasswordSet_)
                            {
                                std::array<std::uint8_t, 16> Nonce{};
                                if (RAND_bytes(Nonce.data(), static_cast<int>(Nonce.size())) != 1)
                                {
                                    co_await Reject(Wire, Rejection::Unavailable);
                                    break;
                                }
                                Bytes Challenge;
                                Challenge.reserve(33);
                                Challenge.push_back(1u); // Status=1: Challenge
                                Challenge.insert(Challenge.end(), AccessPasswordSalt_.begin(), AccessPasswordSalt_.end());
                                Challenge.insert(Challenge.end(), Nonce.begin(), Nonce.end());
                                co_await Wire->Write(Kind::AccessAuthReply, std::move(Challenge), WireWait);
                                const auto AuthResp = co_await Wire->Read(SetupWait);
                                bool PasswordOk = false;
                                if (AuthResp.Kind == Kind::AccessAuth && AuthResp.Body.size() == Digest{}.size())
                                {
                                    Digest Expected{};
                                    unsigned int Len = 0;
                                    if (HMAC(EVP_sha256(), AccessPasswordHash_.data(),
                                            static_cast<int>(AccessPasswordHash_.size()), Nonce.data(),
                                            Nonce.size(), Expected.data(), &Len) &&
                                        Len == Expected.size())
                                    {
                                        PasswordOk = CRYPTO_memcmp(Expected.data(), AuthResp.Body.data(),
                                            Expected.size()) == 0;
                                    }
                                }
                                if (!PasswordOk)
                                {
                                    co_await Wire->Write(Kind::AccessAuthReply, Bytes{2u}, WireWait);
                                    co_await Reject(Wire, Rejection::Untrusted);
                                    break;
                                }
                                co_await Wire->Write(Kind::AccessAuthReply, Bytes{0u}, WireWait);
                            }
                            const auto Codec =
                                First.Kind == Kind::ConnectAv1 ? VideoCodec::Av1 : VideoCodec::H264;
                            const bool Workspace = First.Kind == Kind::ConnectWorkspace;
                            const bool Extended = Workspace || First.Kind == Kind::ConnectAdvanced;
                            const std::span<const std::uint8_t> Body(First.Body);
                            const bool MobileExtended = Mobile && !Body.empty() && (Body.front() & 0x80u) != 0;
                            const std::uint8_t MobileRouteByte = Mobile && !Body.empty()
                                ? static_cast<std::uint8_t>(Body.front() & 0x7Fu)
                                : 0u;
                            if (Mobile && (Body.empty() || (Invite ? MobileRouteByte != 2 && MobileRouteByte != 3 :
                                    MobileRouteByte != 0)))
                            {
                                co_await Reject(Wire, Rejection::Internet);
                                break;
                            }
                            ConnectRequest Request{};
                            bool NativeDirect = false;
                            bool PreferHevc = false;
                            bool AllowPhysicalFallback = false;
                            bool ExtendSecondScreen = false;
                            if (MobileExtended)
                            {
                                const auto Ext = Body.subspan(1);
                                if (Ext.size() != 13 && Ext.size() != 45)
                                    throw ProtocolError("invalid extended mobile desktop request");
                                const auto ReadU16 = [&](std::size_t Offset) -> unsigned
                                {
                                    return (unsigned{Ext[Offset]} << 8) | Ext[Offset + 1];
                                };
                                const auto ReadU32 = [&](std::size_t Offset) -> unsigned
                                {
                                    return (unsigned{Ext[Offset]} << 24) | (unsigned{Ext[Offset + 1]} << 16) |
                                           (unsigned{Ext[Offset + 2]} << 8) | Ext[Offset + 3];
                                };
                                VideoConfig MobileVideo{};
                                MobileVideo.MaxWidth = ReadU16(0);
                                MobileVideo.MaxHeight = ReadU16(2);
                                MobileVideo.Fps = Ext[4];
                                MobileVideo.Kbps = ReadU32(5);
                                MobileVideo.JitterMs = ReadU16(9);
                                const auto Flags = Ext[11];
                                MobileVideo.Software = (Flags & 0x01u) != 0;
                                MobileVideo.VirtualDisplay = (Flags & 0x02u) != 0;
                                AllowPhysicalFallback = (Flags & 0x04u) != 0;
                                NativeDirect = (Flags & 0x08u) != 0 && !PublicLink && !Options.TestPattern;
                                PreferHevc = (Flags & 0x10u) != 0;
                                ExtendSecondScreen = (Flags & 0x20u) != 0;
                                const bool PreferHdr10 = (Flags & 0x40u) != 0;
                                if (ExtendSecondScreen)
                                    MobileVideo.VirtualDisplay = true;
                                if (PreferHdr10 && PreferHevc && NativeDirect)
                                {
                                    MobileVideo.Color = VideoColor::Hdr10;
                                    Request.HdrSink = true;
                                }
                                MobileVideo.Codec = VideoCodec::H264;
                                const auto Pixels = std::uint64_t{MobileVideo.MaxWidth} * MobileVideo.MaxHeight;
                                const unsigned MaxAllowedKbps = NativeDirect ? 500000u : MaxVideoKbps;
                                if (MobileVideo.MaxWidth < 320 || MobileVideo.MaxWidth > 3840 ||
                                    MobileVideo.MaxHeight < 180 || MobileVideo.MaxHeight > 3840 ||
                                    Pixels > 3840ull * 2160ull || MobileVideo.Fps < 15 || MobileVideo.Fps > 144 ||
                                    MobileVideo.Kbps < 500 || MobileVideo.Kbps > MaxAllowedKbps ||
                                    MobileVideo.JitterMs < 10 || MobileVideo.JitterMs > 300)
                                {
                                    throw ProtocolError("invalid extended mobile video configuration");
                                }
                                // 仅在主机明确禁用或根本未安装 SudoVDA 驱动时提前回退；
                                // 若驱动短暂处于 DriverBusy（如移动端刚切换分辨率重连），交由 Host() 内 3 秒重试循环等待释放，绝不误杀虚拟屏。
                                if (MobileVideo.VirtualDisplay && AllowPhysicalFallback &&
                                    (!Options.AllowVirtualDisplay ||
                                        ProbeVirtualDisplay() == DisplayStatus::DriverMissing))
                                {
                                    MobileVideo.VirtualDisplay = false;
                                }
                                Request.Quality = MobileVideo;
                                if (Ext[12] == 1)
                                {
                                    if (Ext.size() != 45)
                                        throw ProtocolError("missing mobile resume token");
                                    Digest ResumeToken{};
                                    std::ranges::copy(Ext.subspan(13, 32), ResumeToken.begin());
                                    Request.Resume = ResumeToken;
                                }
                                else if (Ext[12] != 0 || Ext.size() != 13)
                                {
                                    throw ProtocolError("unexpected mobile resume payload");
                                }
                                Request.Route = static_cast<MediaRoute>(MobileRouteByte);
                            }
                            else
                            {
                                Request = Extended ? ReadAdvancedConnect(First.Body, Workspace)
                                                   : ReadConnect(Mobile ? Body.subspan(1) : Body, Codec);
                                if (Mobile)
                                {
                                    Request.Route = static_cast<MediaRoute>(MobileRouteByte);
                                }
                            }
                            if (PublicLink != (Request.Route != MediaRoute::Lan) ||
                                !CanUseRoute(Request.Route, Invite.has_value()))
                            {
                                co_await Reject(Wire, Rejection::Internet);
                                Result = HostResult::Retry;
                            }
                            else
                            {
                                if (WorkspaceRoute)
                                {
                                    Request.Resume.reset();
                                    if (Invite->Origin == ConnectionOrigin::Assistance)
                                        Request.Clipboard = Request.Audio = Request.Files = false;
                                }
                                Result = co_await Host(Wire, Local, Remote, Fingerprint, Request, Extended,
                                    Workspace, WorkspaceRoute ? &*Invite : nullptr, ControlSession,
                                    Mobile ? media::LanPorts::SystemAssigned : media::LanPorts::Application,
                                    ViewOnly ? SessionTool::View : SessionTool::Desktop, NativeDirect, PreferHevc,
                                    AllowPhysicalFallback, ExtendSecondScreen);
                            }
                        }
                        else if (WorkspaceRoute && First.Kind == Kind::Restart && First.Body.empty())
                        {
                            Result = HostResult::Restart;
                        }
                        else
                            co_await Reject(Wire, Rejection::Protocol);
                        if (Result == HostResult::Switching)
                            CarryControl = true;
                        if ((!WorkspaceRoute && !CarryControl) || Result == HostResult::Closed ||
                            !LinkAllowed() || !Wire->Open())
                            break;
                        if (Result == HostResult::Switching)
                            co_await Wire->Write(Kind::VideoSwitch, {}, WireWait);
                        else if (Result == HostResult::Restart)
                            co_await Wire->Write(Kind::Restart, {}, WireWait);
                        First = co_await Wire->Read(SetupWait);
                    }
                }
                else
                {
                    co_await Reject(Wire, Rejection::Protocol);
                }
            }
            catch (const std::exception&)
            {
                // Transport failures from unknown devices do not replace active session status.
            }
            Wire->Close();
            std::erase(Incoming, Wire);
        }

        /** @brief 在已认证的局域网连接上处理文件收发，同账号免确认，非同账号沿用逐文件确认和撤销。 */
        auto HostFiles(std::shared_ptr<ControlChannel> Wire, Digest Fingerprint, bool LanAccountAuthorized = false)
            -> asio::awaitable<void>
        {
            const auto* Saved = Trust.Find(Fingerprint);
            const bool Authorized = Saved != nullptr || LanAccountAuthorized;
            if (!Authorized || Options.ManagedReceiver || !Options.FileTransfer || (!Options.TestPattern && !InputDesktopIsDefault()))
            {
                co_await Reject(Wire, Rejection::Unavailable);
                co_return;
            }
            if (Active || PairingClient || PendingConfirmation)
            {
                co_await Reject(Wire, Rejection::Busy);
                co_return;
            }
            const Peer PeerInfo = Saved ? *Saved : Peer{Fingerprint, "Same-Account Device", {}, true, std::nullopt};
            const bool Approved = (LanAccountAuthorized || CanSkipPairedConsent(PeerInfo))
                ? true
                : co_await Ask(Wire, PeerInfo, false, false, SessionTool::Files);
            if (!Approved || Closing || !ListenInterface || (!Trust.Find(Fingerprint) && !LanAccountAuthorized) || Active ||
                PairingClient || (!Options.TestPattern && !UserDesktopActive()))
            {
                co_await Reject(Wire, Rejection::Declined);
                co_return;
            }
            auto Current = std::make_shared<Session>();
            Current->Wire = Wire;
            Current->Peer = Fingerprint;
            Current->Info.Peer = PeerInfo.Name;
            Current->Info.Generation = ++SessionSequence;
            Current->Info.Hosting = true;
            Current->Info.SignalingViaHub = Wire->ViaHub();
            Current->Info.Tool = SessionTool::Files;
            Current->Info.Phase = Phase::Streaming;
            Current->Ready = true;
            auto Files = CreateFileLink();
            Current->Files = Files;
            Active = Current;
            PaceFiles(*Current);
            co_await Files->Run(Wire, true);
            if (Active == Current)
            {
                Active.reset();
                Update();
            }
        }

        asio::awaitable<void> ViewFiles(std::shared_ptr<Session> Session, std::shared_ptr<FileLink> FileLink,
            Address Address, IPv4 Local, Digest Token)
        {
            while (!Closing && !Session->Stopped && Session->Files == FileLink)
            {
                auto Channel = std::make_shared<ControlChannel>(Io.get_executor(), Client, false);
                Session->FileDial = Channel;
                try
                {
                    if (Session->HubTicket)
                        co_await OpenWorkspaceTunnel(Channel, "FILE " + Hex(*Session->HubTicket),
                            Session->Peer);
                    else if (Session->Info.SignalingViaHub)
                        co_await OpenHubTunnel(Channel, Local, "DIAL " + Hex(Session->Peer) + " file");
                    else
                        co_await Channel->Connect(Local, Address, WireWait);
                    co_await Channel->Handshake([Peer = Session->Peer](const Digest& Id)
                        { return Id == Peer; }, WireWait);
                    co_await Channel->Write(Kind::FileLink, Bytes(Token.begin(), Token.end()), WireWait);
                    const auto Reply = co_await Channel->Read(WireWait);
                    if (Reply.Kind == Kind::FileLink && Reply.Body.empty() && Session->Files == FileLink &&
                        !Session->Stopped)
                    {
                        co_await FileLink->Run(Channel, false);
                    }
                }
                catch (const std::exception&)
                {
                }
                Channel->Close();
                if (Session->FileDial == Channel)
                    Session->FileDial.reset();
                if (Session->Files != FileLink || Session->Stopped || Closing ||
                    (!Session->HubTicket && !Trust.Find(Session->Peer)))
                    co_return;
                co_await Pause(1s);
            }
        }

        void PaceFiles(Session& Session) const
        {
            if (!Session.Files)
                return;
            const auto& Info = Session.Info;
            const auto RouteBudget = Info.Route == MediaRoute::Lan ? MaxNetworkKbps
                : Info.Route == MediaRoute::TurnTls                ? 12000u
                                                                   : 30000u;
            const auto Ceiling =
                Info.Requested.NetworkKbps ? std::min(RouteBudget, Info.Requested.NetworkKbps) : RouteBudget;
            const auto Assumed = Info.Route == MediaRoute::Lan ? 25000u : 8000u;
            const auto Budget = std::min(Ceiling, Info.AvailableKbps ? Info.AvailableKbps : Assumed);
            const auto Video = Info.Video.Frames
                ? static_cast<unsigned>(
                      std::clamp(Info.BitrateKbps * 1.35 + 512., 512., static_cast<double>(MaxNetworkKbps)))
                : Info.TargetKbps;
            const auto Reserved = std::min(Budget, Video + 192u);
            auto Rate = std::max(32u, (Budget - Reserved) / 2);
            if (Options.FileLimitKbps)
                Rate = std::min(Rate, Options.FileLimitKbps);
            Session.Files->SetRateLimit(Rate);
        }

        asio::awaitable<std::string> LocalSdp(media::Endpoint& Endpoint,
            const std::shared_ptr<ControlChannel>& Wire, Session& Session, IPv4 Local)
        {
            const auto Until = Clock::now() + SetupWait;
            std::optional<Address> Mapped;
            const auto Mapping = Options.Internet.PortMapping;
            bool Checked = Session.Info.Route != MediaRoute::Internet || Mapping == PortMapping::Off ||
                Options.TestInternet;
            while (Wire->Open() && Clock::now() < Until)
            {
                if (!Checked)
                {
                    Endpoint.Poll();
                    if (const auto Port = Endpoint.LocalUdpPort())
                    {
                        Checked = true;
                        if (Mapping == PortMapping::Manual)
                        {
                            Mapped = Address{Options.Internet.MappedAddress, *Port};
                            Session.Info.MappingStatus = "已公布手动映射候选";
                        }
                        else
                        {
                            try
                            {
                                if (const auto Gateway = PcpGateway(Local))
                                {
                                    auto Lease = std::make_shared<PortLease>(Io.get_executor(), Local,
                                        *Gateway, *Port);
                                    Session.PortLease = Lease;
                                    Mapped = co_await Lease->Start();
                                }
                            }
                            catch (const std::exception&)
                            {
                            }
                            Session.Info.MappingStatus =
                                Mapped ? "网关已分配 PCP 映射" : "网关未提供可用映射，继续尝试直连";
                        }
                        if (!Wire->Open() || Session.Stopped)
                            break;
                    }
                }
                if (auto Text = Endpoint.LocalDescription(Mapped))
                    co_return *Text;
                co_await Pause(2ms);
            }
            throw std::runtime_error("WebRTC ICE gathering timed out");
        }

        asio::awaitable<void> WaitForMedia(media::Endpoint& Endpoint,
            const std::shared_ptr<ControlChannel>& Wire, bool RequireFrames)
        {
            const auto Until = Clock::now() + SetupWait;
            while (Wire->Open() && Clock::now() < Until)
            {
                Endpoint.Poll();
                if (Endpoint.Connected() && Endpoint.DataReady() &&
                    (!RequireFrames || Endpoint.HasVideoFrame()))
                    co_return;
                co_await Pause(2ms);
            }
            throw std::runtime_error("timed out waiting for video or input channel");
        }

        asio::awaitable<std::unique_ptr<media::Endpoint>> StartDisplayCapture(media::Options Setup,
            const std::shared_ptr<Session>& Session, bool Virtual, bool GatherEarly)
        {
            Setup.NvencH264 = Setup.Video.Codec == VideoCodec::H264 && !Setup.Video.Software &&
                media::UseNvencH264(Options.PreferUnifiedNvenc);
            Setup.UseWgc = !Session->SecureDesktop;
            // 原生 DXGI 脏矩形局部动态渲染（HdrCapture 内置多显卡 IDXGIOutputDuplication）兼容安全桌面与服务代理，
            // 若极少数环境初始化失败，循环内 line 4115 自动无缝回退 d3d11screencapturesrc。
            Setup.NativeWgc = !Setup.CaptureHdr && !Setup.TestPattern;
            if (Options.ManagedReceiver && !Setup.TestPattern)
            {
                // 缓存当前活跃桌面状态（200ms 刷新），消除每帧 144~240 次 OpenInputDesktop 内核锁争用
                struct DesktopCache
                {
                    std::atomic<std::int64_t> LastCheckMs{0};
                    std::atomic<int> CachedDesktop{static_cast<int>(ActiveDesktop::Default)};
                };
                auto Cache = std::make_shared<DesktopCache>();
                Setup.CaptureAllowed = [Secure = Session->SecureDesktop, Cache = std::move(Cache)]
                {
                    const auto NowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now().time_since_epoch())
                                           .count();
                    const auto PrevMs = Cache->LastCheckMs.load(std::memory_order_relaxed);
                    ActiveDesktop Desktop =
                        static_cast<ActiveDesktop>(Cache->CachedDesktop.load(std::memory_order_relaxed));
                    if (NowMs - PrevMs >= 200 || NowMs < PrevMs)
                    {
                        Desktop = ReadActiveDesktop();
                        Cache->CachedDesktop.store(static_cast<int>(Desktop), std::memory_order_relaxed);
                        Cache->LastCheckMs.store(NowMs, std::memory_order_relaxed);
                    }
                    return Desktop == ActiveDesktop::Default || (Secure && Desktop == ActiveDesktop::Winlogon);
                };
            }
            bool TriedAlternateCapture = false;
            const auto Deadline = Clock::now() + DisplayCaptureWait;
            for (;;)
            {
                std::unique_ptr<media::Endpoint> Endpoint;
                try
                {
                    Endpoint = std::make_unique<media::Endpoint>(Setup);
                    Endpoint->Start();
                    if (Virtual && !Setup.TestPattern)
                    {
                        // 新建的静态 SudoVDA 并行虚拟桌面可能尚未触发首次 DWM 合成：主动轻触一次零偏移重绘确保 <50ms 秒出首帧
                        INPUT Nudge{};
                        Nudge.type = INPUT_MOUSE;
                        Nudge.mi.dwFlags = MOUSEEVENTF_MOVE;
                        SendInput(1, &Nudge, sizeof(Nudge));
                    }
                    if (GatherEarly)
                        Endpoint->Offer();
                    const auto Until = std::min(Deadline, Clock::now() + CaptureFrameWait);
                    while (!Endpoint->HasVideoFrame() && Clock::now() < Until && Session->Wire->Open() &&
                        !Session->Stopped)
                    {
                        Endpoint->Poll();
                        co_await Pause(20ms);
                    }
                    Endpoint->Poll();
                    if (!Endpoint->HasVideoFrame() || Session->Stopped)
                        throw std::runtime_error("capture or encoder produced no frames");
                    co_return Endpoint;
                }
                catch (const std::exception&)
                {
                    const bool Alternate = !Session->SecureDesktop && !TriedAlternateCapture && !Setup.TestPattern &&
                        (!Endpoint || !Endpoint->HasVideoFrame()) &&
                        ((!Setup.UseWgc && Endpoint && Endpoint->UsesDesktopDuplication()) ||
                            (Setup.UseWgc && !Setup.CaptureHdr));
                    if (!Session->Wire->Open() || Session->Stopped || Clock::now() >= Deadline)
                        throw;
                    if (std::exchange(Setup.NativeWgc, false))
                        continue;
                    if (Alternate)
                    {
                        TriedAlternateCapture = true;
                        Setup.UseWgc = !Setup.UseWgc;
                        continue;
                    }
                    if (Setup.Video.Codec == VideoCodec::Av1 || Setup.Video.Software)
                        throw;
                    if (!std::exchange(Setup.NvencH264, false))
                        Setup.Video.Software = true;
                }
            }
        }

        std::vector<DisplayInfo> SessionDisplays(const DisplayLease& Lease, unsigned* OwnedId = nullptr) const
        {
            auto Displays = Options.TestPattern ? Options.TestDisplays : ActiveDisplays();
            if (const auto Owned = Lease.Extension ? Lease.Extension->Active() : std::nullopt)
            {
                auto Entry = std::ranges::find(Displays, Owned->Id, &DisplayInfo::Id);
                if (Entry != Displays.end())
                    *Entry = *Owned;
                else if (Displays.size() < MaxSessionDisplays)
                    Displays.push_back(*Owned);
                else
                    return Displays;
                if (OwnedId)
                    *OwnedId = Owned->Id;
            }
            return Displays;
        }

        Bytes SourceReply(const DisplayInfo& Display, bool NativeSession) const
        {
            const auto Mode = Display.Mode();
            SourceCapabilities Source{Mode.Width, Mode.Height, Mode.Refresh};
            if (Source.Width < 64 || Source.Height < 64 || Source.Width > 16384 || Source.Height > 16384 ||
                Source.Refresh > 1000)
                return {};
            const auto Av1 = InitialSourceQuality(AutomaticVideo, Source, VideoCodec::Av1, false);
            Source.Av1 = media::SupportsAv1Video(true, Av1.MaxWidth, Av1.MaxHeight);
            if (NativeSession)
            {
                const auto H264 = InitialSourceQuality(AutomaticVideo, Source, VideoCodec::H264, false, true);
                Source.NativeH264 = media::SupportsVideoFormat(true, H264, Options.PreferUnifiedNvenc) ||
                    media::SupportsVideoFormat(true, H264);
            }
            return MakeSourceCapabilities(Source, NativeSession);
        }

        asio::awaitable<void> HostDisplayStream(const std::shared_ptr<Session>& Main,
            const DisplayLease& Lease, const ConnectRequest& Request, IPv4 Local, IPv4 Remote,
            const media::IceConfig& Ice, std::map<unsigned, DisplayStream>& Streams)
        {
            const auto& Wire = Main->Wire;
            if (Request.Route != Main->Info.Route || !Request.ListDisplays || !Request.Display ||
                Request.Resume || Request.Clipboard || Request.Audio || Request.Files ||
                Request.Quality.VirtualDisplay)
                throw ProtocolError("invalid additional display request");
            const auto Available = SessionDisplays(Lease);
            const auto Display = std::ranges::find(Available, Request.Display, &DisplayInfo::Id);
            if (Display == Available.end() || Request.Display == Main->Info.Display)
            {
                co_await Reject(Wire, Rejection::Monitor);
                co_return;
            }
            if (Streams.contains(Request.Display) || Streams.size() >= MaxDetachedDisplays)
            {
                co_await Reject(Wire, Rejection::Busy);
                co_return;
            }
            auto Capture = Request.Quality;
            if (const auto Issue = CheckVideoSource(Capture, *Display))
            {
                co_await Reject(Wire, *Issue);
                co_return;
            }
            if (Capture.Color == VideoColor::Hdr10 && !Request.HdrSink)
            {
                co_await Reject(Wire, Rejection::Hdr);
                co_return;
            }
            Capture.Color = Capture.Color != VideoColor::Sdr && Display->Hdr && Request.HdrSink
                ? VideoColor::Hdr10
                : VideoColor::Sdr;
            Capture = FitVideoConfigToSource(Capture, Display->Mode().Width, Display->Mode().Height,
                Display->Refresh);
            const auto Limit = VideoBitrateLimit(Capture);
            Capture.Kbps = std::min(Capture.Kbps, Limit);
            DisplayStream Stream;
            Stream.Display = *Display;
            Session Mapping;
            Mapping.Info.Route = Main->Info.Route;
            std::string Offer;
            std::optional<Rejection> Failure;
            std::optional<Digest> DirectKey;
            if (Request.Route == MediaRoute::Lan && !Options.TestPattern && Wire->NativeSession())
                DirectKey = RandomDigest();
            try
            {
                media::Options StreamSetup{true, Capture, Local, Remote, nullptr, Display->Monitor,
                    Options.TestPattern, {}, {}, Ice, Limit, true, false, Display->Hdr, Display->SdrWhiteNits,
                    false, false, false, Options.TestPatternFps};
                if (DirectKey)
                    StreamSetup.DirectLanKey = *DirectKey;
                Stream.Endpoint = co_await StartDisplayCapture(std::move(StreamSetup), Main, Display->IsVirtual, true);
                Offer = co_await LocalSdp(*Stream.Endpoint, Wire, Mapping, Local);
                if (DirectKey)
                {
                    if (const auto DirectPort = Stream.Endpoint->DirectLanLocalPort())
                    {
                        Offer += std::string(DirectVideoOfferPrefix) + std::to_string(*DirectPort) + ":" +
                            Hex(*DirectKey) + "\r\n";
                    }
                }
            }
            catch (const media::Av1EncoderOpenError&)
            {
                Failure = Rejection::Codec;
            }
            catch (const std::exception&)
            {
                Failure = Rejection::Unavailable;
            }
            if (Failure || Main->Stopped)
            {
                co_await CloseEndpoint(Stream.Endpoint, Ice.Route == MediaRoute::TurnTls);
                if (Wire->Open() && !Main->Stopped)
                    co_await Reject(Wire, *Failure);
                co_return;
            }
            Stream.Lease = std::move(Mapping.PortLease);
            const Accepted Reply{Capture.MaxWidth, Capture.MaxHeight, Capture.Fps, Capture.Kbps,
                RandomDigest(), Stream.Endpoint->ReadStats().Backend, Limit, Capture.Color,
                Display->Hdr && Capture.Color == VideoColor::Sdr, false, false, Display->Id,
                {Display->Mode()}, false};
            co_await Wire->Write(Kind::AcceptedWorkspace, MakeAdvancedAccepted(Reply, Capture.Codec, true),
                WireWait);
            co_await Wire->Write(Kind::Offer, ToBytes(Offer), WireWait);
            const auto Answer = co_await Wire->Read(SetupWait);
            if (Answer.Kind == Kind::DisplayStreamClose && ReadDisplayId(Answer.Body) == Display->Id)
            {
                co_await CloseEndpoint(Stream.Endpoint, Ice.Route == MediaRoute::TurnTls);
                co_return;
            }
            if (Answer.Kind != Kind::Answer)
                throw ProtocolError("expected additional display answer");
            auto AnswerSdp = String(Answer.Body);
            if (const auto PeerDirectPort = StripDirectVideoAnswer(AnswerSdp))
                Stream.Endpoint->SetDirectLanPeer(Address{Remote, *PeerDirectPort});
            Stream.Endpoint->SetRemote(AnswerSdp);
            if (Main->Stopped)
            {
                co_await CloseEndpoint(Stream.Endpoint, Ice.Route == MediaRoute::TurnTls);
                co_return;
            }
            Main->Permit->SetDisplay(Display->Id, Display->Bounds);
            Streams.emplace(Display->Id, std::move(Stream));
        }

        asio::awaitable<DisplayInventory> HandleDisplayCommand(Session& Current, DisplayLease& Lease,
            std::unique_ptr<VirtualDisplay>& PrimaryVirtual, DisplayCommand Command, bool RestartCapture,
            std::unique_ptr<media::Endpoint>& Endpoint, std::unique_ptr<TurnTlsBridge>& Bridge)
        {
            if (Lease.Extension && !Lease.Extension->IsPresent())
                Lease = {};
            const bool Fixture = Options.TestPattern && Options.TestCreateDisplay;
            auto Result = Lease.Extension || PrimaryVirtual || Fixture ? DisplayStatus::Available
                : Options.TestPattern                                  ? DisplayStatus::DriverMissing
                                                                       : ProbeVirtualDisplay();
            if (Result == DisplayStatus::Available && !Options.AllowVirtualDisplay)
                Result = DisplayStatus::Denied;

            const auto Owned = Command.Action == DisplayAction::Remove && Lease.Extension
                ? Lease.Extension->Active()
                : std::nullopt;
            const bool IsCurrent = Lease.Extension &&
                (Lease.Id == Current.Info.Display ||
                    (Owned &&
                        (Owned->Id == Current.Info.Display ||
                            (Owned->Monitor && Owned->Monitor == Current.Display.Monitor))));
            const bool Creating = Command.Action == DisplayAction::Create &&
                Result == DisplayStatus::Available && !Lease.Extension;
            // 新建并行扩展虚拟桌面时不再中断当前正在直播的主桌面（真正并行无感挂载）；
            // 仅在需要释放主屏接管虚拟屏、或移除当前正在观看的扩展屏时才停采重建。
            const bool Removing = Command.Action == DisplayAction::Remove && Lease.Extension;
            const bool NeedsCaptureStop = RestartCapture &&
                ((Creating && PrimaryVirtual != nullptr) || (Removing && IsCurrent));
            if (NeedsCaptureStop)
            {
                Current.UpdatingDisplay = true;
                Current.Permit->Disable();
                co_await CloseMedia(Endpoint, Bridge);
                if (Current.Stopped || !Current.Wire->Open())
                    co_return DisplayInventory{};
            }

            if (Command.Action == DisplayAction::Create && Result == DisplayStatus::Available)
            {
                if (Lease.Extension)
                {
                    Result = DisplayStatus::AlreadyCreated;
                }
                else
                {
                    // 若当前处于 PrimaryTakeover 主屏接管虚拟屏，先平滑释放以归还 SudoVDA 独占句柄，再创建扩展虚拟屏
                    if (PrimaryVirtual)
                    {
                        PrimaryVirtual.reset();
                        co_await Pause(200ms);
                    }
                    try
                    {
                        VideoConfig Mode{Command.Width, Command.Height, Command.Refresh};
                        std::unique_ptr<DisplayExtension> Extension = Fixture
                            ? Options.TestCreateDisplay(Command)
                            : std::make_unique<VirtualDisplay>(Mode);
                        if (!Extension)
                            throw std::runtime_error("virtual display unavailable");
                        const auto Deadline = Clock::now() + 5s;
                        std::optional<DisplayInfo> Created;
                        while (
                            !Created && !Current.Stopped && Current.Wire->Open() && Clock::now() < Deadline)
                        {
                            Created = Extension->Ready();
                            if (!Created)
                                co_await Pause(50ms);
                        }
                        if (!Created)
                            throw std::runtime_error(
                                "Windows did not enumerate the requested extension mode");
                        Lease.Id = Created->Id;
                        Lease.Extension = std::move(Extension);
                    }
                    catch (const VirtualDisplayError& Error)
                    {
                        Result = Error.Status;
                    }
                    catch (const std::exception&)
                    {
                        Result = DisplayStatus::ModeRejected;
                    }
                }
            }
            else if (Command.Action == DisplayAction::Remove && Lease.Extension)
            {
                const bool Removed = Lease.Extension->Remove();
                const auto Deadline = Clock::now() + 2s;
                while (Removed && Lease.Extension->IsPresent() && !Current.Stopped &&
                    Current.Wire->Open() && Clock::now() < Deadline)
                    co_await Pause(50ms);
                if (Lease.Extension->IsPresent())
                    Result = DisplayStatus::ModeRejected;
                else
                {
                    Lease = {};
                    if (IsCurrent)
                        Current.Info.Display = 0;
                }
            }

            DisplayInventory Inventory{Result, 0, {}};
            const auto Displays = SessionDisplays(Lease, &Inventory.OwnedId);
            if (Inventory.OwnedId)
                Lease.Id = Inventory.OwnedId;
            if (Command.Action == DisplayAction::Create && Result == DisplayStatus::Available &&
                !Inventory.OwnedId)
            {
                Lease = {};
                Inventory.Status = DisplayStatus::ModeRejected;
            }
            for (const auto& Display : Displays)
                Inventory.Modes.push_back(Display.Mode());
            Current.Info.DisplayDevices = Inventory;
            Current.Info.Displays = Inventory.Modes;
            Update();
            co_return Inventory;
        }

        [[nodiscard]] auto CanSkipPairedConsent(const Peer& Peer) const -> bool
        {
            if (Options.ManagedReceiver)
            {
                return UnattendedAccessEnabled_;
            }
            if (Options.RequireLocalConsent)
            {
                return false;
            }
            return Options.AutoApproveDirectSessions || Peer.Direct;
        }

        asio::awaitable<HostResult> Host(std::shared_ptr<ControlChannel> Wire, IPv4 Local, IPv4 Remote,
            Digest Fingerprint, ConnectRequest Request, bool Extended, bool Workspace,
            HubInvitation* Grant, HostControlSession& ControlSession, media::LanPorts PeerPorts, SessionTool Tool,
            bool NativeDirect = false, bool PreferHevc = false, bool AllowPhysicalFallback = false,
            bool ExtendSecondScreen = false)
        {
            auto& Lease = ControlSession.Display;
            auto& ScreenMode = ControlSession.ScreenMode;
            const auto* Saved = Trust.Find(Fingerprint);
            const bool SameAccount = (Grant && Grant->Origin == ConnectionOrigin::Account) ||
                ControlSession.LanAccountAuthorized;
            if ((!Saved && !Grant && !SameAccount) || !ListenInterface)
            {
                co_await Reject(Wire, Rejection::Untrusted);
                co_return HostResult::Closed;
            }
            if (Active || PairingClient || PendingConfirmation)
            {
                co_await Reject(Wire, Rejection::Busy);
                co_return HostResult::Retry;
            }
            const bool SecureDesktop =
                Options.ManagedReceiver && Options.SecureDesktop && Tool == SessionTool::Desktop;
            if (!Options.TestPattern && !SecureDesktop && !UserDesktopActive())
            {
                co_await Reject(Wire, Rejection::Unavailable);
                co_return HostResult::Retry;
            }
            auto Capture = Request.Quality;
            const bool Av1 = Capture.Codec == VideoCodec::Av1;
            if (Capture.VirtualDisplay && !Options.AllowVirtualDisplay)
            {
                co_await Reject(Wire, Rejection::VirtualDisplay);
                co_return HostResult::Retry;
            }
            if (Av1 && !media::SupportsAv1Video(true, Capture.MaxWidth, Capture.MaxHeight))
            {
                co_await Reject(Wire, Rejection::Codec);
                co_return HostResult::Retry;
            }
            const auto AccountPeer =
                std::ranges::find(Account.Devices, Fingerprint, &AccountDevice::Fingerprint);
            const lr::Peer Peer = Grant ? lr::Peer{Fingerprint, Grant->Name, HubAddress()}
                : Saved                 ? *Saved
                                        : lr::Peer{Fingerprint,
                                              AccountPeer != Account.Devices.end()
                                                  ? AccountPeer->Name
                                                  : std::string("同账号设备 ") + Hex(Fingerprint).substr(0, 12),
                                              {Remote, Options.Control}};
            const bool Resumed = Request.Resume && MediaResume && MediaResume->Until > Clock::now() &&
                MediaResume->Peer == Fingerprint && MediaResume->Token == *Request.Resume && MediaResume->Tool == Tool;
            const bool CanReconnectDirectly =
                !Grant && (SameAccount || (Saved && CanSkipPairedConsent(*Saved)));
            if (Request.Resume && !Resumed && !CanReconnectDirectly)
            {
                co_await Reject(Wire, Rejection::Declined);
                co_return HostResult::Closed;
            }
            if (Grant && !ControlSession.WorkspaceAuthorized)
            {
                // The inbound tunnel validated the ticket and pinned the peer certificate.
                // Media restarts keep the authorization only on this authenticated control channel.
                if (!std::exchange(Grant->LocalApproval, false))
                {
                    co_await Reject(Wire, Rejection::Declined);
                    co_return HostResult::Closed;
                }
                ControlSession.WorkspaceAuthorized = true;
            }
            auto Session = std::make_shared<lr::windows::Session>();
            Session->Info.Hosting = true;
            Session->Info.ScreenModeChanged = ScreenMode.Changed();
            Session->Info.SignalingViaHub = Wire->ViaHub();
            Session->Info.Proxied = Wire->ViaHub() && UsingProxy();
            if (Grant)
            {
                Session->Info.Origin = Grant->Origin;
                Session->HubTicket = Grant->WorkspaceRoute;
            }
            else if (SameAccount)
            {
                Session->Info.Origin = ConnectionOrigin::Account;
            }
            Session->Info.Generation = ++SessionSequence;
            Session->Info.Peer = Peer.Name;
            Session->Info.Requested = Request.Quality;
            Session->Info.MediaBufferMs = Capture.JitterMs;
            Session->Info.Route = Request.Route;
            Session->Peer = Fingerprint;
            Session->Wire = Wire;
            Session->Info.Tool = Tool;
            Session->SecureDesktop = SecureDesktop;
            Session->Info.SasAvailable = SecureDesktop && static_cast<bool>(Options.SendSas);
            Session->Permit = std::make_shared<InputPermit>(Options.TestInput, LocalInteraction, Tool, SecureDesktop);
            Active = Session;
            Status.clear();
            SetPhase(Session, Phase::Authenticating);
            bool Authorized = SameAccount ||
                (Grant ? ControlSession.WorkspaceAuthorized : Resumed || CanSkipPairedConsent(Peer));
            if (!Authorized)
            {
                SetPhase(Session, Phase::Confirmation);
                Authorized = co_await Ask(Wire, Peer, false, false, Tool);
            }
            if (!Authorized || Session->Stopped || !Wire->Open() || !ListenInterface ||
                (!Wire->ViaHub() && !Listener) || (!Grant && !SameAccount && !Trust.Find(Fingerprint)))
            {
                co_await Reject(Wire, Rejection::Declined);
                if (Active == Session)
                    Active.reset();
                Update();
                co_return HostResult::Closed;
            }
            // A rejected replacement profile must leave a valid grant for a compatible retry.
            if (!Resumed)
                MediaResume.reset();
            bool AllowRetry = true;
            bool Restart = false;
            bool SwitchOnWire = false;
            std::optional<Rejection> SetupFailure;
            std::unique_ptr<VirtualDisplay> VirtualScreen;
            std::unique_ptr<TurnTlsBridge> Bridge;
            std::unique_ptr<media::Endpoint> Endpoint;
            std::unique_ptr<media::MobileDirectHost> DirectHost;
            std::map<unsigned, DisplayStream> Streams;
            try
            {
                SetPhase(Session, Phase::Negotiating);
                if (!Options.TestPattern)
                {
                    SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
                    INPUT WakeInput{};
                    WakeInput.type = INPUT_MOUSE;
                    WakeInput.mi.dwFlags = MOUSEEVENTF_MOVE;
                    SendInput(1, &WakeInput, sizeof(WakeInput));
                }
                auto& Screen = Session->Display;
                Screen = Options.TestPattern
                    ? DisplayInfo{0,
                          {0, 0, static_cast<int>(Capture.MaxWidth), static_cast<int>(Capture.MaxHeight)},
                          Capture.Fps, Options.TestHdr}
                    : ReadDisplayInfo();
                std::vector<DisplayMode> Modes;
                if (!Capture.VirtualDisplay &&
                    (Request.ListDisplays || (!Options.TestPattern && Screen.IsVirtual)))
                {
                    const auto Available = SessionDisplays(Lease);
                    auto Choice = Request.Display
                        ? std::ranges::find(Available, Request.Display, &DisplayInfo::Id)
                        : PreferredDisplay(Available);
                    if (Request.Display && Choice == Available.end() &&
                        (ControlSession.PrimaryVirtual || ControlSession.ChangingScreen))
                    {
                        Choice = PreferredDisplay(Available);
                    }
                    if (Request.Display && Choice == Available.end())
                        throw Denied(Rejection::Monitor);
                    if (Choice != Available.end())
                    {
                        Screen = *Choice;
                        // 若主控端为已创建的虚拟屏（主屏接管或扩展屏）调高了目标帧率，自动按新刷新率重建虚拟屏，
                        // 避免先建 4K@60 再切 144/160fps 时被旧虚拟屏的 60Hz 刷新率锁死。
                        if (!Options.TestPattern && Screen.IsVirtual && Capture.Fps > Screen.Refresh + 2u)
                        {
                            const unsigned TargetHz = std::clamp(Capture.Fps, 30u, 240u);
                            const unsigned TargetW = static_cast<unsigned>(Screen.Bounds.Width) & ~1u;
                            const unsigned TargetH = static_cast<unsigned>(Screen.Bounds.Height) & ~1u;
                            if (ControlSession.PrimaryVirtual && Screen.Primary && TargetW >= 320u && TargetH >= 180u)
                            {
                                try
                                {
                                    ControlSession.PrimaryVirtual.reset();
                                    co_await Pause(120ms);
                                    auto Upgraded = std::make_unique<VirtualDisplay>(
                                        VideoConfig{TargetW, TargetH, TargetHz}, VirtualDisplayRole::PrimaryTakeover);
                                    const auto Until = Clock::now() + 5s;
                                    std::optional<DisplayInfo> ReadyUp;
                                    while (!ReadyUp && Wire->Open() && !Session->Stopped && Clock::now() < Until)
                                    {
                                        ReadyUp = Upgraded->Ready();
                                        if (!ReadyUp)
                                            co_await Pause(50ms);
                                    }
                                    if (ReadyUp)
                                    {
                                        ControlSession.PrimaryVirtual = std::move(Upgraded);
                                        Screen = *ReadyUp;
                                    }
                                }
                                catch (const std::exception&)
                                {
                                    Screen = ReadDisplayInfo();
                                }
                            }
                            else if (Lease.Extension && Lease.Id == Screen.Id && TargetW >= 320u && TargetH >= 180u)
                            {
                                try
                                {
                                    (void)Lease.Extension->Remove();
                                    Lease = {};
                                    co_await Pause(120ms);
                                    auto Upgraded = std::make_unique<VirtualDisplay>(
                                        VideoConfig{TargetW, TargetH, TargetHz}, VirtualDisplayRole::Extend);
                                    const auto Until = Clock::now() + 5s;
                                    std::optional<DisplayInfo> ReadyUp;
                                    while (!ReadyUp && Wire->Open() && !Session->Stopped && Clock::now() < Until)
                                    {
                                        ReadyUp = Upgraded->Ready();
                                        if (!ReadyUp)
                                            co_await Pause(50ms);
                                    }
                                    if (ReadyUp)
                                    {
                                        Lease.Id = ReadyUp->Id;
                                        Lease.Extension = std::move(Upgraded);
                                        Screen = *ReadyUp;
                                    }
                                }
                                catch (const std::exception&)
                                {
                                }
                            }
                        }
                        if (Request.ListDisplays)
                        {
                            const auto Fresh = SessionDisplays(Lease);
                            for (const auto& Item : Fresh)
                                Modes.push_back(Item.Mode());
                        }
                    }
                }
                const bool PhysicalHostHdr = Options.TestHdr || Screen.Hdr ||
                    std::ranges::any_of(ActiveDisplays(),
                        [](const DisplayInfo& D) { return !D.IsVirtual && D.Hdr; });
                if (Capture.VirtualDisplay)
                {
                    // 物理显示器未启用 HDR 时，禁止移动端通过虚拟屏强开 HDR，避免污染系统显示器 HDR 配置导致过曝
                    if (!PhysicalHostHdr && Capture.Color == VideoColor::Hdr10)
                        Capture.Color = VideoColor::Sdr;
                    try
                    {
                        // 远控开启虚拟屏采用主屏接管模式：完整保留电脑现有打开的窗口、桌面图标与任务栏，
                        // 并在断开或切分辨率时自动恢复原实体显示器拓扑。
                        const auto CreateUntil = Clock::now() + 3s;
                        while (!VirtualScreen && Wire->Open() && !Session->Stopped)
                        {
                            bool BusyRetry = false;
                            try
                            {
                                VirtualScreen = std::make_unique<VirtualDisplay>(Capture,
                                    ExtendSecondScreen ? VirtualDisplayRole::Extend
                                                       : VirtualDisplayRole::PrimaryTakeover);
                            }
                            catch (const VirtualDisplayError& Error)
                            {
                                if (Error.Status != DisplayStatus::DriverBusy || Clock::now() >= CreateUntil)
                                    throw;
                                BusyRetry = true;
                            }
                            if (BusyRetry)
                                co_await Pause(120ms);
                        }
                        if (!VirtualScreen)
                            throw Denied(Rejection::VirtualDisplay);
                        const auto Until = Clock::now() + 6s;
                        std::optional<DisplayInfo> Ready;
                        while (!Ready && Wire->Open() && !Session->Stopped && Clock::now() < Until)
                        {
                            Ready = VirtualScreen->Ready();
                            if (!Ready)
                                co_await Pause(50ms);
                        }
                        if (!Ready)
                            throw Denied(Rejection::VirtualDisplay);
                        Screen = *Ready;
                        // 同步虚拟屏真实落盘分辨率（例如非 8 像素对齐手机分辨率由驱动微调后的实际尺寸）
                        if (Screen.Bounds.Width >= 320 && Screen.Bounds.Height >= 180)
                        {
                            Capture.MaxWidth = static_cast<unsigned>(Screen.Bounds.Width);
                            Capture.MaxHeight = static_cast<unsigned>(Screen.Bounds.Height);
                        }
                    }
                    catch (const std::exception&)
                    {
                        if (AllowPhysicalFallback)
                        {
                            VirtualScreen.reset();
                            Capture.VirtualDisplay = false;
                            Screen = ReadDisplayInfo();
                            // 回落至物理屏时按物理屏真实纵横比重算流尺寸，避免 16:9 实体屏强压进 16:10/20:9 画布产生黑边或拉伸。
                            if (Screen.Bounds.Width >= 320 && Screen.Bounds.Height >= 180)
                            {
                                const auto Fitted = FitStreamToSource(
                                    {Capture.MaxWidth, Capture.MaxHeight, Capture.Fps, Capture.Kbps},
                                    static_cast<unsigned>(Screen.Bounds.Width),
                                    static_cast<unsigned>(Screen.Bounds.Height));
                                Capture.MaxWidth = Fitted.Width;
                                Capture.MaxHeight = Fitted.Height;
                            }
                        }
                        else
                        {
                            throw Denied(Rejection::VirtualDisplay);
                        }
                    }
                }
                else if (Options.TestHdr)
                {
                    Screen.Hdr = true;
                }
                if (Screen.Bounds.Width < 64 || Screen.Bounds.Height < 64)
                    throw std::runtime_error("capture monitor unavailable");
                Session->Info.SourceWidth = static_cast<unsigned>(Screen.Bounds.Width);
                Session->Info.SourceHeight = static_cast<unsigned>(Screen.Bounds.Height);
                Session->Info.SourceRefresh = Screen.Refresh;
                Session->Info.SourceHdr = Screen.Hdr;
                if ((!Extended || Capture.VirtualDisplay) && Screen.Refresh >= 15 &&
                    Capture.Fps > Screen.Refresh)
                {
                    Capture.Fps = Screen.Refresh;
                }
                if (const auto Issue = CheckVideoSource(Capture, Screen))
                    throw Denied(*Issue);
                if (Capture.Color == VideoColor::Hdr10 && (!Request.HdrSink || !Screen.Hdr))
                {
                    if (NativeDirect)
                        Capture.Color = VideoColor::Sdr;
                    else if (!Request.HdrSink)
                        throw Denied(Rejection::Hdr);
                }
                if (!Extended && Av1)
                {
                    for (const auto& Candidate : EightK)
                    {
                        if (Candidate.Fps <= Request.Quality.Fps && Candidate.Fps <= Screen.Refresh)
                            Capture.Fps = Candidate.Fps;
                    }
                }
                Capture.Color = Capture.Color != VideoColor::Sdr && Screen.Hdr && Request.HdrSink
                    ? VideoColor::Hdr10
                    : VideoColor::Sdr;
                const bool ToneMapped = Screen.Hdr && Capture.Color == VideoColor::Sdr;
                Capture = FitVideoConfigToSource(Capture, Session->Info.SourceWidth,
                    Session->Info.SourceHeight, Screen.Refresh);
                const auto EncoderLimit = NativeDirect
                    ? std::max(VideoBitrateLimit(Capture), 500000u)
                    : VideoBitrateLimit(Capture);
                Capture.Kbps = std::min(Capture.Kbps, EncoderLimit);
                const bool ShareAudio =
                    Workspace && Request.Audio && Options.ShareAudio && media::SupportsSystemAudio(true);
                const bool DirectAudio = Options.ShareAudio;
                const bool GatherEarly = !ShareAudio && !Capture.NetworkKbps;
                Session->Info.AudioShared = NativeDirect ? DirectAudio : ShareAudio;
                if (Options.TestPattern && Options.TestRejectVideoStart &&
                    Options.TestRejectVideoStart(Capture))
                {
                    throw std::runtime_error("test fixture could not start the requested video format");
                }
                if (NativeDirect && Request.Route == MediaRoute::Lan && !Options.TestPattern)
                {
                    DirectHost = std::make_unique<media::MobileDirectHost>(media::MobileDirectOptions{
                        Local,
                        Screen.Monitor,
                        Capture,
                        Screen.Hdr,
                        Screen.SdrWhiteNits,
                        [Permit = Session->Permit](Input Event) { Permit->Handle(Event); },
                        PreferHevc,
                        DirectAudio,
                        [this, WeakWire = std::weak_ptr<ControlChannel>(Wire)]
                        {
                            asio::post(Io,
                                [WeakWire]
                                {
                                    if (auto Channel = WeakWire.lock())
                                        Channel->Close();
                                });
                        },
                        [Session](std::span<const std::uint8_t> VoiceFrame)
                        {
                            if (!Session->VoiceRouter)
                                Session->VoiceRouter = std::make_unique<VoiceOutputRouter>();
                            Session->VoiceRouter->PushEncodedFrame(VoiceFrame);
                        },
                    });
                    const auto Backend = DirectHost->BackendName();
                    const auto DirectCodec = DirectHost->CodecName();
                    const bool DirectHdrActive = DirectHost->IsHdr10();
                    if (!DirectHdrActive && Capture.Color == VideoColor::Hdr10)
                        Capture.Color = VideoColor::Sdr;
                    const bool DirectToneMapped = Screen.Hdr && !DirectHdrActive;
                    // MakeAccepted 的 H.264 码率字段为 uint16（<=50000），高码率真实值通过 DirectOffer JSON 下发。
                    const auto WireKbps = std::min(Capture.Kbps, MaxVideoKbps);
                    Accepted Accepted{Capture.MaxWidth, Capture.MaxHeight, Capture.Fps, WireKbps,
                        RandomDigest(), Backend, EncoderLimit, Capture.Color, DirectToneMapped,
                        false, DirectAudio, 0, {}, false};
                    Session->MediaResume = Accepted.Resume;
                    Session->Info.Encoder = Backend;
                    Session->Info.TargetKbps = Capture.Kbps;
                    Session->Info.TargetFps = Accepted.Fps;
                    Session->Info.EncoderLimitKbps = EncoderLimit;
                    Session->Info.Color = Capture.Color;
                    Session->Info.ToneMapped = DirectToneMapped;
                    co_await Wire->Write(Kind::Accepted, MakeAccepted(Accepted, Capture.Codec), WireWait);
                    std::string DisplaysJson = "[";
                    const auto ActiveList = ActiveDisplays();
                    for (std::size_t I = 0; I < ActiveList.size(); ++I)
                    {
                        if (I > 0)
                            DisplaysJson += ",";
                        const auto& D = ActiveList[I];
                        DisplaysJson += "{\"id\":" + std::to_string(D.Id) +
                            ",\"width\":" + std::to_string(D.Bounds.Width) +
                            ",\"height\":" + std::to_string(D.Bounds.Height) +
                            ",\"refresh\":" + std::to_string(D.Refresh) +
                            ",\"primary\":" + (D.Primary ? "true" : "false") +
                            ",\"virtual\":" + (D.IsVirtual ? "true" : "false") + "}";
                    }
                    DisplaysJson += "]";
                    const std::string DirectOffer = std::string("{\"native\":true,\"host\":\"") + Local.Str() +
                        "\",\"port\":" + std::to_string(DirectHost->Port()) +
                        ",\"udpPort\":" + std::to_string(DirectHost->UdpPort()) + ",\"key\":\"" +
                        DirectHost->KeyBase64() + "\",\"width\":" + std::to_string(Capture.MaxWidth) +
                        ",\"height\":" + std::to_string(Capture.MaxHeight) +
                        ",\"fps\":" + std::to_string(Capture.Fps) + ",\"kbps\":" + std::to_string(Capture.Kbps) +
                        ",\"codec\":\"" + DirectCodec + "\",\"audio\":" + (DirectAudio ? "true" : "false") +
                        ",\"hdr\":" + (DirectHdrActive ? "true" : "false") +
                        ",\"hdrSupported\":" + (PhysicalHostHdr ? "true" : "false") +
                        ",\"extendSecondScreen\":" + ((ExtendSecondScreen && VirtualScreen) ? "true" : "false") +
                        ",\"activeDisplay\":" + std::to_string(Screen.Id) + ",\"displays\":" + DisplaysJson + "}";
                    co_await Wire->Write(Kind::Offer, ToBytes(DirectOffer), WireWait);
                    auto Answer = co_await Wire->Read(SetupWait);
                    if (Answer.Kind != Kind::Answer)
                        throw ProtocolError("expected native mobile answer");
                    Session->Permit->Enable(Screen.Bounds);
                    const auto ConnectUntil = Clock::now() + 6s;
                    while (!DirectHost->Connected() && !DirectHost->Failed() && Wire->Open() &&
                        !Session->Stopped && Clock::now() < ConnectUntil)
                    {
                        co_await Pause(5ms);
                    }
                    if (!DirectHost->Connected() || DirectHost->Failed())
                        throw std::runtime_error("native mobile media socket failed to connect");
                    MediaResume.reset();
                    Session->Ready = true;
                    ControlSession.ChangingScreen = 0;
                    SetPhase(Session, Phase::Streaming);
                    auto Stamp = Clock::now();
                    std::uint64_t PrevFrames = 0;
                    std::uint64_t PrevBytes = 0;
                    while (Wire->Open() && !Closing && !Session->Stopped && !DirectHost->Failed())
                    {
                        auto Control = co_await Wire->Read(WireWait);
                        if (Session->Stopped || DirectHost->Failed())
                            break;
                        if (Control.Kind == Kind::Close && Control.Body.empty())
                        {
                            AllowRetry = false;
                            break;
                        }
                        if (Session->SecureDesktop)
                        {
                            (void)RefreshCaptureDisplay(Screen, Options.TestHdr);
                        }
                        else if (!UserDesktopActive() || !RefreshCaptureDisplay(Screen, Options.TestHdr))
                        {
                            AllowRetry = false;
                            Session->Permit->Disable();
                            Privacy_.EndSession();
                            Status = "the desktop was locked or the primary monitor changed";
                            co_await Wire->Write(Kind::Close, {}, 1s);
                            break;
                        }
                        if (Control.Kind == Kind::PrivacyControl && Control.Body.size() == 1)
                        {
                            const bool EnablePrivacy = (Control.Body[0] & 0x01u) != 0;
                            const bool LockOnDisconnect = (Control.Body[0] & 0x02u) != 0;
                            const auto PrivacyResult = Privacy_.Apply(EnablePrivacy, LockOnDisconnect);
                            Bytes Reply{static_cast<std::uint8_t>(PrivacyResult.BlankDisplayActive ? 1 : 0),
                                static_cast<std::uint8_t>(PrivacyResult.LockOnDisconnect ? 1 : 0)};
                            co_await Wire->Write(Kind::PrivacyReply, std::move(Reply), WireWait);
                            continue;
                        }
                        if (Control.Kind == Kind::SelectDisplay && Control.Body.size() == 2)
                        {
                            const auto WantedId = ReadDisplayId(Control.Body);
                            const auto List = ActiveDisplays();
                            const auto Match = std::ranges::find(List, WantedId, &DisplayInfo::Id);
                            if (Match != List.end() && Match->Monitor != 0 && Match->Bounds.Width >= 64 &&
                                Match->Bounds.Height >= 64)
                            {
                                Screen = *Match;
                                const unsigned NewW = static_cast<unsigned>(Screen.Bounds.Width) & ~1u;
                                const unsigned NewH = static_cast<unsigned>(Screen.Bounds.Height) & ~1u;
                                Capture.MaxWidth = NewW;
                                Capture.MaxHeight = NewH;
                                Session->Info.Display = Screen.Id;
                                Session->Info.SourceWidth = NewW;
                                Session->Info.SourceHeight = NewH;
                                Session->Info.SourceRefresh = Screen.Refresh;
                                Session->Permit->Enable(Screen.Bounds);
                                DirectHost->SwitchMonitor(Screen.Monitor, NewW, NewH, Screen.Id);
                                Update();
                            }
                            continue;
                        }
                        if (Control.Kind == Kind::ScreenScaleGet || Control.Kind == Kind::ScreenScaleSet)
                        {
                            Bytes ScaleReply;
                            if (Options.AllowScreenScaling &&
                                Session->Info.Origin != ConnectionOrigin::Assistance)
                            {
                                const bool Applied = Control.Kind == Kind::ScreenScaleGet
                                    ? Control.Body.empty()
                                    : ScreenMode.Scale(Screen, ReadDisplayId(Control.Body));
                                if (Applied)
                                {
                                    if (const auto Scales = ScreenMode.Scales(Screen))
                                        ScaleReply = MakeScreenScales(*Scales);
                                    Session->Info.ScreenModeChanged = ScreenMode.Changed();
                                }
                            }
                            co_await Wire->Write(Kind::ScreenScaleReply, std::move(ScaleReply), WireWait);
                            continue;
                        }
                        if (Control.Kind == Kind::Ping && Control.Body.empty())
                        {
                            const auto Now = Clock::now();
                            const auto Elapsed = std::chrono::duration<double>(Now - Stamp).count();
                            const auto CurFrames = DirectHost->Frames();
                            const auto CurBytes = DirectHost->BytesSent();
                            if (Elapsed >= 1.0)
                            {
                                Session->Info.Video.Width = Capture.MaxWidth;
                                Session->Info.Video.Height = Capture.MaxHeight;
                                Session->Info.Video.Frames = CurFrames;
                                Session->Info.SendFps = static_cast<double>(CurFrames - PrevFrames) / Elapsed;
                                Session->Info.BitrateKbps =
                                    static_cast<double>(CurBytes - PrevBytes) / Elapsed * 0.008;
                                const auto InputState = Session->Permit->ReadStatus();
                                Session->Info.InputBlocked = InputState.Blocked;
                                Session->Info.InputCovered = InputState.Covered;
                                Session->Info.InputPaused = InputState.Paused;
                                Session->Info.InputIntegrityBlocked = InputState.IntegrityBlocked;
                                Session->Info.ManagedReceiverInput = Options.ManagedReceiver;
                                Session->Info.InputMoves = InputState.Moves;
                                Session->Info.InputButtons = InputState.Buttons;
                                PrevFrames = CurFrames;
                                PrevBytes = CurBytes;
                                Stamp = Now;
                                Update();
                            }
                            Bytes Pong(16, 0);
                            co_await Wire->Write(Kind::Pong, std::move(Pong), WireWait);
                            continue;
                        }
                    }
                    Session->Permit->Disable();
                    Privacy_.EndSession();
                    AllowRetry = false;
                }
                else
                {
                auto Ice = co_await IceConfig(Request.Route, Bridge, Local, *Session);
                std::optional<Digest> DirectKey;
                if (Request.Route == MediaRoute::Lan && !Options.TestPattern &&
                    PeerPorts == media::LanPorts::Application && Wire->NativeSession())
                {
                    DirectKey = RandomDigest();
                }
                media::Options HostSetup{true, Capture, Local, Remote, nullptr, Screen.Monitor,
                    Options.TestPattern,
                    [Permit = Session->Permit](Input Event) { Permit->Handle(Event); },
                    [Permit = Session->Permit] { Permit->Release(); }, Ice, EncoderLimit, Extended, false,
                    Screen.Hdr, Screen.SdrWhiteNits, ShareAudio, false, false, Options.TestPatternFps,
                    false, false, PeerPorts};
                if (DirectKey)
                    HostSetup.DirectLanKey = *DirectKey;
                Endpoint = co_await StartDisplayCapture(std::move(HostSetup), Session, Screen.IsVirtual, GatherEarly);
                const auto Backend = Endpoint->ReadStats().Backend;
                Accepted Accepted{Capture.MaxWidth, Capture.MaxHeight, Capture.Fps, Capture.Kbps,
                    RandomDigest(), Backend, EncoderLimit, Capture.Color, ToneMapped,
                    Workspace && Request.Clipboard && HasClipboard(), ShareAudio,
                    Modes.empty() ? 0 : Screen.Id, std::move(Modes),
                    Workspace && Request.Files && Options.FileTransfer};
                Session->MediaResume = Accepted.Resume;
                Session->Info.Encoder = Backend;
                Session->Info.TargetKbps = Accepted.Kbps;
                Session->Info.TargetFps = Accepted.Fps;
                Session->Info.EncoderLimitKbps = EncoderLimit;
                Session->Info.Color = Capture.Color;
                Session->Info.ToneMapped = ToneMapped;
                Session->Info.ClipboardSupported = Accepted.Clipboard;
                Session->Info.ClipboardAllowed = Accepted.Clipboard && ControlSession.ClipboardAllowed;
                Session->RichClipboardSupported =
                    Accepted.Clipboard && Options.ClipboardOwner != nullptr && !Options.TestReadClipboard;
                if (Session->RichClipboardSupported)
                {
                    Session->LastClipboardSeq = ClipboardSequence();
                }
                Session->Info.Display = Accepted.Display;
                Session->Info.Displays = Accepted.Displays;
                co_await Wire->Write(Workspace ? Kind::AcceptedWorkspace
                        : Extended             ? Kind::AcceptedAdvanced
                        : Av1                  ? Kind::AcceptedAv1
                                               : Kind::Accepted,
                    Extended ? MakeAdvancedAccepted(Accepted, Capture.Codec, Workspace)
                             : MakeAccepted(Accepted, Capture.Codec),
                    WireWait);
                if (!GatherEarly)
                    Endpoint->Offer();
                auto Offer = co_await LocalSdp(*Endpoint, Wire, *Session, Local);
                if (DirectKey)
                {
                    if (const auto DirectPort = Endpoint->DirectLanLocalPort())
                    {
                        Offer += std::string(DirectVideoOfferPrefix) + std::to_string(*DirectPort) + ":" +
                            Hex(*DirectKey) + "\r\n";
                    }
                }
                const bool LiveVideo = Extended && Endpoint->CanChangeVideoFormat();
                const bool ScreenModesSupported =
                    Wire->NativeSession() && Workspace && Request.ListDisplays && !Options.TestPattern;
                if (Session->Info.SasAvailable)
                {
                    Offer += SasAttribute;
                }
                if (Session->RichClipboardSupported)
                {
                    Offer += RichClipboardAttribute;
                }
                if (Wire->NativeSession())
                {
                    Offer += FastInputAttribute;
                }
                // Leave the existing suffix order intact for peers that do not parse this capability.
                if (Workspace && Wire->ExtendedSession())
                    Offer += InputPermissionAttribute;
                if (ScreenModesSupported)
                {
                    Offer += ScreenModesAttribute;
                    Offer += ScreenScalesAttribute;
                }
                // Keep the suffix order used by existing viewers.
                if (Workspace && Request.ListDisplays)
                    Offer += DisplayRestartAttribute;
                if (Workspace)
                {
                    Offer += InputStatusAttribute;
                    Offer += CaptureStatsAttribute;
                }
                if (Extended)
                {
                    Offer += ManagedDisplayAttribute;
                    Offer += media::SupportsAv1Video(true, 1280, 720) ? HostAv1Available : HostAv1Unavailable;
                }
                Offer += RelativePointerAttribute;
                if (Extended)
                    Offer += VideoProbeAttribute;
                if (LiveVideo)
                    Offer += LiveVideoAttribute;
                co_await Wire->Write(Kind::Offer, ToBytes(Offer), WireWait);
                auto Answer = co_await Wire->Read(SetupWait);
                if (Grant && Answer.Kind == Kind::Restart && Answer.Body.empty())
                    throw RestartVideo{};
                if (Extended && Answer.Kind == Kind::VideoSwitch && Answer.Body.empty())
                    throw SwitchVideo{};
                if (Answer.Kind != Kind::Answer)
                    throw ProtocolError("expected WebRTC answer");
                auto AnswerSdp = String(Answer.Body);
                if (const auto PeerDirectPort = StripDirectVideoAnswer(AnswerSdp))
                    Endpoint->SetDirectLanPeer(Address{Remote, *PeerDirectPort});
                const bool CaptureStats = StripSdpSuffix(AnswerSdp, CaptureStatsAttribute, Workspace);
                const bool InputStatus = StripSdpSuffix(AnswerSdp, InputStatusAttribute, Workspace);
                const bool DisplayRestart =
                    StripSdpSuffix(AnswerSdp, DisplayRestartAttribute, Workspace && Request.ListDisplays);
                const bool InputPermission =
                    StripSdpSuffix(AnswerSdp, InputPermissionAttribute, InputStatus && Wire->ExtendedSession());
                const std::size_t TotalCount = CaptureStats ? 6 : Extended ? 4 : 2;
                // Authorization is already complete. The viewer may send its first click as soon as SCTP opens.
                Session->Permit->Enable(Screen.Bounds);
                Endpoint->SetRemote(AnswerSdp);
                co_await WaitForMedia(*Endpoint, Wire, false);
                MediaResume.reset();
                Session->Ready = true;
                ControlSession.ChangingScreen = 0;
                if (Accepted.Files)
                {
                    Session->Files = CreateFileLink();
                    PaceFiles(*Session);
                }
                SetPhase(Session, Phase::Streaming);
                auto Stamp = Clock::now();
                auto Previous = Endpoint->ReadStats();
                Clock::time_point LastVideoChange{};
                std::optional<Clock::time_point> MediaInterruption;
                auto NextDisplayVerify = Clock::now() + 2s;
                while (Wire->Open() && !Closing && !Session->Stopped)
                {
                    auto Control = co_await Wire->Read(WireWait);
                    if (Session->Stopped)
                        break;
                    if ((Control.Kind == Kind::Close || Control.Kind == Kind::Restart ||
                            (Extended && Control.Kind == Kind::VideoSwitch)) &&
                        Control.Body.empty())
                    {
                        Restart = Control.Kind == Kind::Restart;
                        SwitchOnWire = Control.Kind == Kind::VideoSwitch;
                        AllowRetry = Restart || SwitchOnWire;
                        break;
                    }
                    if (!Endpoint)
                        throw ProtocolError("expected video restart after updating displays");
                    if (Options.TestInterface && Options.TestLinkLost && Options.TestLinkLost())
                    {
                        throw std::runtime_error("local test stopped the control connection");
                    }
                    if (!Options.TestPattern && !Session->SecureDesktop)
                    {
                        const auto VerifyNow = Clock::now();
                        const bool NeedDisplayRefresh = VerifyNow >= NextDisplayVerify;
                        if (NeedDisplayRefresh)
                            NextDisplayVerify = VerifyNow + 2s;
                        if (!UserDesktopActive() ||
                            (NeedDisplayRefresh && !RefreshCaptureDisplay(Screen, Options.TestHdr)))
                        {
                            AllowRetry = false;
                            Session->Permit->Disable();
                            Privacy_.EndSession();
                            Status = "the desktop was locked or the primary monitor changed";
                            co_await Wire->Write(Kind::Close, {}, 1s);
                            break;
                        }
                    }
                    Endpoint->Poll();
                    if (!Endpoint->Connected() || !Endpoint->DataReady())
                    {
                        if (!MediaInterruption)
                        {
                            MediaInterruption = Clock::now();
                            Session->Permit->Disable();
            Privacy_.EndSession();
                            Status = MediaInterrupted;
                            Update();
                        }
                        else if (Clock::now() - *MediaInterruption >= HostMediaRecoveryWait)
                        {
                            throw std::runtime_error(std::string(MediaRecoveryTimeout));
                        }
                    }
                    else if (MediaInterruption)
                    {
                        MediaInterruption.reset();
                        Session->Permit->Enable(Screen.Bounds);
                        if (Status == MediaInterrupted)
                            Status.clear();
                        Update();
                    }
                    if (Control.Kind == Kind::ClipboardRead || Control.Kind == Kind::ClipboardWrite)
                    {
                        co_await HandleClipboard(*Session, Control);
                        continue;
                    }
                    if (Control.Kind == Kind::ClipboardPoll)
                    {
                        co_await HandleRichClipboardPoll(*Session, Control);
                        continue;
                    }
                    if (Control.Kind == Kind::ClipboardMeta)
                    {
                        co_await HandleRichClipboardMeta(*Session, Control);
                        continue;
                    }
                    if (Control.Kind == Kind::PrivacyControl && Control.Body.size() == 1)
                    {
                        const bool EnablePrivacy = (Control.Body[0] & 0x01u) != 0;
                        const bool LockOnDisconnect = (Control.Body[0] & 0x02u) != 0;
                        const auto PrivacyResult = Privacy_.Apply(EnablePrivacy, LockOnDisconnect);
                        Bytes Reply{static_cast<std::uint8_t>(PrivacyResult.BlankDisplayActive ? 1 : 0),
                            static_cast<std::uint8_t>(PrivacyResult.LockOnDisconnect ? 1 : 0)};
                        co_await Wire->Write(Kind::PrivacyReply, std::move(Reply), WireWait);
                        continue;
                    }
                    if (Control.Kind == Kind::FastInputOffer && Control.Body.empty() && Wire->NativeSession())
                    {
                        Bytes Reply;
                        try
                        {
                            if (!Session->FastInputRecv)
                            {
                                Session->FastInputRecv = std::make_unique<media::FastInputReceiver>(
                                    AsyncRuntime::Shared().IoContext(), Local,
                                    [Permit = Session->Permit](Input Event, std::uint16_t DisplayId)
                                    {
                                        Permit->HandleForDisplay(Event, DisplayId);
                                    },
                                    Request.Route != MediaRoute::Lan);
                            }
                            const auto Info = Session->FastInputRecv->OfferInfo();
                            Reply.resize(24);
                            Reply[0] = static_cast<std::uint8_t>(Info.LocalPort >> 8);
                            Reply[1] = static_cast<std::uint8_t>(Info.LocalPort & 0xFFu);
                            for (std::size_t I = 0; I < 8; ++I)
                            {
                                Reply[2 + I] = static_cast<std::uint8_t>((Info.Key0 >> (56 - I * 8)) & 0xFFu);
                                Reply[10 + I] = static_cast<std::uint8_t>((Info.Key1 >> (56 - I * 8)) & 0xFFu);
                            }
                            Reply[18] = static_cast<std::uint8_t>((Info.PublicIp.Value >> 24) & 0xFFu);
                            Reply[19] = static_cast<std::uint8_t>((Info.PublicIp.Value >> 16) & 0xFFu);
                            Reply[20] = static_cast<std::uint8_t>((Info.PublicIp.Value >> 8) & 0xFFu);
                            Reply[21] = static_cast<std::uint8_t>(Info.PublicIp.Value & 0xFFu);
                            Reply[22] = static_cast<std::uint8_t>(Info.PublicPort >> 8);
                            Reply[23] = static_cast<std::uint8_t>(Info.PublicPort & 0xFFu);
                        }
                        catch (const std::exception&)
                        {
                            Reply.clear();
                        }
                        co_await Wire->Write(Kind::FastInputOffer, std::move(Reply), WireWait);
                        continue;
                    }
                    if (Control.Kind == Kind::FastInputReady && Control.Body.size() == 8 && Session->FastInputRecv)
                    {
                        const std::uint16_t ClientPort =
                            static_cast<std::uint16_t>((std::uint16_t{Control.Body[0]} << 8) | Control.Body[1]);
                        const IPv4 ClientPublicIp{(std::uint32_t{Control.Body[2]} << 24) |
                            (std::uint32_t{Control.Body[3]} << 16) | (std::uint32_t{Control.Body[4]} << 8) |
                            Control.Body[5]};
                        const std::uint16_t ClientPublicPort =
                            static_cast<std::uint16_t>((std::uint16_t{Control.Body[6]} << 8) | Control.Body[7]);
                        std::vector<Address> Targets;
                        if (ClientPort != 0 && Remote.Value != 0)
                            Targets.push_back(Address{Remote, ClientPort});
                        if (ClientPublicPort != 0 && ClientPublicIp.Value != 0)
                            Targets.push_back(Address{ClientPublicIp, ClientPublicPort});
                        Session->FastInputRecv->PunchToClient(std::move(Targets));
                        co_await Wire->Write(Kind::Pong, {}, WireWait);
                        continue;
                    }
                    if (Control.Kind == Kind::DisplayStreamRate && Control.Body.size() == 4)
                    {
                        const unsigned DisplayId =
                            (unsigned{Control.Body[0]} << 8) | Control.Body[1];
                        const unsigned TargetFps =
                            (unsigned{Control.Body[2]} << 8) | Control.Body[3];
                        if (DisplayId == 0 || DisplayId == Screen.Id)
                        {
                            if (Endpoint)
                                Endpoint->SetThrottleFps(TargetFps);
                        }
                        else if (auto Found = Streams.find(DisplayId); Found != Streams.end() && Found->second.Endpoint)
                        {
                            Found->second.Endpoint->SetThrottleFps(TargetFps);
                        }
                        co_await Wire->Write(Kind::Pong, {}, WireWait);
                        continue;
                    }
                    if (Control.Kind == Kind::VoiceUplink && !Control.Body.empty())
                    {
                        if (!Session->VoiceRouter)
                        {
                            Session->VoiceRouter = std::make_unique<VoiceOutputRouter>();
                        }
                        Session->VoiceRouter->PushEncodedFrame(Control.Body);
                        if (Session->Info.VoiceOutputDevice.empty())
                            Session->Info.VoiceOutputDevice = Session->VoiceRouter->ActiveOutput().DeviceName;
                        continue;
                    }
                    if (Control.Kind == Kind::SendSas && Control.Body.empty() && Session->Info.SasAvailable)
                    {
                        const auto Now = Clock::now();
                        if (!LocalInteraction && (Session->LastSas == Clock::time_point{} ||
                            Now - Session->LastSas >= 2s))
                        {
                            Session->LastSas = Now;
                            Options.SendSas();
                        }
                        continue;
                    }
                    if (Control.Kind == Kind::DisplayControl && Workspace && Request.ListDisplays)
                    {
                        const auto Command = ReadDisplayCommand(Control.Body);
                        if (Command.Action != DisplayAction::List)
                            Session->SuppressDisplayChangeUntil = Clock::now() + 4s;
                        if (Command.Action != DisplayAction::List && Options.AllowVirtualDisplay)
                        {
                            for (auto& [Id, Stream] : Streams)
                            {
                                Session->Permit->RemoveDisplay(Id);
                                co_await CloseEndpoint(Stream.Endpoint, static_cast<bool>(Bridge));
                            }
                            Streams.clear();
                        }
                        auto Inventory = co_await HandleDisplayCommand(*Session, Lease, ControlSession.PrimaryVirtual,
                            Command, DisplayRestart, Endpoint, Bridge);
                        if (Command.Action != DisplayAction::List)
                            Session->SuppressDisplayChangeUntil = Clock::now() + 2s;
                        if (!Wire->Open() || Session->Stopped || Closing)
                            break;
                        if (Session->UpdatingDisplay && !Options.TestPattern)
                        {
                            // 若当前观看的扩展虚拟屏刚被移除或主屏接管刚切回，刷新 Screen 到物理主屏，避免误判“显示器变化”而断开会话
                            if (!RefreshCaptureDisplay(Screen, Options.TestHdr))
                                Screen = ReadDisplayInfo();
                            Session->Display = Screen;
                            if (!UserDesktopActive() || !Screen.Id)
                            {
                                AllowRetry = false;
                                Status = "the desktop was locked or the primary monitor changed";
                                co_await Wire->Write(Kind::Close, {}, 1s);
                                break;
                            }
                        }
                        else if (!Options.TestPattern && Command.Action != DisplayAction::List)
                        {
                            // 并行挂载/卸载扩展虚拟屏后，Windows 会重新分配物理屏 HMONITOR 句柄；
                            // 立即刷新 Screen 句柄并同步给采集端与 Session->Display，防止异步 WM_DISPLAYCHANGE 误判主屏变化而拆断会话！
                            const auto PrevMonitor = Screen.Monitor;
                            if (!RefreshCaptureDisplay(Screen, Options.TestHdr))
                            {
                                const auto FreshList = SessionDisplays(Lease);
                                const auto Match = std::ranges::find(FreshList, Screen.Id, &DisplayInfo::Id);
                                if (Match != FreshList.end())
                                    Screen = *Match;
                            }
                            Session->Display = Screen;
                            if (Endpoint && Screen.Monitor && Screen.Monitor != PrevMonitor)
                            {
                                (void)Endpoint->SwitchMonitor(Screen.Monitor,
                                    static_cast<unsigned>(Screen.Bounds.Width),
                                    static_cast<unsigned>(Screen.Bounds.Height));
                            }
                        }
                        if (!Wire->ExtendedSession() && Inventory.Status > DisplayStatus::AlreadyCreated)
                            Inventory.Status = DisplayStatus::DriverMissing;
                        const auto ReplyKind = Session->UpdatingDisplay ? Kind::DisplayControlRestart
                                                                        : Kind::DisplayControlReply;
                        co_await Wire->Write(ReplyKind, MakeDisplayInventory(Inventory), WireWait);
                        continue;
                    }
                    if (Control.Kind == Kind::SelectDisplay && Control.Body.size() == 2 && Workspace &&
                        Request.ListDisplays)
                    {
                        // 零重连 <20ms 无感切屏：原位热切换 DXGI 采集句柄并注入单帧 IDR，不拆 WebRTC/NVENC/解码器
                        const auto WantedId = ReadDisplayId(Control.Body);
                        const auto List = SessionDisplays(Lease);
                        const auto Match = std::ranges::find(List, WantedId, &DisplayInfo::Id);
                        Bytes HotReply;
                        if (!Options.TestPattern && Endpoint && Match != List.end() && Match->Monitor != 0 &&
                            Match->Bounds.Width >= 64 && Match->Bounds.Height >= 64 &&
                            Match->Hdr == Screen.Hdr &&
                            Endpoint->SwitchMonitor(Match->Monitor,
                                static_cast<unsigned>(Match->Bounds.Width),
                                static_cast<unsigned>(Match->Bounds.Height)))
                        {
                            Screen = *Match;
                            const unsigned NewW = static_cast<unsigned>(Screen.Bounds.Width) & ~1u;
                            const unsigned NewH = static_cast<unsigned>(Screen.Bounds.Height) & ~1u;
                            Capture.MaxWidth = NewW;
                            Capture.MaxHeight = NewH;
                            Session->Display = Screen;
                            Session->Info.Display = Screen.Id;
                            Session->Info.SourceWidth = NewW;
                            Session->Info.SourceHeight = NewH;
                            Session->Info.SourceRefresh = Screen.Refresh;
                            Session->Permit->Enable(Screen.Bounds);
                            HotReply = SourceReply(Screen, true);
                            Update();
                        }
                        co_await Wire->Write(Kind::SourceInfoReply, std::move(HotReply), WireWait);
                        continue;
                    }
                    if (ScreenModesSupported && Control.Kind == Kind::ScreenModes &&
                        (Control.Body.empty() || Control.Body.size() == 2))
                    {
                        Bytes Reply;
                        if (Options.AllowScreenModes && Session->Info.Origin != ConnectionOrigin::Assistance)
                        {
                            const unsigned TargetId =
                                Control.Body.size() == 2 ? ReadDisplayId(Control.Body) : 0u;
                            DisplayInfo TargetDisp = Screen;
                            bool TargetFound = (TargetId == 0 || TargetId == Screen.Id);
                            if (!TargetFound)
                            {
                                const auto List = SessionDisplays(Lease);
                                if (const auto It = std::ranges::find(List, TargetId, &DisplayInfo::Id);
                                    It != List.end())
                                {
                                    TargetDisp = *It;
                                    TargetFound = true;
                                }
                            }
                            if (TargetFound)
                            {
                                auto Modes = ScreenMode.Modes(TargetDisp);
                                if (Modes.Original.Width)
                                {
                                    // 主机支持 SudoVDA 虚拟屏时，将全部常用高分/超宽/16:10 分辨率完整呈现到「其他分辨率」列表
                                    if (Options.AllowVirtualDisplay &&
                                        (ControlSession.PrimaryVirtual || Lease.Extension || VirtualDisplayAvailable()))
                                    {
                                        static constexpr std::array<ScreenSize, 16> VirtualCatalog{{
                                            {3840, 2160}, {3440, 1440}, {2880, 1800}, {2560, 1600},
                                            {2560, 1440}, {2560, 1080}, {2304, 1440}, {2048, 1152},
                                            {1920, 1200}, {1920, 1080}, {1680, 1050}, {1600, 900},
                                            {1440, 900}, {1366, 768}, {1280, 800}, {1280, 720},
                                        }};
                                        for (const auto Candidate : VirtualCatalog)
                                        {
                                            if (std::ranges::find(Modes.Sizes, Candidate) == Modes.Sizes.end())
                                                Modes.Sizes.push_back(Candidate);
                                        }
                                    }
                                    Reply = MakeScreenModes(Modes);
                                }
                            }
                        }
                        co_await Wire->Write(Kind::ScreenModesReply, std::move(Reply), WireWait);
                        continue;
                    }
                    if ((ScreenModesSupported ||
                            (!Options.TestPattern && PeerPorts == media::LanPorts::SystemAssigned)) &&
                        (Control.Kind == Kind::ScreenScaleGet || Control.Kind == Kind::ScreenScaleSet))
                    {
                        Bytes ScaleReply;
                        if (Options.AllowScreenScaling &&
                            Session->Info.Origin != ConnectionOrigin::Assistance)
                        {
                            unsigned TargetId = 0;
                            unsigned Percent = 0;
                            bool ValidBody = false;
                            if (Control.Kind == Kind::ScreenScaleGet)
                            {
                                ValidBody = Control.Body.empty() || Control.Body.size() == 2;
                                if (Control.Body.size() == 2)
                                    TargetId = ReadDisplayId(Control.Body);
                            }
                            else
                            {
                                ValidBody = Control.Body.size() == 2 || Control.Body.size() == 4;
                                if (ValidBody)
                                {
                                    Percent = ReadDisplayId(std::span<const std::uint8_t>(Control.Body).first(2));
                                    if (Control.Body.size() == 4)
                                        TargetId = ReadDisplayId(std::span<const std::uint8_t>(Control.Body).subspan(2, 2));
                                }
                            }
                            DisplayInfo TargetDisp = Screen;
                            bool TargetFound = ValidBody && (TargetId == 0 || TargetId == Screen.Id);
                            if (ValidBody && !TargetFound)
                            {
                                const auto List = SessionDisplays(Lease);
                                if (const auto It = std::ranges::find(List, TargetId, &DisplayInfo::Id);
                                    It != List.end())
                                {
                                    TargetDisp = *It;
                                    TargetFound = true;
                                }
                            }
                            if (TargetFound)
                            {
                                const bool Applied = Control.Kind == Kind::ScreenScaleGet
                                    ? true
                                    : ScreenMode.Scale(TargetDisp, Percent);
                                if (Applied)
                                {
                                    if (const auto Scales = ScreenMode.Scales(TargetDisp))
                                        ScaleReply = MakeScreenScales(*Scales);
                                    Session->Info.ScreenModeChanged = ScreenMode.Changed();
                                }
                            }
                        }
                        co_await Wire->Write(Kind::ScreenScaleReply, std::move(ScaleReply), WireWait);
                        continue;
                    }
                    if (ScreenModesSupported && Control.Kind == Kind::ScreenModeSet && DisplayRestart &&
                        (Control.Body.size() == 4 || Control.Body.size() == 6))
                    {
                        const auto Size = ReadScreenSize(std::span<const std::uint8_t>(Control.Body).first(4));
                        const unsigned TargetId = Control.Body.size() == 6
                            ? ReadDisplayId(std::span<const std::uint8_t>(Control.Body).subspan(4, 2))
                            : 0u;
                        if (TargetId != 0 && TargetId != Screen.Id)
                        {
                            // 独立窗口 / 并行副屏分辨率切换：绝不中断主桌面（Desktop 1）串流，仅原地调整该副屏！
                            const auto List = SessionDisplays(Lease);
                            const auto Match = std::ranges::find(List, TargetId, &DisplayInfo::Id);
                            if (!Options.AllowScreenModes ||
                                Session->Info.Origin == ConnectionOrigin::Assistance ||
                                Match == List.end())
                            {
                                co_await Wire->Write(Kind::ScreenModesReply, {}, WireWait);
                                continue;
                            }
                            const auto TargetDisp = *Match;
                            const bool IsOwnedExt = Lease.Extension && Lease.Id == TargetId;
                            ScreenSize Desired = Size;
                            if (!Desired.Width && IsOwnedExt)
                            {
                                // 「跟随被控屏幕」：恢复为被控物理主屏原生分辨率
                                const auto PrimaryPhys = ReadDisplayInfo();
                                const auto RefBounds = PrimaryPhys.Bounds.Width >= 640 ? PrimaryPhys.Bounds : Screen.Bounds;
                                Desired.Width = static_cast<unsigned>(RefBounds.Width) & ~1u;
                                Desired.Height = static_cast<unsigned>(RefBounds.Height) & ~1u;
                            }
                            const auto TargetModes = ScreenMode.Modes(TargetDisp);
                            const bool DirectSupported = !Desired.Width ||
                                std::ranges::find(TargetModes.Sizes, Desired) != TargetModes.Sizes.end();
                            const bool ValidVirtualSize = Desired.Width >= 320u && Desired.Height >= 180u &&
                                Desired.Width <= 7680u && Desired.Height <= 4320u;
                            if (!DirectSupported && !(IsOwnedExt && Options.AllowVirtualDisplay && ValidVirtualSize))
                            {
                                co_await Wire->Write(Kind::ScreenModesReply, {}, WireWait);
                                continue;
                            }
                            Session->SuppressDisplayChangeUntil = Clock::now() + 4s;
                            if (auto SIt = Streams.find(TargetId); SIt != Streams.end())
                            {
                                Session->Permit->RemoveDisplay(TargetId);
                                co_await CloseEndpoint(SIt->second.Endpoint, static_cast<bool>(Bridge));
                                Streams.erase(SIt);
                            }
                            bool Ok = false;
                            if (DirectSupported && ScreenMode.Apply(TargetDisp, Desired))
                            {
                                Ok = true;
                            }
                            else if (IsOwnedExt && Options.AllowVirtualDisplay && ValidVirtualSize)
                            {
                                try
                                {
                                    (void)Lease.Extension->Remove();
                                    const auto RmDeadline = Clock::now() + 2s;
                                    while (Lease.Extension->IsPresent() && Wire->Open() && !Session->Stopped &&
                                        Clock::now() < RmDeadline)
                                        co_await Pause(40ms);
                                    Lease = {};
                                    co_await Pause(80ms);
                                    const unsigned TargetHz = std::clamp(
                                        std::max({Session->Info.Requested.Fps, Capture.Fps, Screen.Refresh}),
                                        60u, 240u);
                                    VideoConfig VdMode{Desired.Width & ~1u, Desired.Height & ~1u, TargetHz};
                                    auto Ext = std::make_unique<VirtualDisplay>(VdMode);
                                    const auto Until = Clock::now() + 5s;
                                    std::optional<DisplayInfo> Created;
                                    while (!Created && Wire->Open() && !Session->Stopped && Clock::now() < Until)
                                    {
                                        Created = Ext->Ready();
                                        if (!Created)
                                            co_await Pause(50ms);
                                    }
                                    if (Created)
                                    {
                                        Lease.Id = Created->Id;
                                        Lease.Extension = std::move(Ext);
                                        Ok = true;
                                    }
                                }
                                catch (const std::exception&)
                                {
                                    Lease = {};
                                }
                            }
                            // 虚拟副屏变更后刷新主桌面 HMONITOR，确保 Desktop 1 零中断、零断连
                            if (!Options.TestPattern)
                            {
                                const auto PrevMon = Screen.Monitor;
                                if (!RefreshCaptureDisplay(Screen, Options.TestHdr))
                                {
                                    const auto Fresh = SessionDisplays(Lease);
                                    if (const auto P = std::ranges::find(Fresh, Screen.Id, &DisplayInfo::Id);
                                        P != Fresh.end())
                                        Screen = *P;
                                }
                                Session->Display = Screen;
                                if (Endpoint && Screen.Monitor && Screen.Monitor != PrevMon)
                                {
                                    (void)Endpoint->SwitchMonitor(Screen.Monitor,
                                        static_cast<unsigned>(Screen.Bounds.Width),
                                        static_cast<unsigned>(Screen.Bounds.Height));
                                }
                            }
                            Session->SuppressDisplayChangeUntil = Clock::now() + 2s;
                            if (!Ok)
                            {
                                co_await Wire->Write(Kind::ScreenModesReply, {}, WireWait);
                                continue;
                            }
                            DisplayInventory Inv;
                            Inv.Status = DisplayStatus::Available;
                            Inv.OwnedId = Lease.Id;
                            for (const auto& D : SessionDisplays(Lease))
                                Inv.Modes.push_back(D.Mode());
                            Session->Info.Displays = Inv.Modes;
                            Session->Info.ScreenModeChanged = ScreenMode.Changed();
                            Update();
                            co_await Wire->Write(Kind::DisplayControlReply, MakeDisplayInventory(Inv), WireWait);
                            continue;
                        }
                        const auto Modes = ScreenMode.Modes(Screen);
                        const bool PhysicalSupports = Size.Width && !ControlSession.PrimaryVirtual &&
                            std::ranges::find(Modes.Sizes, Size) != Modes.Sizes.end();
                        const bool ValidVirtualSize = Size.Width >= 320u && Size.Height >= 180u &&
                            Size.Width <= 7680u && Size.Height <= 4320u;
                        const bool CanUseVirtualTakeover = Options.AllowVirtualDisplay && ValidVirtualSize &&
                            (ControlSession.PrimaryVirtual || Lease.Extension || VirtualDisplayAvailable());
                        if (!Options.AllowScreenModes ||
                            Session->Info.Origin == ConnectionOrigin::Assistance ||
                            (Size.Width && !PhysicalSupports && !CanUseVirtualTakeover))
                        {
                            co_await Wire->Write(Kind::ScreenModesReply, {}, WireWait);
                            continue;
                        }
                        Session->UpdatingDisplay = true;
                        Session->Permit->Disable();
                        Privacy_.EndSession();
                        for (auto& [Id, Stream] : Streams)
                            co_await CloseEndpoint(Stream.Endpoint, static_cast<bool>(Bridge));
                        Streams.clear();
                        co_await CloseMedia(Endpoint, Bridge);
                        if (!Wire->Open() || Session->Stopped || Closing)
                            break;
                        Bytes Reply;
                        if (!Size.Width)
                        {
                            // 跟随被控屏幕：若当前为主屏接管虚拟屏，先原子恢复物理显示器拓扑；否则恢复物理屏原始分辨率
                            if (ControlSession.PrimaryVirtual)
                            {
                                ControlSession.PrimaryVirtual.reset();
                                co_await Pause(200ms);
                                Screen = ReadDisplayInfo();
                                ControlSession.ChangingScreen = Screen.Id;
                                Session->Info.ScreenModeChanged = ScreenMode.Changed();
                                if (Screen.Id)
                                    Reply = SourceReply(Screen, true);
                            }
                            else if (ScreenMode.Apply(Screen, Size))
                            {
                                ControlSession.ChangingScreen = Screen.Id;
                                Session->Info.ScreenModeChanged = ScreenMode.Changed();
                                const auto Current = ActiveDisplays();
                                const auto Changed = std::ranges::find(Current, Screen.Id, &DisplayInfo::Id);
                                if (Changed != Current.end())
                                    Reply = SourceReply(*Changed, true);
                            }
                        }
                        else if (PhysicalSupports && ScreenMode.Apply(Screen, Size))
                        {
                            ControlSession.ChangingScreen = Screen.Id;
                            Session->Info.ScreenModeChanged = ScreenMode.Changed();
                            const auto Current = ActiveDisplays();
                            const auto Changed = std::ranges::find(Current, Screen.Id, &DisplayInfo::Id);
                            if (Changed != Current.end())
                                Reply = SourceReply(*Changed, true);
                        }
                        else if (CanUseVirtualTakeover)
                        {
                            // 物理屏不支持所选/主控端分辨率时，按主控端分辨率创建 PrimaryTakeover 主屏接管虚拟屏：
                            // 被控实体屏息屏让出桌面，所有窗口与任务栏无缝移至主控窗口显示，断开或还原时自动恢复实体屏。
                            try
                            {
                                if (Lease.Extension)
                                {
                                    (void)Lease.Extension->Remove();
                                    Lease = {};
                                    co_await Pause(120ms);
                                }
                                ControlSession.PrimaryVirtual.reset();
                                co_await Pause(120ms);
                                const unsigned TargetHz = std::clamp(
                                    std::max({Session->Info.Requested.Fps, Capture.Fps, Screen.Refresh}),
                                    60u, 240u);
                                VideoConfig VdMode{Size.Width & ~1u, Size.Height & ~1u, TargetHz};
                                auto Taken = std::make_unique<VirtualDisplay>(
                                    VdMode, VirtualDisplayRole::PrimaryTakeover);
                                const auto Until = Clock::now() + 5s;
                                std::optional<DisplayInfo> ReadyDisp;
                                while (!ReadyDisp && Wire->Open() && !Session->Stopped && Clock::now() < Until)
                                {
                                    ReadyDisp = Taken->Ready();
                                    if (!ReadyDisp)
                                        co_await Pause(50ms);
                                }
                                if (ReadyDisp)
                                {
                                    ControlSession.PrimaryVirtual = std::move(Taken);
                                    Screen = *ReadyDisp;
                                    ControlSession.ChangingScreen = Screen.Id;
                                    Session->Info.ScreenModeChanged = true;
                                    Reply = SourceReply(Screen, true);
                                }
                            }
                            catch (const std::exception&)
                            {
                                ControlSession.PrimaryVirtual.reset();
                                Screen = ReadDisplayInfo();
                            }
                        }
                        co_await Wire->Write(Kind::ScreenModeRestart, std::move(Reply), WireWait);
                        continue;
                    }
                    if (Control.Kind == Kind::SourceInfo && Wire->NativeSession())
                    {
                        Bytes Reply;
                        if (Control.Body.empty())
                            Reply = SourceReply(Screen, true);
                        else if (Request.ListDisplays)
                        {
                            const auto Displays = SessionDisplays(Lease);
                            const auto Target =
                                std::ranges::find(Displays, ReadDisplayId(Control.Body), &DisplayInfo::Id);
                            if (Target != Displays.end())
                                Reply = SourceReply(*Target, true);
                        }
                        co_await Wire->Write(Kind::SourceInfoReply, std::move(Reply), WireWait);
                        continue;
                    }
                    if (Wire->NativeSession() && Request.ListDisplays &&
                        Control.Kind == Kind::DisplayStreamOpen)
                    {
                        co_await HostDisplayStream(Session, Lease, ReadAdvancedConnect(Control.Body, true),
                            Local, Remote, Ice, Streams);
                        continue;
                    }
                    if (Wire->NativeSession() && Request.ListDisplays &&
                        Control.Kind == Kind::DisplayStreamClose)
                    {
                        const auto Id = ReadDisplayId(Control.Body);
                        if (const auto Stream = Streams.find(Id); Stream != Streams.end())
                        {
                            Session->Permit->RemoveDisplay(Id);
                            co_await CloseEndpoint(Stream->second.Endpoint, static_cast<bool>(Bridge));
                            Streams.erase(Stream);
                        }
                        continue;
                    }
                    for (auto Stream = Streams.begin(); Stream != Streams.end();)
                    {
                        bool Available = Options.TestPattern ||
                            RefreshCaptureDisplay(Stream->second.Display, Options.TestHdr);
                        try
                        {
                            if (Available)
                                Stream->second.Endpoint->Poll();
                        }
                        catch (const std::exception&)
                        {
                            Available = false;
                        }
                        if (Available)
                            ++Stream;
                        else
                        {
                            Session->Permit->RemoveDisplay(Stream->first);
                            co_await CloseEndpoint(Stream->second.Endpoint, static_cast<bool>(Bridge));
                            Stream = Streams.erase(Stream);
                        }
                    }
                    if (Control.Kind == Kind::VideoFormat && LiveVideo)
                    {
                        auto Format = ReadVideoFormat(Control.Body, Capture.Codec);
                        auto Requested = Capture;
                        Requested.MaxWidth = Format.Width;
                        Requested.MaxHeight = Format.Height;
                        Requested.Fps = Format.Fps;
                        if (CheckVideoSource(Requested, Screen) ||
                            (Screen.IsVirtual && Requested.Fps > Screen.Refresh + 2u))
                        {
                            // 若当前虚拟屏刷新率低于主控端新请求的帧率，返回空应答触发平滑重建以按新刷新率升级虚拟屏。
                            co_await Wire->Write(Kind::VideoFormatReply, {}, WireWait);
                            continue;
                        }
                        const auto Delay = std::chrono::ceil<std::chrono::milliseconds>(
                            LastVideoChange + 500ms - Clock::now());
                        if (Delay > 0ms)
                            co_await Pause(Delay);
                        if (!Wire->Open() || Session->Stopped || Closing)
                            break;
                        LastVideoChange = Clock::now();
                        Session->Info.Requested.Fps = Requested.Fps;
                        Format =
                            FitStreamToSource(Format, Session->Info.SourceWidth, Session->Info.SourceHeight);
                        if (Screen.Refresh >= 15)
                            Format.Fps = std::min(Format.Fps, Screen.Refresh);
                        Format.Kbps = std::min(Format.Kbps, EncoderLimit);
                        Bytes Reply;
                        if (Format.Width >= 64 && Format.Height >= 64 && Endpoint->ChangeVideoFormat(Format))
                        {
                            Session->Info.TargetFps = Format.Fps;
                            Session->Info.TargetKbps = Format.Kbps;
                            Reply = MakeVideoFormat(Format, Capture.Codec);
                            Update();
                        }
                        co_await Wire->Write(Kind::VideoFormatReply, std::move(Reply), WireWait);
                        continue;
                    }
                    if (Control.Kind == Kind::VideoProbe && Extended)
                    {
                        const auto Probe = ReadAdvancedConnect(Control.Body,
                            !Control.Body.empty() && Control.Body.front() == 2 && Workspace);
                        if (Probe.Resume || Probe.Route != Request.Route || Probe.Audio || Probe.Clipboard ||
                            Probe.Files)
                            throw ProtocolError("invalid video capability request");
                        const auto& Proposed = Probe.Quality;
                        auto Source = Screen;
                        std::optional<Rejection> Issue;
                        if (Probe.Display && Probe.Display != Screen.Id)
                        {
                            const auto Available = SessionDisplays(Lease);
                            const auto Target = std::ranges::find(Available, Probe.Display, &DisplayInfo::Id);
                            if (Target == Available.end())
                                Issue = Rejection::Monitor;
                            else
                                Source = *Target;
                        }
                        if (!Issue && !Proposed.VirtualDisplay)
                            Issue = CheckVideoSource(Proposed, Source);
                        if (Proposed.VirtualDisplay &&
                            (!Options.AllowVirtualDisplay || !VirtualDisplayAvailable()))
                        {
                            Issue = Rejection::VirtualDisplay;
                        }
                        else if (!Issue)
                        {
                            const auto Candidate = Proposed.VirtualDisplay
                                ? Proposed
                                : FitVideoConfigToSource(Proposed, static_cast<unsigned>(Source.Bounds.Width),
                                      static_cast<unsigned>(Source.Bounds.Height), Source.Refresh);
                            if (!media::SupportsVideoFormat(true, Candidate, Options.PreferUnifiedNvenc) &&
                                !media::SupportsVideoFormat(true, Candidate))
                                Issue = Rejection::Codec;
                        }
                        Bytes Reply;
                        if (Issue)
                            Reply.push_back(static_cast<std::uint8_t>(*Issue));
                        co_await Wire->Write(Kind::VideoProbeReply, std::move(Reply), WireWait);
                        continue;
                    }
                    if (Control.Kind != Kind::Ping || !Control.Body.empty())
                        throw ProtocolError("unexpected control message");
                    const auto Stats = Endpoint->ReadStats();
                    const auto Now = Clock::now();
                    if (Now - Stamp >= MinimumStatsInterval)
                    {
                        const auto Seconds = std::chrono::duration<double>(Now - Stamp).count();
                        const double WindowSendFps =
                            static_cast<double>(Stats.Frames - Previous.Frames) / Seconds;
                        Session->Info.SendFps = (Stats.Frames > Previous.Frames && Stats.ActiveFps > 0.5)
                            ? std::max(WindowSendFps, Stats.ActiveFps)
                            : WindowSendFps;
                        Session->Info.Capture.Fps =
                            static_cast<double>(Stats.CaptureFrames - Previous.CaptureFrames) / Seconds;
                        Session->Info.BitrateKbps =
                            static_cast<double>(Stats.RtpBytes - Previous.RtpBytes) / Seconds * 0.008;
                        Previous = Stats;
                        Stamp = Now;
                    }
                    Session->Info.Capture.Width = Stats.CaptureWidth;
                    Session->Info.Capture.Height = Stats.CaptureHeight;
                    Session->Info.Capture.Frames = Stats.CaptureFrames;
                    Session->Info.Video = Stats;
                    Session->Info.TargetKbps = Stats.TargetKbps;
                    Session->Info.AvailableKbps = Stats.AvailableKbps;
                    PaceFiles(*Session);
                    const auto InputState = Session->Permit->ReadStatus();
                    Session->Info.InputBlocked = InputState.Blocked;
                    Session->Info.InputCovered = InputState.Covered;
                    Session->Info.InputPaused = InputState.Paused;
                    Session->Info.InputIntegrityBlocked = InputState.IntegrityBlocked;
                    Session->Info.ManagedReceiverInput = Options.ManagedReceiver;
                    Session->Info.InputMoves = InputState.Moves;
                    Session->Info.InputButtons = InputState.Buttons;
                    Update();
                    auto Reply = Totals(Stats, TotalCount);
                    if (Accepted.Files)
                        Reply.push_back(
                            Session->Files && Session->Files->Progress().Phase == FilePhase::Queued ? 1 : 0);
                    if (InputStatus)
                    {
                        unsigned Flags = (InputState.Covered ? 1u : 0u) | (InputState.Paused ? 2u : 0u) |
                            (InputState.Blocked ? 4u : 0u);
                        if (InputPermission)
                        {
                            if (InputState.IntegrityBlocked)
                                Flags |= InputIntegrityBlockedFlag;
                            if (Options.ManagedReceiver)
                                Flags |= ManagedReceiverInputFlag;
                        }
                        Reply.push_back(
                            static_cast<std::uint8_t>(Wire->ExtendedSession() ? Flags : Flags & 1u));
                    }
                    co_await Wire->Write(Kind::Pong, std::move(Reply), WireWait);
                }
                }
            }
            catch (const SwitchVideo&)
            {
                SwitchOnWire = true;
            }
            catch (const RestartVideo&)
            {
                Restart = true;
            }
            catch (const Denied& Error)
            {
                Status = Error.what();
                SetupFailure = Error.Reason;
                AllowRetry = false;
            }
            catch (const ProtocolError& Error)
            {
                Status = Error.what();
                AllowRetry = false;
            }
            catch (const media::Av1EncoderOpenError& Error)
            {
                if (!Session->Stopped)
                    Status = Error.what();
                if (!Session->Ready)
                    SetupFailure = Rejection::Codec;
            }
            catch (const std::exception& Error)
            {
                if (!Session->Stopped)
                    Status = Error.what();
                if (!Session->Ready)
                    SetupFailure = Rejection::Unavailable;
                if (Bridge && Bridge->CertificateRejected())
                {
                    Status = "the TURN TLS certificate is invalid or changed";
                    SetupFailure = Rejection::RelayCertificate;
                    AllowRetry = false;
                }
                else if (Bridge && Bridge->DialFailure() != ProxyFailure::None)
                {
                    Status = ProxyFailureText(Bridge->DialFailure());
                    AllowRetry = false;
                }
            }
            Session->Permit->Disable();
            Privacy_.EndSession();
            if (SetupFailure && Active == Session && !Session->Stopped)
                Update();
            if (Session->Revoked && Wire->Open())
            {
                co_await Reject(Wire, Rejection::Untrusted);
            }
            else if (Session->Stopped && Session->Ready && Wire->Open() && !Closing)
            {
                try
                {
                    co_await Wire->Write(Kind::Close, {}, 1s);
                }
                catch (const std::exception&)
                {
                    Wire->Close();
                }
            }
            StopFiles(*Session);
            if (Session->PortLease)
                Session->PortLease->Close();
            for (auto& [Id, Stream] : Streams)
                co_await CloseEndpoint(Stream.Endpoint, static_cast<bool>(Bridge));
            Streams.clear();
            if (DirectHost)
            {
                DirectHost->Close();
                DirectHost.reset();
            }
            co_await CloseMedia(Endpoint, Bridge);
            VirtualScreen.reset();
            if (!Session->Ready && SetupFailure && ControlSession.ChangingScreen)
                (void)ScreenMode.Restore(std::exchange(ControlSession.ChangingScreen, 0u));
            if ((SwitchOnWire || Restart) && !Session->Stopped && Session->Info.ClipboardSupported)
                ControlSession.ClipboardAllowed = Session->Info.ClipboardAllowed;
            if (!Grant && Session->MediaResume && AllowRetry && !Session->Stopped &&
                Trust.Find(Fingerprint) && ListenInterface)
            {
                MediaResume = Resume{Fingerprint, *Session->MediaResume, Clock::now() + RecoverWait + 5s, Tool};
            }
            if (SetupFailure && Wire->Open())
                co_await Reject(Wire, *SetupFailure);
            if (Active == Session)
                Active.reset();
            Update();
            co_return Session->Stopped ? HostResult::Closed
                : SwitchOnWire         ? HostResult::Switching
                : Restart              ? HostResult::Restart
                : SetupFailure         ? HostResult::Retry
                                       : HostResult::Closed;
        }

        void BeginAddPeer(std::variant<PairCode, std::string> Request)
        {
            if (PairingClient || Active)
                throw std::runtime_error("another operation is in progress");
            Status.clear();
            PairedDevice.clear();
            PairingClient = std::make_shared<ControlChannel>(Io.get_executor(), Client, false);
            Update();
            asio::co_spawn(Io, AddPeer(PairingClient, std::move(Request)), asio::detached);
        }

        asio::awaitable<void> AddPeer(std::shared_ptr<ControlChannel> Wire,
            std::variant<PairCode, std::string> Request)
        {
            PrepareVideo(false);
            std::optional<std::chrono::sys_seconds> Deadline;
            const auto ReceiptsPath = DiagnosticPath.parent_path() / L"pair-receipts.bin";
            Digest Receipt{};
            bool Connected = false;
            const auto CheckCurrent = [&]
            {
                if (PairingCancelled || Closing)
                    throw ProtocolError("pairing cancelled");
            };
            try
            {
                CheckCurrent();
                const auto* LongCode = std::get_if<PairCode>(&Request);
                PairCode Adding{};
                if (LongCode)
                {
                    Adding = *LongCode;
                }
                else
                {
                    if (!UsingHub())
                        throw ProtocolError(
                            "configure a self-hosted service to use an eight-digit pairing code");
                    const auto Address = HubAddress();
                    const auto Pin = *Options.Internet.HubCertificate;
                    auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
                    Wire->AttachHub(Link);
                    co_await Link->Open(HubInterface({}), Address, Pin, WireWait, OutboundProxy());
                    CheckCurrent();
                    const auto Target =
                        co_await Link->RedeemPairCode(std::move(std::get<std::string>(Request)), SetupWait);
                    Adding = PairCode{Address, Target.Fingerprint, Target.Token, Pin};
                }
                CheckCurrent();
                Deadline = PairTokenDeadline(Adding.Token);
                if (Adding.Fingerprint == DeviceIdentity.Fingerprint)
                    throw ProtocolError("pairing with the local device is unavailable");
                if (!SHA256(Adding.Token.data(), Adding.Token.size(), Receipt.data()))
                    throw ProtocolError("pairing code verification unavailable");
                if (PairReceipts.empty())
                {
                    try
                    {
                        PairReceipts = LoadUserSettings(ReceiptsPath);
                    }
                    catch (const std::exception&)
                    {
                    }
                    if (PairReceipts.size() > 32 * Receipt.size() || PairReceipts.size() % Receipt.size())
                        PairReceipts.clear();
                }
                for (std::size_t I = 0; I < PairReceipts.size(); I += Receipt.size())
                {
                    if (std::equal(Receipt.begin(), Receipt.end(), PairReceipts.begin() + I))
                        throw ProtocolError("pairing code already used");
                }
                if (Adding.HubCertificate)
                {
                    if (!UsingHub() || Adding.Address != HubAddress() ||
                        Adding.HubCertificate != Options.Internet.HubCertificate)
                    {
                        throw ProtocolError("pairing code does not match the configured self-hosted service");
                    }
                    if (LongCode)
                        co_await OpenHubTunnel(Wire, {}, "DIAL " + Hex(Adding.Fingerprint) + " pair");
                }
                else
                {
                    if (UsingProxy())
                        throw ProtocolError("proxy mode requires a self-hosted pairing code");
                    const auto Path = Route(Adding.Address.Ip);
                    if ((!Path && !InternetAddress(Adding.Address.Ip)) || Adding.Address.Port != Options.Pair)
                    {
                        throw ProtocolError(
                            "pairing code is outside this local network or Internet mode is disabled");
                    }
                    co_await Wire->Connect(Path ? Path->Address : IPv4{}, Adding.Address, WireWait);
                }
                CheckCurrent();
                co_await Wire->Handshake([Expected = Adding.Fingerprint](const Digest& Got)
                    { return Expected == Got; }, WireWait);
                CheckCurrent();
                Connected = true;
                co_await Wire->Write(Deadline ? Kind::PairNamed : Kind::Pair,
                    MakePairRequest(Name, Adding.Token), WireWait);
                CheckCurrent();
                Status = "waiting for local confirmation on the other device";
                Update();
                auto Reply = co_await Wire->Read(SetupWait);
                CheckCurrent();
                if (Reply.Kind == Kind::Pending)
                {
                    if (!Reply.Body.empty())
                    {
                        const auto PeerName = String(Reply.Body);
                        if (!Deadline || PeerName.size() > 96 || CleanName(PeerName) != PeerName)
                            throw ProtocolError("invalid pairing device name");
                        PairedDevice = PeerName;
                        Status = "waiting for local confirmation: " + PeerName;
                        Update();
                    }
                    if (PairReceipts.size() == 32 * Receipt.size())
                        PairReceipts.erase(PairReceipts.begin(), PairReceipts.begin() + Receipt.size());
                    PairReceipts.insert(PairReceipts.end(), Receipt.begin(), Receipt.end());
                    try
                    {
                        SaveUserSettings(ReceiptsPath, PairReceipts);
                    }
                    catch (const std::exception&)
                    {
                    }
                    Reply = co_await Wire->Read(ConfirmWait + SetupWait);
                }
                CheckReject(Reply);
                CheckCurrent();
                if (Reply.Kind != Kind::Paired)
                    throw ProtocolError("invalid pairing response");
                auto [PeerName, Port] = ReadPaired(Reply.Body);
                if (Port != Options.Control)
                    throw ProtocolError("invalid paired device port");
                PairedDevice = PeerName;
                Remember({Adding.Fingerprint, std::move(PeerName), {Adding.Address.Ip, Port}, false,
                    Adding.HubCertificate});
                Status = "paired";
            }
            catch (const std::exception& Error)
            {
                Status = PairingCancelled      ? "pairing cancelled"
                    : Wire->IdentityRejected() ? "the certificate does not match the pairing code"
                                               : Error.what();
                // The host's monotonic timer is authoritative. Local time only explains a failed attempt.
                if (!PairingCancelled && !Connected && !Wire->IdentityRejected() && Deadline &&
                    *Deadline <= std::chrono::system_clock::now() &&
                    (dynamic_cast<const boost::system::system_error*>(&Error) ||
                        Status == "self-hosted device is offline"))
                {
                    Status = "pairing code passed its advertised deadline";
                }
            }
            Wire->Close();
            PairingClient.reset();
            PairingCancelled = false;
            if (!Closing)
                Update();
        }

        asio::awaitable<DisplayStream> ViewDisplayStream(Session& Main, unsigned Id, void* Window,
            VideoConfig Video, IPv4 Local, IPv4 Remote, const media::IceConfig& Ice,
            std::function<void()> OnFrameActivity = {})
        {
            const auto& Wire = Main.Wire;
            const bool HdrSink = Options.TestHdr ||
                (Window && Video.Color != VideoColor::Sdr &&
                    ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(MonitorFromWindow(
                                        static_cast<HWND>(Window), MONITOR_DEFAULTTONEAREST)))
                        .Hdr);
            Video = VideoForWire(Video);
            Video.NetworkKbps = Main.QualityPolicy.AdaptBitrate
                ? (Video.NetworkKbps ? Video.NetworkKbps : MaxNetworkKbps)
                : 0;
            Video.JitterMs =
                MediaJitter(Video.JitterMs, Ice.Route, Main.Info.LocalQualityPath, Main.QualityPolicy,
                    Video.Chroma);
            const ConnectRequest Request{Video, {}, Ice.Route, HdrSink, false, false, true, Id};
            co_await Wire->Write(Kind::DisplayStreamOpen, MakeAdvancedConnect(Request, true), WireWait);
            const auto Reply = co_await Wire->Read(DisplayCaptureWait + SetupWait + WireWait);
            if (Reply.Kind == Kind::Close)
                throw PeerClosed{};
            CheckReject(Reply);
            if (Reply.Kind != Kind::AcceptedWorkspace)
                throw ProtocolError("invalid additional display response");
            const auto Accepted = ReadAdvancedAccepted(Reply.Body, Video.Codec, true);
            if (Accepted.Display != Id || Accepted.Displays.size() != 1 || Accepted.Clipboard ||
                Accepted.Audio || Accepted.Files || Accepted.Width > Video.MaxWidth ||
                Accepted.Height > Video.MaxHeight || Accepted.Fps > Video.Fps || Accepted.Kbps > Video.Kbps ||
                (Video.NetworkKbps && Accepted.EncoderLimitKbps > Video.NetworkKbps) ||
                (Accepted.Color == VideoColor::Hdr10 && (!HdrSink || Video.Color == VideoColor::Sdr)))
                throw ProtocolError("invalid additional display configuration");
            const auto Offer = co_await Wire->Read(SetupWait);
            if (Offer.Kind != Kind::Offer)
                throw ProtocolError("expected additional display offer");
            auto OfferSdp = String(Offer.Body);
            std::uint16_t DirectHostPort = 0;
            Digest DirectKey{};
            const bool UseDirectVideo = StripDirectVideoOffer(OfferSdp, DirectHostPort, DirectKey);
            Video.MaxWidth = Accepted.Width;
            Video.MaxHeight = Accepted.Height;
            Video.Fps = Accepted.Fps;
            Video.Kbps = Accepted.Kbps;
            Video.Color = Accepted.Color;
            DisplayStream Stream;
            Session Mapping;
            Mapping.Info.Route = Ice.Route;
            std::exception_ptr Failure;
            try
            {
                media::Options ViewSetup{false, Video, Local, Remote, Window, 0, false, {}, {}, Ice,
                    Accepted.EncoderLimitKbps, true, HdrSink};
                if (UseDirectVideo)
                {
                    ViewSetup.DirectLanKey = DirectKey;
                    ViewSetup.DirectLanPeer = Address{Remote, DirectHostPort};
                }
                if (OnFrameActivity)
                    ViewSetup.OnFrameActivity = OnFrameActivity;
                Stream.Endpoint = std::make_unique<media::Endpoint>(std::move(ViewSetup));
                Stream.Endpoint->Start();
                Stream.Endpoint->SetRemote(OfferSdp);
                auto Answer = co_await LocalSdp(*Stream.Endpoint, Wire, Mapping, Local);
                if (const auto LocalDirectPort = Stream.Endpoint->DirectLanLocalPort())
                {
                    Answer += std::string(DirectVideoAnswerPrefix) + std::to_string(*LocalDirectPort) + "\r\n";
                }
                co_await Wire->Write(Kind::Answer, ToBytes(Answer), WireWait);
                co_await WaitForMedia(*Stream.Endpoint, Wire, true);
            }
            catch (const std::exception&)
            {
                Failure = std::current_exception();
            }
            if (Failure)
            {
                if (Wire->Open())
                    co_await Wire->Write(Kind::DisplayStreamClose, MakeDisplayId(Id), WireWait);
                co_await CloseEndpoint(Stream.Endpoint, Ice.Route == MediaRoute::TurnTls);
                std::rethrow_exception(Failure);
            }
            Stream.Lease = std::move(Mapping.PortLease);
            Stream.RenderWindow = Window;
            co_return Stream;
        }

        void ConfirmDisplayStreamClosed(Session& Main, unsigned Id)
        {
            auto& Closed = Main.Info.ClosedDisplayStreams;
            if (std::ranges::find(Closed, Id) == Closed.end())
                Closed.push_back(Id);
        }

        void RemoveClosedDisplayStreams(Session& Main)
        {
            std::erase_if(Main.Info.DisplayStreams,
                [&](const DisplayStreamInfo& Item)
                {
                    if (Main.DisplaySurfaces.contains(Item.Id))
                        return false;
                    ConfirmDisplayStreamClosed(Main, Item.Id);
                    return true;
                });
        }

        asio::awaitable<void> PollDisplayStreams(Session& Main, std::map<unsigned, DisplayStream>& Streams,
            bool Refresh)
        {
            for (auto Stream = Streams.begin(); Stream != Streams.end();)
            {
                const auto Id = Stream->first;
                const auto& Endpoint = Stream->second.Endpoint;
                const auto Info = std::ranges::find(Main.Info.DisplayStreams, Id, &DisplayStreamInfo::Id);
                const auto SurfaceIt = Main.DisplaySurfaces.find(Id);
                const bool SurfaceMissing = SurfaceIt == Main.DisplaySurfaces.end();
                const bool SurfaceChanged = !SurfaceMissing && Stream->second.RenderWindow != SurfaceIt->second;
                bool Close = Refresh || SurfaceMissing || SurfaceChanged;
                if (!Close)
                {
                    try
                    {
                        Endpoint->Poll();
                        if (Endpoint->Connected() && Endpoint->DataReady())
                        {
                            Stream->second.Interrupted.reset();
                            Info->Video = Endpoint->ReadStats();
                        }
                        else
                        {
                            const auto Now = Clock::now();
                            if (!Stream->second.Interrupted)
                                Stream->second.Interrupted = Now;
                            Close = Now - *Stream->second.Interrupted > HostMediaRecoveryWait;
                        }
                    }
                    catch (const std::exception&)
                    {
                        Close = true;
                    }
                    if (Close)
                        Info->Error = "副屏串流中断，可重新连接。";
                }
                if (Close)
                {
                    Info->Video = {};
                    co_await Main.Wire->Write(Kind::DisplayStreamClose, MakeDisplayId(Id), WireWait);
                    co_await CloseEndpoint(Stream->second.Endpoint, Main.Info.Route == MediaRoute::TurnTls);
                    Stream = Streams.erase(Stream);
                }
                else
                    ++Stream;
            }
            RemoveClosedDisplayStreams(Main);
        }

        asio::awaitable<void> ViewPeer(std::shared_ptr<Session> Session, Address Address, VideoConfig Quality,
            void* Window)
        {
            Clock::time_point RetryUntil{};
            bool Fallback = false;
            const auto Origin = Session->Info.Origin;
            const bool LanAccount = Session->LanAccountAuth;
            const bool TrustedLan = Session->TrustedLanAuth;
            const bool WorkspaceRoute = Origin != ConnectionOrigin::Paired && !LanAccount;
            const bool Guest = Origin == ConnectionOrigin::Assistance;
            std::shared_ptr<ControlChannel> CarriedWire;
            Session->Info.ConfiguredVideo = Quality;
            Session->Info.ConfiguredPolicy = Session->QualityPolicy;
            Quality = ViewerQuality(Quality, Session->QualityPolicy, Window);
            const bool FollowSource =
                UsesSourceProfile(Session->QualityPolicy) && !Quality.Software && !Quality.VirtualDisplay;
            bool SourceChecked = false;
            bool StartupAv1 = false;
            std::optional<SourceCapabilities> StartupSource;
            std::optional<std::pair<VideoConfig, QualityPolicy>> Rebuilding;

            struct PreviousVideo
            {
                VideoConfig Quality;
                QualityPolicy Policy;
                unsigned Display;
            };

            std::optional<PreviousVideo> Rollback;
            std::string RestoreReason;
            std::optional<AdaptiveQuality> Adaptation;
            const auto LowerQuality = [&](std::string_view Reason)
            {
                if (Rollback || !RestoreReason.empty() || !Options.AdaptiveFallback || Session->Stopped ||
                    Quality.Software)
                    return false;
                const bool Advanced = Quality.VirtualDisplay || Quality.Codec != VideoCodec::H264 ||
                    Quality.Color != VideoColor::Sdr;
                const auto Budget = Quality.NetworkKbps;
                const auto Bitrate = Quality.Kbps;
                const bool NativeH264 = Quality.Codec == VideoCodec::H264 &&
                    std::uint64_t{Quality.MaxWidth} * Quality.MaxHeight > 1920u * 1080u;
                if (FollowSource && StartupSource && (Advanced || NativeH264))
                {
                    auto Source = *StartupSource;
                    Source.Av1 = false;
                    Source.NativeH264 = Source.NativeH264 && !NativeH264;
                    Quality = ResolveSourceQuality(Session->Info.ConfiguredVideo, Session->QualityPolicy,
                        Source, Session->Info.LocalQualityPath);
                }
                else
                    Quality = Advanced ? AutomaticVideo : Compatible;
                Quality.NetworkKbps = Budget;
                Quality.Kbps = std::min(Quality.Kbps, Bitrate);
                Session->Info.QualityFallback = Reason;
                if (!Rebuilding && !FollowSource)
                    Session->Info.ConfiguredVideo = Quality;
                Adaptation.reset();
                return true;
            };
            const bool Audio = !Guest && Options.ReceiveAudio && media::SupportsSystemAudio(false);
            const bool Clipboard = !Guest && HasClipboard();
            const bool Files = !Guest && Options.FileTransfer;
            bool Workspace = Clipboard || Audio || Options.ListDisplays || Files;
            unsigned SelectedDisplay = 0;
            std::optional<DisplayStatus> DisplayRestartFailure;
            const auto FinishVideoChange = [&](bool Success)
            {
                if (Success && Session->VideoChangeStarted)
                {
                    Session->Info.VideoChangeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now() - *Session->VideoChangeStarted)
                                                      .count();
                }
                Session->VideoChangeStarted.reset();
                Session->Info.VideoTransition.clear();
            };
            Session->Info.AudioMuted = Options.MuteAudio;
            const auto* Trusted = Trust.Find(Session->Peer);
            const bool SavedHub = !WorkspaceRoute && Trusted && Trusted->HubCertificate &&
                Trusted->Address == Address &&
                (Address.Ip == Options.Internet.HubAddress || Address.Ip.IsPublicUnicast());
            if (SavedHub && (!UsingHub() || Trusted->HubCertificate != Options.Internet.HubCertificate))
            {
                Status = "the paired device requires its original self-hosted service";
                if (Active == Session)
                    Active.reset();
                Update();
                co_return;
            }
            const bool HasLan = !WorkspaceRoute && !SavedHub && CanUseRoute(MediaRoute::Lan) &&
                Route(Address.Ip) && !Options.TestInternet;
            const bool Hub = UsingHub();
            std::vector<MediaRoute> Routes;
            if (HasLan)
                Routes.push_back(MediaRoute::Lan);
            if (Hub || (!WorkspaceRoute && !HasLan && InternetAddress(Address.Ip)))
            {
                for (auto Link : {MediaRoute::Internet, MediaRoute::TurnUdp, MediaRoute::TurnTls})
                {
                    if (CanUseRoute(Link, Hub) && (!Options.TestInternet || Link >= Options.TestFirstRoute))
                        Routes.push_back(Link);
                }
            }
            std::size_t RouteIndex = 0;
            if (Routes.empty() || Address.Port != Options.Control)
            {
                Status = "address not on an active LAN interface; Internet mode requires an authorized "
                         "public address";
                if (Active == Session)
                    Active.reset();
                Update();
                co_return;
            }
            while (!Session->Stopped && !Closing)
            {
                bool Retry = false;
                bool AdvanceRoute = false;
                bool SentRestart = false;
                bool SwitchOnWire = false;
                bool KnowsVideoSwitch = false;
                bool ReceivedRejection = false;
                std::optional<Rejection> VideoFailure;
                bool AuthorizationLost = false;
                bool PresentationFailed = false;
                const auto Transport = Routes[RouteIndex];
                const bool Lan = Transport == MediaRoute::Lan;
                const bool ViaHub = !Lan && Hub;
                const bool NextRoute = RouteIndex + 1 < Routes.size();
                const bool Extended = Workspace || Transport != MediaRoute::Lan ||
                    UsesAdvancedVideo(Quality) || Session->QualityPolicy.AdaptBitrate;
                Session->Info.Requested = Quality;
                Session->Info.Capture = {};
                Session->Info.Route = Transport;
                const auto HubIp = HubAddress().Ip;
                Session->Info.LocalQualityPath = Lan ||
                    (Transport == MediaRoute::TurnUdp && ViaHub && !UsingProxy() && HubIp.IsLocalRange() &&
                        (Route(HubIp).has_value() ||
                            std::ranges::any_of(LanInterfaces(),
                                [HubIp](const Interface& Network) { return Network.Address == HubIp; })));
                Session->Info.TurnUdpPort = 0;
                Session->Info.SignalingViaHub = ViaHub;
                Session->Info.Proxied = ViaHub && UsingProxy();
                Session->Info.Generation = ++SessionSequence;
                Session->Info.MappingStatus.clear();
                SetPhase(Session, Phase::Authenticating);
                const bool Reuse = static_cast<bool>(CarriedWire);
                auto Wire = Reuse ? std::exchange(CarriedWire, nullptr)
                                  : std::make_shared<ControlChannel>(Io.get_executor(), Client, false);
                Session->Wire = Wire;
                std::unique_ptr<TurnTlsBridge> Bridge;
                std::unique_ptr<media::Endpoint> Endpoint;
                std::map<unsigned, DisplayStream> Streams;
                auto TelemetryWake = std::make_shared<asio::steady_timer>(Io);
                auto TelemetryAlive = std::make_shared<std::atomic_bool>(true);
                const auto StopTelemetry = [TelemetryWake, TelemetryAlive]() noexcept
                {
                    if (TelemetryAlive->exchange(false, std::memory_order_acq_rel))
                    {
                        try
                        {
                            TelemetryWake->cancel();
                        }
                        catch (...)
                        {
                        }
                    }
                };
                struct TelemetryGuard
                {
                    const decltype(StopTelemetry)& Stop;
                    ~TelemetryGuard() { Stop(); }
                } StopTelemetryOnExit{StopTelemetry};
                auto MakeFrameActivityWake = [Exec = Io.get_executor(), TelemetryWake, TelemetryAlive]()
                    -> std::function<void()>
                {
                    return [Exec, TelemetryWake, TelemetryAlive]() noexcept
                    {
                        if (!TelemetryAlive->load(std::memory_order_acquire))
                            return;
                        asio::post(Exec,
                            [TelemetryWake, TelemetryAlive]() noexcept
                            {
                                if (!TelemetryAlive->load(std::memory_order_acquire))
                                    return;
                                try
                                {
                                    TelemetryWake->cancel();
                                }
                                catch (...)
                                {
                                }
                            });
                    };
                };
                bool Authenticated = false, SessionReply = false;
                const auto AttemptStart = Clock::now();
                const auto Elapsed = [&]
                {
                    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - AttemptStart)
                        .count();
                };
                std::string AccessAuthError;
                try
                {
                    if (Quality.Codec == VideoCodec::Av1 &&
                        !media::SupportsAv1Video(false, Quality.MaxWidth, Quality.MaxHeight))
                    {
                        if (LowerQuality("local AV1 hardware decoder is unavailable"))
                        {
                            if (Reuse)
                                CarriedWire = Wire;
                            Session->Machine.Restart();
                            continue;
                        }
                        throw std::runtime_error("the local AV1 hardware decoder is unavailable");
                    }
                    const auto LocalRoute = Lan ? Route(Address.Ip) : std::nullopt;
                    if (Lan && !LocalRoute)
                        throw std::runtime_error("active LAN interface became unavailable");
                    if (!Reuse)
                    {
                        if (WorkspaceRoute)
                        {
                            if (!Guest && !AccountAuth)
                                throw ProtocolError("sign in to the account service first");
                            const auto Request = Guest
                                ? "REQUEST " + Hex(*Session->AssistanceKey) + ' ' + Hex(Session->Peer)
                                : "DIAL " + Hex(AccountAuth->Access) + ' ' + Hex(Session->Peer);
                            SetPhase(Session, Phase::Confirmation);
                            Session->HubTicket = co_await OpenWorkspaceTunnel(Wire, Request, Session->Peer);
                        }
                        else if (ViaHub)
                            co_await OpenHubTunnel(Wire, {}, "DIAL " + Hex(Session->Peer) + " control");
                        else
                            co_await Wire->Connect(LocalRoute ? LocalRoute->Address : IPv4{}, Address,
                                WireWait);
                        co_await Wire->Handshake([Fingerprint = Session->Peer](const Digest& Got)
                            { return Fingerprint == Got; }, WireWait);
                        if (LanAccount)
                        {
                            if (!AccountLanSecret_)
                            {
                                throw ProtocolError("account credentials unavailable for LAN connection");
                            }
                            const auto Proof = ComputeAccountLanProof(*AccountLanSecret_,
                                DeviceIdentity.Fingerprint, Session->Peer);
                            co_await Wire->Write(Kind::AccountLanAuth,
                                Bytes(Proof.begin(), Proof.end()), WireWait);
                        }
                        ++Session->Info.ControlConnections;
                    }
                    Authenticated = true;
                    Session->Info.SetupMs.Authenticated = Elapsed();
                    if (FollowSource && !SourceChecked && Wire->ExtendedSession() && !Reuse)
                    {
                        SourceChecked = true;
                        co_await Wire->Write(Kind::SourceInfo, {}, WireWait);
                        const auto SourceReply = co_await Wire->Read(WireWait);
                        if (SourceReply.Kind != Kind::SourceInfoReply)
                            throw ProtocolError("invalid source capabilities reply");
                        if (!SourceReply.Body.empty())
                        {
                            const auto Source =
                                ReadSourceCapabilities(SourceReply.Body, Wire->NativeSession());
                            StartupSource = Source;
                            const auto Preferred = ResolveSourceQuality(Quality, Session->QualityPolicy,
                                Source, Session->Info.LocalQualityPath, LocalMonitorRefresh(Window),
                                LocalLinkSpeedKbps(IpOf(Wire->Socket().local_endpoint())));
                            if (Preferred.MaxWidth >= 64 && Preferred.MaxHeight >= 64)
                            {
                                Quality = Preferred;
                                StartupAv1 = Quality.Codec == VideoCodec::Av1;
                                Session->Info.Requested = Quality;
                                if (Quality.MaxWidth != (Source.Width & ~1u) ||
                                    Quality.MaxHeight != (Source.Height & ~1u))
                                    Session->Info.AutomaticAdjustment =
                                        "已按远端屏幕比例使用两端支持的画面尺寸。";
                            }
                        }
                    }
                    const bool Av1 = Quality.Codec == VideoCodec::Av1;
                    auto Selected = VideoForWire(Quality);
                    if (Workspace)
                    {
                        Selected.MaxWidth &= ~1u;
                        Selected.MaxHeight &= ~1u;
                    }
                    Selected.JitterMs = MediaJitter(Selected.JitterMs, Transport,
                        Session->Info.LocalQualityPath, Session->QualityPolicy, Selected.Chroma);
                    Session->Info.MediaBufferMs = Selected.JitterMs;
                    // The wire's nonzero budget enables congestion feedback, including in unlimited mode.
                    Selected.NetworkKbps = Session->QualityPolicy.AdaptBitrate
                        ? (Selected.NetworkKbps ? Selected.NetworkKbps : MaxNetworkKbps)
                        : 0;
                    const bool HdrSink = Options.TestHdr ||
                        (Window && (Quality.Color != VideoColor::Sdr) &&
                            ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(MonitorFromWindow(
                                                static_cast<HWND>(Window), MONITOR_DEFAULTTONEAREST)))
                                .Hdr);
                    const bool ListDisplays = Workspace && Options.ListDisplays && !Selected.VirtualDisplay;
                    const ConnectRequest Request{Selected,
                        WorkspaceRoute ? std::nullopt : Session->MediaResume, Transport, HdrSink,
                        Workspace && Clipboard, Workspace && Audio, ListDisplays,
                        ListDisplays ? SelectedDisplay : 0, Workspace && Files};
                    co_await Wire->Write(Workspace ? Kind::ConnectWorkspace
                            : Extended             ? Kind::ConnectAdvanced
                            : Av1                  ? Kind::ConnectAv1
                                                   : Kind::Connect,
                        Extended ? MakeAdvancedConnect(Request, Workspace) : MakeConnect(Request), WireWait);
                    const auto PrepareWait = SetupWait +
                        (Request.Display   ? DisplayCaptureWait
                                : Extended ? CaptureFrameWait
                                           : 0s);
                    auto Reply = co_await Wire->Read(PrepareWait);
                    if (Reply.Kind == Kind::AccessAuthReply && !Reply.Body.empty() && Reply.Body[0] == 3u)
                    {
                        AccessAuthError = "被控端已临时锁定，暂不允许远控连接。";
                        throw Denied{Rejection::Declined};
                    }
                    if (Reply.Kind == Kind::AccessAuthReply && Reply.Body.size() == 33 && Reply.Body[0] == 1u)
                    {
                        // 被控端启用了独立安全访问密码：使用 Salt+Password 派生密钥并计算 Nonce 的 HMAC-SHA256 应答
                        SHA256_CTX Sha{};
                        SHA256_Init(&Sha);
                        SHA256_Update(&Sha, Reply.Body.data() + 1, 16);
                        SHA256_Update(&Sha, ClientAccessPassword_.data(), ClientAccessPassword_.size());
                        Digest PwHash{};
                        SHA256_Final(PwHash.data(), &Sha);
                        Digest Proof{};
                        unsigned int Len = 0;
                        HMAC(EVP_sha256(), PwHash.data(), static_cast<int>(PwHash.size()),
                            Reply.Body.data() + 17, 16, Proof.data(), &Len);
                        Bytes ProofBytes(Proof.begin(), Proof.end());
                        co_await Wire->Write(Kind::AccessAuth, std::move(ProofBytes), WireWait);
                        auto AuthStatus = co_await Wire->Read(WireWait);
                        if (AuthStatus.Kind != Kind::AccessAuthReply || AuthStatus.Body.empty() ||
                            AuthStatus.Body[0] != 0u)
                        {
                            AccessAuthError = "被控端安全访问密码错误，请重新输入。";
                            throw Denied{Rejection::Untrusted};
                        }
                        Reply = co_await Wire->Read(PrepareWait);
                    }
                    if (Reply.Kind == Kind::Pending && Reply.Body.empty())
                    {
                        SessionReply = true;
                        SetPhase(Session, Phase::Confirmation);
                        Reply = co_await Wire->Read(ConfirmWait + PrepareWait);
                    }
                    ReceivedRejection = Reply.Kind == Kind::Reject;
                    CheckReject(Reply);
                    if (Reply.Kind !=
                        (Workspace         ? Kind::AcceptedWorkspace
                                : Extended ? Kind::AcceptedAdvanced
                                : Av1      ? Kind::AcceptedAv1
                                           : Kind::Accepted))
                    {
                        throw ProtocolError("invalid connection response");
                    }
                    SessionReply = true;
                    const auto Accepted = Extended
                        ? ReadAdvancedAccepted(Reply.Body, Quality.Codec, Workspace)
                        : ReadAccepted(Reply.Body, Quality.Codec);
                    Session->Info.SetupMs.HostReady = Elapsed();
                    if ((Extended || Av1) &&
                        (Accepted.Width > Selected.MaxWidth || Accepted.Height > Selected.MaxHeight ||
                            Accepted.Fps > Selected.Fps || Accepted.Kbps > Selected.Kbps ||
                            (Accepted.Color == VideoColor::Hdr10 &&
                                (!HdrSink || Selected.Color == VideoColor::Sdr)) ||
                            (Selected.NetworkKbps && Accepted.EncoderLimitKbps > Selected.NetworkKbps)))
                    {
                        throw ProtocolError("the negotiated video profile exceeds the requested settings");
                    }
                    if ((Accepted.Clipboard && !Request.Clipboard) || (Accepted.Audio && !Request.Audio) ||
                        (Accepted.Files && !Request.Files))
                    {
                        throw ProtocolError("the peer offered a workspace feature that was not requested");
                    }
                    if ((!Request.ListDisplays && Accepted.Display) ||
                        (Request.Display && Accepted.Display != Request.Display))
                    {
                        throw ProtocolError("unexpected display selection");
                    }
                    if (Extended)
                    {
                        Selected.MaxWidth = Accepted.Width;
                        Selected.MaxHeight = Accepted.Height;
                        Selected.Fps = Accepted.Fps;
                        Selected.Kbps = Accepted.Kbps;
                        Selected.Color = Accepted.Color;
                    }
                    const auto BeginAdaptation = [&]
                    {
                        if (Adaptation ||
                            (!Session->QualityPolicy.AdaptFps && !Session->QualityPolicy.AdaptSize))
                            return;
                        auto Initial = Quality;
                        Initial.MaxWidth = Selected.MaxWidth;
                        Initial.MaxHeight = Selected.MaxHeight;
                        Initial.Fps = Selected.Fps;
                        Initial.Kbps = std::min(Quality.Kbps, Selected.Kbps);
                        Adaptation.emplace(Initial, Session->QualityPolicy);
                    };
                    BeginAdaptation();
                    Session->MediaResume = Accepted.Resume;
                    Session->Info.Encoder = Accepted.Encoder;
                    Session->Info.TargetKbps = Accepted.Kbps;
                    Session->Info.TargetFps = Accepted.Fps;
                    Session->Info.EncoderLimitKbps = Accepted.EncoderLimitKbps;
                    Session->Info.Color = Accepted.Color;
                    Session->Info.ToneMapped = Accepted.ToneMapped;
                    Session->Info.HdrOutput = HdrSink && Accepted.Color == VideoColor::Hdr10;
                    Session->Info.ClipboardSupported = Accepted.Clipboard;
                    Session->Info.AudioShared = Accepted.Audio;
                    Session->Info.Display = Accepted.Display;
                    Session->Info.Displays = Accepted.Displays;
                    const auto Display =
                        std::ranges::find(Accepted.Displays, Accepted.Display, &DisplayMode::Id);
                    Session->Info.SourceWidth =
                        Display == Accepted.Displays.end() ? Accepted.Width : Display->Width;
                    Session->Info.SourceHeight =
                        Display == Accepted.Displays.end() ? Accepted.Height : Display->Height;
                    Session->Info.SourceRefresh = Display == Accepted.Displays.end() ? 0 : Display->Refresh;
                    Session->Info.SourceHdr = Display != Accepted.Displays.end() && Display->Hdr;
                    SetPhase(Session, Phase::Negotiating);
                    auto Local = IpOf(Wire->Socket().local_endpoint());
                    auto Ice = co_await IceConfig(Transport, Bridge, Local, *Session);
                    auto Offer = co_await Wire->Read(SetupWait);
                    ReceivedRejection = Offer.Kind == Kind::Reject;
                    CheckReject(Offer);
                    if (Offer.Kind != Kind::Offer)
                        throw ProtocolError("expected WebRTC offer");
                    auto Sdp = String(Offer.Body);
                    std::uint16_t DirectHostPort = 0;
                    Digest DirectKey{};
                    const bool UseDirectVideo = StripDirectVideoOffer(Sdp, DirectHostPort, DirectKey);
                    media::Options ViewSetup{false, Selected, Local, Address.Ip, Window, 0, false, {}, {},
                        Ice, Accepted.EncoderLimitKbps, Extended, HdrSink, false, 80.f, Accepted.Audio,
                        Session->Info.AudioMuted};
                    ViewSetup.OnFrameActivity = MakeFrameActivityWake();
                    if (UseDirectVideo)
                    {
                        ViewSetup.DirectLanKey = DirectKey;
                        ViewSetup.DirectLanPeer = lr::Address{Address.Ip, DirectHostPort};
                    }
                    Endpoint = std::make_unique<media::Endpoint>(std::move(ViewSetup));
                    Endpoint->Start();
                    Session->Info.SetupMs.ReceiverReady = Elapsed();
                    const auto RemoveAttribute = [&](std::string_view Attribute)
                    {
                        const auto Position = Sdp.find(Attribute);
                        if (Position == std::string::npos)
                            return false;
                        Sdp.erase(Position, Attribute.size());
                        return true;
                    };
                    const bool ScreenModesSupported =
                        Wire->NativeSession() && RemoveAttribute(ScreenModesAttribute);
                    const bool ScreenScalesSupported =
                        Wire->NativeSession() && RemoveAttribute(ScreenScalesAttribute);
                    const bool OffersInputPermission =
                        Wire->ExtendedSession() && RemoveAttribute(InputPermissionAttribute);
                    const bool OffersRichClipboard = RemoveAttribute(RichClipboardAttribute);
                    const bool OffersFastInput = Wire->NativeSession() && RemoveAttribute(FastInputAttribute);
                    Session->Info.SasAvailable = RemoveAttribute(SasAttribute);
                    Session->RichClipboardSupported =
                        Accepted.Clipboard && OffersRichClipboard && Options.ClipboardOwner != nullptr &&
                        !Options.TestReadClipboard;
                    const bool LiveVideo = StripSdpSuffix(Sdp, LiveVideoAttribute, Extended);
                    const bool CanProbeVideo = StripSdpSuffix(Sdp, VideoProbeAttribute, Extended);
                    Session->Info.RelativePointer = StripSdpSuffix(Sdp, RelativePointerAttribute);
                    Session->Info.HostAv1.reset();
                    if (StripSdpSuffix(Sdp, HostAv1Available))
                        Session->Info.HostAv1 = true;
                    else if (StripSdpSuffix(Sdp, HostAv1Unavailable))
                        Session->Info.HostAv1 = false;
                    KnowsVideoSwitch = StripSdpSuffix(Sdp, ManagedDisplayAttribute);
                    Session->Info.ManagedDisplays = KnowsVideoSwitch && ListDisplays;
                    Session->Info.DisplayStreamsSupported =
                        Session->Info.ManagedDisplays && Wire->NativeSession();
                    const bool CaptureStats = StripSdpSuffix(Sdp, CaptureStatsAttribute, Workspace);
                    const bool InputStatus = StripSdpSuffix(Sdp, InputStatusAttribute, Workspace);
                    const bool InputPermission =
                        InputStatus && Wire->ExtendedSession() && OffersInputPermission;
                    const bool DisplayRestart =
                        StripSdpSuffix(Sdp, DisplayRestartAttribute, KnowsVideoSwitch && ListDisplays);
                    const std::size_t TotalCount = CaptureStats ? 6 : Extended ? 4 : 2;
                    Endpoint->SetRemote(Sdp);
                    auto Answer = co_await LocalSdp(*Endpoint, Wire, *Session, Local);
                    if (InputPermission)
                        Answer += InputPermissionAttribute;
                    if (DisplayRestart)
                        Answer += DisplayRestartAttribute;
                    if (InputStatus)
                        Answer += InputStatusAttribute;
                    if (CaptureStats)
                        Answer += CaptureStatsAttribute;
                    if (const auto LocalDirectPort = Endpoint->DirectLanLocalPort())
                    {
                        Answer += std::string(DirectVideoAnswerPrefix) + std::to_string(*LocalDirectPort) + "\r\n";
                    }
                    co_await Wire->Write(Kind::Answer, ToBytes(Answer), WireWait);
                    Session->Info.SetupMs.AnswerSent = Elapsed();
                    co_await WaitForMedia(*Endpoint, Wire, true);
                    Session->Info.TransitionStill.reset();
                    Session->Info.InputCovered = false;
                    Session->Info.InputPaused = false;
                    Session->Info.InputBlocked = false;
                    Session->Info.InputIntegrityBlocked = false;
                    Session->Info.ManagedReceiverInput.reset();
                    if (Rebuilding)
                    {
                        Session->Info.ConfiguredVideo = Rebuilding->first;
                        Session->Info.ConfiguredPolicy = Rebuilding->second;
                        Rebuilding.reset();
                    }
                    if (Rollback || !RestoreReason.empty())
                    {
                        if (!RestoreReason.empty())
                            Session->Info.QualityFallback = RestoreReason;
                        FinishVideoChange(RestoreReason.empty());
                        RestoreReason.clear();
                        Rollback.reset();
                    }
                    Session->Media = Endpoint.get();
                    Session->Ready = true;
                    Session->InputTarget = 0;
                    if (!Session->CaptureCursorVisible)
                        Endpoint->Send({InputKind::CaptureCursor, 0});
                    InputGeneration.store(Session->Info.Generation, std::memory_order_release);
                    if (Accepted.Files)
                    {
                        Session->Files = CreateFileLink();
                        PaceFiles(*Session);
                        asio::co_spawn(Io,
                            ViewFiles(Session, Session->Files, Address, IpOf(Wire->Socket().local_endpoint()),
                                Accepted.Resume),
                            asio::detached);
                    }
                    Session->Info.Video = Endpoint->ReadStats();
                    if (!Session->Info.FirstVideoMs && Session->Info.Video.FirstFrame)
                    {
                        Session->Info.FirstVideoMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            *Session->Info.Video.FirstFrame - Session->Clicked)
                                                         .count();
                    }
                    Status.clear();
                    if (const auto* Known = Trust.Find(Session->Peer);
                        !ViaHub && Known && Known->Address != Address)
                    {
                        try
                        {
                            auto Updated = *Known;
                            Updated.Address = Address;
                            Remember(std::move(Updated));
                        }
                        catch (const std::exception&)
                        {
                            Status = "connected but the updated address could not be saved";
                        }
                    }
                    SetPhase(Session, Phase::Streaming);
                    // 本地高频遥测协程：完全解耦于 Ping/Pong 与剪贴板轮询，新帧突增时 <=50ms 即时刷新 HUD 帧率，
                    // 静默桌面下每 200ms 平滑衰减并刷新码率/输入 RTT/并行副屏统计，绝不再出现点击后帧率延迟或漏更。
                    asio::co_spawn(Io,
                        [this, Session, &Endpoint, &Streams, TelemetryWake, TelemetryAlive]()
                            -> asio::awaitable<void>
                        {
                            auto LocalBytesStamp = Clock::now();
                            std::uint64_t LocalPrevBytes = Endpoint ? Endpoint->ReadStats().RtpBytes : 0;
                            bool WasActiveBurst = false;
                            while (TelemetryAlive->load(std::memory_order_acquire) && !Closing &&
                                !Session->Stopped)
                            {
                                TelemetryWake->expires_after(WasActiveBurst ? 100ms : 200ms);
                                boost::system::error_code WaitEc;
                                co_await TelemetryWake->async_wait(
                                    asio::redirect_error(asio::use_awaitable, WaitEc));
                                if (!TelemetryAlive->load(std::memory_order_acquire) || Closing ||
                                    Session->Stopped || !Endpoint)
                                    co_return;
                                const auto LocalNow = Clock::now();
                                const auto LocalStats = Endpoint->ReadStats();
                                WasActiveBurst = LocalStats.ActiveFps > 15.0;
                                Session->Info.Video = LocalStats;
                                Session->Info.ReceiveFps = LocalStats.ActiveFps;
                                if (LocalStats.RtpBytes < LocalPrevBytes)
                                {
                                    LocalPrevBytes = LocalStats.RtpBytes;
                                    LocalBytesStamp = LocalNow;
                                }
                                else if (const auto DtMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                             LocalNow - LocalBytesStamp);
                                         DtMs >= 250ms)
                                {
                                    const double DtSec =
                                        std::chrono::duration<double>(LocalNow - LocalBytesStamp).count();
                                    Session->Info.BitrateKbps =
                                        static_cast<double>(LocalStats.RtpBytes - LocalPrevBytes) / DtSec * 0.008;
                                    LocalPrevBytes = LocalStats.RtpBytes;
                                    LocalBytesStamp = LocalNow;
                                }
                                if (Session->FastInputSend)
                                {
                                    Session->Info.FastInputActive = Session->FastInputSend->Ready();
                                    Session->Info.InputRttMs = Session->FastInputSend->InputRttMs();
                                }
                                for (auto& Item : Session->Info.DisplayStreams)
                                {
                                    if (const auto It = Streams.find(Item.Id);
                                        It != Streams.end() && It->second.Endpoint)
                                    {
                                        Item.Video = It->second.Endpoint->ReadStats();
                                    }
                                }
                                Update();
                            }
                        },
                        asio::detached);
                    if (Accepted.Clipboard && Options.DefaultClipboardShare)
                    {
                        Session->Info.ClipboardSync = true;
                        Session->LastClipboardSeq = ClipboardSequence();
                        Session->NextRichClipboardPoll = Clock::now();
                        if (!Session->RichClipboardSupported)
                        {
                            Session->ObservedLocal = InspectTextClipboard();
                            Session->ObservedRemote.reset();
                            Session->NextClipboardSample = Clock::now();
                        }
                    }
                    if (Session->Info.ManagedDisplays)
                        Session->NextDisplayCommand = DisplayCommand{};
                    RetryUntil = {};
                    auto& QualityWake = Session->QualityWake.emplace(Io);
                    bool LoadScreenModes = ScreenModesSupported && DisplayRestart;
                    bool LoadScreenScales = ScreenScalesSupported;
                    auto Stamp = Clock::now();
                    auto Previous = Endpoint->ReadStats();
                    std::optional<std::array<std::uint64_t, 6>> PreviousRemote;
                    std::optional<Clock::time_point> MissingRtpSince;
                    double RttFloor = -1;
                    const auto ExchangeFormat =
                        [&](VideoFormat Wanted) -> asio::awaitable<std::optional<VideoFormat>>
                    {
                        Endpoint->AllowVideoFormat(Wanted);
                        co_await Wire->Write(Kind::VideoFormat, MakeVideoFormat(Wanted, Selected.Codec),
                            WireWait);
                        const auto Reply = co_await Wire->Read(WireWait);
                        if (Reply.Kind == Kind::Close)
                            throw PeerClosed{};
                        CheckReject(Reply);
                        if (Reply.Kind != Kind::VideoFormatReply)
                            throw ProtocolError("expected live video format reply");
                        if (Reply.Body.empty())
                            co_return std::nullopt;
                        const auto Applied = ReadVideoFormat(Reply.Body, Selected.Codec);
                        if (Applied.Width > Wanted.Width || Applied.Height > Wanted.Height ||
                            Applied.Fps > Wanted.Fps || Applied.Kbps > Wanted.Kbps)
                            throw ProtocolError("the live video format exceeds the requested settings");
                        co_return Applied;
                    };
                    enum class LiveFormatResult
                    {
                        Rejected,
                        Applied,
                        Restored
                    };
                    const auto ApplyLiveFormat = [&](VideoConfig Next,
                                                     bool /*AdaptBitrate*/) -> asio::awaitable<LiveFormatResult>
                    {
                        if (!LiveVideo || !SameVideoPipeline(Quality, Next))
                            co_return LiveFormatResult::Rejected;
                        const VideoFormat Wanted{Next.MaxWidth & ~1u, Next.MaxHeight & ~1u, Next.Fps,
                            std::min(VideoForWire(Next).Kbps, Accepted.EncoderLimitKbps)};
                        const auto Before = Endpoint->ReadStats().Frames;
                        const auto Reply = co_await ExchangeFormat(Wanted);
                        if (!Reply)
                            co_return LiveFormatResult::Rejected;
                        const auto& Applied = *Reply;
                        const auto ConfirmFrame = [&](const VideoFormat& Format,
                                                      std::uint64_t Frames) -> asio::awaitable<bool>
                        {
                            const auto Deadline = Clock::now() + 2400ms;
                            while (Wire->Open() && !Session->Stopped && Clock::now() < Deadline)
                            {
                                Endpoint->Poll();
                                const auto Stats = Endpoint->ReadStats();
                                if (Stats.Frames > Frames && Stats.Width == Format.Width &&
                                    Stats.Height == Format.Height)
                                    co_return true;
                                co_await Pause(35ms);
                            }
                            co_return false;
                        };
                        const bool SizeChanged =
                            Selected.MaxWidth != Applied.Width || Selected.MaxHeight != Applied.Height;
                        if (SizeChanged && !(co_await ConfirmFrame(Applied, Before)))
                        {
                            if (!Wire->Open() || Session->Stopped)
                                throw std::runtime_error("media format change was interrupted");
                            const VideoFormat Prior{Selected.MaxWidth, Selected.MaxHeight, Selected.Fps,
                                Selected.Kbps};
                            // A frame left over from the previous format cannot prove that the sender resumed it.
                            const auto BeforeRestore = Endpoint->ReadStats().Frames;
                            const auto Returned = co_await ExchangeFormat(Prior);
                            if (!Returned || Returned->Width != Prior.Width ||
                                Returned->Height != Prior.Height || Returned->Fps != Prior.Fps ||
                                Returned->Kbps != Prior.Kbps ||
                                !(co_await ConfirmFrame(Prior, BeforeRestore)))
                            {
                                throw std::runtime_error(FormatRestoreFailure);
                            }
                            co_return LiveFormatResult::Restored;
                        }
                        Selected.MaxWidth = Applied.Width;
                        Selected.MaxHeight = Applied.Height;
                        Selected.Fps = Applied.Fps;
                        Selected.Kbps = Applied.Kbps;
                        Quality = Next;
                        Session->Info.Requested = Next;
                        Session->Info.TargetFps = Applied.Fps;
                        Session->Info.TargetKbps = Applied.Kbps;
                        Session->Info.Video = Endpoint->ReadStats();
                        MissingRtpSince.reset();
                        co_return LiveFormatResult::Applied;
                    };
                    const auto ProbeFormat = [&](const VideoConfig& Next, bool SamePipeline,
                                                 unsigned DisplayId = 0) -> asio::awaitable<std::string>
                    {
                        const bool HasHdrOutput = Options.TestHdr ||
                            (Window &&
                                ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(MonitorFromWindow(
                                                    static_cast<HWND>(Window), MONITOR_DEFAULTTONEAREST)))
                                    .Hdr);
                        if (Next.Color == VideoColor::Hdr10 && !HasHdrOutput)
                            co_return "主控屏尚未启用 HDR。";
                        const auto Target =
                            std::ranges::find(Session->Info.Displays, DisplayId, &DisplayMode::Id);
                        if (DisplayId && Target == Session->Info.Displays.end())
                            co_return "被控显示器已不可用。";
                        const auto Width = DisplayId ? Target->Width : Session->Info.SourceWidth;
                        const auto Height = DisplayId ? Target->Height : Session->Info.SourceHeight;
                        const auto Refresh = DisplayId ? Target->Refresh : Session->Info.SourceRefresh;
                        const auto Candidate = !Next.VirtualDisplay && Width && Height
                            ? FitVideoConfigToSource(Next, Width, Height, Refresh)
                            : Next;
                        if (!media::SupportsVideoFormat(false, Candidate))
                            co_return "主控端不支持这组解码参数。";
                        if (DisplayId && !KnowsVideoSwitch)
                            co_return std::string{};
                        if (!CanProbeVideo)
                        {
                            if (SamePipeline && LiveVideo && Next.Fps <= 60 &&
                                Next.MaxWidth * Next.MaxHeight < 7680u * 4320u)
                                co_return std::string{};
                            co_return "对端版本无法核对这组画质，请升级两端。";
                        }
                        const ConnectRequest Probe{VideoForWire(Next), {}, Transport, HasHdrOutput, false,
                            false, DisplayId != 0, DisplayId};
                        co_await Wire->Write(Kind::VideoProbe, MakeAdvancedConnect(Probe, DisplayId != 0),
                            WireWait);
                        const auto Reply = co_await Wire->Read(WireWait);
                        if (Reply.Kind == Kind::Close)
                            throw PeerClosed{};
                        CheckReject(Reply);
                        if (Reply.Kind != Kind::VideoProbeReply || Reply.Body.size() > 1)
                        {
                            throw ProtocolError("invalid video capability response");
                        }
                        if (Reply.Body.empty())
                            co_return std::string{};
                        switch (static_cast<Rejection>(Reply.Body.front()))
                        {
                        case Rejection::Display:
                            co_return Next.MaxWidth == 7680 && Next.MaxHeight == 4320
                                ? "8K 需要原生 7680 × 4320 显示器及对应刷新率。"
                                : "被控显示器的刷新率低于所选帧率。";
                        case Rejection::Hdr:
                            co_return "被控屏尚未启用 HDR。";
                        case Rejection::Codec:
                            co_return "被控端不支持这组编码参数。";
                        case Rejection::VirtualDisplay:
                            co_return "被控端未启用可用的虚拟屏驱动。";
                        case Rejection::Monitor:
                            co_return "被控显示器已不可用。";
                        default:
                            throw ProtocolError("invalid video capability rejection");
                        }
                    };
                    const auto ResolveDisplayQuality = [&](VideoConfig Proposed, QualityPolicy Policy,
                                                           unsigned DisplayId) -> asio::awaitable<VideoConfig>
                    {
                        auto Fitted = ViewerQuality(Proposed, Policy, Window);
                        if ((!UsesSourceProfile(Policy) && !Policy.FollowRefresh) ||
                            (Proposed.VirtualDisplay && !Policy.FollowRefresh))
                            co_return Fitted;
                        SourceCapabilities Source{Session->Info.SourceWidth, Session->Info.SourceHeight,
                            Session->Info.SourceRefresh};
                        if (DisplayId)
                        {
                            const auto Target =
                                std::ranges::find(Session->Info.Displays, DisplayId, &DisplayMode::Id);
                            if (Target == Session->Info.Displays.end())
                                co_return Fitted;
                            Source = {Target->Width, Target->Height, Target->Refresh};
                        }
                        if (!UsesSourceProfile(Policy) || Proposed.Software)
                        {
                            if (Policy.FollowRefresh)
                            {
                                const unsigned LocalHz = LocalMonitorRefresh(Window);
                                Fitted.Fps = std::min(LocalHz,
                                    Proposed.Software                        ? 30u
                                        : Proposed.Codec == VideoCodec::H264 ? 60u
                                                                             : 240u);
                            }
                            co_return Fitted;
                        }
                        if (Wire->NativeSession())
                        {
                            co_await Wire->Write(Kind::SourceInfo,
                                DisplayId ? MakeDisplayId(DisplayId) : Bytes{}, WireWait);
                            const auto Reply = co_await Wire->Read(WireWait);
                            if (Reply.Kind == Kind::Close)
                                throw PeerClosed{};
                            if (Reply.Kind != Kind::SourceInfoReply)
                                throw ProtocolError("unexpected display source reply");
                            if (!Reply.Body.empty())
                                Source = ReadSourceCapabilities(Reply.Body, true);
                        }
                        else if (!DisplayId || DisplayId == Session->Info.Display)
                        {
                            Source.Av1 = StartupSource && StartupSource->Av1;
                        }
                        if (Source.Width < 64 || Source.Height < 64)
                            co_return Fitted;
                        co_return ResolveSourceQuality(Proposed, Policy, Source,
                            Session->Info.LocalQualityPath, LocalMonitorRefresh(Window),
                            LocalLinkSpeedKbps(Local));
                    };
                    bool MainStreamThrottled = false;
                    auto NextPeriodicTick = Clock::now();
                    while (!Closing && !Session->Stopped && Wire->Open())
                    {
                        Endpoint->Poll();
                        const bool LinkReady = Endpoint->Connected() && Endpoint->DataReady();
                        if (!LinkReady)
                            BeginInputRecovery(*Session, MediaInterrupted);
                        if (const auto Since = Session->InputRecoverySince)
                        {
                            if (LinkReady &&
                                Endpoint->Send({InputKind::Release}) == media::InputSendResult::Sent)
                            {
                                Session->InputRecoverySince.reset();
                                Session->Info.MediaRecovering = false;
                                InputGeneration.store(Session->Info.Generation, std::memory_order_release);
                                if (Status == MediaInterrupted || Status == InputBackedUp)
                                    Status.clear();
                                Update();
                            }
                            else if (Clock::now() - *Since >= InputRecoveryWait)
                            {
                                Status = LinkReady ? InputRecoveryTimeout : MediaRecoveryTimeout;
                                SwitchOnWire = KnowsVideoSwitch;
                                co_await Wire->Write(SwitchOnWire ? Kind::VideoSwitch : Kind::Restart, {},
                                    WireWait);
                                SentRestart = Retry = true;
                                break;
                            }
                        }
                        const bool Recovering = Session->InputRecoverySince.has_value();
                        // 最高优先级快速通道：并行桌面标签前后台切换帧率与语音上行，绝不被后续低频轮询或副屏协商阻塞
                        if (!Recovering && !Session->PendingDisplayRates.empty())
                        {
                            auto RawRates = std::exchange(Session->PendingDisplayRates, {});
                            std::vector<std::pair<unsigned, unsigned>> Ordered;
                            Ordered.reserve(RawRates.size());
                            for (const auto& [DispId, TargetFps] : RawRates)
                            {
                                auto It = std::ranges::find_if(Ordered,
                                    [DispId](const auto& Item) { return Item.first == DispId; });
                                if (It != Ordered.end())
                                    It->second = TargetFps;
                                else
                                    Ordered.emplace_back(DispId, TargetFps);
                            }
                            std::stable_partition(Ordered.begin(), Ordered.end(),
                                [](const auto& Item) { return Item.second == 0 || Item.second >= 60; });
                            for (const auto& [DispId, TargetFps] : Ordered)
                            {
                                if (DispId == 0 || DispId == Session->Info.Display)
                                {
                                    MainStreamThrottled = TargetFps > 0 && TargetFps < 60;
                                    if (!MainStreamThrottled && Endpoint)
                                        Endpoint->Expose();
                                }
                                else if (const auto It = Streams.find(DispId);
                                    It != Streams.end() && It->second.Endpoint && (TargetFps == 0 || TargetFps >= 60))
                                {
                                    It->second.Endpoint->Expose();
                                }
                                Bytes Body{
                                    static_cast<std::uint8_t>(DispId >> 8),
                                    static_cast<std::uint8_t>(DispId & 0xFFu),
                                    static_cast<std::uint8_t>(TargetFps >> 8),
                                    static_cast<std::uint8_t>(TargetFps & 0xFFu)};
                                co_await Wire->Write(Kind::DisplayStreamRate, std::move(Body), WireWait);
                                (void)co_await Wire->Read(WireWait);
                            }
                        }
                        if (!Recovering && Session->VoiceMic)
                        {
                            std::deque<Bytes> VoiceBatch;
                            {
                                std::scoped_lock VGuard(Session->VoiceQueueMutex);
                                VoiceBatch.swap(Session->PendingVoiceFrames);
                            }
                            for (auto& Frame : VoiceBatch)
                            {
                                co_await Wire->Write(Kind::VoiceUplink, std::move(Frame), WireWait);
                            }
                        }
                        const bool HasPendingStreamWork = Session->Info.DisplayStreamsSupported &&
                            (Session->RefreshDisplayStreams ||
                                std::ranges::any_of(Session->Info.DisplayStreams,
                                    [&](const DisplayStreamInfo& Item)
                                    {
                                        return (Item.Error.empty() && !Streams.contains(Item.Id)) ||
                                            !Session->DisplaySurfaces.contains(Item.Id);
                                    }));
                        const bool HasImmediateWork = LoadScreenModes || LoadScreenScales ||
                            HasPendingStreamWork || Session->NextQuality.has_value() ||
                            Session->NextDisplay.has_value() || Session->NextDisplayCommand.has_value() ||
                            Session->NextScreenSize.has_value() || Session->NextScreenScale.has_value() ||
                            Session->NextScreenOptionsDisplay.has_value() ||
                            Session->NextPrivacyBlank.has_value() || Session->ClipboardRequest.has_value() ||
                            Session->SasPending || (OffersFastInput && !Session->FastInputNegotiated);
                        const auto LoopNow = Clock::now();
                        if (!HasImmediateWork && !Recovering && LoopNow < NextPeriodicTick)
                        {
                            QualityWake.expires_at(NextPeriodicTick);
                            boost::system::error_code Cancelled;
                            co_await QualityWake.async_wait(
                                asio::redirect_error(asio::use_awaitable, Cancelled));
                            continue;
                        }
                        NextPeriodicTick = LoopNow + 250ms;
                        bool RestartVideo = false;
                        if (!Recovering && std::exchange(LoadScreenModes, false))
                        {
                            co_await Wire->Write(Kind::ScreenModes, {}, WireWait);
                            const auto Reply = co_await Wire->Read(WireWait);
                            if (Reply.Kind == Kind::Close)
                                throw PeerClosed{};
                            if (Reply.Kind != Kind::ScreenModesReply)
                                throw ProtocolError("invalid physical screen modes reply");
                            if (!Reply.Body.empty())
                            {
                                const auto Parsed = ReadScreenModes(Reply.Body);
                                Session->Info.ScreenModeOptions = Parsed;
                                if (Session->Info.Display)
                                    Session->Info.DisplayScreenModes[Session->Info.Display] = Parsed;
                            }
                            Update();
                        }
                        if (!Recovering && Session->NextScreenOptionsDisplay)
                        {
                            const unsigned QueryId = *std::exchange(Session->NextScreenOptionsDisplay, std::nullopt);
                            const Bytes QueryBody = (QueryId && QueryId != Session->Info.Display)
                                ? MakeDisplayId(QueryId)
                                : Bytes{};
                            if (ScreenModesSupported)
                            {
                                co_await Wire->Write(Kind::ScreenModes, QueryBody, WireWait);
                                const auto Reply = co_await Wire->Read(WireWait);
                                if (Reply.Kind == Kind::Close)
                                    throw PeerClosed{};
                                if (Reply.Kind == Kind::ScreenModesReply && !Reply.Body.empty())
                                {
                                    const auto Parsed = ReadScreenModes(Reply.Body);
                                    const unsigned Key = QueryId ? QueryId : Session->Info.Display;
                                    if (Key)
                                        Session->Info.DisplayScreenModes[Key] = Parsed;
                                    if (!QueryId || QueryId == Session->Info.Display)
                                        Session->Info.ScreenModeOptions = Parsed;
                                }
                            }
                            if (ScreenScalesSupported)
                            {
                                co_await Wire->Write(Kind::ScreenScaleGet, QueryBody, WireWait);
                                const auto ScaleReply = co_await Wire->Read(WireWait);
                                if (ScaleReply.Kind == Kind::Close)
                                    throw PeerClosed{};
                                if (ScaleReply.Kind == Kind::ScreenScaleReply && !ScaleReply.Body.empty())
                                {
                                    const auto Parsed = ReadScreenScales(ScaleReply.Body);
                                    const unsigned Key = QueryId ? QueryId : Session->Info.Display;
                                    if (Key)
                                        Session->Info.DisplayScreenScales[Key] = Parsed;
                                    if (!QueryId || QueryId == Session->Info.Display)
                                        Session->Info.ScreenScaleOptions = Parsed;
                                }
                            }
                            Update();
                        }
                        if (!Recovering && ScreenScalesSupported &&
                            (LoadScreenScales || Session->NextScreenScale))
                        {
                            LoadScreenScales = false;
                            const auto ScaleReq = std::exchange(Session->NextScreenScale, std::nullopt);
                            const unsigned ScaleDisp = ScaleReq ? ScaleReq->second : 0u;
                            Bytes ReqBody;
                            if (ScaleReq)
                            {
                                ReqBody = MakeDisplayId(ScaleReq->first);
                                if (ScaleDisp && ScaleDisp != Session->Info.Display)
                                {
                                    const auto DispBytes = MakeDisplayId(ScaleDisp);
                                    ReqBody.insert(ReqBody.end(), DispBytes.begin(), DispBytes.end());
                                }
                            }
                            co_await Wire->Write(ScaleReq ? Kind::ScreenScaleSet : Kind::ScreenScaleGet,
                                std::move(ReqBody), WireWait);
                            const auto ScaleReply = co_await Wire->Read(WireWait);
                            if (ScaleReply.Kind == Kind::Close)
                                throw PeerClosed{};
                            if (ScaleReply.Kind != Kind::ScreenScaleReply)
                                throw ProtocolError("unexpected screen scaling reply");
                            if (!ScaleReply.Body.empty())
                            {
                                const auto Parsed = ReadScreenScales(ScaleReply.Body);
                                const unsigned Key = ScaleDisp ? ScaleDisp : Session->Info.Display;
                                if (Key)
                                    Session->Info.DisplayScreenScales[Key] = Parsed;
                                if (!ScaleDisp || ScaleDisp == Session->Info.Display)
                                    Session->Info.ScreenScaleOptions = Parsed;
                            }
                            else
                            {
                                if (!ScaleDisp || ScaleDisp == Session->Info.Display)
                                    Session->Info.ScreenScaleOptions.reset();
                                if (ScaleReq)
                                    Session->Info.QualityFallback = "未能调整被控端的屏幕缩放。";
                            }
                            Update();
                        }
                        if (const auto SizeReq = Recovering
                                ? std::nullopt
                                : std::exchange(Session->NextScreenSize, std::nullopt))
                        {
                            const auto Size = SizeReq->first;
                            const unsigned SizeDisp = SizeReq->second;
                            Bytes ReqBody = MakeScreenSize(Size);
                            if (SizeDisp && SizeDisp != Session->Info.Display)
                            {
                                const auto DispBytes = MakeDisplayId(SizeDisp);
                                ReqBody.insert(ReqBody.end(), DispBytes.begin(), DispBytes.end());
                            }
                            co_await Wire->Write(Kind::ScreenModeSet, std::move(ReqBody), WireWait);
                            const auto Reply = co_await Wire->Read(DisplayCaptureWait + WireWait);
                            if (Reply.Kind == Kind::Close)
                                throw PeerClosed{};
                            if (Reply.Kind == Kind::DisplayControlReply && SizeDisp && SizeDisp != Session->Info.Display)
                            {
                                // 并行副屏/独立窗口原地切换分辨率完成：主桌面零中断，仅重建该副屏流并刷新分辨率菜单
                                auto Inventory = ReadDisplayInventory(Reply.Body);
                                if (auto SIt = Streams.find(SizeDisp); SIt != Streams.end())
                                {
                                    co_await CloseEndpoint(SIt->second.Endpoint, Ice.Route == MediaRoute::TurnTls);
                                    Streams.erase(SIt);
                                }
                                Session->DisplaySurfaces.erase(SizeDisp);
                                std::erase_if(Session->Info.DisplayStreams,
                                    [SizeDisp](const DisplayStreamInfo& Item) { return Item.Id == SizeDisp; });
                                if (std::ranges::find(Session->Info.ClosedDisplayStreams, SizeDisp) ==
                                    Session->Info.ClosedDisplayStreams.end())
                                    Session->Info.ClosedDisplayStreams.push_back(SizeDisp);
                                Session->Info.DisplayScreenModes.erase(SizeDisp);
                                Session->Info.DisplayScreenScales.erase(SizeDisp);
                                Session->Info.Displays = Inventory.Modes;
                                Session->Info.DisplayDevices = std::move(Inventory);
                                FinishVideoChange(true);
                            }
                            else if (Reply.Kind == Kind::ScreenModeRestart)
                            {
                                Rollback =
                                    PreviousVideo{Quality, Session->QualityPolicy, Session->Info.Display};
                                // PrimaryTakeover 切换虚拟屏或恢复实体屏会变更 Windows DisplayId（如 DISPLAY1 <-> DISPLAY2），
                                // 设为 0 让被控端自动绑定新激活的主显示器，杜绝 Rejection::Monitor 断连。
                                SelectedDisplay = 0;
                                if (!Reply.Body.empty())
                                {
                                    const auto Source = ReadSourceCapabilities(Reply.Body, true);
                                    auto Policy = Session->QualityPolicy;
                                    Policy.SizeMode = VideoSizeMode::Source;
                                    auto Video = Session->Info.ConfiguredVideo;
                                    if (UsesSourceProfile(Policy))
                                    {
                                        Quality = ResolveSourceQuality(Video, Policy, Source,
                                            Session->Info.LocalQualityPath, LocalMonitorRefresh(Window),
                                            LocalLinkSpeedKbps(Local));
                                    }
                                    else
                                    {
                                        Quality = InitialSourceQuality(Video, Source, Video.Codec,
                                            Session->Info.LocalQualityPath,
                                            Source.NativeH264 && !Video.Software);
                                        Video = Quality;
                                    }
                                    Session->QualityPolicy = Policy;
                                    Rebuilding.emplace(Video, Policy);
                                }
                                else
                                {
                                    RestoreReason = "被控端未能切换分辨率，正在恢复画面。";
                                }
                                Adaptation.reset();
                                RestartVideo = true;
                            }
                            else if (Reply.Kind == Kind::ScreenModesReply && Reply.Body.empty())
                            {
                                Session->Info.QualityFallback = "被控端未授权或不支持这个分辨率。";
                                FinishVideoChange(false);
                            }
                            else
                                throw ProtocolError("invalid physical screen mode result");
                            Update();
                        }
                        if (auto Command = Recovering || RestartVideo
                                ? std::nullopt
                                : std::exchange(Session->NextDisplayCommand, std::nullopt))
                        {
                            const auto Started = Clock::now();
                            co_await Wire->Write(Kind::DisplayControl, MakeDisplayCommand(*Command),
                                WireWait);
                            const auto DisplayReply = co_await Wire->Read(
                                Command->Action == DisplayAction::List ? WireWait : SetupWait + WireWait);
                            if (DisplayReply.Kind == Kind::Close)
                                throw PeerClosed{};
                            CheckReject(DisplayReply);
                            RestartVideo = DisplayRestart && Command->Action != DisplayAction::List &&
                                DisplayReply.Kind == Kind::DisplayControlRestart;
                            if (!RestartVideo && DisplayReply.Kind != Kind::DisplayControlReply)
                                throw ProtocolError("invalid display control reply");
                            auto Inventory = ReadDisplayInventory(DisplayReply.Body);
                            if (Command->Action == DisplayAction::Create &&
                                (Inventory.Status == DisplayStatus::Available ||
                                    Inventory.Status == DisplayStatus::ModeRejected))
                            {
                                const auto Owned =
                                    std::ranges::find(Inventory.Modes, Inventory.OwnedId, &DisplayMode::Id);
                                const bool RefreshMatches = Owned != Inventory.Modes.end() &&
                                    (Owned->Refresh == Command->Refresh ||
                                        std::abs(static_cast<int>(Owned->Refresh) -
                                                 static_cast<int>(Command->Refresh)) <= 2);
                                const bool Confirmed = Inventory.Status == DisplayStatus::Available &&
                                    Owned != Inventory.Modes.end() && Owned->Width == Command->Width &&
                                    Owned->Height == Command->Height && RefreshMatches;
                                auto& Attempts = Session->Info.ExtensionAttempts;
                                std::erase_if(Attempts,
                                    [&](const auto& Attempt)
                                    {
                                        return Attempt.Mode.Width == Command->Width &&
                                            Attempt.Mode.Height == Command->Height &&
                                            Attempt.Mode.Refresh == Command->Refresh;
                                    });
                                if (Attempts.size() >= 12)
                                    Attempts.erase(Attempts.begin());
                                Attempts.push_back({*Command, Confirmed});
                                if (!Confirmed)
                                    Inventory.Status = DisplayStatus::ModeRejected;
                            }
                            if (Command->Action == DisplayAction::List && DisplayRestartFailure)
                            {
                                Inventory.Status = *DisplayRestartFailure;
                                DisplayRestartFailure.reset();
                            }
                            else if (RestartVideo && Inventory.Status != DisplayStatus::Available)
                            {
                                DisplayRestartFailure = Inventory.Status;
                            }
                            const unsigned CreatedOwnedId =
                                Command->Action == DisplayAction::Create && Inventory.Status == DisplayStatus::Available
                                ? Inventory.OwnedId
                                : 0u;
                            Session->Info.Displays = Inventory.Modes;
                            Session->Info.DisplayDevices = std::move(Inventory);
                            Session->Info.DisplayCommandPending = false;
                            if (!RestartVideo && CreatedOwnedId && !Session->Info.DisplayStreamsSupported)
                            {
                                // 仅在不支持嵌入并行流时自动热切换主画面；支持嵌入并行流时保持主画面在原桌面，
                                // 由控制端预热 OpenDisplayStream(CreatedOwnedId) 实现 0ms 瞬时并行任务切换，杜绝 code=13 冲突！
                                Session->NextDisplay = CreatedOwnedId;
                                Session->VideoChangeStarted = Started;
                                Session->Info.VideoChangeMs.reset();
                            }
                            if (RestartVideo)
                            {
                                if (CreatedOwnedId)
                                {
                                    SelectedDisplay = CreatedOwnedId;
                                }
                                else if (Command->Action == DisplayAction::Remove &&
                                    std::ranges::find(Session->Info.Displays, Session->Info.Display,
                                        &DisplayMode::Id) == Session->Info.Displays.end())
                                {
                                    SelectedDisplay = 0;
                                    Session->Info.Display = 0;
                                }
                                else
                                {
                                    SelectedDisplay = Session->Info.Display;
                                }
                                if (UsesSourceProfile(Session->QualityPolicy) && !Session->Info.Displays.empty())
                                {
                                    const auto TargetMode = SelectedDisplay
                                        ? std::ranges::find(Session->Info.Displays, SelectedDisplay, &DisplayMode::Id)
                                        : std::ranges::find_if(Session->Info.Displays,
                                              [](const DisplayMode& D) { return D.Primary; });
                                    const auto& Picked = TargetMode != Session->Info.Displays.end()
                                        ? *TargetMode
                                        : Session->Info.Displays.front();
                                    if (Picked.Width >= 64 && Picked.Height >= 64)
                                    {
                                        SourceCapabilities TargetSource{Picked.Width, Picked.Height, Picked.Refresh};
                                        TargetSource.NativeH264 = true;
                                        TargetSource.Av1 = StartupSource && StartupSource->Av1;
                                        Quality = ResolveSourceQuality(Session->Info.ConfiguredVideo,
                                            Session->QualityPolicy, TargetSource, Session->Info.LocalQualityPath,
                                            LocalMonitorRefresh(Window), LocalLinkSpeedKbps(Local));
                                        Adaptation.reset();
                                    }
                                }
                                Rollback = PreviousVideo{Quality, Session->QualityPolicy, SelectedDisplay};
                                Session->VideoChangeStarted = Started;
                                Session->Info.VideoChangeMs.reset();
                                Session->Info.VideoTransition = CreatedOwnedId ? "正在切换至新建扩展桌面…"
                                                                               : "正在恢复主显示器画面…";
                            }
                            Update();
                        }
                        if (auto Pending = Recovering || RestartVideo
                                ? std::nullopt
                                : std::exchange(Session->NextQuality, std::nullopt))
                        {
                            const auto& [Proposal, Policy] = *Pending;
                            const auto Next = co_await ResolveDisplayQuality(Proposal, Policy, 0);
                            const bool MatchingPipeline = SameVideoPipeline(Quality, Next);
                            auto Notice = co_await ProbeFormat(Next, MatchingPipeline);
                            if (!Notice.empty())
                            {
                                Session->Info.QualityFallback = std::move(Notice);
                                FinishVideoChange(false);
                            }
                            else
                            {
                                Session->Info.VideoTransition =
                                    MatchingPipeline ? "正在调整串流画质…" : "正在切换画面…";
                                Update();
                                Rollback =
                                    PreviousVideo{Quality, Session->QualityPolicy, Session->Info.Display};
                                bool AppliedLive = false;
                                if (MatchingPipeline)
                                {
                                    const auto Result = co_await ApplyLiveFormat(Next, Policy.AdaptBitrate);
                                    if (Result == LiveFormatResult::Applied)
                                    {
                                        Quality = Next;
                                        Session->QualityPolicy = Policy;
                                        Session->Info.ConfiguredVideo = Proposal;
                                        Session->Info.ConfiguredPolicy = Policy;
                                        Session->Info.QualityFallback.clear();
                                        Session->Info.AutomaticAdjustment.clear();
                                        Adaptation.reset();
                                        BeginAdaptation();
                                        FinishVideoChange(true);
                                        Rollback.reset();
                                        AppliedLive = true;
                                    }
                                    else if (Result == LiveFormatResult::Restored)
                                    {
                                        Session->Info.QualityFallback = "未收到所选尺寸的新画面，已恢复上一档。";
                                        FinishVideoChange(false);
                                        Rollback.reset();
                                        AppliedLive = true;
                                    }
                                }
                                if (!AppliedLive)
                                {
                                    // 热更新帧率/码率被管线拒绝时自动平滑重建媒体流，绝不卡一下直接回退失效。
                                    Session->Info.VideoTransition = "正在切换画面…";
                                    Rebuilding = *Pending;
                                    Quality = Next;
                                    Session->QualityPolicy = Policy;
                                    Session->Info.QualityFallback.clear();
                                    Session->Info.AutomaticAdjustment.clear();
                                    Adaptation.reset();
                                    RestartVideo = true;
                                }
                            }
                            Update();
                        }
                        if (auto Next = Recovering || RestartVideo
                                ? std::nullopt
                                : std::exchange(Session->NextDisplay, std::nullopt))
                        {
                            // 优先尝试零重连 <20ms 原位热切屏（复用现有 WebRTC 与硬解管线），失败才回退完整重建
                            bool HotSwitched = false;
                            if (Wire->NativeSession() && !Session->Info.SourceHdr)
                            {
                                // 提前放宽接收端 capsfilter 尺寸范围，确保新显示器首帧 IDR 到达瞬间零丢弃直接出画
                                if (const auto TargetDisp = std::ranges::find(Session->Info.Displays, *Next, &DisplayMode::Id);
                                    TargetDisp != Session->Info.Displays.end() &&
                                    TargetDisp->Width >= 64 && TargetDisp->Height >= 64)
                                {
                                    Endpoint->AllowVideoFormat({TargetDisp->Width, TargetDisp->Height,
                                        Quality.Fps, Quality.Kbps});
                                }
                                co_await Wire->Write(Kind::SelectDisplay, MakeDisplayId(*Next), WireWait);
                                const auto HotReply = co_await Wire->Read(WireWait);
                                if (HotReply.Kind == Kind::Close)
                                    throw PeerClosed{};
                                if (HotReply.Kind == Kind::SourceInfoReply && !HotReply.Body.empty())
                                {
                                    const auto HotSource = ReadSourceCapabilities(HotReply.Body, true);
                                    if (HotSource.Width >= 64 && HotSource.Height >= 64)
                                    {
                                        Endpoint->AllowVideoFormat({HotSource.Width, HotSource.Height,
                                            Quality.Fps, Quality.Kbps});
                                        SelectedDisplay = *Next;
                                        Session->Info.Display = *Next;
                                        Session->Info.SourceWidth = HotSource.Width;
                                        Session->Info.SourceHeight = HotSource.Height;
                                        Session->Info.SourceRefresh = HotSource.Refresh;
                                        Quality.MaxWidth = HotSource.Width;
                                        Quality.MaxHeight = HotSource.Height;
                                        Session->Info.QualityFallback.clear();
                                        FinishVideoChange(true);
                                        HotSwitched = true;
                                        Update();
                                    }
                                }
                            }
                            if (!HotSwitched)
                            {
                                const auto NextQuality = UsesSourceProfile(Session->QualityPolicy) ||
                                        Session->QualityPolicy.FollowRefresh
                                    ? co_await ResolveDisplayQuality(Session->Info.ConfiguredVideo,
                                          Session->QualityPolicy, *Next)
                                    : Quality;
                                if (auto Notice = co_await ProbeFormat(NextQuality, false, *Next);
                                    !Notice.empty())
                                {
                                    Session->Info.QualityFallback = std::move(Notice);
                                    FinishVideoChange(false);
                                    Update();
                                }
                                else
                                {
                                    if (!Rollback)
                                        Rollback =
                                            PreviousVideo{Quality, Session->QualityPolicy, Session->Info.Display};
                                    SelectedDisplay = *Next;
                                    Quality = NextQuality;
                                    Adaptation.reset();
                                    Session->Info.VideoTransition = "正在切换显示器…";
                                    RestartVideo = true;
                                    Update();
                                }
                            }
                        }
                        if (!Recovering && !RestartVideo && Session->Info.DisplayStreamsSupported &&
                            !Session->Info.DisplayStreams.empty())
                        {
                            const bool Refresh = std::exchange(Session->RefreshDisplayStreams, false);
                            co_await PollDisplayStreams(*Session, Streams, Refresh);
                            const auto Pending = std::ranges::find_if(Session->Info.DisplayStreams,
                                [&](const DisplayStreamInfo& Item)
                                { return Item.Error.empty() && !Streams.contains(Item.Id); });
                            if (Pending != Session->Info.DisplayStreams.end())
                            {
                                // UI commands can arrive during setup and change the state vector.
                                const auto Id = Pending->Id;
                                const auto Render = Session->DisplaySurfaces.at(Id);
                                std::string Failure;
                                try
                                {
                                    const auto Next = co_await ResolveDisplayQuality(
                                        Session->Info.ConfiguredVideo, Session->QualityPolicy, Id);
                                    auto Stream = co_await ViewDisplayStream(*Session, Id, Render, Next,
                                        Local, Address.Ip, Ice, MakeFrameActivityWake());
                                    Streams.emplace(Id, std::move(Stream));
                                }
                                catch (const ProtocolError&)
                                {
                                    throw;
                                }
                                catch (const Denied& Ex)
                                {
                                    Failure = "被控端无法打开这块屏幕 (code=" +
                                        std::to_string(static_cast<int>(Ex.Reason)) + ")。";
                                }
                                catch (const std::exception&)
                                {
                                    Failure = "副屏未收到可呈现的画面。";
                                }
                                if (const auto Result = std::ranges::find(Session->Info.DisplayStreams, Id,
                                        &DisplayStreamInfo::Id);
                                    Result != Session->Info.DisplayStreams.end())
                                {
                                    Result->Error = std::move(Failure);
                                    if (Streams.contains(Id))
                                        Result->Video = Streams.at(Id).Endpoint->ReadStats();
                                }
                                co_await PollDisplayStreams(*Session, Streams, false);
                            }
                            Update();
                        }
                        if (RestartVideo || (Session->RenewRelayAt && Clock::now() >= *Session->RenewRelayAt))
                        {
                            Endpoint->Send({InputKind::Release});
                            if (!RestartVideo)
                                Status = RelayRenewal;
                            if (Window)
                            {
                                Session->Info.TransitionStill = Endpoint->CopyVideoStill();
                                Update();
                            }
                            SwitchOnWire = KnowsVideoSwitch;
                            co_await Wire->Write(SwitchOnWire ? Kind::VideoSwitch : Kind::Restart, {},
                                WireWait);
                            SentRestart = true;
                            Retry = true;
                            break;
                        }
                        if (Session->Info.SasAvailable && std::exchange(Session->SasPending, false))
                        {
                            co_await Wire->Write(Kind::SendSas, {}, WireWait);
                        }
                        if (!Recovering && !Session->FastInputNegotiated && OffersFastInput && !Options.TestPattern)
                        {
                            Session->FastInputNegotiated = true;
                            co_await Wire->Write(Kind::FastInputOffer, {}, WireWait);
                            const auto OfferMsg = co_await Wire->Read(WireWait);
                            if (OfferMsg.Kind == Kind::FastInputOffer && OfferMsg.Body.size() == 24)
                            {
                                media::FastInputOfferInfo Offer{};
                                Offer.LocalPort = static_cast<std::uint16_t>(
                                    (std::uint16_t{OfferMsg.Body[0]} << 8) | OfferMsg.Body[1]);
                                for (std::size_t I = 0; I < 8; ++I)
                                {
                                    Offer.Key0 = (Offer.Key0 << 8) | OfferMsg.Body[2 + I];
                                    Offer.Key1 = (Offer.Key1 << 8) | OfferMsg.Body[10 + I];
                                }
                                Offer.PublicIp = IPv4{(std::uint32_t{OfferMsg.Body[18]} << 24) |
                                    (std::uint32_t{OfferMsg.Body[19]} << 16) |
                                    (std::uint32_t{OfferMsg.Body[20]} << 8) | OfferMsg.Body[21]};
                                Offer.PublicPort = static_cast<std::uint16_t>(
                                    (std::uint16_t{OfferMsg.Body[22]} << 8) | OfferMsg.Body[23]);
                                try
                                {
                                    std::vector<lr::Address> HostCands;
                                    if (Offer.LocalPort != 0 && Address.Ip.Value != 0)
                                        HostCands.push_back(lr::Address{Address.Ip, Offer.LocalPort});
                                    auto Sender = std::make_shared<media::FastInputSender>(
                                        AsyncRuntime::Shared().IoContext(), Offer, std::move(HostCands));
                                    const std::uint16_t LocalUdp = Sender->LocalPort();
                                    Session->FastInputSend = Sender;
                                    {
                                        std::scoped_lock FastGuard(FastInputMutex);
                                        FastInputActiveSender = Sender;
                                        FastInputActiveGen = Session->Info.Generation;
                                    }
                                    Bytes ReadyBody(8, 0);
                                    ReadyBody[0] = static_cast<std::uint8_t>(LocalUdp >> 8);
                                    ReadyBody[1] = static_cast<std::uint8_t>(LocalUdp & 0xFFu);
                                    co_await Wire->Write(Kind::FastInputReady, std::move(ReadyBody), WireWait);
                                    (void)co_await Wire->Read(WireWait);
                                }
                                catch (const std::exception&)
                                {
                                }
                            }
                        }
                        if (Session->FastInputSend)
                        {
                            Session->Info.FastInputActive = Session->FastInputSend->Ready();
                            Session->Info.InputRttMs = Session->FastInputSend->InputRttMs();
                        }
                        if (auto NextPrivacy = Recovering ? std::nullopt
                                                          : std::exchange(Session->NextPrivacyBlank, std::nullopt))
                        {
                            Bytes Body{static_cast<std::uint8_t>(*NextPrivacy ? 0x01u : 0x00u)};
                            co_await Wire->Write(Kind::PrivacyControl, std::move(Body), WireWait);
                            const auto Reply = co_await Wire->Read(WireWait);
                            if (Reply.Kind == Kind::PrivacyReply && !Reply.Body.empty())
                            {
                                Session->Info.PrivacyBlank = Reply.Body[0] != 0;
                                Update();
                            }
                        }
                        if (auto Clip = Recovering ? std::nullopt
                                                   : std::exchange(Session->ClipboardRequest, std::nullopt))
                        {
                            co_await ExchangeClipboard(*Session, std::move(*Clip));
                            if (!Wire->Open() || Session->Stopped)
                                break;
                        }
                        else if (!Recovering && Session->RichClipboardSupported)
                        {
                            co_await SyncRichClipboard(*Session, Window);
                            if (!Wire->Open() || Session->Stopped)
                                break;
                        }
                        else if (auto Automatic =
                                     Recovering ? std::nullopt : AutomaticClipboard(*Session, Window))
                        {
                            co_await ExchangeClipboard(*Session, std::move(*Automatic));
                            if (!Wire->Open() || Session->Stopped)
                                break;
                        }
                        const auto Ping = Clock::now();
                        co_await Wire->Write(Kind::Ping, {}, WireWait);
                        auto Response = co_await Wire->Read(WireWait);
                        if (Response.Kind == Kind::Close)
                            throw PeerClosed{};
                        CheckReject(Response);
                        if (Response.Kind != Kind::Pong)
                            throw ProtocolError("invalid heartbeat");
                        if (InputStatus)
                        {
                            const unsigned MaxFlags = InputPermission ? 31u
                                : Wire->ExtendedSession()             ? 7u
                                                                      : 1u;
                            if (Response.Body.size() != TotalCount * 8 + (Accepted.Files ? 2 : 1) ||
                                Response.Body.back() > MaxFlags)
                                throw ProtocolError("invalid input status");
                            const auto Flags = Response.Body.back();
                            Session->Info.InputCovered = (Flags & 1u) != 0;
                            Session->Info.InputPaused = (Flags & 2u) != 0;
                            Session->Info.InputBlocked = (Flags & 4u) != 0;
                            if (InputPermission)
                            {
                                Session->Info.InputIntegrityBlocked =
                                    (Flags & InputIntegrityBlockedFlag) != 0;
                                Session->Info.ManagedReceiverInput = (Flags & ManagedReceiverInputFlag) != 0;
                            }
                            Response.Body.pop_back();
                        }
                        if (Accepted.Files)
                        {
                            if (Response.Body.size() != TotalCount * 8 + 1 || Response.Body.back() > 1)
                                throw ProtocolError("invalid file channel status");
                            if (Response.Body.back() && Session->Files)
                                Session->Files->PeerHasOffer();
                            Response.Body.pop_back();
                        }
                        const auto Remote = ReadTotals(Response.Body, TotalCount);
                        if (CaptureStats)
                        {
                            const auto Width = static_cast<unsigned>(Remote[5] >> 32);
                            const auto Height = static_cast<unsigned>(Remote[5]);
                            if (Width > 65535 || Height > 65535 ||
                                (PreviousRemote && Remote[4] < (*PreviousRemote)[4]))
                                throw ProtocolError("invalid capture statistics");
                            Session->Info.Capture.Width = Width;
                            Session->Info.Capture.Height = Height;
                            Session->Info.Capture.Frames = Remote[4];
                        }
                        if (Extended)
                        {
                            if (Remote[2] < 500 || Remote[2] > Accepted.EncoderLimitKbps ||
                                Remote[3] > Selected.NetworkKbps)
                            {
                                throw ProtocolError("invalid rate feedback");
                            }
                            Session->Info.TargetKbps = static_cast<unsigned>(Remote[2]);
                            Session->Info.AvailableKbps = static_cast<unsigned>(Remote[3]);
                            PaceFiles(*Session);
                        }
                        const auto Now = Clock::now();
                        Session->Info.SignalingRttMs =
                            std::chrono::duration<double, std::milli>(Now - Ping).count();
                        const auto Stats = Endpoint->ReadStats();
                        const bool SampleReady = Now - Stamp >= MinimumStatsInterval;
                        if (SampleReady)
                        {
                            // The authenticated sender is producing new RTP while no packets or
                            // decoded frames reach us. A genuinely static desktop clears this timer.
                            const bool Missing = !Session->InputRecoverySince && PreviousRemote &&
                                Remote[1] > (*PreviousRemote)[1] && Remote[0] > (*PreviousRemote)[0] &&
                                Stats.RtpBytes == Previous.RtpBytes && Stats.Frames == Previous.Frames;
                            if (!Missing)
                                MissingRtpSince.reset();
                            else if (!MissingRtpSince)
                                MissingRtpSince = Stamp;
                            else if (Now - *MissingRtpSince >= 4s)
                            {
                                Endpoint->Send({InputKind::Release});
                                co_await Wire->Write(Kind::Restart, {}, WireWait);
                                SentRestart = true;
                                Status = "media packets stopped while the sender was active";
                                AdvanceRoute = NextRoute;
                                Retry = true;
                                break;
                            }
                            const auto Seconds = std::chrono::duration<double>(Now - Stamp).count();
                            Session->Info.ReceiveFps = Stats.ActiveFps;
                            Session->Info.BitrateKbps =
                                static_cast<double>(Stats.RtpBytes - Previous.RtpBytes) / Seconds * 0.008;
                            if (PreviousRemote && Remote[0] >= (*PreviousRemote)[0])
                                Session->Info.SendFps =
                                    static_cast<double>(Remote[0] - (*PreviousRemote)[0]) / Seconds;
                            if (CaptureStats && PreviousRemote)
                                Session->Info.Capture.Fps =
                                    static_cast<double>(Remote[4] - (*PreviousRemote)[4]) / Seconds;
                            if (Stats.MediaRttMs > 0 && (RttFloor < 0 || Stats.MediaRttMs < RttFloor))
                                RttFloor = Stats.MediaRttMs;
                            const auto Lost =
                                Previous.PacketsLost >= 0 && Stats.PacketsLost > Previous.PacketsLost
                                ? static_cast<std::uint64_t>(Stats.PacketsLost - Previous.PacketsLost)
                                : 0;
                            const auto Packets = Stats.PacketsReceived >= Previous.PacketsReceived
                                ? Stats.PacketsReceived - Previous.PacketsReceived
                                : 0;
                            const bool LossPressure = Lost >= 3 && Packets >= 12 &&
                                static_cast<double>(Lost) > 0.04 * static_cast<double>(Packets);
                            const bool LatencyPressure = RttFloor > 0 && Stats.MediaRttMs > RttFloor + 80 &&
                                Stats.MediaRttMs > RttFloor * 1.5;
                            if (Adaptation && !MainStreamThrottled && !Session->InputRecoverySince &&
                                (!Session->Files || !Session->Files->Transferring()))
                            {
                                const QualitySample Sample{
                                    Session->Info.AvailableKbps,
                                    Stats.Frames >= Previous.Frames ? Stats.Frames - Previous.Frames : 0,
                                    Stats.Dropped >= Previous.Dropped ? Stats.Dropped - Previous.Dropped : 0,
                                    PreviousRemote && Remote[0] > (*PreviousRemote)[0] &&
                                        Remote[1] > (*PreviousRemote)[1],
                                    LossPressure || LatencyPressure,
                                };
                                if (const auto Change = Adaptation->Sample(Sample, Now))
                                {
                                    Session->Info.AutomaticAdjustment =
                                        Change->Reason == QualityChange::Restored ? "连接稳定，已逐档恢复画质"
                                        : Change->Reason == QualityChange::Presentation
                                        ? "呈现负载较高，已降低画质"
                                        : "网络波动，已降低画质";
                                    if ((co_await ApplyLiveFormat(Change->Video,
                                            Session->QualityPolicy.AdaptBitrate)) !=
                                        LiveFormatResult::Applied)
                                    {
                                        Adaptation.reset();
                                        Session->Info.AutomaticAdjustment = "已保留当前画面，继续调整码率。";
                                    }
                                }
                            }
                        }
                        Session->Info.Video = Stats;
                        if (SampleReady || !PreviousRemote)
                        {
                            Previous = Stats;
                            PreviousRemote = Remote;
                            Stamp = Now;
                        }
                        Update();
                        if (Session->InputRecoverySince ||
                            (!Session->NextQuality && !Session->NextDisplay && !Session->NextDisplayCommand))
                        {
                            QualityWake.expires_after(
                                Session->RichClipboardSupported && Session->Info.ClipboardSync ? 250ms : 500ms);
                            boost::system::error_code Cancelled;
                            co_await QualityWake.async_wait(
                                asio::redirect_error(asio::use_awaitable, Cancelled));
                        }
                    }
                }
                catch (const PeerClosed&)
                {
                    if (!Session->Stopped)
                        Status = RemoteClosed;
                    Session->Stopped = true;
                }
                catch (const Denied& Error)
                {
                    Status = !AccessAuthError.empty() ? AccessAuthError : Error.what();
                    VideoFailure = Error.Reason;
                    AuthorizationLost =
                        Error.Reason == Rejection::Declined || Error.Reason == Rejection::Untrusted;
                    if (Workspace && Authenticated && !SessionReply && Error.Reason == Rejection::Protocol)
                    {
                        Workspace = false;
                        Retry = true;
                    }
                    if (Error.Reason == Rejection::Busy && RetryUntil != Clock::time_point{})
                        Retry = true;
                    const bool Unsupported = Error.Reason == Rejection::VirtualDisplay ||
                        Error.Reason == Rejection::Hdr || Error.Reason == Rejection::Display ||
                        Error.Reason == Rejection::Codec;
                    if (Authenticated && Error.Reason == Rejection::Monitor && SelectedDisplay && !Rollback)
                    {
                        SelectedDisplay = 0;
                        RestoreReason = "先前选择的显示器已不可用，已切回默认显示器。";
                        Session->Info.VideoTransition = "正在切回默认显示器…";
                        Adaptation.reset();
                        Retry = true;
                    }
                    else if (Authenticated && Unsupported && LowerQuality(Error.what()))
                    {
                        Retry = true;
                        SelectedDisplay = 0;
                    }
                    else if ((Error.Reason == Rejection::Unavailable ||
                                 (WorkspaceRoute && Error.Reason == Rejection::Internet)) &&
                        (Session->MediaResume || WorkspaceRoute) && NextRoute)
                    {
                        Retry = AdvanceRoute = true;
                    }
                    else if (Authenticated && Error.Reason == Rejection::Unavailable &&
                        LowerQuality(Error.what()))
                    {
                        Retry = true;
                    }
                    else if (Lan && Error.Reason == Rejection::Unavailable && Session->MediaResume &&
                        !Quality.Software && !Fallback && !Quality.VirtualDisplay &&
                        Quality.Color == VideoColor::Sdr)
                    {
                        Quality = Compatible;
                        Retry = Fallback = true;
                    }
                }
                catch (const HubUnavailable& Error)
                {
                    Status = Error.what();
                    Retry = Session->MediaResume.has_value() && !Session->Stopped;
                }
                catch (const ProtocolError& Error)
                {
                    Status = Error.what();
                    KnowsVideoSwitch = false;
                }
                catch (const boost::system::system_error& Error)
                {
                    const auto ProtocolClosed = Error.code() == asio::error::eof ||
                        Error.code() == asio::error::connection_reset ||
                        Error.code() == asio::ssl::error::stream_truncated;
                    if (Workspace && Authenticated && !SessionReply && ProtocolClosed && !Session->Stopped)
                    {
                        Workspace = false;
                        Retry = true;
                        Status.clear();
                    }
                    else if (Wire->IdentityRejected() ||
                        Error.code().category() == asio::error::get_ssl_category())
                    {
                        Status = "the other device certificate changed or trust was revoked";
                        AuthorizationLost = true;
                    }
                    else if (!Session->Stopped)
                    {
                        Status = "the signaling connection was interrupted";
                        const bool LanUnavailable = Lan && Hub && !Authenticated && NextRoute;
                        Retry = Session->MediaResume.has_value() || LanUnavailable;
                        AdvanceRoute = Retry && !Session->Ready && NextRoute;
                        if (Extended && !Retry && Error.code() == asio::error::eof)
                            Status = "the device requires a compatible advanced protocol version";
                    }
                }
                catch (const media::VideoPresentationError& Error)
                {
                    if (!Session->Stopped)
                    {
                        Status = Error.what();
                        PresentationFailed = true;
                        // A running session can try to restore the local renderer once on its existing route.
                        Retry = Session->Ready ||
                            (StartupAv1 && Quality.Codec == VideoCodec::Av1 && LowerQuality(Status));
                    }
                }
                catch (const std::exception& Error)
                {
                    if (!Session->Stopped)
                    {
                        Status = Error.what();
                        Retry = Session->MediaResume.has_value() ||
                            (WorkspaceRoute && Authenticated && Wire->Open() && NextRoute);
                        AdvanceRoute = Retry && !Session->Ready && NextRoute;
                        if (Authenticated && SessionReply && !Session->Ready && !AdvanceRoute &&
                            LowerQuality(Status))
                        {
                            Retry = true;
                        }
                        else if (Lan && !Session->Ready && Retry && !Quality.Software && !Fallback &&
                            !Quality.VirtualDisplay && Quality.Color == VideoColor::Sdr)
                        {
                            Quality = Compatible;
                            Fallback = true;
                        }
                    }
                }
                if (Rollback && !SentRestart && !Session->Stopped && !AuthorizationLost)
                {
                    if (Window && Endpoint && !Session->Info.TransitionStill)
                    {
                        try
                        {
                            Session->Info.TransitionStill = Endpoint->CopyVideoStill();
                        }
                        catch (const std::exception&)
                        {
                        }
                    }
                    Quality = Rollback->Quality;
                    SelectedDisplay = Rollback->Display;
                    Session->QualityPolicy = Rollback->Policy;
                    RestoreReason = std::string("已恢复上次可用画面。") +
                        (PresentationFailed ? "主控端未能呈现新画面。" : VideoSwitchFailure(VideoFailure));
                    Session->Info.VideoTransition = "正在恢复上次可用画面…";
                    Adaptation.reset();
                    Rebuilding.reset();
                    Rollback.reset();
                    Retry = true;
                    AdvanceRoute = false;
                }
                else if (!SentRestart && !Rollback && RestoreReason.empty() && Session->VideoChangeStarted)
                {
                    FinishVideoChange(false);
                    Session->Info.QualityFallback = "画质切换中断，正在恢复当前会话。";
                }
                if (Bridge && Bridge->CertificateRejected() && !Session->Stopped)
                {
                    Status = "the TURN TLS certificate is invalid or changed";
                    Retry = false;
                }
                else if (Bridge && Bridge->DialFailure() != ProxyFailure::None && !Session->Stopped)
                {
                    Status = ProxyFailureText(Bridge->DialFailure());
                    Retry = false;
                }
                StopTelemetry();
                InputGeneration.store(0, std::memory_order_release);
                {
                    std::scoped_lock FastGuard(FastInputMutex);
                    if (FastInputActiveGen == Session->Info.Generation)
                    {
                        FastInputActiveSender.reset();
                        FastInputActiveGen = 0;
                    }
                    if (LastFastMoveGen_ == Session->Info.Generation)
                    {
                        LastFastMove_.reset();
                        LastFastMoveGen_ = 0;
                    }
                }
                if (Session->FastInputSend)
                {
                    Session->FastInputSend->Close();
                    Session->FastInputSend.reset();
                }
                Session->FastInputNegotiated = false;
                Session->Info.FastInputActive = false;
                Session->Info.InputRttMs = -1;
                InputBackpressureSince.reset();
                Session->InputRecoverySince.reset();
                Session->Info.MediaRecovering = false;
                Session->QualityWake.reset();
                Session->NextDisplayCommand.reset();
                Session->NextScreenSize.reset();
                Session->NextScreenScale.reset();
                Session->NextScreenOptionsDisplay.reset();
                Session->Info.DisplayCommandPending = false;
                Session->Info.ManagedDisplays = false;
                Session->Info.DisplayStreamsSupported = false;
                Session->Info.ScreenModeOptions.reset();
                Session->Info.ScreenScaleOptions.reset();
                if (Session->CredentialRequest)
                    Session->CredentialRequest->Close();
                Session->CredentialRequest.reset();
                Session->RenewRelayAt.reset();
                Session->Media = nullptr;
                StopFiles(*Session);
                Session->ClipboardRequest.reset();
                StopClipboardSync(*Session);
                Session->Info.ClipboardPending = false;
                Session->Info.ClipboardSupported = false;
                Session->Info.ClipboardResult.reset();
                Session->Info.AudioShared = false;
                Session->Info.Display = 0;
                Session->Info.Displays.clear();
                Session->Info.DisplayDevices.reset();
                if (Session->PortLease)
                    Session->PortLease->Close();
                Session->PortLease.reset();
                for (auto& [Id, Stream] : Streams)
                    co_await CloseEndpoint(Stream.Endpoint, static_cast<bool>(Bridge));
                Streams.clear();
                for (auto& Item : Session->Info.DisplayStreams)
                    Item.Video = {};
                RemoveClosedDisplayStreams(*Session);
                co_await CloseMedia(Endpoint, Bridge);
                const bool RestoreOnWire =
                    (!RestoreReason.empty() || PresentationFailed) && (Reuse || KnowsVideoSwitch);
                if ((WorkspaceRoute || SwitchOnWire || RestoreOnWire) && Retry && Authenticated &&
                    Wire->Open() && !Session->Stopped && !Closing)
                {
                    try
                    {
                        const auto RestartKind = SwitchOnWire || (!WorkspaceRoute && RestoreOnWire)
                            ? Kind::VideoSwitch
                            : Kind::Restart;
                        if (!ReceivedRejection || SentRestart)
                        {
                            if (!SentRestart)
                                co_await Wire->Write(RestartKind, {}, WireWait);
                            bool Acknowledged = false;
                            for (unsigned Count = 0; Count < 3; ++Count)
                            {
                                auto Ack = co_await Wire->Read(SetupWait + WireWait);
                                if (Ack.Kind == RestartKind && Ack.Body.empty())
                                {
                                    Acknowledged = true;
                                    break;
                                }
                                if (Ack.Kind != Kind::Offer && Ack.Kind != Kind::Reject)
                                    break;
                            }
                            if (!Acknowledged)
                                throw ProtocolError("the peer did not acknowledge video restart");
                        }
                        CarriedWire = Wire;
                    }
                    catch (const std::exception&)
                    {
                    }
                }
                if (!CarriedWire)
                {
                    DisplayRestartFailure.reset();
                    Session->Info.DisplayDevices.reset();
                    Wire->Close();
                    Session->HubTicket.reset();
                    if (WorkspaceRoute)
                        Session->MediaResume.reset();
                }
                if (!Retry || Session->Stopped || Closing || (Guest && !CarriedWire) ||
                    (!WorkspaceRoute && !LanAccount && !TrustedLan && !Trust.Find(Session->Peer)) ||
                    (LanAccount && !AccountLanSecret_) ||
                    (WorkspaceRoute && Origin == ConnectionOrigin::Account && !AccountAuth))
                    break;
                if (RetryUntil == Clock::time_point{})
                    RetryUntil = Clock::now() + RecoverWait;
                if (Clock::now() >= RetryUntil)
                    break;
                if (AdvanceRoute)
                {
                    ++RouteIndex;
                    Adaptation.reset();
                }
                Session->Machine.Restart();
                Session->Info.Phase = Phase::Reconnecting;
                Session->Ready = false;
                Session->Info.Video = {};
                Session->Info.ReceiveFps = Session->Info.SendFps = Session->Info.BitrateKbps = 0;
                Update();
                // Acknowledged switches are already on a live authenticated channel.
                if (!CarriedWire || !SentRestart || !SwitchOnWire)
                    co_await Pause(500ms);
            }
            if (CarriedWire)
                CarriedWire->Close();
            if (Active == Session)
                Active.reset();
            Update();
        }
    };

    DesktopService::DesktopService(std::filesystem::path Directory, std::string Name, DesktopOptions Options)
        : Implementation(std::make_unique<State>(std::move(Directory), std::move(Name), std::move(Options)))
    {
    }

    DesktopService::~DesktopService()
    {
        Implementation->Shutdown();
    }

    void DesktopService::Listen(std::optional<Interface> Network)
    {
        auto& State = *Implementation;
        State.Post(
            [&State, Network = std::move(Network)]
            {
                State.StopListening();
                if (Network)
                {
                    const auto Interfaces = LanInterfaces();
                    const auto Found = std::ranges::find_if(Interfaces, [&](const auto& Device)
                        { return Network->Index == Device.Index && Network->Address == Device.Address; });
                    if (!State.Options.TestInterface && Found == Interfaces.end())
                    {
                        State.Update();
                        throw std::runtime_error("the selected LAN interface is unavailable");
                    }
                    const auto Selected = Found == Interfaces.end() ? *Network : *Found;
                    if (!HubOnlyReceiving(State.Options.Internet))
                    {
                        try
                        {
                            State.Listener = State.Bind(Selected, State.Options.Control, false);
                        }
                        catch (const std::exception&)
                        {
                            std::this_thread::sleep_for(120ms);
                            try
                            {
                                State.Listener = State.Bind(Selected, State.Options.Control, false);
                            }
                            catch (const std::exception&)
                            {
                                State.Status =
                                    "端口 45861 被另一个 LanRemote 进程占用，请关闭重复窗口或后台服务后重试。";
                                State.Update();
                                return;
                            }
                        }
                    }
                    State.ListenInterface = Selected;
                    State.PrepareVideo(true);
                    State.StartHubRegistration();
                }
                State.Status.clear();
                State.Update();
            });
    }

    void DesktopService::RefreshHubRegistration()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                if (State->Registration)
                {
                    State->RefreshHubRequested_ = true;
                    State->Registration->Close();
                }
                else
                {
                    State->HubRetry.cancel();
                }
            });
    }

    void DesktopService::StartPairing(std::chrono::seconds Duration, bool PublicCode, PairingFormat Format,
        bool Reusable)
    {
        auto& State = *Implementation;
        State.Post(
            [&State, Duration, PublicCode, Format, Reusable]
            {
                if (!State.ListenInterface)
                    throw std::runtime_error("enable receiving first");
                if (State.PendingConfirmation)
                    throw std::runtime_error("a confirmation is already pending");
                const bool Permanent = Reusable && Duration == 0s;
                if (!Permanent && Duration <= 0s)
                    throw std::runtime_error("invalid pairing duration");
                const bool ViaHub = PublicCode && State.UsingHub();
                if (!ViaHub && !State.Listener)
                    throw ProtocolError("仅中继模式请生成公网添加码。");
                if (State.UsingProxy() && !ViaHub)
                    throw ProtocolError("proxy mode requires a self-hosted pairing code");
                if (ViaHub && !State.HubOnline)
                    throw std::runtime_error("self-hosted service registration is offline");
                if (PublicCode && !ViaHub &&
                    (!State.Options.Internet.Enabled || !State.Options.Internet.Address.Value))
                {
                    throw std::runtime_error("no public IPv4 is configured for the host");
                }
                State.ClosePairing();
                constexpr auto MaxFiniteDuration = std::chrono::seconds(std::chrono::hours(24 * 365 * 50));
                const bool EffectivePermanent = Permanent || Duration >= MaxFiniteDuration;
                const auto Deadline = EffectivePermanent ? Clock::time_point::max() : Clock::now() + Duration;
                const auto Token = EffectivePermanent
                    ? RandomDigest()
                    : DatedPairToken(RandomDigest(),
                          std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now() + Duration));
                if (!ViaHub)
                    State.PairListener = State.Bind(*State.ListenInterface, State.Options.Pair, true);
                const auto Address = ViaHub ? State.HubAddress()
                                            : lr::Address{PublicCode ? State.Options.Internet.Address
                                                                     : State.ListenInterface->Address,
                                                  State.Options.Pair};
                PairCode Offer{Address, State.DeviceIdentity.Fingerprint, Token,
                    ViaHub ? State.Options.Internet.HubCertificate : std::nullopt};
                State.ArmPairing(Token, Deadline, Reusable || EffectivePermanent);
                if (ViaHub && Format == PairingFormat::NumericPreferred)
                {
                    State.PairOffer = std::make_shared<const PairCode>(std::move(Offer));
                    State.PairOfferChanged.cancel();
                    State.Status.clear();
                }
                else
                    State.Code = std::move(Offer);
                State.Update();
            });
    }

    void DesktopService::CancelPairing()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                State->ClosePairing();
                State->Update();
            });
    }

    void DesktopService::Pair(PairCode Code)
    {
        Implementation->Post([State = Implementation.get(), Code] { State->BeginAddPeer(Code); });
    }

    void DesktopService::Pair(std::string NumericCode)
    {
        Implementation->Post(
            [State = Implementation.get(), NumericCode = std::move(NumericCode)]() mutable
            {
                if (!ValidHubPairCode(NumericCode))
                    throw ProtocolError("invalid relay pairing code");
                State->BeginAddPeer(std::move(NumericCode));
            });
    }

    void DesktopService::CancelPairRequest()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                if (!State->PairingClient)
                    return;
                State->PairingCancelled = true;
                State->Status = "pairing cancelled";
                State->PairingClient->Close();
                State->Update();
            });
    }

    void DesktopService::Confirm(std::uint64_t Id, bool Allow)
    {
        Implementation->Post(
            [State = Implementation.get(), Id, Allow]
            {
                if (State->PendingConfirmation && State->PendingConfirmation->Id == Id && !State->Decision)
                    State->Decision = Allow;
            });
    }

    void DesktopService::Connect(Digest Peer, Address Address, VideoConfig Quality, void* Window,
        Clock::time_point RequestedAt, QualityPolicy Policy)
    {
        Implementation->Post(
            [State = Implementation.get(), Peer, Address, Quality, Window, RequestedAt, Policy]
            {
                if (State->Active || State->PairingClient)
                    throw std::runtime_error("another operation is in progress");
                const auto* Trusted = State->Trust.Find(Peer);
                if (!Trusted)
                    throw std::runtime_error("device must be paired before connection");
                auto Session = std::make_shared<lr::windows::Session>();
                Session->Clicked = RequestedAt;
                Session->Peer = Peer;
                Session->QualityPolicy = Policy;
                Session->Info.Peer = Trusted->Name;
                State->Status.clear();
                State->Active = Session;
                asio::co_spawn(State->Io, State->ViewPeer(Session, Address, Quality, Window), asio::detached);
            });
    }

    void DesktopService::ConnectLanAccount(Digest Peer, Address Address, std::string PeerName,
        VideoConfig Quality, void* Window, Clock::time_point RequestedAt, QualityPolicy Policy)
    {
        Implementation->Post(
            [State = Implementation.get(), Peer, Address, PeerName = std::move(PeerName), Quality, Window,
                RequestedAt, Policy]() mutable
            {
                if (State->Active || State->PairingClient)
                    throw std::runtime_error("another operation is in progress");
                if (Peer == State->DeviceIdentity.Fingerprint)
                    throw ProtocolError("请选择另一台设备。");
                if (!State->AccountLanSecret_ && !State->IsCachedAccountPeer(Peer))
                    throw ProtocolError("请先登录同账号后再直连该局域网设备。");
                auto Session = std::make_shared<lr::windows::Session>();
                Session->Clicked = RequestedAt;
                Session->Peer = Peer;
                Session->QualityPolicy = Policy;
                Session->Info.Origin = ConnectionOrigin::Account;
                Session->LanAccountAuth = State->AccountLanSecret_.has_value();
                Session->Info.Peer = PeerName.empty() ? "同账号设备 " + Hex(Peer).substr(0, 12)
                                                      : CleanName(PeerName);
                State->Status.clear();
                State->Active = Session;
                State->PrepareVideo(false);
                asio::co_spawn(State->Io, State->ViewPeer(Session, Address, Quality, Window), asio::detached);
            });
    }

    void DesktopService::ConnectTrustedLan(Digest Peer, Address Address, std::string PeerName,
        VideoConfig Quality, void* Window, Clock::time_point RequestedAt, QualityPolicy Policy)
    {
        Implementation->Post(
            [State = Implementation.get(), Peer, Address, PeerName = std::move(PeerName), Quality, Window,
                RequestedAt, Policy]() mutable
            {
                if (State->Active || State->PairingClient)
                    throw std::runtime_error("another operation is in progress");
                if (Peer == State->DeviceIdentity.Fingerprint)
                    throw ProtocolError("请选择另一台设备。");
                if (!Address.Ip.IsLocalRange())
                    throw ProtocolError("局域网直连仅支持同网段 IPv4 设备。");
                auto Session = std::make_shared<lr::windows::Session>();
                Session->Clicked = RequestedAt;
                Session->Peer = Peer;
                Session->QualityPolicy = Policy;
                Session->Info.Origin = ConnectionOrigin::Paired;
                Session->LanAccountAuth = false;
                Session->TrustedLanAuth = true;
                Session->Info.Peer = PeerName.empty() ? "局域网设备 " + Hex(Peer).substr(0, 12)
                                                      : CleanName(PeerName);
                State->Status.clear();
                State->Active = Session;
                State->PrepareVideo(false);
                asio::co_spawn(State->Io, State->ViewPeer(Session, Address, Quality, Window), asio::detached);
            });
    }

    void DesktopService::Disconnect()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                State->CloseSession();
                State->Update();
            });
    }

    void DesktopService::LoginAccount(std::string User, std::string Password, std::optional<Digest> Invite)
    {
        if (!ValidAccountName(User) || Password.size() < 6 || Password.size() > 96)
            throw ProtocolError(
                "账号为 3 至 64 位小写字母、数字、点、下划线或连字符。密码需为 6 至 96 个 UTF-8 字节。");
        const auto LanSecret = DeriveAccountLanSecret(User, Password);
        const auto PasswordBytes = Password.size();
        auto Command = Invite ? "REGISTER " + Hex(*Invite) + ' ' : std::string("LOGIN ");
        Command += User + ' ' + WireHex(Password);
        SecureZeroMemory(Password.data(), Password.size());
        Implementation->Post(
            [State = Implementation.get(), User = std::move(User), Command = std::move(Command), LanSecret,
                HasInvite = Invite.has_value(), PasswordBytes]() mutable
            {
                if (State->Account.Busy || State->AccountAuth)
                    throw ProtocolError("请等当前账号操作结束或先退出已登录账号。");
                if (!State->UsingHub())
                {
                    if (HasInvite)
                    {
                        throw ProtocolError("使用邀请码注册需要先配置自建服务。");
                    }
                    State->RestoreAccount = false;
                    State->Account.Status.clear();
                    State->Account.Devices.clear();
                    State->ApplyAccountLanCredentials(std::move(User), LanSecret);
                    State->Update();
                    return;
                }
                if (PasswordBytes < 12)
                {
                    throw ProtocolError("登录自建服务时，密码需为 12 至 96 个 UTF-8 字节。");
                }
                State->RestoreAccount = false;
                State->Account.Busy = true;
                State->Account.Status.clear();
                State->Update();
                asio::co_spawn(State->Io,
                    State->ChangeAccount(State->AccountGeneration, std::move(User), std::move(Command),
                        std::nullopt, LanSecret),
                    asio::detached);
            });
    }

    void DesktopService::LogoutAccount()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                if (!State->AccountAuth && !State->RestoreAccount && !State->AccountLanSecret_)
                {
                    return;
                }
                std::string Command;
                if (State->AccountAuth && State->UsingHub())
                {
                    Command = "LOGOUT " + Hex(State->AccountAuth->Access);
                }
                ++State->AccountGeneration;
                if (State->AccountRequest)
                {
                    State->AccountRequest->Close();
                    State->AccountRequest.reset();
                }
                State->Account.Busy = !Command.empty();
                State->Account.Status.clear();
                State->ClearAccount();
                State->Update();
                if (!Command.empty())
                {
                    asio::co_spawn(State->Io,
                        State->ChangeAccount(State->AccountGeneration, {}, std::move(Command)),
                        asio::detached);
                }
            });
    }

    void DesktopService::SetAccountLanCredentials(std::string User, std::optional<Digest> Secret)
    {
        Implementation->Post(
            [State = Implementation.get(), User = std::move(User), Secret]() mutable
            {
                if (Secret && !ValidAccountName(User))
                {
                    return;
                }
                State->ApplyAccountLanCredentials(std::move(User), Secret);
                State->Update();
            });
    }

    auto DesktopService::AccountLanCredentials() const
        -> std::pair<std::string, std::optional<Digest>>
    {
        std::scoped_lock Lock(Implementation->AccountLanMutex_);
        return {Implementation->AccountLanUser_, Implementation->AccountLanSecret_};
    }

    void DesktopService::RemoveAccountDevice(Digest Peer)
    {
        Implementation->Post(
            [State = Implementation.get(), Peer]
            {
                if (!State->AccountAuth || State->Account.Busy)
                    throw ProtocolError("请登录账号后管理设备。");
                State->Account.Busy = true;
                State->Account.Status.clear();
                State->Update();
                asio::co_spawn(State->Io,
                    State->ChangeAccount(State->AccountGeneration, {},
                        "UNBIND " + Hex(State->AccountAuth->Access) + ' ' + Hex(Peer), Peer),
                    asio::detached);
            });
    }

    void DesktopService::RefreshAccountDirectory()
    {
        Implementation->Post([State = Implementation.get()] { State->AccountTimer.cancel(); });
    }

    void DesktopService::StartAssistance(std::optional<Digest> Admission, bool Fixed, bool Rotate)
    {
        Implementation->Post(
            [State = Implementation.get(), Admission, Fixed, Rotate]
            {
                if (!State->UsingHub() || !State->ListenInterface)
                    throw ProtocolError("请先配置自建服务并开启本机接收。");
                if (State->Active && State->Active->Info.Origin == ConnectionOrigin::Assistance)
                    throw ProtocolError("请先结束当前协助会话。");
                std::optional<Digest> Key;
                if (Fixed)
                {
                    const auto Path = State->DiagnosticPath.parent_path() / L"support-key.bin";
                    if (!Rotate)
                        Key = Unhex(String(LoadUserSettings(Path)));
                    if (!Key)
                    {
                        Key = RandomDigest();
                        SaveUserSettings(Path, ToBytes(Hex(*Key)));
                    }
                }
                State->EndAssistance();
                auto Command = "RECEIVE " + (Admission ? Hex(*Admission) : std::string("-"));
                if (Key)
                    Command += ' ' + Hex(*Key);
                State->Assistance.Busy = true;
                State->Assistance.Fixed = Fixed;
                State->AssistanceReceiver =
                    std::make_shared<HubLink>(State->Io.get_executor(), State->Client);
                State->Update();
                asio::co_spawn(State->Io,
                    State->ReceiveWorkspace(State->AssistanceReceiver, State->HubGeneration,
                        std::move(Command), true),
                    asio::detached);
            });
    }

    void DesktopService::StopAssistance()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                State->EndAssistance();
                State->Update();
            });
    }

    void DesktopService::ConnectWorkspace(Digest Peer, VideoConfig Quality, void* Window,
        Clock::time_point RequestedAt, QualityPolicy Policy, std::optional<Digest> AssistanceKey)
    {
        Implementation->Post(
            [State = Implementation.get(), Peer, Quality, Window, RequestedAt, Policy, AssistanceKey]
            {
                if (State->Active || State->PairingClient)
                    throw ProtocolError("another operation is in progress");
                if (!State->UsingHub())
                    throw ProtocolError("self-hosted service is disabled");
                if (Peer == State->DeviceIdentity.Fingerprint)
                    throw ProtocolError("请选择另一台设备。");
                const auto Device =
                    std::ranges::find(State->Account.Devices, Peer, &AccountDevice::Fingerprint);
                if (!AssistanceKey &&
                    (!State->AccountAuth || Device == State->Account.Devices.end() || !Device->Online))
                    throw HubUnavailable("the device is offline on the self-hosted service");
                auto Session = std::make_shared<lr::windows::Session>();
                Session->Clicked = RequestedAt;
                Session->Peer = Peer;
                Session->QualityPolicy = Policy;
                Session->AssistanceKey = AssistanceKey;
                Session->Info.Origin =
                    AssistanceKey ? ConnectionOrigin::Assistance : ConnectionOrigin::Account;
                Session->Info.Peer = AssistanceKey ? "协助连接 " + Hex(Peer).substr(0, 12) : Device->Name;
                State->Status.clear();
                State->Active = Session;
                State->PrepareVideo(false);
                const Address Address{State->HubAddress().Ip, State->Options.Control};
                asio::co_spawn(State->Io, State->ViewPeer(Session, Address, Quality, Window), asio::detached);
            });
    }

    void DesktopService::ConfigureInternet(InternetSettings Settings)
    {
        ValidateInternet(Settings, Implementation->Options.TestInternet);
        Implementation->Post(
            [State = Implementation.get(), Settings = std::move(Settings)]
            {
                const bool HubOnly = HubOnlyReceiving(Settings);
                bool ListenerFailed = false;
                if (State->ListenInterface && !HubOnly && !State->Listener)
                {
                    try
                    {
                        State->Listener = State->Bind(*State->ListenInterface, State->Options.Control, false);
                    }
                    catch (const std::exception&)
                    {
                        State->StopListening();
                        ListenerFailed = true;
                    }
                }
                if (HubOnly)
                    State->CloseDirectListener();
                State->StopHubRegistration();
                ++State->AccountGeneration;
                if (State->AccountRequest)
                    State->AccountRequest->Close();
                State->AccountRequest.reset();
                State->AccountAuth.reset();
                if (State->AccountLanSecret_ && !State->AccountLanUser_.empty())
                {
                    State->Account.User = State->AccountLanUser_;
                    State->Account.Online = false;
                    State->Account.Devices.clear();
                    State->Account.LanTag = DeriveAccountLanTag(*State->AccountLanSecret_);
                }
                else
                {
                    State->Account = {};
                }
                State->RestoreAccount = true;
                State->Options.Internet = Settings;
                State->ClosePairing();
                if (State->PairingClient)
                {
                    State->PairingCancelled = true;
                    State->PairingClient->Close();
                }
                if (State->Active && (HubOnly || State->Active->Info.Route != MediaRoute::Lan))
                    State->CloseSession();
                State->StartHubRegistration();
                State->AccountTimer.cancel();
                if (ListenerFailed)
                    State->Status = "局域网端口不可用，已暂停接收。请检查端口后重新开启。";
                State->Update();
            });
    }

    void DesktopService::VerifyRelayEnrollment(InternetSettings Settings, std::optional<Digest> Invitation,
        std::function<void(std::string)> Finished)
    {
        auto* State = Implementation.get();
        ValidateInternet(Settings, State->Options.TestInternet);
        if (!Settings.Enabled || !Settings.UseHub || !Settings.HubCertificate)
            throw ProtocolError("invalid relay enrollment settings");
        asio::co_spawn(State->Io, State->VerifyRelay(std::move(Settings), Invitation),
            [Finished = std::move(Finished)](std::exception_ptr Error, std::string Message)
            { Finished(Error ? "中转登记失败，请稍后重试。" : std::move(Message)); });
    }

    void DesktopService::AllowVirtualDisplay(bool Enabled)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled]
            {
                State->Options.AllowVirtualDisplay = Enabled;
                if (!Enabled && State->Active && State->Active->Info.Hosting &&
                    (State->Active->Info.Requested.VirtualDisplay ||
                        (State->Active->Info.DisplayDevices && State->Active->Info.DisplayDevices->OwnedId)))
                {
                    State->CloseSession();
                }
                State->Update();
            });
    }

    void DesktopService::AllowScreenModes(bool Enabled)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled]
            {
                State->Options.AllowScreenModes = Enabled;
                State->Options.AllowScreenScaling = Enabled;
                if (!Enabled && State->Active && State->Active->Info.Hosting &&
                    State->Active->Info.ScreenModeChanged)
                    State->CloseSession();
                State->Update();
            });
    }

    void DesktopService::ChangeQuality(VideoConfig Quality, std::uint64_t Generation, QualityPolicy Policy)
    {
        const auto Submitted = Clock::now();
        Implementation->Post(
            [State = Implementation.get(), Quality, Generation, Policy, Submitted]
            {
                const auto& Session = State->Active;
                if (Session && !Session->Info.Hosting && Session->Ready && !Session->Stopped &&
                    Session->Info.VideoTransition.empty() &&
                    (!Generation || Session->Info.Generation == Generation))
                {
                    Session->NextQuality.emplace(Quality, Policy);
                    Session->VideoChangeStarted = Submitted;
                    Session->Info.VideoChangeMs.reset();
                    Session->Info.QualityFallback.clear();
                    Session->Info.VideoTransition = "正在核对两端能力…";
                    if (Session->QualityWake)
                        Session->QualityWake->cancel();
                    State->Update();
                }
            });
    }

    void DesktopService::SetFileLimit(unsigned Kbps)
    {
        if (Kbps && (Kbps < 32 || Kbps > MaxNetworkKbps))
            throw ProtocolError("invalid file bandwidth limit");
        Implementation->Post(
            [State = Implementation.get(), Kbps]
            {
                State->Options.FileLimitKbps = Kbps;
                if (State->Active)
                    State->PaceFiles(*State->Active);
            });
    }

    void DesktopService::SetDirect(Digest Peer, bool Allow)
    {
        Implementation->Post(
            [State = Implementation.get(), Peer, Allow]
            {
                auto Next = State->Trust;
                Next.SetDirect(Peer, Allow);
                State->Commit(std::move(Next));
                if (!Allow && State->Active && State->Active->SecureDesktop && State->Active->Peer == Peer)
                {
                    State->CloseSession(true);
                }
                if (!Allow && State->MediaResume && State->MediaResume->Peer == Peer)
                    State->MediaResume.reset();
                State->Update();
            });
    }

    void DesktopService::SetUnattendedAccess(bool Enabled)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled]
            {
                if (!State->Options.ManagedReceiver)
                {
                    return;
                }
                State->UnattendedAccessEnabled_ = Enabled;
                State->Update();
            });
    }

    void DesktopService::SetTrustedLanDirect(bool Enabled)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled]
            {
                if (State->TrustedLanDirectEnabled_ == Enabled)
                {
                    return;
                }
                State->TrustedLanDirectEnabled_ = Enabled;
                State->Update();
            });
    }

    void DesktopService::EndTerminal(std::uint64_t Id)
    {
        Implementation->Post([State = Implementation.get(), Id] { State->Terminals.End(Id); });
    }

    void DesktopService::AllowSecureDesktop(bool Enabled)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled]
            {
                if (State->Options.ManagedReceiver)
                {
                    State->Options.SecureDesktop = Enabled;
                    if (!Enabled && State->Active && State->Active->SecureDesktop)
                    {
                        State->CloseSession(true);
                    }
                    State->Update();
                }
            });
    }

    void DesktopService::Revoke(Digest Peer)
    {
        Implementation->Post(
            [State = Implementation.get(), Peer]
            {
                auto Next = State->Trust;
                if (!Next.Revoke(Peer))
                    return;
                State->Terminals.Revoke(Peer);
                State->Preview_.Clear();
                State->DevPreview_.RevokePeer(Hex(Peer));
                if (State->Active && State->Active->Peer == Peer)
                    State->CloseSession(true);
                if (State->MediaResume && State->MediaResume->Peer == Peer)
                    State->MediaResume.reset();
                State->Commit(std::move(Next));
                State->Update();
            });
    }

    void DesktopService::SendInputEvent(Input Input, std::uint64_t Generation, unsigned Display)
    {
        // 分流策略：
        // 1) 高频指针移动（Move / RelativeMove / RawRelativeMove）走无锁 UDP 快通道（<0.5ms），
        //    丢一帧立即被下一帧覆盖，且记录最新绝对坐标 LastFastMove_；
        // 2) 离散状态边沿（Button / Key / Wheel / Release / Touch / Pen / Text / Gamepad）走有序可靠 SCTP，
        //    确保 Wi-Fi 偶发丢包时绝不丢失 Button Up / Key Up（消除卡键与拖拽粘连）；
        //    并在点击/滚轮前原子附带最新 LastFastMove_，确保点击位置与当前光标严格一致。
        const bool IsMotion = Input.Kind == InputKind::Move || Input.Kind == InputKind::RelativeMove ||
            Input.Kind == InputKind::RawRelativeMove;
        if (IsMotion)
        {
            std::shared_ptr<media::FastInputSender> Fast;
            {
                std::scoped_lock Guard(Implementation->FastInputMutex);
                if (Implementation->FastInputActiveGen == Generation)
                    Fast = Implementation->FastInputActiveSender;
            }
            if (Fast && Fast->TrySend(Input, static_cast<std::uint16_t>(Display)))
            {
                if (Input.Kind == InputKind::Move)
                {
                    std::scoped_lock Guard(Implementation->FastInputMutex);
                    if (Implementation->FastInputActiveGen == Generation)
                    {
                        Implementation->LastFastMove_ = {Input, Display};
                        Implementation->LastFastMoveGen_ = Generation;
                    }
                }
                return;
            }
            Implementation->EnqueueInput(Input, Generation, Display);
            return;
        }
        std::optional<lr::Input> PrecedingMove;
        if (Input.Kind == InputKind::Button || Input.Kind == InputKind::Wheel)
        {
            std::scoped_lock Guard(Implementation->FastInputMutex);
            if (Implementation->LastFastMoveGen_ == Generation && Implementation->LastFastMove_ &&
                Implementation->LastFastMove_->second == Display)
            {
                PrecedingMove = Implementation->LastFastMove_->first;
                Implementation->LastFastMove_.reset();
            }
        }
        Implementation->EnqueueInput(Input, Generation, Display, PrecedingMove);
    }

    void DesktopService::RememberMachinePeer(Peer Peer)
    {
        Implementation->Post(
            [State = Implementation.get(), Peer = std::move(Peer)]() mutable
            {
                if (State->Options.ManagedReceiver && Peer.Fingerprint != State->DeviceIdentity.Fingerprint)
                {
                    Peer.Direct = false;
                    State->Remember(std::move(Peer));
                    State->Update();
                }
            });
    }

    void DesktopService::RefreshMachinePeers(std::vector<Peer> Peers)
    {
        Implementation->Post(
            [State = Implementation.get(), Peers = std::move(Peers)]() mutable
            {
                if (State->Options.MachineIdentity)
                {
                    State->Trust = TrustRegistry(std::move(Peers));
                    State->Update();
                }
            });
    }

    void DesktopService::SendSas(std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Generation]
            {
                const auto& Active = State->Active;
                if (Active && !Active->Info.Hosting && Active->Ready && !Active->Stopped &&
                    Active->Info.Generation == Generation && Active->Info.SasAvailable)
                {
                    Active->SasPending = true;
                    if (Active->QualityWake)
                    {
                        Active->QualityWake->cancel();
                    }
                }
            });
    }

    void DesktopService::SetPrivacyScreen(bool Enabled, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled, Generation]
            {
                const auto& Active = State->Active;
                if (Active && !Active->Info.Hosting && Active->Ready && !Active->Stopped &&
                    Active->Info.Generation == Generation)
                {
                    Active->NextPrivacyBlank = Enabled;
                    if (Active->QualityWake)
                    {
                        Active->QualityWake->cancel();
                    }
                }
            });
    }

    std::shared_ptr<const media::VideoStill> DesktopService::CaptureScreenshot() const
    {
        auto Promise = std::make_shared<std::promise<std::shared_ptr<const media::VideoStill>>>();
        auto Future = Promise->get_future();
        Implementation->Post(
            [State = Implementation.get(), Promise]
            {
                std::shared_ptr<const media::VideoStill> Still;
                const auto& Active = State->Active;
                if (Active && !Active->Info.Hosting && Active->Media && Active->Ready && !Active->Stopped)
                {
                    Still = Active->Media->CopyVideoStill(true);
                }
                Promise->set_value(std::move(Still));
            });
        if (Future.wait_for(2s) == std::future_status::ready)
            return Future.get();
        return {};
    }

    bool DesktopService::StartRecording(std::filesystem::path OutputPath, std::uint64_t Generation)
    {
        auto Promise = std::make_shared<std::promise<bool>>();
        auto Future = Promise->get_future();
        Implementation->Post(
            [State = Implementation.get(), OutputPath = std::move(OutputPath), Generation, Promise]() mutable
            {
                bool Started = false;
                const auto& Active = State->Active;
                if (Active && !Active->Info.Hosting && Active->Media && Active->Ready && !Active->Stopped &&
                    Active->Info.Generation == Generation)
                {
                    Started = Active->Media->StartRecording(OutputPath);
                    Active->Info.Recording = Active->Media->IsRecording();
                    State->Update();
                }
                Promise->set_value(Started);
            });
        if (Future.wait_for(3s) == std::future_status::ready)
            return Future.get();
        return false;
    }

    void DesktopService::StopRecording()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                const auto& Active = State->Active;
                if (Active && !Active->Info.Hosting && Active->Media)
                {
                    Active->Media->StopRecording();
                    Active->Info.Recording = false;
                    State->Update();
                }
            });
    }

    void DesktopService::AllowClipboard(bool Allowed, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Allowed, Generation]
            {
                auto& Session = State->Active;
                if (!Session || !Session->Info.Hosting || !Session->Ready || Session->Stopped ||
                    Session->Info.Generation != Generation || !Session->Info.ClipboardSupported)
                    return;
                Session->Info.ClipboardAllowed = Allowed;
                State->Update();
            });
    }

    void DesktopService::RequestClipboard(bool ReadRemote, std::uint64_t Generation)
    {
        const auto Current = Snapshot().Session;
        if (Current.Hosting || Current.Phase != Phase::Streaming || Current.Generation != Generation ||
            !Current.ClipboardSupported || Current.ClipboardPending)
            return;
        ClipboardContent Content{ClipboardResult::Success, {}};
        if (!ReadRemote)
            Content = Implementation->ReadClipboard();
        Implementation->Post(
            [State = Implementation.get(), ReadRemote, Generation, Content = std::move(Content)]() mutable
            {
                auto& Session = State->Active;
                if (!Session || Session->Info.Hosting || !Session->Ready || Session->Stopped ||
                    Session->Info.Generation != Generation || !Session->Info.ClipboardSupported ||
                    Session->Info.ClipboardPending)
                    return;
                Session->ClipboardRequest.emplace(ClipboardRequest{ReadRemote, std::move(Content)});
                Session->Info.ClipboardPending = true;
                Session->Info.ClipboardResult.reset();
                State->Update();
            });
    }

    void DesktopService::SyncClipboard(bool Enabled, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled, Generation]
            {
                const auto& Session = State->Active;
                if (!Session || Session->Info.Hosting || !Session->Ready || Session->Stopped ||
                    Session->Info.Generation != Generation || !Session->Info.ClipboardSupported)
                    return;
                State->StopClipboardSync(*Session);
                Session->Info.ClipboardSync = Enabled;
                Session->NextClipboardSample = {};
                State->Update();
            });
    }

    void DesktopService::AllowSystemAudio(bool Enabled)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled]
            {
                State->Options.ShareAudio = Enabled;
                if (!Enabled && State->Active && State->Active->Info.Hosting &&
                    State->Active->Info.AudioShared)
                    State->CloseSession();
                State->Update();
            });
    }

    void DesktopService::MuteSystemAudio(bool Muted, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Muted, Generation]
            {
                auto& Session = State->Active;
                if (!Session || Session->Info.Generation != Generation || !Session->Media ||
                    !Session->Info.AudioShared || Session->Stopped)
                    return;
                Session->Media->MuteAudio(Muted);
                Session->Info.AudioMuted = Muted;
                State->Update();
            });
    }

    void DesktopService::SelectDisplay(unsigned Display, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Display, Generation]
            {
                auto& Session = State->Active;
                if (!Session || Session->Info.Generation != Generation || !Session->Media ||
                    Session->Stopped || !Session->Info.VideoTransition.empty() ||
                    Display == Session->Info.Display ||
                    std::ranges::find(Session->Info.Displays, Display, &DisplayMode::Id) ==
                        Session->Info.Displays.end())
                    return;
                Session->NextDisplay = Display;
                Session->VideoChangeStarted = Clock::now();
                Session->Info.VideoChangeMs.reset();
                Session->Info.QualityFallback.clear();
                Session->Info.VideoTransition = "正在核对显示器…";
                if (Session->QualityWake)
                    Session->QualityWake->cancel();
                State->Update();
            });
    }

    void DesktopService::OpenDisplayStream(unsigned Display, void* RenderWindow, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Display, RenderWindow, Generation]
            {
                const auto& Session = State->Active;
                if (!Session || !Generation || Session->Info.Generation != Generation || !Session->Ready ||
                    Session->Stopped || Session->Info.Hosting || !Session->Info.DisplayStreamsSupported ||
                    Display == Session->Info.Display ||
                    std::ranges::find(Session->Info.Displays, Display, &DisplayMode::Id) ==
                        Session->Info.Displays.end())
                    return;
                auto& Streams = Session->Info.DisplayStreams;
                std::erase(Session->Info.ClosedDisplayStreams, Display);
                if (auto Existing = std::ranges::find(Streams, Display, &DisplayStreamInfo::Id);
                    Existing != Streams.end())
                {
                    Session->DisplaySurfaces[Display] = RenderWindow;
                    Existing->Error.clear();
                }
                else if (Streams.size() < MaxDetachedDisplays)
                {
                    Session->DisplaySurfaces.emplace(Display, RenderWindow);
                    Streams.push_back({Display});
                }
                if (Session->QualityWake)
                    Session->QualityWake->cancel();
                State->Update();
            });
    }

    void DesktopService::CloseDisplayStream(unsigned Display)
    {
        Implementation->Post(
            [State = Implementation.get(), Display]
            {
                const auto& Session = State->Active;
                if (!Session || Session->Info.Hosting)
                    return;
                Session->DisplaySurfaces.erase(Display);
                if (std::ranges::find(Session->Info.DisplayStreams, Display, &DisplayStreamInfo::Id) ==
                    Session->Info.DisplayStreams.end())
                {
                    State->ConfirmDisplayStreamClosed(*Session, Display);
                    State->Update();
                }
                if (Session->QualityWake)
                    Session->QualityWake->cancel();
            });
    }

    void DesktopService::SetDisplayStreamFps(unsigned Display, unsigned Fps, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Display, Fps, Generation]
            {
                const auto& Session = State->Active;
                if (!Session || Session->Info.Generation != Generation || Session->Info.Hosting ||
                    !Session->Ready || Session->Stopped)
                    return;
                Session->PendingDisplayRates.emplace_back(Display, Fps);
                if (Session->QualityWake)
                    Session->QualityWake->cancel();
            });
    }

    void DesktopService::SetVoiceUplinkEnabled(bool Enabled, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Enabled, Generation]
            {
                const auto& Session = State->Active;
                if (!Session || Session->Info.Generation != Generation || Session->Info.Hosting ||
                    !Session->Ready || Session->Stopped)
                    return;
                if (Enabled && !Session->VoiceMic)
                {
                    auto WeakSession = std::weak_ptr(Session);
                    auto Executor = State->Io.get_executor();
                    Session->VoiceMic = std::make_unique<VoiceMicSender>(
                        [WeakSession, Executor](std::vector<std::uint8_t> Frame)
                        {
                            if (auto Locked = WeakSession.lock())
                            {
                                {
                                    std::scoped_lock Guard(Locked->VoiceQueueMutex);
                                    while (Locked->PendingVoiceFrames.size() >= 6)
                                        Locked->PendingVoiceFrames.pop_front();
                                    Locked->PendingVoiceFrames.push_back(std::move(Frame));
                                }
                                asio::post(Executor,
                                    [WeakSession]()
                                    {
                                        if (auto S = WeakSession.lock(); S && S->QualityWake)
                                            S->QualityWake->cancel();
                                    });
                            }
                        });
                }
                else if (!Enabled && Session->VoiceMic)
                {
                    Session->VoiceMic->Close();
                    Session->VoiceMic.reset();
                }
                Session->Info.VoiceUplinkActive = static_cast<bool>(Session->VoiceMic);
                State->Update();
            });
    }

    void DesktopService::SetAccessPassword(std::string Password)
    {
        Implementation->Post(
            [State = Implementation.get(), Password = std::move(Password)]() mutable
            {
                if (Password.empty())
                {
                    State->AccessPasswordSet_ = false;
                    State->AccessPasswordSalt_.fill(0);
                    State->AccessPasswordHash_.fill(0);
                }
                else
                {
                    if (RAND_bytes(State->AccessPasswordSalt_.data(),
                            static_cast<int>(State->AccessPasswordSalt_.size())) == 1)
                    {
                        SHA256_CTX Sha{};
                        SHA256_Init(&Sha);
                        SHA256_Update(&Sha, State->AccessPasswordSalt_.data(), State->AccessPasswordSalt_.size());
                        SHA256_Update(&Sha, Password.data(), Password.size());
                        SHA256_Final(State->AccessPasswordHash_.data(), &Sha);
                        State->AccessPasswordSet_ = true;
                    }
                }
                State->Update();
            });
    }

    void DesktopService::SetAccessLocked(bool Locked)
    {
        Implementation->Post(
            [State = Implementation.get(), Locked]
            {
                State->AccessLocked_ = Locked;
                State->Update();
            });
    }

    void DesktopService::SetClientAccessPassword(std::string Password)
    {
        Implementation->Post(
            [State = Implementation.get(), Password = std::move(Password)]() mutable
            {
                State->ClientAccessPassword_ = std::move(Password);
            });
    }

    void DesktopService::SetScreenSize(ScreenSize Size, std::uint64_t Generation, unsigned DisplayId)
    {
        (void)MakeScreenSize(Size);
        Implementation->Post(
            [State = Implementation.get(), Size, Generation, DisplayId]
            {
                const auto& Session = State->Active;
                if (!Session || Session->Info.Generation != Generation || !Session->Media ||
                    Session->Stopped || Session->Info.Hosting ||
                    !Session->Info.VideoTransition.empty())
                    return;
                const bool HasOptions = Session->Info.ScreenModeOptions.has_value() ||
                    (DisplayId && Session->Info.DisplayScreenModes.contains(DisplayId));
                if (!HasOptions)
                    return;
                Session->NextScreenSize = std::make_pair(Size, DisplayId);
                Session->VideoChangeStarted = Clock::now();
                Session->Info.VideoChangeMs.reset();
                Session->Info.QualityFallback.clear();
                Session->Info.VideoTransition = "正在切换被控屏分辨率…";
                if (Session->QualityWake)
                    Session->QualityWake->cancel();
                State->Update();
            });
    }

    void DesktopService::SetScreenScale(unsigned Percent, std::uint64_t Generation, unsigned DisplayId)
    {
        Implementation->Post(
            [State = Implementation.get(), Percent, Generation, DisplayId]
            {
                const auto& Session = State->Active;
                if (!Session || Session->Info.Generation != Generation || !Session->Media ||
                    Session->Stopped || Session->Info.Hosting ||
                    !Session->Info.VideoTransition.empty())
                    return;
                const ScreenScales* Opts = nullptr;
                if (DisplayId)
                {
                    if (const auto It = Session->Info.DisplayScreenScales.find(DisplayId);
                        It != Session->Info.DisplayScreenScales.end())
                        Opts = &It->second;
                }
                if (!Opts && Session->Info.ScreenScaleOptions)
                    Opts = &*Session->Info.ScreenScaleOptions;
                if (!Opts)
                    return;
                if (std::ranges::find(Opts->Values, Percent) == Opts->Values.end())
                    return;
                Session->NextScreenScale = std::make_pair(Percent, DisplayId);
                if (Session->QualityWake)
                    Session->QualityWake->cancel();
            });
    }

    void DesktopService::RequestDisplayScreenOptions(unsigned DisplayId, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), DisplayId, Generation]
            {
                const auto& Session = State->Active;
                if (!Session || Session->Info.Generation != Generation || !Session->Media ||
                    Session->Stopped || Session->Info.Hosting)
                    return;
                Session->NextScreenOptionsDisplay = DisplayId;
                if (Session->QualityWake)
                    Session->QualityWake->cancel();
            });
    }

    void DesktopService::ManageDisplay(DisplayCommand Command, std::uint64_t Generation)
    {
        (void)MakeDisplayCommand(Command);
        Implementation->Post(
            [State = Implementation.get(), Command, Generation]
            {
                const auto& Session = State->Active;
                if (!Session || Session->Info.Hosting || !Session->Ready || Session->Stopped ||
                    Session->Info.Generation != Generation || !Session->Info.ManagedDisplays ||
                    Session->Info.DisplayCommandPending || !Session->Info.VideoTransition.empty())
                    return;
                Session->NextDisplayCommand = Command;
                Session->Info.DisplayCommandPending = true;
                if (Session->QualityWake)
                    Session->QualityWake->cancel();
                State->Update();
            });
    }

    void DesktopService::OfferFile(std::filesystem::path Source, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Source = std::move(Source), Generation]
            {
                const auto& Session = State->Active;
                if (Session && Session->Info.Generation == Generation && Session->Files && Session->Ready &&
                    !Session->Stopped)
                {
                    Session->Files->Offer(Source);
                }
            });
    }

    void DesktopService::OfferClipboardBitmap(Bytes Bitmap, std::uint64_t Generation)
    {
        Implementation->Post(
            [State = Implementation.get(), Bitmap = std::move(Bitmap), Generation]() mutable
            {
                const auto& Session = State->Active;
                if (Session && Session->Info.Generation == Generation && Session->Files && Session->Ready &&
                    !Session->Stopped)
                    Session->Files->OfferBitmap(std::move(Bitmap));
            });
    }

    void DesktopService::ApproveFile(std::optional<std::filesystem::path> Destination,
        std::uint64_t Generation, std::uint64_t Id)
    {
        Implementation->Post(
            [State = Implementation.get(), Destination = std::move(Destination), Generation, Id]() mutable
            {
                const auto& Session = State->Active;
                if (Session && Session->Info.Generation == Generation && Session->Files && Session->Ready &&
                    !Session->Stopped)
                {
                    Session->Files->Decide(Id, std::move(Destination));
                }
            });
    }

    void DesktopService::CancelFile(std::uint64_t Generation, std::uint64_t Id)
    {
        Implementation->Post(
            [State = Implementation.get(), Generation, Id]
            {
                const auto& Session = State->Active;
                if (Session && Session->Info.Generation == Generation && Session->Files)
                    Session->Files->Cancel(Id);
            });
    }

    void DesktopService::SetLocalInteraction(bool Engaged)
    {
        const bool WasEngaged = Implementation->LocalInteraction.exchange(Engaged);
        if (Engaged && !WasEngaged)
            Implementation->Post(
                [State = Implementation.get()]
                {
                    if (State->Active && State->Active->Permit)
                        State->Active->Permit->Release();
                });
    }

    void DesktopService::Interrupted()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                if (State->Options.ManagedReceiver)
                {
                    if (State->PendingConfirmation)
                    {
                        State->Decision = false;
                    }
                    State->ClosePairing();
                }
                else
                {
                    State->StopListening();
                }
                State->CloseSession();
                State->Status = "the desktop was locked or the display changed";
                State->Update();
            });
    }

    void DesktopService::DisplayChanged()
    {
        Implementation->Post(
            [State = Implementation.get()]
            {
                const auto& Session = State->Active;
                if (!Session || !Session->Info.Hosting || !Session->Ready || Session->UpdatingDisplay ||
                    State->Options.TestPattern || State->Options.TestHdr)
                    return;
                if (Clock::now() < Session->SuppressDisplayChangeUntil)
                {
                    (void)RefreshCaptureDisplay(Session->Display);
                    return;
                }
                if (!RefreshCaptureDisplay(Session->Display))
                {
                    State->CloseSession();
                    State->Status = "the capture display mode changed";
                    State->Update();
                }
            });
    }

    DesktopState DesktopService::Snapshot() const
    {
        std::scoped_lock Guard(Implementation->ViewMutex);
        return Implementation->View;
    }

    auto DesktopService::UnattendedAccessEnabled() const -> bool
    {
        std::scoped_lock Guard(Implementation->ViewMutex);
        return Implementation->View.UnattendedAccessEnabled;
    }

    auto DesktopService::TrustedLanDirectEnabled() const -> bool
    {
        std::scoped_lock Guard(Implementation->ViewMutex);
        return Implementation->View.TrustedLanDirectEnabled;
    }

    Digest DesktopService::Fingerprint() const
    {
        return Implementation->DeviceIdentity.Fingerprint;
    }

} // namespace lr::windows
