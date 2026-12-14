#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>

#include <windows.h>
#include <objbase.h>

#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace lr::windows
{
    auto SessionWindow::State::OnUiThread() const noexcept
        -> bool
    {
        const DWORD Tid = UiThreadId.load(std::memory_order_acquire);
        return Tid == 0 || Tid == GetCurrentThreadId();
    }

    auto SessionWindow::State::PostUiTask(std::function<void()> Task)
        -> bool
    {
        if (!Task)
        {
            return false;
        }
        const HWND Target = WindowHandle.load(std::memory_order_acquire);
        if (!Target)
        {
            return false;
        }
        bool ShouldPost = false;
        {
            std::scoped_lock Guard(UiTaskMutex);
            ShouldPost = UiTasks.empty();
            UiTasks.push_back(std::move(Task));
        }
        if (ShouldPost && !PostMessageW(Target, detail::UiTaskMessage, 0, 0))
        {
            std::scoped_lock Guard(UiTaskMutex);
            UiTasks.clear();
            return false;
        }
        return true;
    }

    auto SessionWindow::State::InvokeSyncOnUiThread(std::function<void()> Task)
        -> void
    {
        if (OnUiThread())
        {
            Task();
            return;
        }
        auto Done = std::make_shared<std::promise<void>>();
        auto Future = Done->get_future();
        auto Wrapped = [Task = std::move(Task), Done]() mutable
        {
            try
            {
                Task();
            }
            catch (...)
            {
            }
            Done->set_value();
        };
        if (!PostUiTask(std::move(Wrapped)))
        {
            return;
        }
        Future.wait();
    }

    auto SessionWindow::State::DrainUiTasks()
        -> void
    {
        const auto Lifetime = shared_from_this();
        for (;;)
        {
            std::deque<std::function<void()>> Batch;
            {
                std::scoped_lock Guard(UiTaskMutex);
                if (UiTasks.empty())
                {
                    return;
                }
                Batch.swap(UiTasks);
            }
            for (auto& Task : Batch)
            {
                if (Task)
                {
                    Task();
                }
            }
        }
    }

    auto SessionWindow::State::EnqueueCoalescedUpdate(std::wstring_view StatusText, unsigned Width,
        unsigned Height, bool ReadyFlag, bool CanRetryFlag, const SessionTools& Tools)
        -> void
    {
        const HWND Target = WindowHandle.load(std::memory_order_acquire);
        if (!Target)
        {
            return;
        }
        PendingUpdatePayload Payload;
        Payload.Status.assign(StatusText);
        Payload.Width = Width;
        Payload.Height = Height;
        Payload.Ready = ReadyFlag;
        Payload.CanRetry = CanRetryFlag;
        Payload.Tools = Tools;
        Payload.DisplaysCopy.assign(Tools.Displays.begin(), Tools.Displays.end());
        Payload.DetachedCopy.assign(Tools.DetachedDisplays.begin(), Tools.DetachedDisplays.end());
        if (Tools.ScreenModeOptions)
        {
            Payload.ModesCopy = *Tools.ScreenModeOptions;
        }
        if (Tools.ScreenScaleOptions)
        {
            Payload.ScalesCopy = *Tools.ScreenScaleOptions;
        }
        bool ShouldPost = false;
        {
            std::scoped_lock Guard(PendingUpdateMutex);
            PendingUpdate = std::move(Payload);
            if (!UpdatePosted)
            {
                UpdatePosted = true;
                ShouldPost = true;
            }
        }
        if (ShouldPost && !PostMessageW(Target, detail::CoalescedUpdateMessage, 0, 0))
        {
            std::scoped_lock Guard(PendingUpdateMutex);
            UpdatePosted = false;
        }
    }

    auto SessionWindow::State::DrainPendingUpdate()
        -> void
    {
        std::optional<PendingUpdatePayload> Next;
        {
            std::scoped_lock Guard(PendingUpdateMutex);
            Next = std::exchange(PendingUpdate, std::nullopt);
            UpdatePosted = false;
        }
        if (!Next || !Window)
        {
            return;
        }
        SessionTools Resolved = Next->Tools;
        Resolved.Displays = Next->DisplaysCopy;
        Resolved.DetachedDisplays = Next->DetachedCopy;
        Resolved.ScreenModeOptions = Next->ModesCopy ? &*Next->ModesCopy : nullptr;
        Resolved.ScreenScaleOptions = Next->ScalesCopy ? &*Next->ScalesCopy : nullptr;
        ApplyUpdate(Next->Status, Next->Width, Next->Height, Next->Ready, Next->CanRetry, Resolved);
    }

    auto SessionWindow::State::RequestVideoExpose() const
        -> void
    {
        if (Ready && Callbacks.ExposeVideo)
        {
            Callbacks.ExposeVideo(ActiveEmbeddedDisplay);
        }
    }

    auto SessionWindow::Create(std::wstring_view Title, void* Icon, bool DedicatedThread)
        -> void
    {
        auto& Self = *Implementation;
        Self.DedicatedThread = DedicatedThread;
        if (!DedicatedThread)
        {
            Self.UiThreadId.store(GetCurrentThreadId(), std::memory_order_release);
            Self.CreateOnCurrentThread(Title, Icon);
            return;
        }
        auto ReadyPromise = std::make_shared<std::promise<std::exception_ptr>>();
        auto ReadyFuture = ReadyPromise->get_future();
        auto OwnedTitle = std::wstring(Title);
        auto StateRef = Implementation;
        Self.UiThread = std::thread(
            [StateRef, OwnedTitle = std::move(OwnedTitle), Icon, ReadyPromise]() mutable
            {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
                const HRESULT ComHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                const bool ComInit = (ComHr == S_OK || ComHr == S_FALSE);
                StateRef->UiThreadId.store(GetCurrentThreadId(), std::memory_order_release);
                try
                {
                    StateRef->CreateOnCurrentThread(OwnedTitle, Icon);
                    ReadyPromise->set_value(nullptr);
                }
                catch (...)
                {
                    StateRef->DestroyOnCurrentThread();
                    ReadyPromise->set_value(std::current_exception());
                    if (ComInit)
                    {
                        CoUninitialize();
                    }
                    return;
                }
                MSG Msg{};
                while (GetMessageW(&Msg, nullptr, 0, 0) > 0)
                {
                    TranslateMessage(&Msg);
                    DispatchMessageW(&Msg);
                }
                StateRef->DestroyOnCurrentThread();
                if (ComInit)
                {
                    CoUninitialize();
                }
            });
        if (const auto Err = ReadyFuture.get())
        {
            if (Self.UiThread.joinable())
            {
                Self.UiThread.join();
            }
            std::rethrow_exception(Err);
        }
    }

    auto SessionWindow::Close()
        -> void
    {
        const auto Lifetime = Implementation;
        auto& Self = *Lifetime;
        if (Self.UiThread.joinable())
        {
            if (Self.OnUiThread())
            {
                Self.DestroyOnCurrentThread();
                return;
            }
            const DWORD Tid = Self.UiThreadId.load(std::memory_order_acquire);
            if (!Self.PostUiTask([Lifetime]() { Lifetime->DestroyOnCurrentThread(); }) && Tid)
            {
                PostThreadMessageW(Tid, WM_QUIT, 0, 0);
            }
            Self.UiThread.join();
            return;
        }
        Self.DestroyOnCurrentThread();
    }

    auto SessionWindow::Activate()
        -> void
    {
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask(
                [Lifetime]()
                {
                    auto& Self = *Lifetime;
                    if (Self.Window && (SetForegroundWindow(Self.Window) || GetActiveWindow() == Self.Window))
                    {
                        Self.FocusLocal(Self.CanRetry ? (Self.Callbacks.Retry ? Self.Retry : Self.MenuButton)
                                : Self.ExternalPanelOpen || Self.PanelOpen ? Self.MenuButton
                                                                           : Self.Surface);
                    }
                });
            return;
        }
        auto& Self = *Lifetime;
        if (Self.Window && (SetForegroundWindow(Self.Window) || GetActiveWindow() == Self.Window))
        {
            Self.FocusLocal(Self.CanRetry ? (Self.Callbacks.Retry ? Self.Retry : Self.MenuButton)
                    : Self.ExternalPanelOpen || Self.PanelOpen ? Self.MenuButton
                                                               : Self.Surface);
        }
    }

    auto SessionWindow::Hide()
        -> void
    {
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask(
                [Lifetime]()
                {
                    if (Lifetime->Window)
                    {
                        ShowWindow(Lifetime->Window, SW_HIDE);
                    }
                });
            return;
        }
        if (Lifetime->Window)
        {
            ShowWindow(Lifetime->Window, SW_HIDE);
        }
    }

    auto SessionWindow::SetExternalPanel(bool Open, bool RestoreFocus)
        -> void
    {
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask(
                [Lifetime, Open, RestoreFocus]()
                {
                    auto& Self = *Lifetime;
                    if (std::exchange(Self.ExternalPanelOpen, Open) == Open)
                    {
                        return;
                    }
                    if (Open)
                    {
                        Self.Release();
                    }
                    else if (RestoreFocus && !Self.Closing && Self.Window &&
                        (SetForegroundWindow(Self.Window) || GetActiveWindow() == Self.Window))
                    {
                        Self.FocusLocal(Self.CanRetry ? (Self.Callbacks.Retry ? Self.Retry : Self.MenuButton)
                                : Self.PanelOpen      ? Self.MenuButton
                                                      : Self.Surface);
                    }
                });
            return;
        }
        auto& Self = *Lifetime;
        if (std::exchange(Self.ExternalPanelOpen, Open) == Open)
        {
            return;
        }
        if (Open)
        {
            Self.Release();
        }
        else if (RestoreFocus && !Self.Closing)
        {
            Activate();
        }
    }

    auto SessionWindow::SetToolPane(void* Pane, bool RestoreFocus, int PreferredHeight)
        -> void
    {
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask(
                [Lifetime, Pane, RestoreFocus, PreferredHeight]()
                {
                    auto& Self = *Lifetime;
                    Self.ToolPane = static_cast<HWND>(Pane);
                    Self.ToolPaneHeight = PreferredHeight;
                    const bool Open = Pane != nullptr;
                    if (std::exchange(Self.ExternalPanelOpen, Open) != Open && Open)
                    {
                        Self.Release();
                    }
                    if (!Self.Window)
                    {
                        return;
                    }
                    if (Pane)
                    {
                        detail::ApplyWin11PopupMaterial(
                            Self.ToolPane, Self.DarkTheme && !detail::HighContrast(), false, Self.Colors.Edge);
                        Self.PanelOpen = true;
                        Self.Layout();
                    }
                    else
                    {
                        Self.DismissPanel(RestoreFocus);
                    }
                });
            return;
        }
        auto& Self = *Lifetime;
        Self.ToolPane = static_cast<HWND>(Pane);
        Self.ToolPaneHeight = PreferredHeight;
        SetExternalPanel(Pane != nullptr, false);
        if (!Self.Window)
        {
            return;
        }
        if (Pane)
        {
            detail::ApplyWin11PopupMaterial(Self.ToolPane, Self.DarkTheme && !detail::HighContrast(), false,
                Self.Colors.Edge);
            Self.PanelOpen = true;
            Self.Layout();
        }
        else
        {
            Self.DismissPanel(RestoreFocus);
        }
    }

    auto SessionWindow::SetPreferences(SessionPreferences Preferences)
        -> void
    {
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask(
                [Lifetime, Preferences]()
                {
                    Lifetime->Preferences = Preferences;
                    Lifetime->LocalKeys.reset();
                });
            return;
        }
        Lifetime->Preferences = Preferences;
        Lifetime->LocalKeys.reset();
    }

    auto SessionWindow::SetDarkTheme(bool Dark)
        -> void
    {
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask(
                [Lifetime, Dark]()
                {
                    if (Lifetime->DarkTheme != Dark)
                    {
                        Lifetime->DarkTheme = Dark;
                        Lifetime->ApplyTheme();
                    }
                });
            return;
        }
        auto& Self = *Lifetime;
        if (Self.DarkTheme == Dark)
        {
            return;
        }
        Self.DarkTheme = Dark;
        Self.ApplyTheme();
    }

    auto SessionWindow::SetRemoteCursor(CursorShapeId Shape)
        -> void
    {
        const HWND Target = Implementation->WindowHandle.load(std::memory_order_acquire);
        if (Target)
        {
            PostMessageW(Target, detail::RemoteCursorMessage, static_cast<WPARAM>(Shape), 0);
        }
    }

    auto SessionWindow::Update(std::wstring_view Status, unsigned Width, unsigned Height, bool Ready,
        bool CanRetry, const SessionTools& Tools)
        -> void
    {
        if (!Implementation->OnUiThread())
        {
            Implementation->EnqueueCoalescedUpdate(Status, Width, Height, Ready, CanRetry, Tools);
            return;
        }
        Implementation->ApplyUpdate(Status, Width, Height, Ready, CanRetry, Tools);
    }
} // namespace lr::windows
