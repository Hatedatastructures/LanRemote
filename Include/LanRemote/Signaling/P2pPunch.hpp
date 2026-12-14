#pragma once

/** @file
 * @brief 声明基于 Boost.Asio C++20 协程的零配置 RFC-5389 STUN 公网映射探测与双向认证 UDP P2P 打洞引擎。
 */

#include <LanRemote/Core/Pairing.hpp>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/udp.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lr
{
    /** @brief STUN 探测得到的本机公网 UDP 反射端点。 */
    struct StunMappedEndpoint
    {
        IPv4 PublicIp{};
        std::uint16_t PublicPort = 0;
        std::string ServerUsed;
    };

    /**
     * @brief 使用已绑定的 Boost.Asio UDP 套接字向公共或自定义 STUN 服务器发起 RFC-5389 Binding Request，
     *        零配置获取当前 NAT 映射的公网 IPv4 与端口（不占用额外端口，保证后续同一套接字可直接打洞）。
     */
    [[nodiscard]] auto DiscoverPublicEndpoint(boost::asio::ip::udp::socket& Socket,
        const std::vector<std::string>& CustomStunServers = {},
        std::chrono::milliseconds Timeout = std::chrono::milliseconds(900))
        -> boost::asio::awaitable<std::optional<StunMappedEndpoint>>;

} // namespace lr
