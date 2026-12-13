#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>

namespace hub
{

    enum class GuestAdmission
    {
        Disabled,
        Invite,
        Open
    };

    struct Config
    {
        std::string ListenAddress = "0.0.0.0";
        std::uint16_t ListenPort = 443;
        std::uint16_t TurnTcpPort = 3478;
        std::uint16_t TurnUdpPort = 0;
        unsigned MaxMbps = 100;
        unsigned MaxConnections = 256;
        std::chrono::seconds TicketTtl{30};
        std::chrono::seconds CredentialsTtl{600};
        std::chrono::seconds RelayIdle{300};
        std::filesystem::path Certificate, Key, DeviceFile;
        std::filesystem::path AccountDb, TurnAdmissionFile;
        bool DeviceEnrollment = false;
        GuestAdmission GuestPolicy = GuestAdmission::Disabled;
        std::chrono::seconds OfferTtl{600};
        unsigned MaxGuests = 32, GuestsPerIp = 4, AttemptsPerMinute = 24;
        std::string TurnSecret;
    };

    std::string ReadFile(const std::filesystem::path& Path, std::size_t MaxSize);
    std::string NormalizeId(std::string_view Text);
    using DeviceList = std::set<std::string, std::less<>>;
    DeviceList ReadDevices(const std::filesystem::path& Path);
    Config LoadConfig(const std::filesystem::path& Path);

} // namespace hub
