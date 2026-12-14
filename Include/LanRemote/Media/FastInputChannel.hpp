#pragma once

/** @file
 * @brief 声明基于 Boost.Asio C++20 协程的亚毫秒直连 UDP 输入快通道（SipHash-1-3 认证 + DSCP EF QoS），
 *        彻底绕开单线程 Runtime.Io 队列与 WebRTC SCTP/DTLS 6 层跳点，实现 <0.5ms 鼠标输入到达被控端。
 */

#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Core/Pairing.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace lr::media
{
    /** @brief 直连 UDP 输入快通道的握手元数据（经 TLS 控制通道交换）。 */
    struct FastInputOfferInfo
    {
        std::uint16_t LocalPort = 0;
        std::uint64_t Key0 = 0;
        std::uint64_t Key1 = 0;
        IPv4 PublicIp{};
        std::uint16_t PublicPort = 0;
    };

    /**
     * @brief 被控端直连 UDP 输入快通道接收器：
     *        在独立的网络 I/O 池协程上监听 SipHash-1-3 认证的 32 字节极速输入包，
     *        直接投递给非阻塞 InputWorker 注入线程（零 Runtime.Io 排队），并实时响应亚毫秒 Echo RTT 探针。
     */
    class FastInputReceiver
    {
    public:
        using InputCallback = std::function<void(Input, std::uint16_t DisplayId)>;

        FastInputReceiver(boost::asio::io_context& Io, IPv4 BindIp, InputCallback OnInput,
            bool DiscoverStun = false);
        ~FastInputReceiver();

        FastInputReceiver(const FastInputReceiver&) = delete;
        FastInputReceiver& operator=(const FastInputReceiver&) = delete;

        /** @brief 返回经 TLS 控制通道发送给主控端的握手信息（端口 + 128 位 SipHash 密钥 + 可选 STUN 公网端点）。 */
        [[nodiscard]] auto OfferInfo() const noexcept -> FastInputOfferInfo;
        /** @brief 当主控端回报其局域网/公网端点时，异步发起双向 UDP 打洞以确保跨 NAT 也能走快通道。 */
        void PunchToClient(std::vector<Address> ClientCandidates);
        [[nodiscard]] auto PacketsAccepted() const noexcept -> std::uint64_t;
        void Close();

    private:
        struct Impl;
        std::shared_ptr<Impl> State_;
    };

    /**
     * @brief 主控端直连 UDP 输入快通道发送器：
     *        支持从 Win32 UI/WM_INPUT 线程零锁直发 32 字节 SipHash-1-3 认证 UDP 数据报（<50µs 上线），
     *        同时内建 2Hz 亚毫秒输入链路 Echo 探针，实时上报真实输入往返延迟（InputRttMs）。
     */
    class FastInputSender
    {
    public:
        using CursorCallback = std::function<void(CursorShapeId)>;

        FastInputSender(boost::asio::io_context& Io, const FastInputOfferInfo& Offer,
            std::vector<Address> HostCandidates);
        ~FastInputSender();

        FastInputSender(const FastInputSender&) = delete;
        FastInputSender& operator=(const FastInputSender&) = delete;

        /** @brief 返回本机绑定的 UDP 端口（用于通过控制通道通知被控端协同打洞）。 */
        [[nodiscard]] auto LocalPort() const noexcept -> std::uint16_t;
        /** @brief 快通道是否已通过双向探针验证就绪。 */
        [[nodiscard]] auto Ready() const noexcept -> bool;
        /** @brief 返回最新实测的输入快通道端到端网络 RTT（毫秒）；未测得时返回 -1。 */
        [[nodiscard]] auto InputRttMs() const noexcept -> double;
        /** @brief 返回已通过 UDP 快通道发送的输入包计数。 */
        [[nodiscard]] auto PacketsSent() const noexcept -> std::uint64_t;
        /** @brief 返回最近同步到的远端硬件光标形状。 */
        [[nodiscard]] auto RemoteCursorShape() const noexcept -> CursorShapeId;
        /** @brief 注册远端光标形状变更回调（在低优先级或快通道回包线程触发，调用方应轻量投递至 UI）。 */
        void SetCursorCallback(CursorCallback OnCursor);
        /**
         * @brief 线程安全零阻塞直发高频指针移动事件（可直接从 WM_MOUSEMOVE / WM_INPUT 调用，完全不进 Runtime.Io 队列）。
         * @return 成功通过已验证 UDP 快通道发出返回 true；未就绪或出错返回 false（调用方自动回退 WebRTC DataChannel）。
         */
        [[nodiscard]] auto TrySend(const Input& Event, std::uint16_t DisplayId) noexcept -> bool;
        /**
         * @brief 线程安全直发可靠离散输入（点击/按键/滚轮/释放/触控/压感），附带 15ms 快速重传与 ACK 确认，
         *        可原子携带一条前置绝对移动坐标在同一 32 字节 UDP 包中发出，彻底绕过 WebRTC SCTP 队头阻塞。
         */
        [[nodiscard]] auto TrySendReliable(const Input& Event, std::uint16_t DisplayId,
            std::optional<Input> PrecedingMove = std::nullopt) noexcept -> bool;
        void Close();

    private:
        struct Impl;
        std::shared_ptr<Impl> State_;
    };

} // namespace lr::media
