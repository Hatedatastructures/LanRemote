#include "Config.hpp"

#include <charconv>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace hub
{
    namespace
    {
        std::string_view Trim(std::string_view S)
        {
            const auto Start = S.find_first_not_of(" \t\r");
            if (Start == S.npos)
                return {};
            return S.substr(Start, S.find_last_not_of(" \t\r") - Start + 1);
        }

        template <class F>
        void Lines(const std::filesystem::path& Path, std::size_t MaxSize, F Visit)
        {
            auto Data = ReadFile(Path, MaxSize);
            if (Data.starts_with("\xEF\xBB\xBF"))
                Data.erase(0, 3);
            std::istringstream Input(std::move(Data));
            for (std::string Line; std::getline(Input, Line);)
            {
                auto S = Trim(Line);
                if (!S.empty() && !S.starts_with('#'))
                    Visit(S);
            }
        }
    } // namespace

    std::string ReadFile(const std::filesystem::path& Path, std::size_t MaxSize)
    {
        std::ifstream In(Path, std::ios::binary | std::ios::ate);
        const auto Size = In.tellg();
        if (Size < 0 || static_cast<std::uintmax_t>(Size) > MaxSize)
            throw std::runtime_error("cannot read configuration or identity file within size limit");
        std::string Data(static_cast<std::size_t>(Size), '\0');
        In.seekg(0);
        if (!In.read(Data.data(), static_cast<std::streamsize>(Data.size())) || Data.find('\0') != Data.npos)
            throw std::runtime_error("invalid configuration or identity file");
        return Data;
    }

    std::string NormalizeId(std::string_view Text)
    {
        if (Text.size() != 64)
            return {};
        std::string Result(Text);
        for (auto& C : Result)
        {
            if (C >= 'A' && C <= 'F')
                C = static_cast<char>(C + 'a' - 'A');
            if (!(C >= '0' && C <= '9') && !(C >= 'a' && C <= 'f'))
                return {};
        }
        return Result;
    }

    Config LoadConfig(const std::filesystem::path& Path)
    {
        if (!Path.is_absolute())
            throw std::runtime_error("--config requires an absolute path");
        std::map<std::string, std::string, std::less<>> Values;
        Lines(Path, 64 * 1024,
            [&](std::string_view Line)
            {
                const auto Pos = Line.find('=');
                if (Pos == Line.npos)
                    throw std::runtime_error("expected key=value");
                const auto Key = Trim(Line.substr(0, Pos)), Value = Trim(Line.substr(Pos + 1));
                if (Key.empty() || Value.empty() || !Values.emplace(Key, Value).second)
                    throw std::runtime_error("empty or duplicate configuration setting");
            });
        auto Take = [&](const char* Name, std::string Fallback = {})
        {
            auto Node = Values.extract(Name);
            return Node.empty() ? Fallback : std::move(Node.mapped());
        };
        auto File = [&](const char* Name)
        {
            const auto Value = Take(Name);
            if (Value.empty())
                throw std::runtime_error(std::string("missing setting ") + Name);
            return Path.parent_path() /
                std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(Value.data()), Value.size()));
        };
        auto Number = [&](const char* Name, unsigned Fallback, unsigned Max, unsigned Min = 1)
        {
            const auto Value = Take(Name);
            if (Value.empty())
                return Fallback;
            unsigned N = 0;
            const auto [End, Error] = std::from_chars(Value.data(), Value.data() + Value.size(), N);
            if (Error != std::errc{} || End != Value.data() + Value.size() || N < Min || N > Max)
                throw std::runtime_error(std::string("invalid numeric setting ") + Name);
            return N;
        };
        Config C;
        C.ListenAddress = Take("listen_address", C.ListenAddress);
        C.ListenPort = static_cast<std::uint16_t>(Number("listen_port", C.ListenPort, 65535));
        C.TurnTcpPort = static_cast<std::uint16_t>(Number("turn_tcp_port", C.TurnTcpPort, 65535));
        C.TurnUdpPort = static_cast<std::uint16_t>(Number("turn_udp_port", C.TurnUdpPort, 65535));
        if (C.ListenPort == C.TurnTcpPort)
            throw std::runtime_error("TURN backend port must differ from hub port");
        C.MaxConnections = Number("max_connections", C.MaxConnections, 16384);
        C.MaxMbps = Number("max_mbps", C.MaxMbps, 100000, 0);
        C.TicketTtl = std::chrono::seconds(Number("ticket_ttl_seconds", 30, 120));
        C.CredentialsTtl = std::chrono::seconds(Number("credentials_ttl_seconds", 600, 3600));
        C.RelayIdle = std::chrono::seconds(Number("relay_idle_seconds", 300, 86400));
        C.Certificate = File("cert");
        C.Key = File("key");
        C.DeviceFile = File("devices");
        auto OptionalPath = [&](const char* Name) -> std::filesystem::path
        {
            auto Value = Take(Name);
            return Value.empty()
                ? std::filesystem::path{}
                : Path.parent_path() /
                    std::filesystem::path(
                        std::u8string_view(reinterpret_cast<const char8_t*>(Value.data()), Value.size()));
        };
        C.AccountDb = OptionalPath("account_db");
        C.TurnAdmissionFile = OptionalPath("turn_admission_file");
        const auto Enrollment = Take("device_enrollment", "off");
        if (Enrollment != "on" && Enrollment != "off")
            throw std::runtime_error("invalid device_enrollment");
        C.DeviceEnrollment = Enrollment == "on";
        if (C.DeviceEnrollment && (C.AccountDb.empty() || C.TurnAdmissionFile.empty()))
            throw std::runtime_error("device enrollment requires account_db and turn_admission_file");
        auto Admission = Take("guest_admission", "off");
        if (Admission == "invite")
            C.GuestPolicy = GuestAdmission::Invite;
        else if (Admission == "open")
            C.GuestPolicy = GuestAdmission::Open;
        else if (Admission != "off")
            throw std::runtime_error("invalid guest_admission");
        if (C.AccountDb.empty() &&
            (C.GuestPolicy != GuestAdmission::Disabled || !C.TurnAdmissionFile.empty()))
            throw std::runtime_error("v2 options require account_db");
        C.OfferTtl = std::chrono::seconds(Number("offer_ttl_seconds", 600, 600));
        C.MaxGuests = Number("max_guest_connections", C.MaxGuests, 1024);
        C.GuestsPerIp = Number("guest_connections_per_ip", C.GuestsPerIp, 128);
        C.AttemptsPerMinute = Number("attempts_per_ip_minute", C.AttemptsPerMinute, 1000);
        const auto SecretFile = File("turn_secret_file");
        if (!C.TurnAdmissionFile.empty())
        {
            const auto Target = std::filesystem::weakly_canonical(C.TurnAdmissionFile);
            for (const auto& Other : {C.DeviceFile, C.AccountDb, Path, C.Certificate, C.Key, SecretFile})
            {
                std::error_code Ec;
                if (Target == std::filesystem::weakly_canonical(Other) ||
                    std::filesystem::equivalent(Target, Other, Ec))
                    throw std::runtime_error("TURN admission output must be a separate file");
            }
        }
        C.TurnSecret = ReadFile(SecretFile, 4096);
        if (C.TurnSecret.ends_with('\n'))
            C.TurnSecret.pop_back();
        if (C.TurnSecret.ends_with('\r'))
            C.TurnSecret.pop_back();
        if (C.TurnSecret.empty() || C.TurnSecret.find_first_of("\r\n") != C.TurnSecret.npos)
            throw std::runtime_error("TURN secret file must contain a single nonempty line");
        if (!Values.empty())
            throw std::runtime_error("unknown configuration setting");
        return C;
    }

    DeviceList ReadDevices(const std::filesystem::path& Path)
    {
        DeviceList Devices;
        Lines(Path, 1024 * 1024,
            [&](std::string_view Line)
            {
                auto Id = NormalizeId(Line);
                if (Id.empty())
                    throw std::runtime_error("invalid SHA-256 device fingerprint in allowlist");
                Devices.insert(std::move(Id));
            });
        return Devices;
    }
} // namespace hub
