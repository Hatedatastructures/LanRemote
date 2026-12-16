#pragma once

#include <LanRemote/Core/Input.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <utility>

namespace lr::windows::detail
{
    /** @brief 触控生成的鼠标消息不打断手势。实体鼠标接手时先释放中断的触点。 */
    [[nodiscard]] inline auto IgnoreMouse(bool FromTouch, std::uint32_t Extra, const TouchGesture& Touch,
        auto&& Release) -> bool
    {
        if (FromTouch || (Extra & 0xffffff80u) == 0xff515780u)
        {
            return true;
        }
        if (Touch.Active())
        {
            Release();
        }
        return false;
    }

    /** @brief 单线程窗口的最新有效坐标。失焦时与输入代次一起清空。 */
    struct PointerMoves
    {
        std::optional<Input> Pending;
        Clock::time_point LastEmit{};
        bool Posted = false;

        /** @return 需要立即发送时返回真。排队中的下一条鼠标消息可能在画面外，不能代替冲刷。 */
        [[nodiscard]] auto Queue(Input Move, Clock::time_point Now, auto&& Post) -> bool
        {
            Pending = Move;
            if (Now - LastEmit >= std::chrono::milliseconds(1))
            {
                return true;
            }
            if (!Posted)
            {
                Posted = Post();
            }
            return !Posted;
        }

        /** @brief 同步冲刷不撤回已投递的通知。旧代次的通知不能消费新点。 */
        [[nodiscard]] auto OnMessage(bool Current) -> bool
        {
            return Current && std::exchange(Posted, false) && Pending.has_value();
        }
    };
} // namespace lr::windows::detail
