#pragma once

/** @file
 * @brief 手机局域网媒体接收。只在现有直连通过认证后协商，输入及控制仍走 TCP。
 */
#include <winsock2.h>

#include "PhoneWire.hpp"

namespace lr::phone::detail
{
    inline constexpr std::uint8_t MsgMediaPath = 0x1a;
    inline constexpr std::uint8_t MsgVideoBundle = 0x1b;

    /** @brief 由接收线程独占，借用控制套接字，析构时只关闭本次 UDP 端点。 */
    class PhoneUdp
    {
    public:
        enum class Result
        {
            Tcp,
            Again,
            Media,
            Closed
        };
        using Feedback = std::function<void(std::uint8_t)>;

        explicit PhoneUdp(Feedback Send);
        ~PhoneUdp();
        PhoneUdp(const PhoneUdp&) = delete;
        auto operator=(const PhoneUdp&) -> PhoneUdp& = delete;

        /** @brief 处理加密 TCP 返回的端口、切换标记或回退确认。 */
        auto Control(SOCKET Direct, std::span<const std::uint8_t> Body) -> void;
        /** @brief 复用两条通道，TCP 就绪时由调用方读取，Media 时 Plain 是完整的已认证帧。 */
        [[nodiscard]] auto Poll(SOCKET Direct, Bytes& Plain) -> Result;
        [[nodiscard]] auto Active() const -> bool;
        [[nodiscard]] auto Repairs() const -> unsigned;
        [[nodiscard]] auto Losses() const -> unsigned;

    private:
        struct State;
        std::unique_ptr<State> State_;
    };
} // namespace lr::phone::detail
