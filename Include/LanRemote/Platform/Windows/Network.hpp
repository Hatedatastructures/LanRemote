#pragma once

#include <LanRemote/Signaling/Proxy.hpp>

#include <filesystem>

namespace lr::windows
{

    enum class RouteMode
    {
        Automatic,
        Lan,
        Direct,
        Relay,
        Proxy
    };
    enum class PortMapping
    {
        Off,
        Automatic,
        Manual
    };

    std::string_view RouteModeName(RouteMode Mode);
    RouteMode ParseRouteMode(std::string_view Name);
    std::string_view PortMappingName(PortMapping Choice);
    PortMapping ParsePortMapping(std::string_view Name);

    struct InternetSettings
    {
        bool Enabled = false;
        IPv4 Address;
        IPv4 Relay;
        unsigned UdpPort = 3478;
        unsigned TlsPort = 0;
        std::string User;
        std::string Password;
        std::optional<Digest> RelayCertificate;
        bool UseHub = false;
        IPv4 HubAddress{};
        unsigned HubPort = 443;
        std::optional<Digest> HubCertificate{};
        RouteMode RouteMode = RouteMode::Automatic;
        ProxySettings Proxy{};
        PortMapping PortMapping = PortMapping::Off;
        IPv4 MappedAddress;
    };

    void ValidateInternet(const InternetSettings& Settings, bool Loopback = false);
    bool ValidHubAddress(IPv4 Address);
    InternetSettings LoadInternet(const std::filesystem::path& Path);
    void SaveInternet(const std::filesystem::path& Path, const InternetSettings& Settings);
    /** @brief 解码 DPAPI 文件或本机控制通道中使用的网络设置格式。 */
    [[nodiscard]] auto DecodeInternet(std::span<const std::uint8_t> Stored) -> InternetSettings;
    /** @brief 编码当前网络设置，结果可能包含代理和中继凭据。 */
    [[nodiscard]] auto EncodeInternet(const InternetSettings& Settings) -> Bytes;
    std::string TurnUri(const InternetSettings& Settings, std::optional<std::uint16_t> BridgePort = {});

} // namespace lr::windows
