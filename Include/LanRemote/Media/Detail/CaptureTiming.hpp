#pragma once

/** @file
 * @brief DXGI 取帧和 WGC 提交截止时间。强制刷新不占用下一次 DXGI 画面更新时间。
 */
#include <LanRemote/Core/Types.hpp>

#include <algorithm>
#include <chrono>

namespace lr::media::detail
{
    [[nodiscard]] constexpr auto CapturePeriod(unsigned Fps, unsigned Throttle) noexcept
        -> std::chrono::nanoseconds
    {
        return std::chrono::nanoseconds(1'000'000'000 / std::clamp(Throttle ? Throttle : Fps, 1u, 240u));
    }

    [[nodiscard]] constexpr auto CaptureDue(Clock::time_point Next, std::chrono::nanoseconds Period) noexcept
        -> Clock::time_point
    {
        return Next - Period / 4;
    }

    /** @brief WGC 允许提前三分之一周期。120 Hz 及以上沿用无额外等待的回调路径。 */
    [[nodiscard]] constexpr auto WgcDue(Clock::time_point Next, unsigned Fps, unsigned Throttle) noexcept
        -> Clock::time_point
    {
        return (Throttle ? Throttle : Fps) >= 120 ? Clock::time_point{} :
            Next - CapturePeriod(Fps, Throttle) / 3;
    }

    [[nodiscard]] constexpr auto AfterCapture(Clock::time_point Next, Clock::time_point Now,
        std::chrono::nanoseconds Period) noexcept -> Clock::time_point
    {
        if (Now < CaptureDue(Next, Period))
            return Next;
        return (Next == Clock::time_point{} || Next < Now - Period ? Now : Next) + Period;
    }
} // namespace lr::media::detail
