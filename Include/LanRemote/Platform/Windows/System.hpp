#pragma once

#include <LanRemote/Core/Input.hpp>

#include <filesystem>

namespace lr::windows
{

    struct Interface
    {
        IPv4 Address;
        unsigned Prefix;
        unsigned Index;
        std::string Name;
        bool InboundFirewallBlocked = false;
        [[nodiscard]] bool Allows(IPv4 Peer) const;
    };

    std::string Utf8(std::wstring_view Text);
    std::wstring Wide(std::string_view Text);
    std::string ComputerName();
    std::vector<Interface> LanInterfaces(bool CheckInboundFirewall = false);
    std::optional<Interface> RouteTo(IPv4 Peer);
    std::filesystem::path AppDataDirectory();
    Rect PrimaryScreen();
    /** @brief 当前控制台输入桌面的可用类型。 */
    enum class ActiveDesktop { Unavailable, Default, Winlogon };
    [[nodiscard]] auto ReadActiveDesktop() -> ActiveDesktop;
    /** @brief 无缓存地检查当前活动输入桌面是否为 Default。 */
    [[nodiscard]] bool InputDesktopIsDefault();
    bool UserDesktopActive();

} // namespace lr::windows
