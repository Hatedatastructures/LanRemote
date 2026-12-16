#pragma once

/** @file
 * @brief Windows 播放端的 48 kHz 双声道 PCM16 缓冲。所有操作由播放端在同一把锁下调用。
 */
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace lr::phone::detail
{
    class PhonePcm
    {
    public:
        static constexpr std::size_t FrameBytes = 4;
        static constexpr std::size_t Capacity = 48000 * FrameBytes * 65 / 1000;

        auto Clear() noexcept -> void
        {
            Head_ = 0;
            Count_ = 0;
        }

        /** @brief 积压超限时按整帧淘汰到半容量，单个超长包只保留最新帧。 */
        auto Push(std::span<const std::uint8_t> Pcm) noexcept -> void
        {
            if (Pcm.empty())
                return;
            if (Pcm.size() > Capacity)
            {
                Clear();
                Pcm = Pcm.subspan(RoundUp(Pcm.size() - Capacity));
            }
            else if (Count_ + Pcm.size() > Capacity)
            {
                Drop(std::min(Count_, RoundUp(Count_ + Pcm.size() - Capacity / 2)));
            }
            const auto Tail = (Head_ + Count_) % Capacity;
            const auto First = std::min(Pcm.size(), Capacity - Tail);
            std::memcpy(Data_.data() + Tail, Pcm.data(), First);
            if (First < Pcm.size())
                std::memcpy(Data_.data(), Pcm.data() + First, Pcm.size() - First);
            Count_ += Pcm.size();
        }

        /** @brief 只交付完整采样帧，未填部分由调用方补静音。 */
        [[nodiscard]] auto Pop(std::span<std::uint8_t> Dst) noexcept -> std::size_t
        {
            const auto Size = std::min(Count_, Dst.size()) / FrameBytes * FrameBytes;
            if (Size == 0)
                return 0;
            const auto First = std::min(Size, Capacity - Head_);
            std::memcpy(Dst.data(), Data_.data() + Head_, First);
            if (First < Size)
                std::memcpy(Dst.data() + First, Data_.data(), Size - First);
            Drop(Size);
            return Size;
        }

    private:
        static constexpr auto RoundUp(std::size_t Size) noexcept -> std::size_t
        {
            return (Size + FrameBytes - 1) / FrameBytes * FrameBytes;
        }

        auto Drop(std::size_t Bytes) noexcept -> void
        {
            Head_ = (Head_ + Bytes) % Capacity;
            Count_ -= Bytes;
        }

        std::array<std::uint8_t, Capacity> Data_;
        std::size_t Head_ = 0;
        std::size_t Count_ = 0;
    };
} // namespace lr::phone::detail
