#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace lr::media::detail
{
    /** @brief 离散输入的有界待确认队列。首发的非阻塞写与登记串行，重传使用批次副本。 */
    template <std::size_t PacketSize>
    class InputRetries
    {
    public:
        using Clock = std::chrono::steady_clock;
        using Packet = std::array<std::uint8_t, PacketSize>;
        static constexpr std::size_t Capacity = 64;

        struct Submission
        {
            bool Sent = false;
            bool Wake = false;
        };

        struct Batch
        {
            std::array<Packet, Capacity> Packets;
            std::size_t Count = 0;
            Clock::time_point Next = Clock::time_point::max();
        };

        InputRetries()
        {
            Pending_.reserve(Capacity);
        }

        /** @brief Write 必须是非阻塞发送，不得重入队列。失败时保留原有待确认项。 */
        [[nodiscard]] auto Send(std::uint32_t Seq, const Packet& Bytes, auto&& Write) -> Submission
        {
            std::scoped_lock Guard(Mutex_);
            if (!Write(Bytes))
            {
                return {};
            }
            if (Pending_.size() == Capacity)
            {
                Pending_.erase(Pending_.begin());
            }
            const auto Deadline = Clock::now() + std::chrono::milliseconds(15);
            Pending_.push_back({Seq, Bytes, Deadline, 0});
            const bool Earlier = Deadline < Wake_;
            Wake_ = std::min(Wake_, Deadline);
            return {true, Earlier};
        }

        auto Clear() -> void
        {
            std::scoped_lock Guard(Mutex_);
            Pending_.clear();
            Wake_ = Clock::time_point::max();
        }

        auto Acknowledge(std::uint32_t Seq) -> void
        {
            std::scoped_lock Guard(Mutex_);
            std::erase_if(Pending_, [Seq](const Entry& Item) { return Item.Seq == Seq; });
        }

        auto Collect(Clock::time_point Now, bool Ready, Batch& Due) -> void
        {
            std::scoped_lock Guard(Mutex_);
            Due.Count = 0;
            Wake_ = Clock::time_point::max();
            if (!Ready)
            {
                Pending_.clear();
            }
            for (auto& Item : Pending_)
            {
                if (Now >= Item.Deadline)
                {
                    if (Item.Retries == 12)
                    {
                        continue;
                    }
                    Due.Packets[Due.Count++] = Item.Bytes;
                    Item.Deadline = Now + std::chrono::milliseconds(++Item.Retries <= 4 ? 15 : 25);
                }
                Wake_ = std::min(Wake_, Item.Deadline);
            }
            std::erase_if(Pending_, [Now](const Entry& Item) { return Item.Deadline <= Now; });
            Due.Next = Wake_;
        }

    private:
        struct Entry
        {
            std::uint32_t Seq;
            Packet Bytes;
            Clock::time_point Deadline;
            unsigned Retries;
        };

        std::mutex Mutex_;
        std::vector<Entry> Pending_;
        Clock::time_point Wake_ = Clock::time_point::max();
    };
} // namespace lr::media::detail
