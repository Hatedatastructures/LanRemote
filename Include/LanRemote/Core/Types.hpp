#pragma once

/** @file
 * @brief 声明核心模块共用的字节、指纹、时钟和协议错误类型。
 */

#include <array>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace lr
{
    /** @brief 持有一段任意协议字节。 */
    using Bytes = std::vector<std::uint8_t>;
    /** @brief 持有 32 字节的指纹或令牌。 */
    using Digest = std::array<std::uint8_t, 32>;
    /** @brief 用于相对计时的单调时钟。 */
    using Clock = std::chrono::steady_clock;

    /** @brief 报告协议字段、版本或长度无效。 */
    class ProtocolError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };
} // namespace lr
