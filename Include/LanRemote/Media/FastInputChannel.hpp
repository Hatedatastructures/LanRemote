#pragma once

/** @file
 * @brief 声明直连 UDP 输入通道。两端各自持有单线程执行器，输入回调不经过 Runtime.Io。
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
     * @brief 被控端接收器在自己的工作线程上交付输入。首个有效数据报到达后才轮询光标形状。
     * @details 回调内可以关闭或释放接收器。若在前置坐标回调内关闭，当前数据报的后续按键也会取消。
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
        /** @brief 允许重复调用。外部线程等待退出，回调内发起关闭后由工作线程自行收尾。 */
        void Close();

    private:
        struct Impl;
        std::shared_ptr<Impl> State_;
    };

    /**
     * @brief 主控端 UDP 输入发送器。移动走直发路径，离散输入等待确认并按截止时间重试。
     * @details 周期探针更新可用性和往返时间。投递时延由网络、系统调度和对端共同决定。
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
        /** @brief 工作线程通知光标变化，调用方应轻量投递至 UI。关闭后不再保留新回调。 */
        void SetCursorCallback(CursorCallback OnCursor);
        /**
         * @brief 线程安全零阻塞直发高频指针移动事件（可直接从 WM_MOUSEMOVE / WM_INPUT 调用，完全不进 Runtime.Io 队列）。
         * @return 成功通过已验证 UDP 快通道发出返回 true；未就绪或出错返回 false（调用方自动回退 WebRTC DataChannel）。
         */
        [[nodiscard]] auto TrySend(const Input& Event, std::uint16_t DisplayId) noexcept -> bool;
        /**
         * @brief 离散输入可带一个前置绝对坐标。首发非阻塞，最早 15 ms 后重传。
         * @details 在同一把锁下写入和登记，保留最近 64 个未确认包，每包最多重试 12 次。
         * @return 首发成功返回真。通道不可用或写入失败时返回假，由上层选择回退路径。
         */
        [[nodiscard]] auto TrySendReliable(const Input& Event, std::uint16_t DisplayId,
            std::optional<Input> PrecedingMove = std::nullopt) noexcept -> bool;
        /** @brief 在光标回调中关闭时不等待自身，其他调用线程等待执行器退出。 */
        void Close();

    private:
        struct Impl;
        std::shared_ptr<Impl> State_;
    };

} // namespace lr::media
