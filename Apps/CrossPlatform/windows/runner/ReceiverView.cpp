#include "ReceiverView.hpp"

#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>

#include <array>
#include <string_view>

namespace
{
    namespace Win = lr::windows;

    constexpr UINT_PTR ReturnTimer = 0x4c55;
    constexpr UINT ReturnPollMs = 250;

    [[nodiscard]] auto IsWorkspace(HWND Window) noexcept -> bool
    {
        if (!Window)
        {
            return false;
        }
        DWORD Process = 0;
        GetWindowThreadProcessId(Window, &Process);
        DWORD CurrentSession = 0;
        DWORD WorkspaceSession = 0;
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &CurrentSession) ||
            !ProcessIdToSessionId(Process, &WorkspaceSession))
        {
            return false;
        }
        if (WorkspaceSession != CurrentSession)
        {
            return false;
        }
        std::array<wchar_t, 64> Class{};
        std::array<wchar_t, 64> Caption{};
        GetClassNameW(Window, Class.data(), static_cast<int>(Class.size()));
        GetWindowTextW(Window, Caption.data(), static_cast<int>(Caption.size()));
        return std::wstring_view(Class.data()) == Win::WorkspaceWindowClass &&
            std::wstring_view(Caption.data()) == Win::WorkspaceWindowTitle;
    }
} // namespace

ReceiverView::ReceiverView(HWND Window) noexcept : Window_(Window)
{
}

ReceiverView::~ReceiverView()
{
    if (Workspace_)
    {
        Publish(false);
    }
    KillTimer(Window_, ReturnTimer);
}

void ReceiverView::Track() noexcept
{
    const auto Message = Win::TrackReceiverMessage();
    const auto Receiver = Win::InstalledReceiverWindow();
    if (Receiver && Message && PostMessageW(Receiver, Message, reinterpret_cast<WPARAM>(Window_), 0))
    {
        Receiver_ = Receiver;
    }
}

auto ReceiverView::Open() noexcept -> bool
{
    const auto Receiver = Win::InstalledReceiverWindow();
    if (!Win::ShowInstalledReceiver(Receiver, Window_))
    {
        return false;
    }
    Receiver_ = Receiver;
    return true;
}

void ReceiverView::Bind(HWND Workspace) noexcept
{
    if (IsWorkspace(Workspace))
    {
        Workspace_ = Workspace;
    }
}

void ReceiverView::Publish(bool Visible) noexcept
{
    if (!IsWorkspace(Workspace_))
    {
        Workspace_ = nullptr;
        return;
    }
    const auto Message = Win::ReceiverVisibilityMessage();
    if (Message)
    {
        PostMessageW(Workspace_, Message, reinterpret_cast<WPARAM>(Window_), Visible);
    }
}

auto ReceiverView::HandleMessage(UINT Message, WPARAM Parameter, LPARAM Value) noexcept -> bool
{
    if (Message == WM_TIMER && Parameter == ReturnTimer)
    {
        if (Hidden_ && !IsWindowVisible(Receiver_))
        {
            Restore();
        }
        return true;
    }
    if (!Message || Message != Win::ReceiverVisibilityMessage())
    {
        return false;
    }
    if (reinterpret_cast<HWND>(Parameter) != Receiver_ || !Receiver_)
    {
        return true;
    }
    if (!Value)
    {
        Restore();
    }
    else if (!Hidden_ && IsWindowVisible(Receiver_) && SetTimer(Window_, ReturnTimer, ReturnPollMs, nullptr))
    {
        Hidden_ = true;
        ShowWindow(Window_, SW_HIDE);
    }
    return true;
}

auto ReceiverView::IsHidden() const noexcept -> bool
{
    return Hidden_;
}

void ReceiverView::Restore() noexcept
{
    if (!Hidden_)
    {
        return;
    }
    Hidden_ = false;
    KillTimer(Window_, ReturnTimer);
    ShowWindow(Window_, SW_SHOW);
    SetForegroundWindow(Window_);
}
