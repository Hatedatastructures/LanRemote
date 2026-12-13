#include <LanRemote/Platform/Windows/Detail/PrivacyScreen.hpp>

#include <windows.h>

namespace lr::windows
{
    namespace
    {
        constexpr wchar_t PrivacyWindowClass[] = L"LanRemotePrivacyOverlay";
        constexpr UINT StopPrivacyMessage = WM_APP + 77;

        LRESULT CALLBACK PrivacyWndProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
        {
            switch (Message)
            {
            case WM_PAINT: {
                PAINTSTRUCT Paint{};
                const HDC Dc = BeginPaint(Window, &Paint);
                RECT Bounds{};
                GetClientRect(Window, &Bounds);
                const HBRUSH Black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
                FillRect(Dc, &Bounds, Black);
                SetBkMode(Dc, TRANSPARENT);
                SetTextColor(Dc, RGB(140, 148, 160));
                DrawTextW(Dc, L"LanRemote 隐私屏已开启 · 本机按 Esc 或 Ctrl+Alt+Del 可随时解除", -1,
                    &Bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                EndPaint(Window, &Paint);
                return 0;
            }
            case WM_KEYDOWN:
                if (WParam == VK_ESCAPE)
                {
                    DestroyWindow(Window);
                    return 0;
                }
                break;
            case StopPrivacyMessage:
                DestroyWindow(Window);
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                break;
            }
            return DefWindowProcW(Window, Message, WParam, LParam);
        }

        auto EnsureClassRegistered()
            -> bool
        {
            WNDCLASSEXW Class{};
            Class.cbSize = sizeof(Class);
            Class.lpfnWndProc = PrivacyWndProc;
            Class.hInstance = GetModuleHandleW(nullptr);
            Class.lpszClassName = PrivacyWindowClass;
            if (RegisterClassExW(&Class) != 0)
            {
                return true;
            }
            return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
        }
    } // namespace

    PrivacyController::~PrivacyController()
    {
        StopOverlay();
    }

    auto PrivacyController::Apply(bool BlankDisplay, bool LockOnDisconnect)
        -> PrivacyState
    {
        LockOnDisconnect_.store(LockOnDisconnect, std::memory_order_release);
        BlankRequested_.store(BlankDisplay, std::memory_order_release);
        if (!BlankDisplay)
        {
            StopOverlay();
            return State();
        }
        if (BlankActive_.load(std::memory_order_acquire))
        {
            return State();
        }
        StopOverlay();
        Stopping_.store(false, std::memory_order_release);
        OverlayThread_ = std::jthread([this]
        {
            if (!EnsureClassRegistered())
            {
                return;
            }
            const int Left = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int Top = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int Width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            const int Height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            const HWND Window = CreateWindowExW(
                WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                PrivacyWindowClass, L"LanRemote Privacy", WS_POPUP, Left, Top, Width, Height, nullptr,
                nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!Window)
            {
                return;
            }
            // 使 WGC/DXGI 采集穿透遮罩窗口，远控端照常看到桌面而实体显示器呈现黑屏。
            if (!SetWindowDisplayAffinity(Window, WDA_EXCLUDEFROMCAPTURE))
            {
                DestroyWindow(Window);
                return;
            }
            OverlayHwnd_.store(Window, std::memory_order_release);
            BlankActive_.store(true, std::memory_order_release);
            ShowWindow(Window, SW_SHOWNOACTIVATE);
            UpdateWindow(Window);
            MSG Message{};
            while (!Stopping_.load(std::memory_order_acquire) && GetMessageW(&Message, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&Message);
                DispatchMessageW(&Message);
            }
            OverlayHwnd_.store(nullptr, std::memory_order_release);
            BlankActive_.store(false, std::memory_order_release);
        });
        // 等待遮罩初始化完成（最多 200ms）。
        for (int Step = 0; Step < 20 && !BlankActive_.load(std::memory_order_acquire); ++Step)
        {
            Sleep(10);
        }
        return State();
    }

    auto PrivacyController::EndSession()
        -> void
    {
        const bool ShouldLock = LockOnDisconnect_.exchange(false, std::memory_order_acq_rel);
        BlankRequested_.store(false, std::memory_order_release);
        StopOverlay();
        if (ShouldLock)
        {
            LockWorkStation();
        }
    }

    auto PrivacyController::State() const noexcept
        -> PrivacyState
    {
        return {BlankRequested_.load(std::memory_order_acquire),
            BlankActive_.load(std::memory_order_acquire),
            LockOnDisconnect_.load(std::memory_order_acquire)};
    }

    auto PrivacyController::StopOverlay()
        -> void
    {
        Stopping_.store(true, std::memory_order_release);
        if (const auto Raw = OverlayHwnd_.load(std::memory_order_acquire))
        {
            PostMessageW(static_cast<HWND>(Raw), StopPrivacyMessage, 0, 0);
        }
        if (OverlayThread_.joinable())
        {
            OverlayThread_.join();
        }
        BlankActive_.store(false, std::memory_order_release);
    }

} // namespace lr::windows
