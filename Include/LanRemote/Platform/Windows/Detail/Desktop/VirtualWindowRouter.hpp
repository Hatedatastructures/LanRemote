#pragma once

/** @file
 * @brief 虚拟扩展屏新启动应用窗口自动路由：在非主虚拟屏内点击/按键后，将 Windows 误开到主屏的新顶层窗口自动归位至该虚拟屏。
 */

#ifdef _WIN32

#include <LanRemote/Core/Input.hpp>

#include <memory>

namespace lr::windows
{
    /** @brief 事件驱动（SetWinEventHook）的扩展屏新窗口归位路由器，零轮询开销。 */
    class VirtualWindowRouter
    {
    public:
        VirtualWindowRouter();
        ~VirtualWindowRouter();

        VirtualWindowRouter(const VirtualWindowRouter&) = delete;
        VirtualWindowRouter& operator=(const VirtualWindowRouter&) = delete;

        /** @brief 用户在非主扩展虚拟屏触发点击/按键时激活 3.5 秒窗口路由窗口期。 */
        auto ArmForDisplay(Rect DisplayBounds) -> void;

        /** @brief 用户切回主屏操作时立即解除路由，绝不干扰主屏新开窗口。 */
        auto Disarm() -> void;

    private:
        struct RouterState;
        std::unique_ptr<RouterState> State_;
    };
} // namespace lr::windows

#endif
