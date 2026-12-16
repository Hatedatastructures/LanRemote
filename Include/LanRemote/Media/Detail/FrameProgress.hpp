#pragma once

/** @file
 * @brief 单个视频 pad 串行发布帧，允许任意线程读取最近一次完整发布。
 */
#include <LanRemote/Media/Endpoint.hpp>

#include <array>
#include <atomic>
#include <cstdint>

namespace lr::media::detail
{
    class FrameProgress
    {
    public:
        /** @brief 尺寸高低各 16 位。先写非当前槽，再发布完整 64 位计数。 */
        void Publish(std::uint32_t Size = 0) noexcept
        {
            const auto Next = Count_.load(std::memory_order_relaxed) + 1;
            Sizes_[Next & 1].store(Size, std::memory_order_release);
            Count_.store(Next, std::memory_order_release);
        }

        [[nodiscard]] auto Any() const noexcept -> bool
        {
            return Count_.load(std::memory_order_acquire) != 0;
        }

        [[nodiscard]] auto Read() const noexcept -> FrameSample
        {
            for (;;)
            {
                const auto Count = Count_.load(std::memory_order_acquire);
                const auto Size = Sizes_[Count & 1].load(std::memory_order_acquire);
                // 若读到同槽的下一次写入，期间必已发布另一槽，复查计数即可识别。
                if (Count == Count_.load(std::memory_order_acquire))
                    return {Count, Size >> 16, Size & 65535u};
            }
        }

    private:
        std::array<std::atomic<std::uint32_t>, 2> Sizes_{};
        std::atomic<std::uint64_t> Count_{0};
    };
} // namespace lr::media::detail
