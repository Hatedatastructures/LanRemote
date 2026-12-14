#pragma once

/** @file
 * @brief 共享网络大端序编解码工具与有界流式读写器（仅供模块内部使用）。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace lr::detail
{
    /** @brief 按大端序写入 16 位无符号整数到目标字节缓冲。 */
    constexpr auto WriteBe16(std::uint8_t* Dst, std::uint16_t Value) noexcept -> void
    {
        Dst[0] = static_cast<std::uint8_t>((Value >> 8) & 0xFFu);
        Dst[1] = static_cast<std::uint8_t>(Value & 0xFFu);
    }

    /** @brief 按大端序写入 32 位无符号整数到目标字节缓冲。 */
    constexpr auto WriteBe32(std::uint8_t* Dst, std::uint32_t Value) noexcept -> void
    {
        Dst[0] = static_cast<std::uint8_t>((Value >> 24) & 0xFFu);
        Dst[1] = static_cast<std::uint8_t>((Value >> 16) & 0xFFu);
        Dst[2] = static_cast<std::uint8_t>((Value >> 8) & 0xFFu);
        Dst[3] = static_cast<std::uint8_t>(Value & 0xFFu);
    }

    /** @brief 按大端序写入 64 位无符号整数到目标字节缓冲。 */
    constexpr auto WriteBe64(std::uint8_t* Dst, std::uint64_t Value) noexcept -> void
    {
        for (std::size_t I = 0; I < 8; ++I)
        {
            Dst[I] = static_cast<std::uint8_t>((Value >> (56 - I * 8)) & 0xFFu);
        }
    }

    /** @brief 按大端序从源字节缓冲读取 16 位无符号整数。 */
    [[nodiscard]] constexpr auto ReadBe16(const std::uint8_t* Src) noexcept -> std::uint16_t
    {
        return static_cast<std::uint16_t>((std::uint16_t{Src[0]} << 8) | Src[1]);
    }

    /** @brief 按大端序从源字节缓冲读取 32 位无符号整数。 */
    [[nodiscard]] constexpr auto ReadBe32(const std::uint8_t* Src) noexcept -> std::uint32_t
    {
        return (std::uint32_t{Src[0]} << 24) | (std::uint32_t{Src[1]} << 16) |
            (std::uint32_t{Src[2]} << 8) | Src[3];
    }

    /** @brief 按大端序从源字节缓冲读取 64 位无符号整数。 */
    [[nodiscard]] constexpr auto ReadBe64(const std::uint8_t* Src) noexcept -> std::uint64_t
    {
        std::uint64_t Value = 0;
        for (std::size_t I = 0; I < 8; ++I)
        {
            Value = (Value << 8) | Src[I];
        }
        return Value;
    }

    /** @brief 依次写入大端协议字段并持有编码缓冲。 */
    class WireWriter
    {
    public:
        /** @brief 追加字段的低八位。 */
        auto WriteU8(unsigned Value) -> void
        {
            Data_.push_back(static_cast<std::uint8_t>(Value));
        }

        /** @brief 按大端顺序追加字段的低十六位。 */
        auto WriteU16(unsigned Value) -> void
        {
            WriteU8(Value >> 8);
            WriteU8(Value);
        }

        /** @brief 按大端顺序追加三十二位字段。 */
        auto WriteU32(std::uint32_t Value) -> void
        {
            WriteU16(Value >> 16);
            WriteU16(Value);
        }

        /** @brief 追加定长的指纹或令牌。 */
        auto WriteDigest(const Digest& Value) -> void
        {
            Data_.insert(Data_.end(), Value.begin(), Value.end());
        }

        /** @brief 清洗名称并写入长度和字节。 */
        auto WriteName(std::string_view Value) -> void
        {
            auto Bounded = CleanName(Value);
            WriteU8(static_cast<unsigned>(Bounded.size()));
            Data_.insert(Data_.end(), Bounded.begin(), Bounded.end());
        }

        /** @brief 交付已经编码的字节。 */
        auto Finish() && -> Bytes
        {
            return std::move(Data_);
        }

    private:
        Bytes Data_;
    };

    /** @brief 在调用期间借用消息体，按顺序读取并检查边界。 */
    class WireReader
    {
    public:
        /** @brief 从消息体建立借用视图。 */
        explicit WireReader(std::span<const std::uint8_t> Body) : Data_(Body)
        {
        }

        /** @brief 读取一个无符号字节。 */
        auto ReadU8() -> unsigned
        {
            return Take(1)[0];
        }

        /** @brief 按大端顺序读取两个字节。 */
        auto ReadU16() -> unsigned
        {
            const auto High = ReadU8();
            return (High << 8) | ReadU8();
        }

        /** @brief 按大端顺序读取四个字节。 */
        auto ReadU32() -> std::uint32_t
        {
            const auto High = ReadU16();
            return (High << 16) | ReadU16();
        }

        /** @brief 读取定长的指纹或令牌。 */
        auto ReadDigest() -> Digest
        {
            Digest Value{};
            std::ranges::copy(Take(Value.size()), Value.begin());
            return Value;
        }

        /** @brief 读取并验证设备名。 */
        auto ReadName() -> std::string
        {
            const auto Count = ReadU8();
            if (Count == 0 || Count > 96)
            {
                throw ProtocolError("invalid name length");
            }
            auto Result = String(Take(Count));
            if (CleanName(Result) != Result)
            {
                throw ProtocolError("invalid name");
            }
            return Result;
        }

        /** @brief 读取严格为零或一的标志。 */
        auto ReadFlag() -> bool
        {
            const auto Value = ReadU8();
            if (Value > 1)
            {
                throw ProtocolError("invalid flag");
            }
            return Value != 0;
        }

        /** @brief 确认全部输入字节已消费。 */
        auto Finish() -> void
        {
            if (!Data_.empty())
            {
                throw ProtocolError("trailing payload");
            }
        }

        /** @brief 返回尚未消费的剩余字节数。 */
        [[nodiscard]] auto Remaining() const noexcept -> std::size_t
        {
            return Data_.size();
        }

        /** @brief 借用并消耗指定数量的输入字节。 */
        auto Take(std::size_t Count) -> std::span<const std::uint8_t>
        {
            if (Count > Data_.size())
            {
                throw ProtocolError("truncated payload");
            }
            auto Result = Data_.first(Count);
            Data_ = Data_.subspan(Count);
            return Result;
        }

    private:
        std::span<const std::uint8_t> Data_;
    };
} // namespace lr::detail
