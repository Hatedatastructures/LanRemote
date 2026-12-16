#include "Runtime/Helpers.hpp"

#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>

#include <windows.h>
#include <iphlpapi.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lr::windows::runtime
{
    auto VideoSwitchFailure(std::optional<Rejection> Reason)
        -> const char*
    {
        if (Reason == Rejection::Unavailable)
        {
            return "被控端未能启动所选画面的采集或编码。";
        }
        if (Reason == Rejection::Codec)
        {
            return "被控端未能启动所选编码。";
        }
        if (Reason == Rejection::Monitor)
        {
            return "所选显示器已不可用。";
        }
        if (Reason == Rejection::Display)
        {
            return "显示源无法提供所选尺寸或刷新率。";
        }
        if (Reason == Rejection::Hdr)
        {
            return "所选显示器无法提供当前 HDR 设置。";
        }
        if (Reason == Rejection::VirtualDisplay)
        {
            return "被控端未能启用所选虚拟屏模式。";
        }
        return "切换时未能收到新的可用画面。";
    }

    auto RefreshCaptureDisplay(DisplayInfo& Display, bool TestHdr)
        -> bool
    {
        auto Current = ReadDisplayInfo(Display.Monitor);
        if (!Current.Monitor || Current.Id != Display.Id)
        {
            const auto Displays = ActiveDisplays();
            const auto Match = std::ranges::find(Displays, Display.Id, &DisplayInfo::Id);
            if (Match == Displays.end())
            {
                return false;
            }
            Current = *Match;
        }
        if (Current.Bounds.Width != Display.Bounds.Width ||
            Current.Bounds.Height != Display.Bounds.Height || Current.IsVirtual != Display.IsVirtual ||
            Current.Primary != Display.Primary || Current.Refresh != Display.Refresh ||
            (!TestHdr && Current.Hdr != Display.Hdr))
        {
            return false;
        }
        // 增删或改分辨率其他虚拟屏时，Windows 会平移右侧显示器桌面原点或替换 HMONITOR；仅同步句柄与原点而不中断采集。
        Display.Monitor = Current.Monitor;
        Display.Bounds = Current.Bounds;
        return true;
    }

    auto ViewerQuality(VideoConfig Video, QualityPolicy Policy, void* Window)
        -> VideoConfig
    {
        if (!Window || Policy.SizeMode != VideoSizeMode::Viewport)
        {
            return Video;
        }
        MONITORINFO Monitor{sizeof(Monitor)};
        if (!GetMonitorInfoW(
                MonitorFromWindow(static_cast<HWND>(Window), MONITOR_DEFAULTTONEAREST), &Monitor))
        {
            return Video;
        }
        const auto Width = static_cast<unsigned>(Monitor.rcMonitor.right - Monitor.rcMonitor.left);
        const auto Height = static_cast<unsigned>(Monitor.rcMonitor.bottom - Monitor.rcMonitor.top);
        if (Video.VirtualDisplay && (Width > Height) != (Video.MaxWidth > Video.MaxHeight))
        {
            std::swap(Video.MaxWidth, Video.MaxHeight);
        }
        return FitQuality(Video, Width, Height);
    }

    auto UsesSourceProfile(QualityPolicy Policy)
        -> bool
    {
        return Policy.SizeMode == VideoSizeMode::Source && Policy.Mode != QualityMode::Custom;
    }

    auto LocalMonitorRefresh(void* Window)
        -> unsigned
    {
        const auto Monitor = Window
            ? MonitorFromWindow(static_cast<HWND>(Window), MONITOR_DEFAULTTONEAREST)
            : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        const auto Info = ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(Monitor));
        return Info.Refresh >= 15 ? std::clamp(Info.Refresh, 30u, 240u) : 60u;
    }

    auto LocalQualityPath(MediaRoute Route, bool ViaHub, bool Proxied, IPv4 Hub,
        const std::optional<Interface>& TestNetwork) -> bool
    {
        if (Route == MediaRoute::Lan) return true;
        if (Route != MediaRoute::TurnUdp || !ViaHub || Proxied || !Hub.IsLocalRange()) return false;
        if (TestNetwork) return TestNetwork->Address == Hub || TestNetwork->Allows(Hub);
        return RouteTo(Hub).has_value() ||
            std::ranges::any_of(LanInterfaces(), [Hub](const Interface& Network) { return Network.Address == Hub; });
    }

    static auto LocalLinkSpeedKbps(IPv4 LocalIp)
        -> unsigned
    {
        if (LocalIp.Value == 0)
        {
            return 0;
        }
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
            {
                return 0;
            }
            for (auto* Adapter = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(Buffer.data());
                 Adapter != nullptr; Adapter = Adapter->Next)
            {
                if (Adapter->OperStatus != IfOperStatusUp)
                {
                    continue;
                }
                for (auto* Unicast = Adapter->FirstUnicastAddress; Unicast != nullptr;
                     Unicast = Unicast->Next)
                {
                    if (!Unicast->Address.lpSockaddr ||
                        Unicast->Address.lpSockaddr->sa_family != AF_INET)
                    {
                        continue;
                    }
                    const auto* Sin =
                        reinterpret_cast<const sockaddr_in*>(Unicast->Address.lpSockaddr);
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
                        {
                            return static_cast<unsigned>(
                                std::min<std::uint64_t>(SpeedBps / 1000ull, 10'000'000ull));
                        }
                    }
                }
            }
            break;
        }
        return 0;
    }

    auto ResolveWindowQuality(VideoConfig Video, QualityPolicy Policy,
        const SourceCapabilities& Source, bool Local, void* Window, IPv4 LocalIp) -> VideoConfig
    {
        const auto Refresh = Policy.FollowRefresh ? LocalMonitorRefresh(Window) : 0u;
        const auto Link = Local && Policy.AdaptBitrate ? LocalLinkSpeedKbps(LocalIp) : 0u;
        return ResolveSourceQuality(Video, Policy, Source, Local, Refresh, Link);
    }

    auto ResolveSourceQuality(VideoConfig Video, QualityPolicy Policy,
        const SourceCapabilities& Source, bool Local, unsigned LocalRefresh,
        unsigned LocalLinkKbps)
        -> VideoConfig
    {
        if (Policy.FollowRefresh)
        {
            // 帧率跟随主控端显示器刷新率（与 UU 远程一致）；未传入主控刷新率时回退远端刷新率。
            const unsigned TargetRefresh =
                LocalRefresh ? LocalRefresh : (Source.Refresh ? Source.Refresh : 60u);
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
            {
                return Hevc;
            }
            if (Want444)
            {
                Hevc.Chroma = VideoChroma::Yuv420;
                if (media::SupportsHevcVideo(false, Hevc.MaxWidth, Hevc.MaxHeight, false))
                {
                    return Hevc;
                }
            }
        }
        auto H264 = Video;
        H264.Fps = std::min(60u, H264.Fps);
        const auto Hd = Fit(H264, VideoCodec::H264);
        if (Video.Fps <= 60 && Hd.MaxWidth == (Source.Width & ~1u) &&
            Hd.MaxHeight == (Source.Height & ~1u))
        {
            return Hd;
        }
        if (Source.NativeH264)
        {
            const auto Native = Fit(H264, VideoCodec::H264, true);
            if (media::SupportsVideoFormat(false, Native))
            {
                return Native;
            }
        }
        if (Policy.Mode == QualityMode::Performance && Source.Av1)
        {
            const auto Native = Fit(Video, VideoCodec::Av1);
            if (media::SupportsAv1Video(false, Native.MaxWidth, Native.MaxHeight))
            {
                return Native;
            }
        }
        return Hd;
    }

    auto MediaJitter(unsigned Configured, MediaRoute Route, bool Local, QualityPolicy Policy,
        VideoChroma Chroma)
        -> unsigned
    {
        if (Local && Route != MediaRoute::TurnTls && Policy.Mode != QualityMode::Custom)
        {
            // 局域网直连（RTT < 1ms）：标准 4:2:0 压至 2ms 极限延迟；真彩 4:4:4 单帧体积翻倍，保留 12ms 防止 Wi-Fi 突发截断。
            const unsigned LanTarget = Chroma == VideoChroma::Yuv444 ? 12u : 2u;
            return std::min(Configured, Route == MediaRoute::Lan ? LanTarget : 16u);
        }
        if (Route == MediaRoute::Lan)
        {
            return Chroma == VideoChroma::Yuv444 ? std::max(Configured, 12u) : Configured;
        }
        return std::max(Configured, Route == MediaRoute::TurnTls ? 100u : 65u);
    }

    auto StripDirectVideoOffer(std::string& Sdp, std::uint16_t& Port, Digest& Key)
        -> bool
    {
        const auto Pos = Sdp.find(DirectVideoOfferPrefix);
        if (Pos == std::string::npos)
        {
            return false;
        }
        const auto End = Sdp.find("\r\n", Pos);
        if (End == std::string::npos)
        {
            return false;
        }
        const auto Value = std::string_view(Sdp).substr(
            Pos + DirectVideoOfferPrefix.size(), End - (Pos + DirectVideoOfferPrefix.size()));
        const auto Colon = Value.find(':');
        if (Colon == std::string_view::npos)
        {
            return false;
        }
        unsigned ParsedPort = 0;
        const auto PortStr = Value.substr(0, Colon);
        const auto KeyStr = Value.substr(Colon + 1);
        if (PortStr.empty() || KeyStr.size() != 64)
        {
            return false;
        }
        for (const char C : PortStr)
        {
            if (C < '0' || C > '9')
            {
                return false;
            }
            ParsedPort = ParsedPort * 10u + static_cast<unsigned>(C - '0');
        }
        if (ParsedPort == 0 || ParsedPort > 65535u)
        {
            return false;
        }
        const auto HexVal = [](char C) -> int
        {
            if (C >= '0' && C <= '9')
            {
                return C - '0';
            }
            if (C >= 'a' && C <= 'f')
            {
                return 10 + (C - 'a');
            }
            if (C >= 'A' && C <= 'F')
            {
                return 10 + (C - 'A');
            }
            return -1;
        };
        for (std::size_t I = 0; I < 32; ++I)
        {
            const int Hi = HexVal(KeyStr[I * 2]);
            const int Lo = HexVal(KeyStr[I * 2 + 1]);
            if (Hi < 0 || Lo < 0)
            {
                return false;
            }
            Key[I] = static_cast<std::uint8_t>((Hi << 4) | Lo);
        }
        Port = static_cast<std::uint16_t>(ParsedPort);
        Sdp.erase(Pos, (End + 2) - Pos);
        return true;
    }

    auto StripDirectVideoAnswer(std::string& Sdp)
        -> std::optional<std::uint16_t>
    {
        const auto Pos = Sdp.find(DirectVideoAnswerPrefix);
        if (Pos == std::string::npos)
        {
            return {};
        }
        const auto End = Sdp.find("\r\n", Pos);
        if (End == std::string::npos)
        {
            return {};
        }
        const auto PortStr = std::string_view(Sdp).substr(
            Pos + DirectVideoAnswerPrefix.size(), End - (Pos + DirectVideoAnswerPrefix.size()));
        if (PortStr.empty())
        {
            return {};
        }
        unsigned ParsedPort = 0;
        for (const char C : PortStr)
        {
            if (C < '0' || C > '9')
            {
                return {};
            }
            ParsedPort = ParsedPort * 10u + static_cast<unsigned>(C - '0');
        }
        if (ParsedPort == 0 || ParsedPort > 65535u)
        {
            return {};
        }
        Sdp.erase(Pos, (End + 2) - Pos);
        return static_cast<std::uint16_t>(ParsedPort);
    }

    auto StripSdpSuffix(std::string& Sdp, std::string_view Suffix, bool Allowed)
        -> bool
    {
        if (!Allowed || !Sdp.ends_with(Suffix))
        {
            return false;
        }
        Sdp.resize(Sdp.size() - Suffix.size());
        return true;
    }

    auto SameVideoPipeline(const VideoConfig& Current, const VideoConfig& Next)
        -> bool
    {
        return Current.Codec == Next.Codec && Current.Color == Next.Color &&
            Current.Chroma == Next.Chroma && Current.Software == Next.Software &&
            !Current.VirtualDisplay && !Next.VirtualDisplay &&
            Current.JitterMs == Next.JitterMs && Current.NetworkKbps == Next.NetworkKbps;
    }

    auto HubOnlyReceiving(const InternetSettings& Settings)
        -> bool
    {
        return Settings.Enabled && Settings.UseHub &&
            (Settings.RouteMode == RouteMode::Relay || Settings.RouteMode == RouteMode::Proxy);
    }

    auto CheckVideoSource(const VideoConfig& Video, const DisplayInfo& Screen)
        -> std::optional<Rejection>
    {
        if (Video.Codec == VideoCodec::Av1 && Video.MaxWidth == 7680 && Video.MaxHeight == 4320 &&
            (Screen.Bounds.Width != 7680 || Screen.Bounds.Height != 4320 || Screen.Refresh < 30))
        {
            return Rejection::Display;
        }
        if (Video.Color == VideoColor::Hdr10 && !Screen.Hdr)
        {
            return Rejection::Hdr;
        }
        // 不再因主控端刷新率高于被控实体屏而硬拒绝，由 FitVideoConfigToSource 按实体屏上限平滑适配，
        // 开启虚拟屏后则按主控端目标帧率满刷输出。
        return {};
    }

    auto FitVideoConfigToSource(VideoConfig Video, unsigned Width, unsigned Height, unsigned Refresh)
        -> VideoConfig
    {
        const auto Size =
            FitStreamToSource({Video.MaxWidth, Video.MaxHeight, Video.Fps, Video.Kbps}, Width, Height);
        Video.MaxWidth = Size.Width;
        Video.MaxHeight = Size.Height;
        if (Refresh >= 15)
        {
            Video.Fps = std::min(Video.Fps, Refresh);
        }
        return Video;
    }

    auto PreferredDisplay(const std::vector<DisplayInfo>& Displays)
        -> std::vector<DisplayInfo>::const_iterator
    {
        return std::ranges::min_element(Displays, {}, [](const DisplayInfo& Display)
            { return (Display.IsVirtual ? 2 : 0) + (Display.Primary ? 0 : 1); });
    }
} // namespace lr::windows::runtime
