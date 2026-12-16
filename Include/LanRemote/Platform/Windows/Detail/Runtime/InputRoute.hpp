#pragma once

/** @file
 * @brief 同一代次的快通道与有序通道之间交接指针位置。
 */

#include <LanRemote/Core/Input.hpp>

#include <cstdint>
#include <optional>
#include <utility>

namespace lr::windows::runtime
{
    /** @brief 调用方在输入锁内发送，换代或恢复时销毁上一个位置。 */
    class InputRoute
    {
    public:
        struct Delivery
        {
            bool Sent;                        ///< 已从快通道发送。
            std::optional<Input> Before = {}; ///< 回退时需要补发的快通道坐标。
        };

        /** @brief 只发送一次。普通通道已有的移动无需在回退时重复入队。 */
        [[nodiscard]] auto Send(auto& Fast, Input Event, unsigned Display) -> Delivery
        {
            const auto Target = static_cast<std::uint16_t>(Display);
            switch (Event.Kind)
            {
            case InputKind::Move:
                Position_ = Event;
                Display_ = Display;
                Direct_ = Fast.TrySend(Event, Target);
                return {Direct_};
            case InputKind::RelativeMove:
            case InputKind::RawRelativeMove:
                Position_.reset();
                return {Fast.TrySend(Event, Target)};
            case InputKind::Release:
                Position_.reset();
                break;
            case InputKind::Button:
            case InputKind::Wheel:
                if (Display == Display_ && Position_)
                {
                    const auto Point = std::exchange(Position_, std::nullopt);
                    const bool Sent = Fast.TrySendReliable(Event, Target, Point);
                    return {Sent, !Sent && Direct_ ? Point : std::nullopt};
                }
                break;
            case InputKind::DisplayTarget:
                Position_.reset();
                return {false};
            case InputKind::CaptureCursor:
                return {false};
            default:
                break;
            }
            return {Fast.TrySendReliable(Event, Target)};
        }

    private:
        std::optional<Input> Position_;
        unsigned Display_ = 0;
        bool Direct_ = false;
    };
} // namespace lr::windows::runtime
