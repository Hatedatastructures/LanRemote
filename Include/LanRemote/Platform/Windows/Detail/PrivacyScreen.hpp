#pragma once

/** @file
 * @brief 声明主机实体隐私遮罩与断线自动锁屏 RAII 控制器（覆盖 O05）。
 */

#include <atomic>
#include <cstdint>
#include <thread>

namespace lr::windows
{

    /** @brief 隐私屏与断线锁屏策略状态。 */
    struct PrivacyState
    {
        bool BlankDisplayRequested = false;
        bool BlankDisplayActive = false;
        bool LockOnDisconnect = false;
    };

    /**
     * @brief 管理实体屏幕隐私遮罩窗口与离开自动锁屏。
     * @details 遮罩窗口使用 WDA_EXCLUDEFROMCAPTURE，使远控端正常采集桌面而旁人无法看到实体画面；
     *          本机用户随时可按 Escape 或 Ctrl+Alt+Del 解除；析构时强制恢复并按策略锁屏。
     */
    class PrivacyController
    {
    public:
        PrivacyController() = default;
        ~PrivacyController();

        PrivacyController(const PrivacyController&) = delete;
        PrivacyController& operator=(const PrivacyController&) = delete;

        /** @brief 更新隐私屏与断线锁屏策略，返回实际生效结果。 */
        [[nodiscard]] auto Apply(bool BlankDisplay, bool LockOnDisconnect)
            -> PrivacyState;

        /** @brief 会话结束或断线时调用：先撤除实体遮罩，再按策略锁定工作站。 */
        auto EndSession()
            -> void;

        /** @brief 读取当前隐私屏与锁屏策略状态。 */
        [[nodiscard]] auto State() const noexcept
            -> PrivacyState;

    private:
        auto StopOverlay()
            -> void;

        std::atomic<bool> BlankRequested_{false};
        std::atomic<bool> BlankActive_{false};
        std::atomic<bool> LockOnDisconnect_{false};
        std::atomic<bool> Stopping_{false};
        std::atomic<void*> OverlayHwnd_{nullptr};
        std::jthread OverlayThread_;
    };

} // namespace lr::windows
