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

    /** @brief UDP P2P 打洞协商参数。 */
    struct P2pPunchConfig
    {
        /** @brief 由控制通道 TLS 会话派生的 128 位 SipHash-1-3 认证密钥。 */
        std::uint64_t Key0 = 0;
        std::uint64_t Key1 = 0;
        /** @brief 对端候选地址列表（含局域网地址、STUN 公网反射地址及端口预测偏移）。 */
        std::vector<Address> PeerCandidates;
        /** @brief 总打洞超时（默认 1600ms，局域网通常 <2ms 成功，公网穿透通常 30~180ms 成功）。 */
        std::chrono::milliseconds Timeout{1600};
        /** @brief 打洞探测包发送间隔。 */
        std::chrono::milliseconds ProbeInterval{40};
    };

    /** @brief 打洞结果：包含已验证双向可达的最优直连端点及实测 RTT。 */
    struct P2pPunchResult
    {
        boost::asio::ip::udp::endpoint PeerEndpoint;
        double RttMs = 0.0;
    };

    /**
     * @brief 使用已绑定的 Boost.Asio UDP 套接字向公共或自定义 STUN 服务器发起 RFC-5389 Binding Request，
     *        零配置获取当前 NAT 映射的公网 IPv4 与端口（不占用额外端口，保证后续同一套接字可直接打洞）。
     */
    [[nodiscard]] auto DiscoverPublicEndpoint(boost::asio::ip::udp::socket& Socket,
        const std::vector<std::string>& CustomStunServers = {},
        std::chrono::milliseconds Timeout = std::chrono::milliseconds(900))
        -> boost::asio::awaitable<std::optional<StunMappedEndpoint>>;

    /**
     * @brief 在已绑定的 Boost.Asio UDP 套接字上并发执行双向认证 UDP 打洞（SipHash-1-3 签名防伪造），
     *        同时覆盖局域网直连、全锥/受限锥 NAT 穿透与轻度对称 NAT 端口步进预测（±1..±3）。
     */
    [[nodiscard]] auto PunchUdpPeer(boost::asio::ip::udp::socket& Socket, P2pPunchConfig Config)
        -> boost::asio::awaitable<std::optional<P2pPunchResult>>;

} // namespace lr
