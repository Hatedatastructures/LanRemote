/** @file
 * @brief 用真实限速队列重放重复取消、队首重排和回调投递。全程只用单线程本地执行器。
 */
#include <utility>
#include <boost/asio.hpp>
#include "Bandwidth.hpp"

#include <algorithm>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace
{
    auto Check(bool Condition) -> void
    {
        if (!Condition)
        {
            throw std::runtime_error("unexpected bandwidth completion");
        }
    }

    auto Trial(std::mt19937& Random, unsigned Limit) -> void
    {
        namespace Asio = boost::asio;
        Asio::io_context Io;
        hub::Bandwidth Budget(Io, Limit);
        const std::size_t Count = 16 + Random() % 240;
        std::vector<hub::Bandwidth::Slot> Slots(Count);
        std::vector<int> Results(Count, -1);
        std::vector<int> Expected(Count, 1);
        std::vector<std::size_t> Delivered;
        for (std::size_t I = 0; I < Count; ++I)
        {
            // 头两笔用完整块耗尽信用并排队，后续小笔请求不可超越队首。
            const auto Bytes = I < 2 ? hub::BlockSize : 1u + Random() % 12u;
            Asio::co_spawn(Io, Budget.Acquire(Slots[I], Bytes),
                [&, I](std::exception_ptr Error, bool Granted)
                {
                    Check(!Error && Results[I] == -1 && !Slots[I]);
                    Results[I] = Granted;
                    if (Granted)
                    {
                        Delivered.push_back(I);
                    }
                });
        }
        Io.poll();
        Check(Results.front() == 1);
        if (Limit && Slots[1])
        {
            // 按打乱的顺序取消部分尾部，再取消队首。重复调用必须等价于一次。
            std::vector<std::size_t> Order(Count - 2);
            std::iota(Order.begin(), Order.end(), 2);
            std::shuffle(Order.begin(), Order.end(), Random);
            Order.resize(Random() % (Order.size() + 1));
            Order.push_back(1);
            for (const auto I : Order)
            {
                Check(Slots[I] && Results[I] == -1);
                Expected[I] = 0;
                Budget.Cancel(Slots[I]);
                Budget.Cancel(Slots[I]);
            }
        }
        if (Io.stopped())
        {
            Io.restart();
        }
        Io.run();
        Check(Results == Expected);
        Check(std::ranges::is_sorted(Delivered));
        for (auto& Slot : Slots)
        {
            Check(!Slot);
            Budget.Cancel(Slot);
        }
    }
} // namespace

int main()
try
{
    std::mt19937 Random(0x4c524251);
    for (unsigned I = 0; I < 64; ++I)
    {
        Trial(Random, 1);
        Trial(Random, 0);
    }
    std::cout << "128 bandwidth queue trials passed\n";
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
