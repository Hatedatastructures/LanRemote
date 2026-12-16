#pragma once

#include <cstdint>
#include <optional>
#include <utility>

namespace lr::windows::detail
{
    /** @brief 仅由工作区消息线程访问。Shell 模态循环退出前不可销毁会话服务。 */
    struct FilePickerState
    {
        struct Request
        {
            std::uint64_t Generation;
            std::uint64_t Id;
            bool Receiving;
        };

        std::optional<Request> Pending;
        std::optional<std::uint64_t> Generation;
        bool Dismissing = false;
        bool Closing = false;

        [[nodiscard]] auto Queue(Request Value) -> bool
        {
            if (Pending || Generation || Closing)
            {
                return false;
            }
            Pending = Value;
            return true;
        }

        [[nodiscard]] auto Begin() -> std::optional<Request>
        {
            if (Pending)
            {
                Generation = Pending->Generation;
            }
            return std::exchange(Pending, std::nullopt);
        }

        [[nodiscard]] auto DeferClose() noexcept -> bool
        {
            if (!Generation)
            {
                return false;
            }
            Closing = true;
            return true;
        }

        /** @return 本次退出选择器后是否需要补发一次主窗口关闭消息。 */
        [[nodiscard]] auto Finish() noexcept -> bool
        {
            Dismissing = false;
            return std::exchange(Generation, std::nullopt).has_value() && Closing;
        }
    };
} // namespace lr::windows::detail
