#include "FlutterWindow.hpp"
#include "Resource.h"
#include "Utils.hpp"

#include <shellapi.h>

#include <optional>

#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>
#include "flutter/generated_plugin_registrant.h"

namespace
{
    constexpr UINT TrayMessage = WM_APP + 0x155;
    constexpr UINT TrayIconId = 1;
    constexpr UINT OpenWorkspaceCommand = 1;
    constexpr UINT ExitWorkspaceCommand = 0x4e81;
}

FlutterWindow::FlutterWindow(const flutter::DartProject& Project, bool Receiver, bool StartHidden)
    : Project(Project), Receiver(Receiver), StartHidden_(StartHidden)
{
}

FlutterWindow::~FlutterWindow()
{
}

bool FlutterWindow::OnCreate()
{
    TraceStartup("window.parent.created");
    if (!Win32Window::OnCreate())
    {
        return false;
    }

    RECT Frame = GetClientArea();
    TraceStartup("flutter.view.begin");

    // The size here must match the window dimensions to avoid unnecessary surface
    // creation / destruction in the startup path.
    FlutterController = std::make_unique<flutter::FlutterViewController>(Frame.right - Frame.left,
        Frame.bottom - Frame.top, Project);
    TraceStartup("flutter.view.done");
    // Ensure that basic setup of the controller was successful.
    if (!FlutterController->engine() || !FlutterController->view())
    {
        return false;
    }
    RegisterPlugins(FlutterController->engine());
    Workspace =
        std::make_unique<WorkspaceBridge>(FlutterController->engine()->messenger(), GetHandle(), Receiver);
    const auto View = FlutterController->view()->GetNativeWindow();
    SetChildContent(View);
    Chrome = std::make_unique<WindowChrome>(GetHandle(), View, FlutterController->engine()->messenger());
    Chrome->Enable();
    TraceStartup("window.show.begin");

    // 首帧渲染就绪后再显示主窗口（配合 250ms 兜底定时器），消除冷启动白屏/黑屏闪烁；
    // 开机自启 (--auto-run) 时若托盘图标就绪则静默驻留托盘不弹窗。
    constexpr UINT_PTR FirstFrameShowTimer = 0x51A0u;
    const bool KeepHiddenInTray = !Receiver && StartHidden_;
    if (!Receiver)
    {
        TaskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        ActivateMessage_ = RegisterWindowMessageW(L"LanRemote.DesktopClient.Activate");
        if (ActivateMessage_)
        {
            ChangeWindowMessageFilterEx(GetHandle(), ActivateMessage_, MSGFLT_ALLOW, nullptr);
        }
        TrayIcon_ = AddTrayIcon();
        if (!KeepHiddenInTray || !TrayIcon_)
        {
            SetTimer(GetHandle(), FirstFrameShowTimer, 250, nullptr);
        }
    }
    TraceStartup("window.show.done");
    FlutterController->engine()->SetNextFrameCallback(
        [this]()
        {
            TraceStartup("flutter.first.frame");
            if (!Receiver && !(StartHidden_ && TrayIcon_) && GetHandle() && !IsWindowVisible(GetHandle()))
            {
                KillTimer(GetHandle(), FirstFrameShowTimer);
                Show();
            }
        });

    // Flutter can complete the first frame before the "show window" callback is
    // registered. The following call ensures a frame is pending to ensure the
    // window is shown. It is a no-op if the first frame hasn't completed yet.
    FlutterController->ForceRedraw();

    return true;
}

void FlutterWindow::OnDestroy()
{
    RemoveTrayIcon();
    Chrome.reset();
    Workspace.reset();
    if (FlutterController)
    {
        FlutterController = nullptr;
    }

    Win32Window::OnDestroy();
}

auto FlutterWindow::AddTrayIcon() noexcept
    -> bool
{
    NOTIFYICONDATAW Icon{};
    Icon.cbSize = sizeof(Icon);
    Icon.hWnd = GetHandle();
    Icon.uID = TrayIconId;
    Icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    Icon.uCallbackMessage = TrayMessage;
    Icon.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON));
    wcscpy_s(Icon.szTip, L"LanRemote");
    if (!Icon.hIcon || !Shell_NotifyIconW(NIM_ADD, &Icon))
    {
        return false;
    }
    Icon.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &Icon);
    TrayWindow_ = Icon.hWnd;
    return true;
}

auto FlutterWindow::RemoveTrayIcon() noexcept
    -> void
{
    if (TrayIcon_)
    {
        NOTIFYICONDATAW Icon{};
        Icon.cbSize = sizeof(Icon);
        Icon.hWnd = TrayWindow_ ? TrayWindow_ : GetHandle();
        Icon.uID = TrayIconId;
        if (Icon.hWnd)
        {
            Shell_NotifyIconW(NIM_DELETE, &Icon);
        }
        TrayIcon_ = false;
        TrayWindow_ = nullptr;
    }
}

auto FlutterWindow::OpenWorkspace() noexcept
    -> void
{
    const auto Window = GetHandle();
    ShowWindow(Window, IsIconic(Window) ? SW_RESTORE : SW_SHOW);
    SetWindowPos(Window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(Window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(Window);
}

auto FlutterWindow::ShowTrayMenu() noexcept
    -> void
{
    const auto Menu = CreatePopupMenu();
    if (!Menu)
    {
        return;
    }
    AppendMenuW(Menu, MF_STRING, OpenWorkspaceCommand, L"打开主窗口");
    AppendMenuW(Menu, MF_STRING, ExitWorkspaceCommand, L"退出界面");
    POINT Cursor{};
    GetCursorPos(&Cursor);
    const auto Window = GetHandle();
    SetForegroundWindow(Window);
    const auto Command = TrackPopupMenu(Menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        Cursor.x, Cursor.y, 0, Window, nullptr);
    DestroyMenu(Menu);
    PostMessageW(Window, WM_NULL, 0, 0);
    if (Command == OpenWorkspaceCommand)
    {
        OpenWorkspace();
    }
    else if (Command == ExitWorkspaceCommand)
    {
        PostMessageW(Window, WM_COMMAND, ExitWorkspaceCommand, 0);
    }
}

LRESULT
FlutterWindow::MessageHandler(HWND Hwnd, UINT const Message, WPARAM const Wparam,
    LPARAM const Lparam) noexcept
{
    if (Message == WorkspaceBridge::FinishClosing)
    {
        Destroy();
        return 0;
    }
    if (!Receiver && Message == WM_COMMAND && Wparam == ExitWorkspaceCommand && !Lparam)
    {
        if (!Workspace || !Workspace->DeferCloseForFilePicker())
        {
            Destroy();
        }
        return 0;
    }
    if (!Receiver && Message && Message == ActivateMessage_)
    {
        OpenWorkspace();
        return 0;
    }
    if (Message && Message == TaskbarCreated_)
    {
        TrayIcon_ = AddTrayIcon();
        if (!TrayIcon_ && !IsWindowVisible(Hwnd) &&
            (!Workspace || !Workspace->ReceiverViewVisible()))
        {
            OpenWorkspace();
        }
        return 0;
    }
    if (Message == WM_TIMER && Wparam == 0x51A0u)
    {
        KillTimer(Hwnd, 0x51A0u);
        if (!Receiver && !IsWindowVisible(Hwnd))
            Show();
        return 0;
    }
    if (Message == TrayMessage)
    {
        switch (LOWORD(Lparam))
        {
        case NIN_SELECT:
        case NIN_KEYSELECT:
            OpenWorkspace();
            break;
        case WM_CONTEXTMENU:
            ShowTrayMenu();
            break;
        }
        return 0;
    }
    const bool Closing = Message == WM_CLOSE || (Message == WM_SYSCOMMAND && (Wparam & 0xfff0) == SC_CLOSE);
    if (Receiver && Workspace && (Closing || (Message && Message == lr::windows::ShowReceiverMessage())))
    {
        Workspace->ShowReceiver(!Closing, Closing ? nullptr : reinterpret_cast<HWND>(Wparam));
        return 0;
    }
    if (Closing && Workspace && Workspace->DeferCloseForFilePicker())
        return 0;
    if (Closing && TrayIcon_)
    {
        ShowWindow(Hwnd, SW_HIDE);
        return 0;
    }
    if (Chrome)
    {
        if (auto Result = Chrome->HandleMessage(Message, Wparam, Lparam))
            return *Result;
    }
    if (Workspace)
        Workspace->HandleMessage(Message, Wparam, Lparam);
    // Give Flutter, including plugins, an opportunity to handle window messages.
    if (FlutterController)
    {
        std::optional<LRESULT> Result =
            FlutterController->HandleTopLevelWindowProc(Hwnd, Message, Wparam, Lparam);
        if (Result)
        {
            return *Result;
        }
    }

    switch (Message)
    {
    case WM_FONTCHANGE:
        if (FlutterController)
            FlutterController->engine()->ReloadSystemFonts();
        break;
    }

    return Win32Window::MessageHandler(Hwnd, Message, Wparam, Lparam);
}
