#pragma once

/** @file
 * @brief DirectLan 收齐一个视频访问单元后，按分块顺序写入唯一的解码缓冲。
 */
#include <LanRemote/Media/Detail/GstHelpers.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace lr::media::detail
{
    inline constexpr std::size_t DirectChunkHeaderSize = 8;
    using DirectChunks = std::span<const std::vector<std::uint8_t>>;

    /** @brief 分块由接收线程借出，返回的缓冲独立持有连续正文。空帧、非法分块或正文分配失败返回空指针。 */
    [[nodiscard]] inline auto DirectBuffer(DirectChunks Parts) -> BufferPtr
    {
        std::size_t Size = 0;
        for (const auto& Part : Parts)
        {
            if (Part.size() <= DirectChunkHeaderSize ||
                Part.size() - DirectChunkHeaderSize > std::numeric_limits<std::size_t>::max() - Size)
                return {};
            Size += Part.size() - DirectChunkHeaderSize;
        }
        if (Size == 0)
            return {};
        auto* Bytes = static_cast<std::uint8_t*>(g_try_malloc(Size));
        if (!Bytes)
            return {};
        auto* Next = Bytes;
        for (const auto& Part : Parts)
        {
            const auto Body = std::span(Part).subspan(DirectChunkHeaderSize);
            std::memcpy(Next, Body.data(), Body.size());
            Next += Body.size();
        }
        // wrapped 接管 g_try_malloc 的存储，最后一个缓冲引用释放时调用 g_free。
        return BufferPtr(gst_buffer_new_wrapped(Bytes, Size));
    }
} // namespace lr::media::detail
