#pragma once

/** @file
 * @brief 媒体和输入通道的 32 位序号比较与去重。
 */
#include <cstdint>
#include <optional>

namespace lr::media::detail
{
    /** @brief 在同一序列且相距不足半圈时，判断本次序号是否更晚。 */
    [[nodiscard]] constexpr auto NewerSequence(std::uint32_t Value, std::uint32_t Previous) noexcept -> bool
    {
        const auto Distance = Value - Previous;
        return Distance != 0 && Distance < 0x80000000u;
    }

    /** @brief 直连视频只提交完整帧。提交失败、断链或积压后须从关键帧恢复。 */
    class DirectVideoOrder
    {
    public:
        enum class Result
        {
            Stale,
            AwaitKey,
            Dropped,
            Accepted
        };

        [[nodiscard]] auto IsNew(std::uint32_t Id) const noexcept -> bool
        {
            return !Last_ || NewerSequence(Id, *Last_);
        }

        auto Lost() noexcept -> void
        {
            Ready_ = false;
        }

        /** @param Push 同步提交当前帧。参数说明是否出现时间线中断，返回真才推进帧号。 */
        template<class Submit>
        [[nodiscard]] auto Offer(std::uint32_t Id, bool Key, std::uint64_t Backlog, Submit Push) -> Result
        {
            if (!IsNew(Id))
                return Result::Stale;
            const bool Gap = Last_ && Id != *Last_ + 1u;
            if (!Key && (!Ready_ || Gap || Backlog >= 4))
            {
                Lost();
                return Gap || Backlog >= 4 ? Result::Dropped : Result::AwaitKey;
            }
            if (!Push(Last_ && (Gap || !Ready_)))
            {
                Lost();
                return Result::Dropped;
            }
            Last_ = Id;
            Ready_ = true;
            return Result::Accepted;
        }

    private:
        std::optional<std::uint32_t> Last_;
        bool Ready_ = false;
    };

    /** @brief 单接收线程的 64 项滑动窗口。掩码为空表示尚未见过第一个序号。 */
    class SequenceWindow
    {
    public:
        /** @return 有效窗口内第一次到达的序号返回真。 */
        [[nodiscard]] auto Accept(std::uint32_t Sequence) noexcept -> bool
        {
            if (!Seen_ || NewerSequence(Sequence, Latest_))
            {
                const auto Step = Sequence - Latest_;
                Seen_ = Step >= 64 ? 1 : (Seen_ << Step) | 1;
                Latest_ = Sequence;
                return true;
            }
            const auto Back = Latest_ - Sequence;
            if (Back >= 64 || (Seen_ & (std::uint64_t{1} << Back)))
            {
                return false;
            }
            Seen_ |= std::uint64_t{1} << Back;
            return true;
        }

    private:
        std::uint32_t Latest_ = 0;
        std::uint64_t Seen_ = 0;
    };
} // namespace lr::media::detail
