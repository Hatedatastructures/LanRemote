#pragma once

/** @file
 * @brief Windows 输入回放内部工作线程、安全检查与触控/手写笔注入辅助声明。
 */

#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <windows.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace lr::windows::detail
{
    /**
     * @brief 判断目标窗口是否属于系统安全/凭据遮罩，禁止普通模式注入。
     * @param Window 命中或前台窗口句柄。
     * @return 属于系统安全提示窗口时返回真。
     */
    [[nodiscard]] auto SystemPromptWindow(HWND Window)
        -> bool;

    /**
     * @brief 判断向目标窗口注入输入是否受 UIPI 完整性级别限制。
     * @param Target 命中的目标窗口句柄。
     * @return 目标完整性高于当前无 UIAccess 进程时返回真。
     */
    [[nodiscard]] auto RequiresHigherIntegrity(HWND Target)
        -> bool;
} // namespace lr::windows::detail

namespace lr::windows
{
    /**
     * @brief 专用零窗口纯 Win32 异步输入线程与合成指针注入辅助入口。
     * @details 托管服务模式复用跨桌面句柄与非阻塞队列，并承担触控与手写笔的内部访问桥接。
     */
    struct InputInjector::InputWorker
    {
        /** @brief 异步队列中的单条待注入输入及其目标显示矩形。 */
        struct QueuedInput
        {
            Input Event{};
            Rect Screen{};
        };

        std::mutex Mutex;
        std::condition_variable Wake;
        std::condition_variable Done;
        std::deque<QueuedInput> Queue;
        std::function<void()> SyncTask;
        bool SyncPending = false;
        bool Stop = false;
        InputInjector* Owner = nullptr;
        HDESK AttachedDesktop = nullptr;
        bool AttachedWinlogon = false;
        Clock::time_point LastDesktopCheck{};
        std::thread Thread;

        // 独立合成指针（触控/手写笔）专用线程：Windows 一旦在线程上调用 InitializeTouchInjection 或
        // CreateSyntheticPointerDevice，便永久禁止该线程再调用 SetThreadDesktop（ERROR_BUSY），
        // 隔离到独立线程可确保主键鼠 InputWorker 永不被污染，毫秒切入 Winlogon/UAC 安全桌面。
        std::mutex PointerMutex;
        std::condition_variable PointerWake;
        std::condition_variable PointerDone;
        std::function<void()> PointerTask;
        bool PointerPending = false;
        bool PointerStop = false;
        std::thread PointerThread;

        explicit InputWorker(InputInjector* OwnerPtr);
        ~InputWorker();

        auto RunOnPointerThread(std::function<void()> Fn) -> void;

        /**
         * @brief 确保工作线程附着在当前活跃输入桌面（Default 或 Winlogon）。
         * @param ForceRefresh 为真时忽略缓存强制重新打开输入桌面。
         * @return 桌面可用并已附着时返回真。
         */
        [[nodiscard]] auto EnsureAttachedDesktop(bool ForceRefresh)
            -> bool;

        /**
         * @brief 将单条输入入队并自动合并尾部连续移动事件。
         * @param Event 待注入输入事件。
         * @param Screen 目标显示器像素矩形。
         */
        auto Enqueue(Input Event, Rect Screen)
            -> void;

        /**
         * @brief 在输入工作线程上同步执行回调并等待完成。
         * @param Fn 待执行的同步任务。
         */
        auto Run(std::function<void()> Fn)
            -> void;

        /**
         * @brief 注入多点触控事件并维护内核触点槽位状态。
         * @param Self 所属输入注入器实例。
         * @param Event 触控输入事件。
         * @param Screen 目标显示器像素矩形。
         * @param IsWinlogon 当前是否处于 Winlogon 桌面。
         * @param IntegrityBlocked 可选的 UIPI 阻断输出标记。
         * @return 成功或被安全遮罩静默吞掉时返回真。
         */
        [[nodiscard]] static auto InjectTouch(InputInjector& Self, Input Event, Rect Screen, bool IsWinlogon,
            bool* IntegrityBlocked)
            -> bool;

        /**
         * @brief 注入手写笔合成指针事件（悬停、压感、倾角与侧键/橡皮擦）。
         * @param Self 所属输入注入器实例。
         * @param Event 手写笔输入事件。
         * @param Screen 目标显示器像素矩形。
         * @param IsWinlogon 当前是否处于 Winlogon 桌面。
         * @param IntegrityBlocked 可选的 UIPI 阻断输出标记。
         * @return 成功或被安全遮罩静默吞掉时返回真。
         */
        [[nodiscard]] static auto InjectPen(InputInjector& Self, Input Event, Rect Screen, bool IsWinlogon,
            bool* IntegrityBlocked)
            -> bool;

        /**
         * @brief 释放当前残留的活跃触点与手写笔接触状态。
         * @param Self 所属输入注入器实例。
         * @param DesktopAvailable 为真时同步通知系统释放合成指针。
         */
        static auto ReleasePointerDevices(InputInjector& Self, bool DesktopAvailable)
            -> void;

        /**
         * @brief 销毁当前注入器持有的合成手写笔设备句柄。
         * @param Self 所属输入注入器实例。
         */
        static auto CleanupPenDevice(InputInjector& Self)
            -> void;
    };
} // namespace lr::windows
