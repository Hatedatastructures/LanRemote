#include <LanRemote/Platform/Windows/Detail/Desktop/VirtualWindowRouter.hpp>

#ifdef _WIN32

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_set>

namespace lr::windows
{
    namespace
    {
        using SteadyClock = std::chrono::steady_clock;

        constexpr UINT ArmSnapshotMessage = WM_APP + 0x221;

        auto IsShellOrIgnoredWindow(HWND Hwnd) noexcept -> bool
        {
            if (!Hwnd || !IsWindow(Hwnd) || !IsWindowVisible(Hwnd) || IsIconic(Hwnd))
            {
                return true;
            }
            const LONG_PTR Style = GetWindowLongPtrW(Hwnd, GWL_STYLE);
            const LONG_PTR ExStyle = GetWindowLongPtrW(Hwnd, GWL_EXSTYLE);
            if ((Style & WS_CHILD) != 0 || (ExStyle & WS_EX_TOOLWINDOW) != 0 ||
                (ExStyle & WS_EX_NOACTIVATE) != 0)
            {
                return true;
            }
            if (GetWindow(Hwnd, GW_OWNER) != nullptr)
            {
                return true;
            }
            wchar_t ClassName[64]{};
            const int Len = GetClassNameW(Hwnd, ClassName, static_cast<int>(std::size(ClassName)));
            if (Len <= 0)
            {
                return true;
            }
            const std::wstring_view Name(ClassName, static_cast<std::size_t>(Len));
            return Name == L"Shell_TrayWnd" || Name == L"Shell_SecondaryTrayWnd" ||
                Name == L"Progman" || Name == L"WorkerW" || Name == L"Windows.UI.Core.CoreWindow" ||
                Name == L"XamlExplorerHostIslandWindow" || Name == L"NotifyIconOverflowWindow" ||
                Name == L"MultitaskingViewFrame" || Name == L"ForegroundStaging" ||
                Name == L"ApplicationManager_DesktopShellWindow" || Name == L"TopLevelWindowForOverflowXamlIsland";
        }

        auto MoveWindowToTargetRect(HWND Hwnd, Rect TargetBounds) noexcept -> void
        {
            RECT WinRc{};
            if (!GetWindowRect(Hwnd, &WinRc))
            {
                return;
            }
            const int WinW = WinRc.right - WinRc.left;
            const int WinH = WinRc.bottom - WinRc.top;
            if (WinW < 120 || WinH < 80)
            {
                return;
            }
            const int CenterX = (WinRc.left + WinRc.right) / 2;
            const int CenterY = (WinRc.top + WinRc.bottom) / 2;
            const RECT TargetRc{TargetBounds.X, TargetBounds.Y,
                TargetBounds.X + TargetBounds.Width, TargetBounds.Y + TargetBounds.Height};
            if (PtInRect(&TargetRc, POINT{CenterX, CenterY}))
            {
                return;
            }

            RECT Work = TargetRc;
            if (const HMONITOR Mon = MonitorFromRect(&TargetRc, MONITOR_DEFAULTTONEAREST))
            {
                MONITORINFO Mi{sizeof(Mi)};
                if (GetMonitorInfoW(Mon, &Mi))
                {
                    Work = Mi.rcWork;
                }
            }
            const int WorkW = std::max(160, static_cast<int>(Work.right - Work.left));
            const int WorkH = std::max(120, static_cast<int>(Work.bottom - Work.top));
            const bool WasMaximized = IsZoomed(Hwnd) != FALSE;
            if (WasMaximized)
            {
                ShowWindow(Hwnd, SW_RESTORE);
                GetWindowRect(Hwnd, &WinRc);
            }
            const int CurW = std::clamp(static_cast<int>(WinRc.right - WinRc.left), 160, WorkW);
            const int CurH = std::clamp(static_cast<int>(WinRc.bottom - WinRc.top), 120, WorkH);
            const int DstX = Work.left + (WorkW - CurW) / 2;
            const int DstY = Work.top + (WorkH - CurH) / 2;
            SetWindowPos(Hwnd, nullptr, DstX, DstY, CurW, CurH,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            if (WasMaximized)
            {
                ShowWindow(Hwnd, SW_MAXIMIZE);
            }
        }
    } // namespace

    struct VirtualWindowRouter::RouterState
    {
        static inline std::mutex GlobalMutex;
        static inline RouterState* ActiveInstance = nullptr;

        std::mutex Mutex;
        Rect TargetBounds{};
        SteadyClock::time_point ArmedUntil{};
        bool Armed = false;
        std::unordered_set<std::uintptr_t> KnownWindows;
        std::atomic<DWORD> ThreadId{0};
        std::atomic<bool> Stopping{false};
        std::thread Worker;

        ~RouterState()
        {
            Stop();
        }

        auto EnsureStarted() -> void
        {
            if (Worker.joinable() || Stopping.load(std::memory_order_acquire))
            {
                return;
            }
            Worker = std::thread([this] { RunLoop(); });
        }

        auto Stop() -> void
        {
            Stopping.store(true, std::memory_order_release);
            if (const DWORD Tid = ThreadId.load(std::memory_order_acquire); Tid != 0)
            {
                PostThreadMessageW(Tid, WM_QUIT, 0, 0);
            }
            if (Worker.joinable())
            {
                Worker.join();
            }
        }

        auto SnapshotVisibleLocked() -> void
        {
            KnownWindows.clear();
            EnumWindows(
                +[](HWND Hwnd, LPARAM Param) -> BOOL
                {
                    if (IsWindowVisible(Hwnd))
                    {
                        static_cast<std::unordered_set<std::uintptr_t>*>(
                            reinterpret_cast<void*>(Param))
                            ->insert(reinterpret_cast<std::uintptr_t>(Hwnd));
                    }
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&KnownWindows));
        }

        auto OnWindowEvent(HWND Hwnd) noexcept -> void
        {
            if (Stopping.load(std::memory_order_acquire) || IsShellOrIgnoredWindow(Hwnd))
            {
                return;
            }
            Rect Bounds{};
            {
                std::scoped_lock Lock(Mutex);
                if (!Armed || SteadyClock::now() > ArmedUntil)
                {
                    Armed = false;
                    return;
                }
                const auto Key = reinterpret_cast<std::uintptr_t>(Hwnd);
                if (!KnownWindows.insert(Key).second)
                {
                    return;
                }
                Bounds = TargetBounds;
            }
            MoveWindowToTargetRect(Hwnd, Bounds);
        }

        static void CALLBACK WinEventCallback(HWINEVENTHOOK, DWORD, HWND Hwnd, LONG IdObject,
            LONG IdChild, DWORD, DWORD)
        {
            if (IdObject != OBJID_WINDOW || IdChild != CHILDID_SELF || !Hwnd)
            {
                return;
            }
            RouterState* Target = nullptr;
            {
                std::scoped_lock Lock(GlobalMutex);
                Target = ActiveInstance;
            }
            if (Target)
            {
                Target->OnWindowEvent(Hwnd);
            }
        }

        auto RunLoop() -> void
        {
            MSG Dummy{};
            PeekMessageW(&Dummy, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
            ThreadId.store(GetCurrentThreadId(), std::memory_order_release);
            {
                std::scoped_lock Lock(GlobalMutex);
                ActiveInstance = this;
            }
            const HWINEVENTHOOK ShowHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW,
                nullptr, WinEventCallback, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            const HWINEVENTHOOK ForeHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND,
                EVENT_SYSTEM_FOREGROUND, nullptr, WinEventCallback, 0, 0,
                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

            MSG Msg{};
            while (!Stopping.load(std::memory_order_acquire) && GetMessageW(&Msg, nullptr, 0, 0) > 0)
            {
                if (Msg.message == ArmSnapshotMessage)
                {
                    std::scoped_lock Lock(Mutex);
                    SnapshotVisibleLocked();
                }
            }
            if (ShowHook)
            {
                UnhookWinEvent(ShowHook);
            }
            if (ForeHook)
            {
                UnhookWinEvent(ForeHook);
            }
            {
                std::scoped_lock Lock(GlobalMutex);
                if (ActiveInstance == this)
                {
                    ActiveInstance = nullptr;
                }
            }
        }
    };

    VirtualWindowRouter::VirtualWindowRouter()
        : State_(std::make_unique<RouterState>())
    {
    }

    VirtualWindowRouter::~VirtualWindowRouter() = default;

    auto VirtualWindowRouter::ArmForDisplay(Rect DisplayBounds) -> void
    {
        if (!State_ || DisplayBounds.Width < 160 || DisplayBounds.Height < 120)
        {
            return;
        }
        State_->EnsureStarted();
        bool NeedSnapshot = false;
        {
            std::scoped_lock Lock(State_->Mutex);
            const auto Now = SteadyClock::now();
            const bool SameTarget = State_->Armed && State_->TargetBounds.X == DisplayBounds.X &&
                State_->TargetBounds.Y == DisplayBounds.Y &&
                State_->TargetBounds.Width == DisplayBounds.Width &&
                State_->TargetBounds.Height == DisplayBounds.Height &&
                Now <= State_->ArmedUntil;
            if (!SameTarget)
            {
                State_->SnapshotVisibleLocked();
                NeedSnapshot = true;
            }
            State_->TargetBounds = DisplayBounds;
            State_->ArmedUntil = Now + std::chrono::milliseconds(3500);
            State_->Armed = true;
        }
        if (NeedSnapshot)
        {
            if (const DWORD Tid = State_->ThreadId.load(std::memory_order_acquire); Tid != 0)
            {
                PostThreadMessageW(Tid, ArmSnapshotMessage, 0, 0);
            }
        }
    }

    auto VirtualWindowRouter::Disarm() -> void
    {
        if (!State_)
        {
            return;
        }
        std::scoped_lock Lock(State_->Mutex);
        State_->Armed = false;
        State_->ArmedUntil = {};
    }
} // namespace lr::windows

#endif
