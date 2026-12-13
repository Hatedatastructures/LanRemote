#pragma once

/** @file
 * @brief 声明无锁、无伪共享的单生产者单消费者环形队列（SPSC Ring），用于高频键鼠输入零锁传递。
 */

#include <array>
#include <atomic>
#include <cstddef>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace lr
{
    /**
     * @brief 缓存行对齐的无锁 SPSC 环形缓冲区。
     * @tparam T 元素类型，须可移动或可拷贝。
     * @tparam Capacity 容量，须为 2 的幂且至少为 2。
     */
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
    template <class T, std::size_t Capacity>
    class SpscRing
    {
        static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
            "SpscRing Capacity must be a power of two >= 2");

    public:
        /** @brief 队列可同时容纳的最大有效元素数。 */
        static constexpr std::size_t MaxElements = Capacity - 1;

        /**
         * @brief 生产者端无锁入队（单线程调用）。
         * @param Value 待入队元素。
         * @return 队列未满且入队成功返回真。
         */
        [[nodiscard]] auto TryPush(const T& Value) noexcept(std::is_nothrow_copy_assignable_v<T>)
            -> bool
        {
            const auto Head = Head_.load(std::memory_order_relaxed);
            const auto Next = (Head + 1u) & Mask;
            if (Next == CachedTail_)
            {
                CachedTail_ = Tail_.load(std::memory_order_acquire);
                if (Next == CachedTail_)
                {
                    return false;
                }
            }
            Buffer_[Head] = Value;
            Head_.store(Next, std::memory_order_release);
            return true;
        }

        /**
         * @brief 生产者端无锁移动入队（单线程调用）。
         * @param Value 待入队元素。
         * @return 队列未满且入队成功返回真。
         */
        [[nodiscard]] auto TryPush(T&& Value) noexcept(std::is_nothrow_move_assignable_v<T>)
            -> bool
        {
            const auto Head = Head_.load(std::memory_order_relaxed);
            const auto Next = (Head + 1u) & Mask;
            if (Next == CachedTail_)
            {
                CachedTail_ = Tail_.load(std::memory_order_acquire);
                if (Next == CachedTail_)
                {
                    return false;
                }
            }
            Buffer_[Head] = std::move(Value);
            Head_.store(Next, std::memory_order_release);
            return true;
        }

        /**
         * @brief 消费者端无锁出队（单线程调用）。
         * @param Out 接收出队元素的引用。
         * @return 队列非空并成功取出返回真。
         */
        [[nodiscard]] auto TryPop(T& Out) noexcept(std::is_nothrow_move_assignable_v<T>)
            -> bool
        {
            const auto Tail = Tail_.load(std::memory_order_relaxed);
            if (Tail == CachedHead_)
            {
                CachedHead_ = Head_.load(std::memory_order_acquire);
                if (Tail == CachedHead_)
                {
                    return false;
                }
            }
            Out = std::move(Buffer_[Tail]);
            Tail_.store((Tail + 1u) & Mask, std::memory_order_release);
            return true;
        }

        /** @brief 消费者端批量抽干最多 MaxCount 个元素并依次调用 Handler。 */
        template <class Fn>
        auto Drain(std::size_t MaxCount, Fn&& Handler)
            -> std::size_t
        {
            std::size_t Popped = 0;
            T Item{};
            while (Popped < MaxCount && TryPop(Item))
            {
                Handler(std::move(Item));
                ++Popped;
            }
            return Popped;
        }

        /** @brief 近似查询当前队列元素数（无锁）。 */
        [[nodiscard]] auto SizeApprox() const noexcept
            -> std::size_t
        {
            const auto Head = Head_.load(std::memory_order_acquire);
            const auto Tail = Tail_.load(std::memory_order_acquire);
            return (Head - Tail) & Mask;
        }

        /** @brief 清空队列（须在双端静默时调用）。 */
        auto Reset() noexcept
            -> void
        {
            Head_.store(0, std::memory_order_relaxed);
            Tail_.store(0, std::memory_order_relaxed);
            CachedHead_ = 0;
            CachedTail_ = 0;
        }

    private:
        static constexpr std::size_t Mask = Capacity - 1;
        static constexpr std::size_t CacheLine = 64;

        alignas(CacheLine) std::atomic<std::size_t> Head_{0};
        std::size_t CachedTail_ = 0;

        alignas(CacheLine) std::atomic<std::size_t> Tail_{0};
        std::size_t CachedHead_ = 0;

        alignas(CacheLine) std::array<T, Capacity> Buffer_{};
    };
#ifdef _MSC_VER
#pragma warning(pop)
#endif
} // namespace lr
