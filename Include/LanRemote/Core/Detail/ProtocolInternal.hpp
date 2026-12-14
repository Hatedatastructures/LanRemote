#pragma once

/** @file
 * @brief 协议实现单元之间共享的内部解析与校验辅助函数（仅供 lr_core 内部使用）。
 */

#include <LanRemote/Core/WireVideo.hpp>

#include <charconv>
#include <optional>
#include <string_view>

namespace lr::detail
{
    /** @brief 解析无前导零且完整匹配的十进制无符号整数字段。 */
    template<class Integer>
    [[nodiscard]] auto ParseUnsigned(std::string_view Text)
        -> std::optional<Integer>
    {
        Integer Value{};
        if (Text.empty() || (Text.size() > 1 && Text.front() == '0'))
        {
            return {};
        }
        const auto Result = std::from_chars(Text.data(), Text.data() + Text.size(), Value);
        if (Result.ec != std::errc{} || Result.ptr != Text.data() + Text.size())
        {
            return {};
        }
        return Value;
    }

    /** @brief 取出分隔符前的字段并推进输入视图。 */
    [[nodiscard]] inline auto TakeField(std::string_view& Text, char Delimiter)
        -> std::optional<std::string_view>
    {
        const auto Index = Text.find(Delimiter);
        if (Index == Text.npos)
        {
            return {};
        }
        auto Result = Text.substr(0, Index);
        Text.remove_prefix(Index + 1);
        return Result;
    }

    /** @brief 仅在功能启用时返回对应的协议掩码。 */
    [[nodiscard]] constexpr auto FlagBits(bool Enabled, unsigned Mask) noexcept
        -> unsigned
    {
        if (Enabled)
        {
            return Mask;
        }
        return 0;
    }

    /** @brief 检查尺寸和帧率是否命中基础协议支持的 8K AV1 档位。 */
    [[nodiscard]] constexpr auto IsEightK(unsigned Width, unsigned Height, unsigned Fps) noexcept
        -> bool
    {
        return Width == 7680 && Height == 4320 && (Fps == 30 || Fps == 60 || Fps == 120);
    }

    /** @brief 查询指定视频编码格式允许的码率上限。 */
    [[nodiscard]] constexpr auto CodecLimit(VideoCodec Codec) noexcept
        -> unsigned
    {
        if (Codec == VideoCodec::Av1)
        {
            return Av1MaxKbps;
        }
        if (Codec == VideoCodec::Hevc)
        {
            return HevcMaxKbps;
        }
        return MaxVideoKbps;
    }
} // namespace lr::detail
