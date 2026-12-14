#pragma once

/** @file
 * @brief 统一 Windows 实时多媒体线程调度策略（MMCSS avrt.dll + 1ms 高精度时钟域），消除跨文件重复实现。
 */

#include <LanRemote/Media/DirectLan.hpp>

#ifdef _WIN32
#include <cstdint>

namespace lr::media::detail
{
    /** @brief RAII 提升当前线程的 MMCSS 实时多媒体调度档与线程优先级，析构自动恢复。 */
    class ScopedMmcssPriority
    {
    public:
        /**
         * @brief 为当前线程绑定 MMCSS 任务并可选启用 1ms 高精度时钟域。
         * @param PrimaryTask 首选 MMCSS 任务名（如 L"Pro Audio" 或 L"Games"）。
         * @param FallbackTask 备用 MMCSS 任务名（可为 nullptr）。
         * @param HighResTimer 是否同时绑定 1ms 系统时钟精度。
         * @param PriorityLevel SetThreadPriority 回退/补充级别（默认 THREAD_PRIORITY_HIGHEST = 2）。
         */
        explicit ScopedMmcssPriority(const wchar_t* PrimaryTask = L"Pro Audio",
            const wchar_t* FallbackTask = L"Games", bool HighResTimer = false,
            int PriorityLevel = 2) noexcept;
        ~ScopedMmcssPriority() noexcept;

        ScopedMmcssPriority(const ScopedMmcssPriority&) = delete;
        ScopedMmcssPriority& operator=(const ScopedMmcssPriority&) = delete;

        /** @brief 返回 MMCSS 句柄是否成功注册。 */
        [[nodiscard]] auto Active() const noexcept -> bool
        {
            return MmcssHandle_ != nullptr;
        }

    private:
        void* MmcssHandle_ = nullptr;
        bool HighResTimer_ = false;
    };
} // namespace lr::media::detail
#endif
