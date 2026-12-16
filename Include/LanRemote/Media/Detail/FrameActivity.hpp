#pragma once

/** @file
 * @brief 单个视频 pad 的帧率统计和活动通知。回调串行记录，遥测线程只读最近 32 个样本。
 */
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace lr::media::detail
{
    class FrameActivity
    {
    public:
        /** @brief 同一 pad 按流顺序调用。返回当前帧是否应唤醒接收端界面。 */
        [[nodiscard]] auto Record(std::int64_t Now, bool Notify) noexcept -> bool
        {
            const auto Slot = Next_.load(std::memory_order_relaxed);
            const auto Previous = Times_[(Slot + Count - 1) % Count].load(std::memory_order_relaxed);
            Times_[Slot].store(Now, std::memory_order_release);
            Next_.store((Slot + 1) % Count, std::memory_order_release);
            if (!Notify)
                return false;
            if (Previous <= 0 || Now < Previous || Now - Previous > GapUs)
            {
                Active_ = false;
                return false;
            }
            if (Active_ && Now - Notified_ < 33'000)
                return false;
            Active_ = true;
            Notified_ = Now;
            return true;
        }

        /** @brief 最近一次连续活动的平均帧率。样本不足时返回一秒内保留的帧数。 */
        [[nodiscard]] auto Rate(std::int64_t Now) const noexcept -> double
        {
            const auto Start = Next_.load(std::memory_order_acquire);
            std::array<std::int64_t, Count> Times;
            unsigned Used = 0;
            bool Ordered = true;
            for (unsigned I = 0; I < Count; ++I)
            {
                const auto T = Times_[(Start + I) % Count].load(std::memory_order_acquire);
                if (T <= 0 || T > Now || Now - T > 1'000'000)
                    continue;
                if (Used && T < Times[Used - 1])
                    Ordered = false;
                Times[Used++] = T;
            }
            if (Used < 2)
                return Used;
            // 读者跨过一次覆盖写时，仍按实际读到的时间戳计算。
            if (!Ordered)
                std::sort(Times.begin(), Times.begin() + Used);
            const auto Last = Times[Used - 1];
            if (Now - Last > 350'000)
                return Used;
            auto First = Used - 1;
            while (First && Times[First] > Times[First - 1] &&
                Times[First] - Times[First - 1] <= GapUs && Last - Times[First - 1] <= 300'000)
                --First;
            const auto Span = Last - Times[First];
            return Span < 2'000 ? Used :
                std::clamp((Used - First - 1) / (Span / 1'000'000.0), 1.0, 240.0);
        }

    private:
        static constexpr unsigned Count = 32;
        static constexpr std::int64_t GapUs = 150'000;
        std::array<std::atomic<std::int64_t>, Count> Times_{};
        std::atomic<unsigned> Next_{0};
        std::int64_t Notified_ = 0;
        bool Active_ = false;
    };
} // namespace lr::media::detail
