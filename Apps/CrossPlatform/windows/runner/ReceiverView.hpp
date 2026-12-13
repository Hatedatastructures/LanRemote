#pragma once

#include <windows.h>

/** @brief 协调普通工作区和独立接收管理窗口的显隐。 */
class ReceiverView final
{
public:
    explicit ReceiverView(HWND Window) noexcept;

    ~ReceiverView();

    ReceiverView(const ReceiverView&) = delete;

    auto operator=(const ReceiverView&) -> ReceiverView& = delete;

    void Track() noexcept;

    [[nodiscard]] auto Open() noexcept -> bool;

    void Bind(HWND Workspace) noexcept;

    void Publish(bool Visible) noexcept;

    [[nodiscard]] auto HandleMessage(UINT Message, WPARAM Parameter, LPARAM Value) noexcept -> bool;

    [[nodiscard]] auto IsHidden() const noexcept -> bool;

private:
    void Restore() noexcept;

    HWND Window_;
    HWND Receiver_ = nullptr;
    HWND Workspace_ = nullptr;
    bool Hidden_ = false;
};
