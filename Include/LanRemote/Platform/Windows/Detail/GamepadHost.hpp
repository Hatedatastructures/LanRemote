#pragma once

/** @file
 * @brief 声明主机侧外接手柄输入状态机与可选 ViGEmBus 动态桥接（覆盖 G03）。
 */

#include <LanRemote/Core/Input.hpp>

#include <array>
#include <cstdint>
#include <mutex>

namespace lr::windows
{

    /** @brief 单台虚拟 XInput 手柄的实时轴与按键状态。 */
    struct GamepadState
    {
        std::uint16_t Buttons = 0;
        std::int16_t LeftStickX = 0;
        std::int16_t LeftStickY = 0;
        std::int16_t RightStickX = 0;
        std::int16_t RightStickY = 0;
        std::uint8_t LeftTrigger = 0;
        std::uint8_t RightTrigger = 0;
        bool Connected = false;
    };

    /**
     * @brief 接收并校验来自移动端/主控端的 `InputKind::Gamepad` 事件，断连时强制归零释放防止粘键。
     */
    class GamepadHost
    {
    public:
        GamepadHost();
        ~GamepadHost();

        GamepadHost(const GamepadHost&) = delete;
        GamepadHost& operator=(const GamepadHost&) = delete;

        /** @brief 探测本机是否存在受支持的虚拟手柄驱动（如 ViGEmClient.dll）。 */
        [[nodiscard]] auto DriverAvailable() const noexcept
            -> bool
        {
            return DriverPresent_;
        }

        /** @brief 应用一条 `InputKind::Gamepad` 事件，返回当前槽位状态。 */
        auto Apply(Input Event)
            -> void;

        /** @brief 释放全部 4 个槽位按键与轴（断连、切后台或切设备时调用，保证 0 粘键）。 */
        auto ReleaseAll()
            -> void;

        /** @brief 读取指定槽位（0..3）当前状态快照。 */
        [[nodiscard]] auto Slot(unsigned Index) const
            -> GamepadState;

    private:
        struct ViGEmRuntime;
        void EnsureViGEmTargetLocked(unsigned Index);
        void SubmitViGEmLocked(unsigned Index);
        void UnplugAllLocked();

        mutable std::mutex Mutex_;
        std::array<GamepadState, 4> Slots_{};
        bool DriverPresent_ = false;
        std::unique_ptr<ViGEmRuntime> ViGEm_;
    };

} // namespace lr::windows
