#pragma once

/** @file
 * @brief 声明跨平台 Boost.Asio C++20 协程双池运行时：严格隔离非阻塞网络 I/O 池与计算密集型线程池。
 */

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace lr
{
    /**
     * @brief 跨平台网络 I/O 与计算双池执行器。
     *        - NetworkIoPool（asio::io_context）：专职非阻塞 UDP/TCP/TLS 异步协程读写与亚毫秒输入快通道，严禁执行耗时 CPU 计算。
     *        - ComputePool（asio::thread_pool）：专职 AVX2 RS-FEC 编解码、AES-256-GCM 加解密、SHA-256 文件哈希、剪贴板/截图压缩等计算密集型任务。
     */
    class AsyncRuntime
    {
    public:
        explicit AsyncRuntime(std::size_t IoThreads = 2, std::size_t ComputeThreads = 0)
            : IoGuard_(boost::asio::make_work_guard(IoContext_)),
              ComputePool_(ComputeThreads ? ComputeThreads : DefaultComputeThreads())
        {
            const std::size_t Count = std::clamp<std::size_t>(IoThreads, 1, 4);
            IoThreads_.reserve(Count);
            for (std::size_t Index = 0; Index < Count; ++Index)
            {
                IoThreads_.emplace_back([this] { IoContext_.run(); });
            }
        }

        ~AsyncRuntime()
        {
            Stop();
        }

        AsyncRuntime(const AsyncRuntime&) = delete;
        AsyncRuntime& operator=(const AsyncRuntime&) = delete;

        /** @brief 返回进程共享的双池运行时单例（懒初始化，跨 lr_signaling / lr_media / lr_runtime 复用）。 */
        [[nodiscard]] static auto Shared() -> AsyncRuntime&
        {
            static AsyncRuntime Instance;
            return Instance;
        }

        /** @brief 返回专用于异步网络 I/O 协程的 io_context。 */
        [[nodiscard]] auto IoContext() noexcept -> boost::asio::io_context&
        {
            return IoContext_;
        }

        /** @brief 返回专用于计算密集型任务（FEC/加密/哈希/压缩）的线程池。 */
        [[nodiscard]] auto ComputePool() noexcept -> boost::asio::thread_pool&
        {
            return ComputePool_;
        }

        /** @brief 优雅停止网络 I/O 与计算双池并回收所有工作线程。 */
        void Stop()
        {
            IoGuard_.reset();
            IoContext_.stop();
            for (auto& Thread : IoThreads_)
            {
                if (Thread.joinable())
                    Thread.join();
            }
            IoThreads_.clear();
            ComputePool_.stop();
            ComputePool_.join();
        }

        /**
         * @brief 在 C++20 协程中将计算密集型闭包无缝卸载到 ComputePool 执行，完成后自动恢复回原网络 I/O 协程执行器。
         */
        template <class Fn>
        static auto CoRunCompute(boost::asio::thread_pool& Pool, Fn&& Work)
            -> boost::asio::awaitable<std::invoke_result_t<std::decay_t<Fn>>>
        {
            using ResultType = std::invoke_result_t<std::decay_t<Fn>>;
            auto CallerExec = co_await boost::asio::this_coro::executor;
            co_return co_await boost::asio::async_initiate<decltype(boost::asio::use_awaitable),
                void(std::exception_ptr, ResultType)>(
                [&Pool, CallerExec, Task = std::forward<Fn>(Work)](auto Handler) mutable
                {
                    auto SharedHandler = std::make_shared<std::decay_t<decltype(Handler)>>(std::move(Handler));
                    boost::asio::post(Pool,
                        [CallerExec, SharedHandler = std::move(SharedHandler), Task = std::move(Task)]() mutable
                        {
                            std::exception_ptr Failure;
                            std::optional<ResultType> Value;
                            try
                            {
                                Value.emplace(Task());
                            }
                            catch (...)
                            {
                                Failure = std::current_exception();
                            }
                            boost::asio::post(CallerExec,
                                [SharedHandler = std::move(SharedHandler), Failure = std::move(Failure),
                                    Value = std::move(Value)]() mutable
                                {
                                    if (Failure)
                                    {
                                        (*SharedHandler)(Failure, ResultType{});
                                    }
                                    else
                                    {
                                        (*SharedHandler)(std::exception_ptr{}, std::move(*Value));
                                    }
                                });
                        });
                },
                boost::asio::use_awaitable);
        }

        /** @brief 无返回值特化：将 void 计算任务卸载到 ComputePool 执行并恢复到当前协程执行器。 */
        template <class Fn>
            requires std::is_void_v<std::invoke_result_t<std::decay_t<Fn>>>
        static auto CoRunComputeVoid(boost::asio::thread_pool& Pool, Fn&& Work)
            -> boost::asio::awaitable<void>
        {
            auto CallerExec = co_await boost::asio::this_coro::executor;
            co_await boost::asio::async_initiate<decltype(boost::asio::use_awaitable),
                void(std::exception_ptr)>(
                [&Pool, CallerExec, Task = std::forward<Fn>(Work)](auto Handler) mutable
                {
                    auto SharedHandler = std::make_shared<std::decay_t<decltype(Handler)>>(std::move(Handler));
                    boost::asio::post(Pool,
                        [CallerExec, SharedHandler = std::move(SharedHandler), Task = std::move(Task)]() mutable
                        {
                            std::exception_ptr Failure;
                            try
                            {
                                Task();
                            }
                            catch (...)
                            {
                                Failure = std::current_exception();
                            }
                            boost::asio::post(CallerExec,
                                [SharedHandler = std::move(SharedHandler), Failure = std::move(Failure)]() mutable
                                {
                                    (*SharedHandler)(Failure);
                                });
                        });
                },
                boost::asio::use_awaitable);
        }

    private:
        [[nodiscard]] static auto DefaultComputeThreads() noexcept -> std::size_t
        {
            const auto Hardware = std::thread::hardware_concurrency();
            return std::clamp<std::size_t>(Hardware ? Hardware / 2u : 4u, 2u, 8u);
        }

        boost::asio::io_context IoContext_;
        boost::asio::executor_work_guard<boost::asio::io_context::executor_type> IoGuard_;
        std::vector<std::thread> IoThreads_;
        boost::asio::thread_pool ComputePool_;
    };

} // namespace lr
