#pragma once

#include <LanRemote/Terminal/Terminal.hpp>

#include <algorithm>
#include <memory>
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
            if (BytesValue.empty()) return;
            std::lock_guard Lock(Mutex_);
            Produced_ += BytesValue.size();
            const auto Tail = BytesValue.last(std::min(BytesValue.size(), Capacity));
            const auto At = (Produced_ - Tail.size()) % Capacity;
            const auto First = std::min<std::size_t>(Tail.size(), Capacity - At);
            std::copy_n(Tail.begin(), First, Buffer_.get() + At);
            std::copy(Tail.begin() + First, Tail.end(), Buffer_.get());
        }

        [[nodiscard]] auto Read(std::uint64_t Offset, bool Eof, std::uint8_t Prefix = 0) const -> TerminalOutput
        {
            std::lock_guard Lock(Mutex_);
            if (Offset > Produced_)
            {
                throw std::invalid_argument("invalid terminal output position");
            }
            const auto Oldest = Produced_ - std::min<std::uint64_t>(Produced_, Capacity);
            const auto Start = std::max(Offset, Oldest);
            const auto Count = static_cast<std::size_t>(std::min<std::uint64_t>(Produced_ - Start, 32 * 1024));
            TerminalOutput Result{Start, {}, Eof && Start + Count == Produced_};
            Result.Data.reserve(Prefix + Count);
            Result.Data.resize(Prefix);
            if (Count != 0)
            {
                const auto At = Start % Capacity;
                const auto First = std::min<std::size_t>(Count, Capacity - At);
                const auto* Data = Buffer_.get();
                Result.Data.insert(Result.Data.end(), Data + At, Data + At + First);
                if (First < Count)
                    Result.Data.insert(Result.Data.end(), Data, Data + (Count - First));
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
        // 只读取 [Oldest, Produced_)，该区间内所有字节均由 Append 写入。
        static constexpr std::size_t Capacity = 2 * 1024 * 1024;
        std::unique_ptr<std::uint8_t[]> Buffer_ = std::make_unique_for_overwrite<std::uint8_t[]>(Capacity);
        std::uint64_t Produced_ = 0;
    };
}
