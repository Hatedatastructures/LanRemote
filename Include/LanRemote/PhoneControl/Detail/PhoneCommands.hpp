#pragma once

/** @file
 * @brief 手机控制命令的有界多生产者、单消费者队列。调用方在队列锁外收发。
 */
#include "PhoneWire.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace lr::phone::detail
{
    struct PhoneCommand
    {
        std::uint8_t Type = 0;
        std::string Body;

        /** @brief 包含内嵌零字节，借用至命令被移动或销毁。 */
        [[nodiscard]] auto Payload() const noexcept -> std::span<const std::uint8_t>
        {
            return {reinterpret_cast<const std::uint8_t*>(Body.data()), Body.size()};
        }

        [[nodiscard]] auto Move() const noexcept -> bool
        {
            return Type == MsgTouch && Body.size() == 6 && Body[0] == 2;
        }
    };

    class PhoneCommands
    {
    public:
        /** @brief 上一轮生产者与消费者均已退出后重开。 */
        auto Start() noexcept -> void
        {
            Stopped_.store(false, std::memory_order_release);
        }

        auto Stop() -> void
        {
            {
                std::scoped_lock Lock(Mutex_);
                Stopped_.store(true, std::memory_order_release);
                while (Count_ > 0)
                    At(--Count_) = {};
            }
            Ready_.notify_one();
        }

        [[nodiscard]] auto Stopped() const noexcept -> bool
        {
            return Stopped_.load(std::memory_order_acquire);
        }

        /** @brief 二进制短命令与 UTF-8 文本共用存储，常用实现的短字符串无需额外分配。 */
        auto Push(std::uint8_t Type, std::initializer_list<std::uint8_t> Bytes) -> void
        {
            Push(Type, std::string(Bytes.begin(), Bytes.end()));
        }

        auto Push(std::uint8_t Type, std::string Body) -> void
        {
            PhoneCommand Next{Type, std::move(Body)};
            std::unique_lock Lock(Mutex_);
            if (Stopped())
                return;
            if (Count_ && Next.Move() && At(Count_ - 1).Move())
            {
                At(Count_ - 1) = std::move(Next);
                return;
            }
            if (Count_ == Slots_.size())
            {
                // 优先舍弃移动。全为离散命令时保持原来的满载策略，移动不得挤掉按键。
                std::size_t Index = 0;
                while (Index < Count_ && !At(Index).Move())
                    ++Index;
                if (Index == Count_)
                {
                    if (Next.Move())
                        return;
                    Index = 0;
                }
                for (; Index > 0; --Index)
                    At(Index) = std::move(At(Index - 1));
                ++Head_;
                --Count_;
            }
            At(Count_++) = std::move(Next);
            if (Count_ != 1)
                return;
            Lock.unlock();
            Ready_.notify_one();
        }

        /** @brief 停止时丢弃排队数据并返回空。仅允许一个线程等待。 */
        [[nodiscard]] auto Wait() -> std::optional<PhoneCommand>
        {
            std::unique_lock Lock(Mutex_);
            Ready_.wait(Lock, [&] { return Stopped() || Count_ != 0; });
            if (Stopped())
                return {};
            --Count_;
            return std::move(Slots_[Head_++ % Slots_.size()]);
        }

    private:
        auto At(std::size_t Index) noexcept -> PhoneCommand&
        {
            return Slots_[(Head_ + Index) % Slots_.size()];
        }

        std::atomic_bool Stopped_{true};
        std::mutex Mutex_;
        std::condition_variable Ready_;
        std::array<PhoneCommand, 64> Slots_;
        std::size_t Head_ = 0;
        std::size_t Count_ = 0;
    };
} // namespace lr::phone::detail
