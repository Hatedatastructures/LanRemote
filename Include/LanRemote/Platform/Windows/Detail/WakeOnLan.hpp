#pragma once

/** @file
 * @brief 声明可信设备 Wake-on-LAN 魔术包构造、本机网卡 MAC 查询与局域网唤醒发送（覆盖 O06）。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace lr::windows
{

    /** @brief 6 字节以太网 MAC 地址。 */
    using MacAddress = std::array<std::uint8_t, 6>;

    /** @brief 标准 102 字节 WOL Magic Packet（6 字节 0xFF + 16 次重复 MAC）。 */
    using MagicPacket = std::array<std::uint8_t, 102>;

    /** @brief 解析 `AA:BB:CC:DD:EE:FF` 或 `AA-BB-CC-DD-EE-FF` 格式 MAC 地址。 */
    [[nodiscard]] auto ParseMacAddress(std::string_view Text)
        -> std::optional<MacAddress>;

    /** @brief 格式化 MAC 地址为大写冒号分隔文本。 */
    [[nodiscard]] auto FormatMacAddress(const MacAddress& Mac)
        -> std::string;

    /** @brief 构造 102 字节标准 Wake-on-LAN 魔术包。 */
    [[nodiscard]] auto BuildMagicPacket(const MacAddress& Mac) noexcept
        -> MagicPacket;

    /** @brief 查询指定局域网 IPv4 对应本机物理网卡的 MAC 地址。 */
    [[nodiscard]] auto LocalAdapterMac(IPv4 LocalAddress)
        -> std::optional<MacAddress>;

    /** @brief 向指定广播地址（默认受限广播 255.255.255.255，UDP 端口 9）发送 WOL 魔术包。 */
    [[nodiscard]] auto SendWakeOnLan(const MacAddress& Mac, IPv4 BroadcastIp = IPv4{0xFFFFFFFFu},
        std::uint16_t Port = 9)
        -> bool;

} // namespace lr::windows
