#pragma once

#include <LanRemote/Terminal/Terminal.hpp>

#include <algorithm>
#include <mutex>
#include <stdexcept>

namespace lr::terminal
{
    /** @brief 单调字节水位和定长回放缓冲，两种 PTY 使用相同的截断和重放规则。 */
    class OutputHistory
    {
    public:
        auto Append(std::span<const std::uint8_t> BytesValue) -> void
        {
            std::lock_guard Lock(Mutex_);
            Produced_ += BytesValue.size();
            const auto Tail = BytesValue.last(std::min(BytesValue.size(), Buffer_.size()));
            const auto At = (Produced_ - Tail.size()) % Buffer_.size();
            const auto First = std::min<std::size_t>(Tail.size(), Buffer_.size() - At);
            std::copy_n(Tail.begin(), First, Buffer_.data() + At);
            std::copy(Tail.begin() + First, Tail.end(), Buffer_.begin());
        }

        [[nodiscard]] auto Read(std::uint64_t Offset, bool Eof) const -> TerminalOutput
        {
            std::lock_guard Lock(Mutex_);
            if (Offset > Produced_)
            {
                throw std::invalid_argument("invalid terminal output position");
            }
            const auto Oldest = Produced_ - std::min<std::uint64_t>(Produced_, Buffer_.size());
            const auto Start = std::max(Offset, Oldest);
            const auto Count = static_cast<std::size_t>(std::min<std::uint64_t>(Produced_ - Start, 32 * 1024));
            TerminalOutput Result{Start, Bytes(Count), Eof && Start + Count == Produced_};
            if (Count != 0)
            {
                const auto At = Start % Buffer_.size();
                const auto First = std::min<std::size_t>(Count, Buffer_.size() - At);
                std::copy_n(Buffer_.data() + At, First, Result.Data.begin());
                std::copy_n(Buffer_.data(), Count - First, Result.Data.begin() + First);
            }
            return Result;
        }

        [[nodiscard]] auto Size() const -> std::uint64_t
        {
            std::lock_guard Lock(Mutex_);
            return Produced_;
        }

    private:
        mutable std::mutex Mutex_;
        Bytes Buffer_ = Bytes(2 * 1024 * 1024);
        std::uint64_t Produced_ = 0;
    };
}
