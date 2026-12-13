#include <LanRemote/Platform/Windows/Network.hpp>
#include <LanRemote/Platform/Windows/Credentials.hpp>

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace lr::windows
{
    namespace
    {

        bool ValidCredential(std::string_view Value)
        {
            return Value.size() <= 256 &&
                std::ranges::none_of(Value, [](unsigned char C) { return C < 32 || C == 127; });
        }

        std::string EscapeUri(std::string_view Value)
        {
            constexpr std::string_view Digits = "0123456789ABCDEF";
            std::string Result;
            for (const unsigned char C : Value)
            {
                if ((C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '-' ||
                    C == '_' || C == '.' || C == '~')
                {
                    Result.push_back(static_cast<char>(C));
                }
                else
                {
                    Result += {'%', Digits[C >> 4], Digits[C & 15]};
                }
            }
            return Result;
        }

    } // namespace

    std::string_view RouteModeName(RouteMode Mode)
    {
        switch (Mode)
        {
        case RouteMode::Automatic:
            return "auto";
        case RouteMode::Lan:
            return "lan";
        case RouteMode::Direct:
            return "direct";
        case RouteMode::Relay:
            return "relay";
        case RouteMode::Proxy:
            return "proxy";
        }
        throw ProtocolError("invalid route mode");
    }

    RouteMode ParseRouteMode(std::string_view Name)
    {
        for (auto Mode :
            {RouteMode::Automatic, RouteMode::Lan, RouteMode::Direct, RouteMode::Relay, RouteMode::Proxy})
        {
            if (RouteModeName(Mode) == Name)
                return Mode;
        }
        throw ProtocolError("invalid route mode");
    }

    std::string_view PortMappingName(PortMapping Choice)
    {
        switch (Choice)
        {
        case PortMapping::Off:
            return "off";
        case PortMapping::Automatic:
            return "auto";
        case PortMapping::Manual:
            return "manual";
        }
        throw ProtocolError("invalid port mapping choice");
    }

    PortMapping ParsePortMapping(std::string_view Name)
    {
        for (auto Choice : {PortMapping::Off, PortMapping::Automatic, PortMapping::Manual})
        {
            if (PortMappingName(Choice) == Name)
                return Choice;
        }
        throw ProtocolError("invalid port mapping choice");
    }

    bool ValidHubAddress(IPv4 Ip)
    {
        return Ip.IsPublicUnicast() || Ip.IsLocalRange() || Ip.Value == 0x7f000001;
    }

    void ValidateInternet(const InternetSettings& Settings, bool Loopback)
    {
        RouteModeName(Settings.RouteMode);
        PortMappingName(Settings.PortMapping);
        ValidateProxy(Settings.Proxy);
        if (Settings.RouteMode == RouteMode::Proxy && Settings.Proxy.Type == ProxyType::None)
            throw ProtocolError("proxy route requires a configured proxy");
        if ((Settings.MappedAddress.Value && !Settings.MappedAddress.IsPublicUnicast()) ||
            (Settings.PortMapping == PortMapping::Manual && !Settings.MappedAddress.Value))
            throw ProtocolError("手动端口映射需要路由器的公网 IPv4。");
        const auto Allowed = [Loopback](IPv4 Ip)
        { return Ip.IsPublicUnicast() || (Loopback && Ip.Value == 0x7f000001u); };
        if ((Settings.HubAddress.Value && !ValidHubAddress(Settings.HubAddress)) || !Settings.HubPort ||
            Settings.HubPort > 65535 ||
            (Settings.UseHub && (!Settings.HubAddress.Value || !Settings.HubCertificate)))
            throw ProtocolError("invalid self-hosted server settings");
        if ((Settings.Address.Value && !Allowed(Settings.Address)) ||
            (Settings.Relay.Value && !Allowed(Settings.Relay)) || Settings.UdpPort > 65535 ||
            Settings.TlsPort > 65535 || !ValidCredential(Settings.User) ||
            !ValidCredential(Settings.Password) || Settings.User.find(':') != Settings.User.npos ||
            Settings.User.empty() != Settings.Password.empty() ||
            ((!Settings.User.empty() || Settings.TlsPort) && !Settings.Relay.Value) ||
            (Settings.TlsPort && (!Settings.RelayCertificate || Settings.User.empty())))
        {
            throw ProtocolError("invalid Internet or TURN settings");
        }
    }

    InternetSettings LoadInternet(const std::filesystem::path& Path)
    {
        return DecodeInternet(LoadUserSettings(Path));
    }

    auto DecodeInternet(std::span<const std::uint8_t> Stored) -> InternetSettings
    {
        if (Stored.empty())
            return {};
        if (Stored.size() > 8192)
            throw ProtocolError("invalid saved Internet settings size");
        std::istringstream File(String(Stored));
        InternetSettings Value;
        std::string Signature, Pin;
        if (!(File >> Signature >> Value.Enabled >> Value.Address.Value >> Value.Relay.Value >>
                Value.UdpPort >> Value.TlsPort >> std::quoted(Value.User) >> std::quoted(Value.Password) >>
                Pin) ||
            (Signature != "LRNET1" && Signature != "LRNET2" && Signature != "LRNET3" &&
                Signature != "LRNET4") ||
            (Pin != "-" && !(Value.RelayCertificate = Unhex(Pin))))
        {
            throw ProtocolError("invalid saved Internet settings");
        }
        if (Signature != "LRNET1" &&
            (!(File >> Value.UseHub >> Value.HubAddress.Value >> Value.HubPort >> Pin) ||
                (Pin != "-" && !(Value.HubCertificate = Unhex(Pin)))))
            throw ProtocolError("invalid saved self-hosted server settings");
        if (Signature == "LRNET3" || Signature == "LRNET4")
        {
            std::string Route, Type, Mapping;
            if (!(File >> Route >> Type >> std::quoted(Value.Proxy.Host) >> Value.Proxy.Port >>
                    std::quoted(Value.Proxy.User) >> std::quoted(Value.Proxy.Password) >> Mapping))
                throw ProtocolError("invalid saved route or proxy settings");
            Value.RouteMode = ParseRouteMode(Route);
            Value.Proxy.Type = ParseProxyType(Type);
            Value.PortMapping = ParsePortMapping(Mapping);
            if (Signature == "LRNET4" && !(File >> Value.MappedAddress.Value))
                throw ProtocolError("invalid saved mapping address");
            if (Signature == "LRNET3" && Value.PortMapping == PortMapping::Manual)
                Value.PortMapping = PortMapping::Off;
        }
        File >> std::ws;
        if (!File.eof())
            throw ProtocolError("invalid saved Internet settings");
        ValidateInternet(Value);
        return Value;
    }

    void SaveInternet(const std::filesystem::path& Path, const InternetSettings& Value)
    {
        SaveUserSettings(Path, EncodeInternet(Value));
    }

    auto EncodeInternet(const InternetSettings& Value) -> Bytes
    {
        ValidateInternet(Value);
        std::ostringstream File;
        const bool Extended = Value.RouteMode != RouteMode::Automatic || Value.Proxy != ProxySettings{} ||
            Value.PortMapping != PortMapping::Off || Value.MappedAddress.Value;
        const bool EncodeHub = Extended || Value.UseHub || Value.HubAddress.Value || Value.HubPort != 443 ||
            Value.HubCertificate.has_value();
        File << (Extended           ? "LRNET4 "
                        : EncodeHub ? "LRNET2 "
                                    : "LRNET1 ")
             << Value.Enabled << ' ' << Value.Address.Value << ' ' << Value.Relay.Value << ' '
             << Value.UdpPort << ' ' << Value.TlsPort << ' ' << std::quoted(Value.User) << ' '
             << std::quoted(Value.Password) << ' '
             << (Value.RelayCertificate ? Hex(*Value.RelayCertificate) : "-");
        if (EncodeHub)
            File << ' ' << Value.UseHub << ' ' << Value.HubAddress.Value << ' ' << Value.HubPort << ' '
                 << (Value.HubCertificate ? Hex(*Value.HubCertificate) : "-");
        if (Extended)
            File << ' ' << RouteModeName(Value.RouteMode) << ' ' << ProxyTypeName(Value.Proxy.Type) << ' '
                 << std::quoted(Value.Proxy.Host) << ' ' << Value.Proxy.Port << ' '
                 << std::quoted(Value.Proxy.User) << ' ' << std::quoted(Value.Proxy.Password) << ' '
                 << PortMappingName(Value.PortMapping) << ' ' << Value.MappedAddress.Value;
        return ToBytes(File.str());
    }

    std::string TurnUri(const InternetSettings& Settings, std::optional<std::uint16_t> BridgePort)
    {
        return "turn://" + EscapeUri(Settings.User) + ':' + EscapeUri(Settings.Password) + '@' +
            (BridgePort ? "127.0.0.1" : Settings.Relay.Str()) + ':' +
            std::to_string(BridgePort.value_or(static_cast<std::uint16_t>(Settings.UdpPort))) +
            (BridgePort ? "?transport=tcp" : "?transport=udp");
    }

} // namespace lr::windows
