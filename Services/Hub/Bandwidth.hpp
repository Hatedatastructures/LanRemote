#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#ifdef _WIN32
#include <boost/asio/windows/object_handle.hpp>
#endif
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <list>
#include <memory>

namespace hub
{
    namespace asio = boost::asio;
    using SteadyClock = std::chrono::steady_clock;
    inline constexpr std::size_t BlockSize = 16 * 1024;

    // Each copy direction has at most one queued request. One FIFO per service-wide
    // ingress/egress limit avoids multiplying the allowance by the number of connections.
    class Bandwidth
    {
        struct Request;
        using Pending = std::list<std::shared_ptr<Request>>;

        struct Request
        {
            Request(asio::io_context& Io, std::size_t N) : Wake(Io, SteadyClock::time_point::max()), Bytes(N)
            {
            }

            asio::steady_timer Wake;
            std::size_t Bytes;
            // 仅在 Owner 指向本限速器时 Position 有效。唤醒协程前先解除队列关联。
            Bandwidth* Owner = nullptr;
            Pending::iterator Position;
            bool Granted = false;
        };

    public:
        using Slot = std::shared_ptr<Request>;
        Bandwidth(asio::io_context& Io, unsigned Mbps)
            : Io(Io), Timer(Io),
#ifdef _WIN32
              PreciseTimer(Io),
#endif
              BytesPerSecond(Mbps * 125000.)
        {
#ifdef _WIN32
            if (Mbps)
            {
                // A coarse wake can lose several blocks of earned credit at the burst ceiling.
                const auto Handle = ::CreateWaitableTimerExW(nullptr, nullptr,
                    CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
                if (Handle)
                {
                    boost::system::error_code Ec;
                    PreciseTimer.assign(Handle, Ec);
                    if (Ec)
                        ::CloseHandle(Handle);
                }
            }
#endif
        }

        asio::awaitable<bool> Acquire(Slot& Slot, std::size_t Bytes)
        {
            if (!BytesPerSecond)
                co_return true;
            Refill();
            if (Queue.empty() && Credit >= Bytes)
            {
                Credit -= static_cast<double>(Bytes);
                co_return true;
            }
            auto Request = std::make_shared<Bandwidth::Request>(Io, Bytes);
            Request->Position = Queue.insert(Queue.end(), Request);
            Request->Owner = this;
            Slot = Request;
            if (Queue.size() == 1)
                Schedule();
            if (!Request->Granted)
            {
                boost::system::error_code Ec;
                co_await Request->Wake.async_wait(asio::redirect_error(asio::use_awaitable, Ec));
            }
            Slot.reset();
            co_return Request->Granted;
        }

        void Cancel(Slot& Slot)
        {
            if (!Slot || Slot->Owner != this)
                return;
            const bool First = Slot->Position == Queue.begin();
            Slot->Owner = nullptr;
            Queue.erase(Slot->Position);
            Slot->Wake.cancel();
            if (First)
            {
                ++TimerVersion;
                Timer.cancel();
#ifdef _WIN32
                if (PreciseTimer.is_open())
                {
                    ::CancelWaitableTimer(PreciseTimer.native_handle());
                    PreciseTimer.cancel();
                }
#endif
                Schedule();
            }
        }

    private:
        void Refill()
        {
            const auto Now = SteadyClock::now();
            Credit = std::min<double>(BlockSize,
                Credit + std::chrono::duration<double>(Now - Last).count() * BytesPerSecond);
            Last = Now;
        }

        void Schedule()
        {
            Refill();
            while (!Queue.empty())
            {
                auto& Request = Queue.front();
                const double Charge = static_cast<double>(Request->Bytes);
                if (Credit < Charge)
                {
                    WaitForCredit(std::chrono::ceil<SteadyClock::duration>(
                        std::chrono::duration<double>((Charge - Credit) / BytesPerSecond)));
                    return;
                }
                Credit -= Charge;
                Request->Owner = nullptr;
                Request->Granted = true;
                Request->Wake.cancel();
                Queue.pop_front();
            }
        }

        void WaitForCredit(SteadyClock::duration Delay)
        {
            const auto Version = ++TimerVersion;
            const auto Wake = [this, Version](boost::system::error_code Ec)
            {
                if (!Ec && Version == TimerVersion)
                    Schedule();
            };
#ifdef _WIN32
            if (PreciseTimer.is_open())
            {
                using Tick = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
                LARGE_INTEGER Due{};
                Due.QuadPart = -std::chrono::ceil<Tick>(Delay).count();
                if (::SetWaitableTimer(PreciseTimer.native_handle(), &Due, 0, nullptr, nullptr, FALSE))
                {
                    PreciseTimer.async_wait(
                        [this, Version](boost::system::error_code Ec)
                        {
                            if (Version != TimerVersion)
                                return;
                            if (Ec)
                            {
                                boost::system::error_code Ignored;
                                PreciseTimer.close(Ignored);
                            }
                            Schedule();
                        });
                    return;
                }
            }
#endif
            Timer.expires_after(Delay);
            Timer.async_wait(Wake);
        }

        asio::io_context& Io;
        asio::steady_timer Timer;
#ifdef _WIN32
        asio::windows::object_handle PreciseTimer;
#endif
        std::uint64_t TimerVersion = 0;
        const double BytesPerSecond;
        SteadyClock::time_point Last = SteadyClock::now();
        double Credit = BlockSize;
        Pending Queue;
    };
} // namespace hub
