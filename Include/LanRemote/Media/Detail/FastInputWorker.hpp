#pragma once

#include "WinThreadPolicy.hpp"

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace lr::media::detail
{
    /** @brief 输入快通道独占的执行器。只有一个线程运行它，收包和定时任务天然串行。 */
    class FastInputWorker
    {
    public:
        [[nodiscard]] bool Stopped() const noexcept
        {
            return Stopped_.load(std::memory_order_acquire);
        }

    protected:
        boost::asio::io_context Io_;
        boost::asio::ip::udp::socket Socket_{Io_};
        std::atomic_bool Stopped_{false};

        // 工作线程持有端点直到 run 退出，回调中释放最后一个外部句柄也不会提前销毁执行器。
        void Launch(std::shared_ptr<void> Lifetime, bool Receiver)
        {
            Worker_ = std::thread([this, Keep = std::move(Lifetime), Receiver]
                {
#ifdef _WIN32
                    if (Receiver)
                    {
                        const ScopedMmcssPriority Priority(L"Games", nullptr, false, THREAD_PRIORITY_HIGHEST);
                        Io_.run();
                        return;
                    }
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
                    Io_.run();
                });
        }

        template<class... Timers>
        void Stop(Timers&... Alarms)
        {
            boost::asio::post(Io_,
                [this, &Alarms...]
                {
                    (Alarms.cancel(), ...);
                    boost::system::error_code Ignored;
                    Socket_.close(Ignored);
                    Work_.reset();
                });
        }

        void Join()
        {
            if (Io_.get_executor().running_in_this_thread())
                return;
            std::scoped_lock Lock(JoinMutex_);
            if (Worker_.joinable())
                Worker_.join();
        }

        ~FastInputWorker()
        {
            // 外部 Close 已 join，唯一例外是 run 返回时工作线程自己释放最后一份引用。
            if (Worker_.joinable())
                Worker_.detach();
        }

    private:
        boost::asio::executor_work_guard<boost::asio::io_context::executor_type> Work_{Io_.get_executor()};
        std::mutex JoinMutex_;
        std::thread Worker_;
    };
} // namespace lr::media::detail
