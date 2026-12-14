#pragma once

/** @file
 * @brief 共享 AES-256-GCM 12 字节方向递增 Nonce 构造工具（供 DirectLan 与 MobileDirectHost 复用）。
 */

#include <LanRemote/Core/Detail/WireCodec.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace lr::media::detail
{
    inline constexpr std::size_t AeadKeySize = 32;
    inline constexpr std::size_t AeadNonceSize = 12;
    inline constexpr std::size_t AeadTagSize = 16;

    /** @brief 构造 12 字节 AES-256-GCM Nonce：[4 字节大端方向前缀][8 字节大端单调序号]。 */
    [[nodiscard]] constexpr auto BuildAeadNonce(std::uint32_t DirectionPrefix,
        std::uint64_t Counter) noexcept -> std::array<std::uint8_t, AeadNonceSize>
    {
        std::array<std::uint8_t, AeadNonceSize> Nonce{};
        lr::detail::WriteBe32(Nonce.data(), DirectionPrefix);
        lr::detail::WriteBe64(Nonce.data() + 4, Counter);
        return Nonce;
    }
} // namespace lr::media::detail
