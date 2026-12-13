#pragma once

#include "Config.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace hub
{

    bool ValidName(std::string_view Value);
    std::string DecodeText(std::string_view Hex, std::size_t Minimum, std::size_t Maximum);
    std::string EncodeHex(std::string_view Value);
    std::string PasswordDigest(std::string Password, std::string SaltHex);

    struct Login
    {
        std::int64_t Session = 0;
        std::string Account;

        explicit operator bool() const
        {
            return Session != 0;
        }
    };

    struct Device
    {
        std::string Fingerprint, Label;
    };

    struct PasswordRecord
    {
        std::string Salt, Digest;
    };

    class Accounts
    {
    public:
        explicit Accounts(const std::filesystem::path& Path);
        ~Accounts();
        Accounts(const Accounts&) = delete;
        Accounts& operator=(const Accounts&) = delete;

        std::string Invite(std::string_view Kind);
        bool HasInvite(std::string_view Token, std::string_view Kind);
        bool ConsumeInvite(std::string_view Token, std::string_view Kind);
        std::string InviteRelayDevice(std::string_view Name);
        bool EnrollRelayDevice(std::string_view Token, std::string_view Cert);
        bool RevokeRelayDevice(std::string_view Name);
        DeviceList RelayDevices();
        std::vector<std::string> RelayDeviceNames();
        PasswordRecord Password(std::string_view Name);
        bool SetPassword(std::string_view Name, const PasswordRecord& Record, bool Reset);
        std::string RegisterUser(std::string_view Token, std::string_view Name, const PasswordRecord& Record,
            std::string_view Fingerprint);
        std::string SignIn(std::string_view Name, const PasswordRecord& Verified,
            std::string_view Fingerprint);
        std::string Refresh(std::string_view Token, std::string_view Fingerprint);
        std::string RefreshRetry(std::string_view Token, std::string_view Fingerprint, std::string_view Secret);
        Login Authorize(std::string_view Access, std::string_view Fingerprint);
        bool Logout(const Login& Login);
        bool Bind(const Login& Login, std::string_view Fingerprint, std::string_view Label);
        bool Unbind(const Login& Login, std::string_view Fingerprint);
        bool Bound(const Login& Login, std::string_view Fingerprint);
        std::vector<Device> Directory(const Login& Login);

    private:
        std::string IssueSession(std::string_view Name, std::string_view Fingerprint);
        sqlite3* Db = nullptr;
    };

    int AccountAdmin(const std::filesystem::path& Config, std::string_view Action, std::string_view User);
} // namespace hub
