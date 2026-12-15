#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>
#include <LanRemote/Media/Endpoint.hpp>

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace lr::windows
{
    auto SessionWindow::State::RegisterWindowClasses(HINSTANCE Instance)
        -> void
    {
        static std::once_flag Registered;
        std::call_once(Registered,
            [Instance]
            {
                const INITCOMMONCONTROLSEX Common{sizeof(Common), ICC_BAR_CLASSES};
                InitCommonControlsEx(&Common);
                WNDCLASSW Setup{};
                Setup.hInstance = Instance;
                Setup.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
                Setup.hbrBackground = nullptr;
                Setup.lpszClassName = detail::SessionClass;
                Setup.lpfnWndProc = WindowProc;
                if (!RegisterClassW(&Setup))
                {
                    throw std::runtime_error("cannot register session window");
                }
                Setup.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
                Setup.style = CS_DBLCLKS;
                Setup.lpszClassName = detail::ScreenClass;
                Setup.lpfnWndProc = ScreenProc;
                if (!RegisterClassW(&Setup))
                {
                    throw std::runtime_error("cannot register video surface");
                }
                Setup.style = 0;
                Setup.hbrBackground = nullptr;
                Setup.lpszClassName = detail::RendererClass;
                Setup.lpfnWndProc = RendererProc;
                if (!RegisterClassW(&Setup))
                {
                    throw std::runtime_error("cannot register video renderer");
                }
                Setup.hbrBackground = nullptr;
                Setup.lpszClassName = detail::PanelClass;
                Setup.lpfnWndProc = PanelProc;
                if (!RegisterClassW(&Setup))
                {
                    throw std::runtime_error("cannot register session panel");
                }
                Setup.lpszClassName = detail::ModeScrollClass;
                Setup.lpfnWndProc = ModeScrollProc;
                if (!RegisterClassW(&Setup))
                {
                    throw std::runtime_error("cannot register screen mode list");
                }
            });
    }

    auto SessionWindow::State::CreateSubclassedButton(const wchar_t* Label, unsigned Id, HWND Parent)
        -> HWND
    {
        const auto Target = Child(L"BUTTON", Label, BS_OWNERDRAW | WS_TABSTOP | WS_CLIPSIBLINGS, Id, Parent);
        SetWindowSubclass(Target, ControlProc, 1, reinterpret_cast<DWORD_PTR>(this));
        return Target;
    }

    SessionWindow::SessionWindow(SessionCallbacks Callbacks)
        : Implementation(std::make_shared<State>(std::move(Callbacks)))
    {
    }

    SessionWindow::~SessionWindow()
    {
        Close();
    }

    auto SessionWindow::State::CreateOnCurrentThread(std::wstring_view Title, void* Icon)
        -> void
    {
        const auto Instance = GetModuleHandleW(nullptr);
        State::RegisterWindowClasses(Instance);
        auto& Self = *this;
        const auto Name = std::wstring(Title);
        constexpr std::wstring_view Prefix = L"LanRemote · ";
        const auto DeviceTitle = Title.starts_with(Prefix) ? Title.substr(Prefix.size()) : Title;
        Self.DeviceName = DeviceTitle.empty() ? L"远端设备" : DeviceTitle;
        Self.InitialFitPending = true;
        Self.ConnectedSince.reset();
        Self.InitialSourceWidth = Self.InitialSourceHeight = 0;
        if (!CreateWindowExW(0, detail::SessionClass, Name.c_str(),
                (WS_OVERLAPPEDWINDOW & ~WS_SYSMENU) | WS_CLIPCHILDREN,
                CW_USEDEFAULT, CW_USEDEFAULT, 1100, 690, nullptr, nullptr, Instance, &Self))
        {
            throw std::runtime_error("cannot create session window");
        }
        Self.WindowHandle.store(Self.Window, std::memory_order_release);
        Self.InstallKeyboardHook();
        Self.RefreshCachedDpi();
        if (Self.Callbacks.DropFile)
        {
            DragAcceptFiles(Self.Window, TRUE);
        }
        if (Icon)
        {
            SendMessageW(Self.Window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(Icon));
            SendMessageW(Self.Window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(Icon));
        }
        Self.Surface = CreateWindowExW(0, detail::ScreenClass,
            L"远端画面（F11 切换全屏，Ctrl+Alt+Home 打开会话控制）",
            WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 0, 1, 1, Self.Window,
            nullptr, Instance, &Self);
        if (!Self.Surface)
        {
            throw std::runtime_error("cannot create video surface");
        }
        Self.SurfaceHandle.store(Self.Surface, std::memory_order_release);
        State::DisableSurfaceIme(Self.Surface);
        // 渲染子窗口保持禁用状态，确保视频接收端重建子窗口时不影响输入命中测试。
        Self.Renderer = CreateWindowExW(0, detail::RendererClass, nullptr,
            WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 1, 1,
            Self.Surface, nullptr, Instance, &Self);
        Self.RendererHandle.store(Self.Renderer, std::memory_order_release);
        const auto MakePopup = [&](const wchar_t* Label)
        {
            return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, detail::PanelClass, Label,
                WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 1, 1, Self.Window, nullptr, Instance,
                &Self);
        };
        Self.Panel = MakePopup(L"会话控制");
        Self.SubPanel = MakePopup(L"二级菜单");
        Self.LeafPanel = MakePopup(L"三级菜单");
        if (!Self.Renderer || !Self.Panel || !Self.SubPanel || !Self.LeafPanel)
        {
            throw std::runtime_error("cannot create session controls");
        }
        Self.MenuButton = Self.CreateSubclassedButton(L"控制中心", detail::SessionMenuId);
        for (std::size_t Index = 0; Index < Self.TabButtons.size(); ++Index)
        {
            Self.TabButtons[Index] =
                Self.CreateSubclassedButton(L"", detail::FirstTabId + static_cast<unsigned>(Index));
        }
        Self.NewDisplay = Self.CreateSubclassedButton(L"新建并行桌面", detail::NewDisplayId);
        Self.CaptionButtons = {Self.CreateSubclassedButton(L"最小化", detail::CaptionMinId),
            Self.CreateSubclassedButton(L"最大化", detail::CaptionMaxId),
            Self.CreateSubclassedButton(L"关闭远控", detail::CaptionCloseId)};
        Self.Retry = Self.CreateSubclassedButton(L"重新连接", detail::RetryId);
        Self.Status = Self.Child(L"STATIC", L"正在连接", SS_OWNERDRAW | WS_CLIPSIBLINGS, detail::StatusId);
        Self.MetricsLabel = Self.Child(L"STATIC", L"", SS_OWNERDRAW | WS_CLIPSIBLINGS, detail::MetricsId);
        SetTimer(Self.Window, detail::CaptionTimer, 1000, nullptr);
        Self.Notice = Self.Child(L"STATIC", Self.LastStatus.c_str(),
            SS_OWNERDRAW | WS_CLIPSIBLINGS | WS_DISABLED, detail::NoticeId);
        Self.TransitionCover = Self.Child(L"STATIC", L"正在切换画面", SS_OWNERDRAW | WS_CLIPSIBLINGS,
            detail::TransitionStillId);
        Self.CreatePanelControls(Instance);
        EnableWindow(Self.Retry, static_cast<bool>(Self.Callbacks.Retry));
        Self.ApplyFont();
        Self.ApplyTheme();
        Self.Layout();
        ShowWindow(Self.Window, SW_SHOW);
        if (Self.Preferences.Launch == SessionLaunch::Fullscreen ||
            (Self.Preferences.Launch == SessionLaunch::Remember && Self.Preferences.LastFullscreen))
        {
            Self.ToggleFullscreen(false);
        }
        else if (Self.Callbacks.FullscreenChanged)
        {
            Self.Callbacks.FullscreenChanged(false);
        }
        SetFocus(Self.Surface);
    }

    auto SessionWindow::State::DestroyOnCurrentThread()
        -> void
    {
        const auto Lifetime = shared_from_this();
        auto& Self = *Lifetime;
        Self.RemoveKeyboardHook();
        Self.WindowHandle.store(nullptr, std::memory_order_release);
        Self.SurfaceHandle.store(nullptr, std::memory_order_release);
        Self.RendererHandle.store(nullptr, std::memory_order_release);
        {
            std::scoped_lock Guard(Self.PendingUpdateMutex);
            Self.PendingUpdate.reset();
            Self.UpdatePosted = false;
        }
        Self.Release();
        for (HWND* Popup : {&Self.LeafPanel, &Self.SubPanel, &Self.Panel})
        {
            if (*Popup)
            {
                DestroyWindow(*Popup);
                *Popup = nullptr;
            }
        }
        Self.ModeScrollView = nullptr;
        if (Self.Window)
        {
            DestroyWindow(Self.Window);
        }
        // 确保销毁后排空残留同步任务，避免外部线程永远阻塞。
        Self.DrainUiTasks();
        if (Self.Font)
        {
            DeleteObject(Self.Font);
            Self.Font = nullptr;
        }
        if (Self.CaptionFont)
        {
            DeleteObject(Self.CaptionFont);
            Self.CaptionFont = nullptr;
        }
        if (Self.SmallFont)
        {
            DeleteObject(Self.SmallFont);
            Self.SmallFont = nullptr;
        }
        if (Self.HeadingFont)
        {
            DeleteObject(Self.HeadingFont);
            Self.HeadingFont = nullptr;
        }
        if (Self.MetricFont)
        {
            DeleteObject(Self.MetricFont);
            Self.MetricFont = nullptr;
        }
        if (Self.IconFont)
        {
            DeleteObject(Self.IconFont);
            Self.IconFont = nullptr;
        }
    }

    auto SessionWindow::State::ApplyUpdate(std::wstring_view StatusText, unsigned Width, unsigned Height,
        bool NextReady, bool NextCanRetry, const SessionTools& Tools)
        -> void
    {
        const auto Lifetime = shared_from_this();
        auto& Self = *Lifetime;
        if (!Self.Window)
        {
            return;
        }
        const bool GenerationChanged = Self.ToolsGeneration != Tools.Generation;
        const bool Lost = Self.Ready && !NextReady;
        const bool ReadyChanged = Self.Ready != (NextReady && !Self.Closing);
        const bool StillChanged = Self.TransitionStill != Tools.TransitionStill;
        const bool RetryChanged = Self.CanRetry != NextCanRetry && !Self.Closing;
        const bool ResetInput = GenerationChanged || Lost || RetryChanged;
        const bool NextInputPaused = NextReady && Tools.InputPaused;
        const bool ClosePanel = ResetInput && (!Self.ToolPane || NextCanRetry);
        const bool ReturnFocus = GetFocus() == Self.Retry || (Self.PanelOpen && ClosePanel);
        const bool PreserveTransitionDisplays =
            !NextReady && Tools.TransitionStill != nullptr && Tools.Displays.empty() && !Self.Displays.empty();
        const bool DisplaysChanged = !PreserveTransitionDisplays &&
            (Self.Display != Tools.Display || !std::ranges::equal(Self.Displays, Tools.Displays));
        const bool TabsChanged = DisplaysChanged || Self.DisplayStreams != Tools.DisplayStreams ||
            !std::ranges::equal(Self.DetachedDisplays, Tools.DetachedDisplays);
        const ScreenSize NextSourceSize{Tools.SourceWidth, Tools.SourceHeight};
        const bool ScreenModesChanged =
            static_cast<bool>(Self.ModeOptions) != (Tools.ScreenModeOptions != nullptr) ||
            (Self.ModeOptions && Tools.ScreenModeOptions &&
                (Self.ModeOptions->Original != Tools.ScreenModeOptions->Original ||
                    Self.ModeOptions->Sizes != Tools.ScreenModeOptions->Sizes));
        const bool ScaleChanged =
            static_cast<bool>(Self.ScaleOptions) != (Tools.ScreenScaleOptions != nullptr) ||
            (Self.ScaleOptions && Tools.ScreenScaleOptions &&
                *Self.ScaleOptions != *Tools.ScreenScaleOptions);
        const bool QualityLimitsChanged =
            Self.MaxFps != Tools.MaxFps || Self.MaxBitrateMbps != Tools.MaxBitrateMbps;
        const bool PanelChanged = ReadyChanged || TabsChanged || ScreenModesChanged || ScaleChanged ||
            Self.SourceRefresh != Tools.SourceRefresh || Self.SourceSize != NextSourceSize ||
            Self.Quality != Tools.Quality || Self.ConfiguredFps != Tools.ConfiguredFps ||
            Self.ConfiguredKbps != Tools.ConfiguredKbps || QualityLimitsChanged ||
            Self.ClipboardReady != (Tools.ClipboardReady && NextReady) ||
            Self.ClipboardSync != (Tools.ClipboardSync && NextReady) ||
            Self.AudioShared != (Tools.AudioShared && NextReady) || Self.AudioMuted != Tools.AudioMuted ||
            Self.PrivacyBlank != Tools.PrivacyBlank || Self.Recording != Tools.Recording ||
            Self.TrueColor != Tools.TrueColor || Self.VoiceUplinkActive != Tools.VoiceUplinkActive ||
            Self.FullFps != Tools.FullFps || Self.FullBitrate != Tools.FullBitrate ||
            Self.FilesAvailable != (Tools.FilesAvailable && NextReady) || Self.VideoWidth != Width ||
            Self.VideoHeight != Height || Self.RelativePointer != Tools.RelativePointer;
        if (!ResetInput &&
            ((NextInputPaused && !Self.InputPaused) ||
                ((Self.Touch.Active() || Self.Captured.any()) &&
                    (Self.VideoWidth != Width || Self.VideoHeight != Height))))
        {
            Self.Release();
        }
        if (ResetInput)
        {
            Self.CaptureCursorVisible.reset();
            Self.ApplyRemoteCursor(CursorShapeId::Arrow);
            ++Self.SessionRevision;
            Self.Release();
            if (!Self.Window)
            {
                return;
            }
            if (ClosePanel)
            {
                Self.DismissPanel(false);
            }
            Self.Performance.Clear();
            InvalidateRect(Self.Chart, nullptr, FALSE);
        }
        Self.Ready = NextReady && !Self.Closing;
        if (!Self.ConnectedSince && Self.Ready)
        {
            Self.ConnectedSince = Clock::now();
        }
        Self.Quality = Tools.Quality;
        Self.SourceSize = NextSourceSize;
        Self.SourceRefresh = Tools.SourceRefresh;
        Self.MaxBitrateMbps = Tools.MaxBitrateMbps;
        if (ScaleChanged)
        {
            if (Tools.ScreenScaleOptions)
            {
                Self.ScaleOptions = *Tools.ScreenScaleOptions;
            }
            else
            {
                Self.ScaleOptions.reset();
            }
        }
        if (ScreenModesChanged)
        {
            if (Tools.ScreenModeOptions)
            {
                Self.ModeOptions = *Tools.ScreenModeOptions;
            }
            else
            {
                Self.ModeOptions.reset();
            }
            if (Self.PanelOpen &&
                (Self.Page == detail::PanelPage::ScreenSizes ||
                    Self.LeafPage == detail::PanelPage::ScreenSizes))
            {
                Self.PopulateScreenModes();
            }
        }
        Self.ConfiguredFps = Tools.ConfiguredFps;
        Self.ConfiguredKbps = Tools.ConfiguredKbps;
        Self.MaxFps = Tools.MaxFps;
        Self.DisplayStreams = Tools.DisplayStreams;
        if (TabsChanged)
        {
            Self.DetachedDisplays.assign(Tools.DetachedDisplays.begin(), Tools.DetachedDisplays.end());
        }
        Self.InputPaused = NextInputPaused && Self.Ready;
        const bool NextInputCovered = Self.Ready && Tools.InputCovered;
        const bool InputCoveredChanged =
            std::exchange(Self.InputCovered, NextInputCovered) != NextInputCovered;
        Self.TransitionStill = Tools.TransitionStill;
        Self.RelativePointer = Tools.RelativePointer && Self.Ready;
        if (Self.Ready && !Self.RelativePointer)
        {
            Self.Trackpad = false;
        }
        Self.ClipboardReady = Tools.ClipboardReady && Self.Ready;
        Self.ClipboardSync = Self.Ready && Tools.ClipboardSync;
        Self.AudioShared = Tools.AudioShared && Self.Ready;
        Self.AudioMuted = Tools.AudioMuted;
        Self.PrivacyBlank = Tools.PrivacyBlank && Self.Ready;
        Self.Recording = Tools.Recording && Self.Ready;
        Self.TrueColor = Tools.TrueColor && Self.Ready;
        Self.VoiceUplinkActive = Tools.VoiceUplinkActive && Self.Ready;
        Self.FullFps = Tools.FullFps && Self.Ready;
        Self.FullBitrate = Tools.FullBitrate && Self.Ready;
        if (!PreserveTransitionDisplays)
        {
            Self.Display = Tools.Display;
            if (DisplaysChanged)
            {
                Self.Displays.assign(Tools.Displays.begin(), Tools.Displays.end());
            }
        }
        Self.ToolsGeneration = Tools.Generation;
        Self.FilesAvailable = Tools.FilesAvailable && Self.Ready;
        Self.VideoWidth = Width;
        Self.VideoHeight = Height;
        if (StatusText.empty())
        {
            StatusText = NextCanRetry ? L"连接已结束" : L"正在连接…";
        }
        const bool StatusChanged = !Self.Closing && Self.LastStatus != StatusText;
        if (StatusChanged)
        {
            Self.LastStatus = StatusText;
        }
        if ((NextCanRetry || !Self.Ready || Self.InputCovered) &&
            (StatusChanged || RetryChanged || ReadyChanged || InputCoveredChanged))
        {
            SetWindowTextW(Self.Notice, Self.LastStatus.c_str());
        }
        if (RetryChanged)
        {
            Self.CanRetry = NextCanRetry;
        }
        if (RetryChanged || ReadyChanged)
        {
            Self.UpdateCaptionText();
        }
        if (TabsChanged || RetryChanged || ReadyChanged || StillChanged || InputCoveredChanged ||
            (StatusChanged && (Self.CanRetry || Self.InputCovered || (!Self.Ready && Self.Fullscreen))))
        {
            Self.Layout();
        }
        if (Self.InitialFitPending)
        {
            if (!Self.InitialSourceWidth && Tools.SourceWidth && Tools.SourceHeight)
            {
                Self.InitialSourceWidth = Tools.SourceWidth;
                Self.InitialSourceHeight = Tools.SourceHeight;
            }
            Self.FitInitialWindow();
        }
        if (ResetInput)
        {
            if (NextCanRetry)
            {
                Self.FocusLocal(Self.Callbacks.Retry ? Self.Retry : Self.MenuButton);
            }
            else if (ReturnFocus)
            {
                Self.FocusLocal(Self.Surface);
            }
        }
        if (Self.PanelOpen && PanelChanged)
        {
            if (DisplaysChanged && Self.Page == detail::PanelPage::Displays)
            {
                Self.PopulateDisplays();
            }
            if (QualityLimitsChanged)
            {
                Self.CancelBitrateDrag();
            }
            const bool Relayout = TabsChanged || ScreenModesChanged || ScaleChanged ||
                (QualityLimitsChanged && Self.Page == detail::PanelPage::Presets);
            if (Relayout)
            {
                Self.LayoutPanel();
            }
            Self.UpdatePanelButtons();
            if (!Relayout)
            {
                RedrawWindow(Self.Panel, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
                if (Self.SubPanel && IsWindowVisible(Self.SubPanel))
                {
                    RedrawWindow(Self.SubPanel, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
                }
                if (Self.LeafPanel && IsWindowVisible(Self.LeafPanel))
                {
                    RedrawWindow(Self.LeafPanel, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
                }
            }
        }
        const auto NowPerf = Clock::now();
        if (Self.Ready && (NowPerf - Self.LastChartUpdate >= std::chrono::milliseconds(200)) &&
            Self.Performance.Record(Tools.Metrics))
        {
            Self.LastChartUpdate = NowPerf;
            if (Self.ReportVisible() && !Self.ConnectionDetails)
            {
                InvalidateRect(Self.Chart, nullptr, FALSE);
            }
        }
        Self.LatestMetrics = Tools.Metrics;
        const auto NextTelemetry = Self.FormatTelemetryText();
        if (NextTelemetry != Self.CachedTelemetry)
        {
            Self.CachedTelemetry = NextTelemetry;
            if (Self.MetricsLabel && IsWindowVisible(Self.MetricsLabel))
            {
                // 异步失效重绘顶栏指标，避免同步 UpdateWindow 强制 GDI 刷新拖慢高频输入与缩放。
                InvalidateRect(Self.MetricsLabel, nullptr, FALSE);
            }
        }
        Self.UpdateReport(ResetInput);
    }

    auto SessionWindow::VideoHandle() const
        -> void*
    {
        return Implementation->SurfaceHandle.load(std::memory_order_acquire);
    }

    auto SessionWindow::RenderHandle() const
        -> void*
    {
        return Implementation->RendererHandle.load(std::memory_order_acquire);
    }

    auto SessionWindow::State::EnsureEmbeddedRenderOnUi(unsigned TargetId)
        -> void*
    {
        if (!Surface || !TargetId)
        {
            return nullptr;
        }
        if (const auto It = EmbeddedRenderers.find(TargetId);
            It != EmbeddedRenderers.end() && It->second)
        {
            return It->second;
        }
        RECT Area{};
        GetClientRect(Surface, &Area);
        const HWND Child = CreateWindowExW(0, detail::RendererClass, nullptr,
            WS_CHILD | WS_DISABLED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, std::max<int>(1, Area.right),
            std::max<int>(1, Area.bottom), Surface, nullptr, GetModuleHandleW(nullptr), this);
        if (!Child)
        {
            return nullptr;
        }
        EmbeddedRenderers.emplace(TargetId, Child);
        return Child;
    }

    auto SessionWindow::EnsureEmbeddedRender(unsigned TargetId)
        -> void*
    {
        void* Result = nullptr;
        Implementation->InvokeSyncOnUiThread(
            [&] { Result = Implementation->EnsureEmbeddedRenderOnUi(TargetId); });
        return Result;
    }

    auto SessionWindow::State::ShowEmbeddedRenderOnUi(unsigned TargetId)
        -> void
    {
        if (!Surface || !Renderer)
        {
            return;
        }
        const bool ShowSecondary = TargetId != 0 && EmbeddedRenderers.contains(TargetId);
        const unsigned NextActive = ShowSecondary ? TargetId : 0;
        if (ActiveEmbeddedDisplay != NextActive)
        {
            Release();
        }
        ActiveEmbeddedDisplay = NextActive;
        ActiveEmbeddedDisplayAtomic.store(NextActive, std::memory_order_release);
        RECT Area{};
        GetClientRect(Surface, &Area);
        const int W = std::max<int>(1, Area.right);
        const int H = std::max<int>(1, Area.bottom);
        HWND TargetHwnd = ShowSecondary ? EmbeddedRenderers[TargetId] : Renderer;
        if (TargetHwnd)
        {
            RECT CurRc{};
            GetClientRect(TargetHwnd, &CurRc);
            UINT Flags = SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOREDRAW;
            if (CurRc.right == W && CurRc.bottom == H)
            {
                Flags |= SWP_NOMOVE | SWP_NOSIZE;
            }
            SetWindowPos(TargetHwnd, HWND_TOP, 0, 0, W, H, Flags);
        }
        if (ShowSecondary && IsWindowVisible(Renderer))
        {
            ShowWindow(Renderer, SW_HIDE);
        }
        for (const auto& [Id, Child] : EmbeddedRenderers)
        {
            if (!Child)
            {
                continue;
            }
            if ((!ShowSecondary || Id != TargetId) && IsWindowVisible(Child))
            {
                ShowWindow(Child, SW_HIDE);
            }
        }
        RequestVideoExpose();
        if (CanControl())
        {
            FocusLocal(Surface);
        }
        for (const auto Tab : TabButtons)
        {
            if (Tab && IsWindowVisible(Tab))
            {
                InvalidateRect(Tab, nullptr, FALSE);
            }
        }
        if (MetricsLabel && IsWindowVisible(MetricsLabel))
        {
            InvalidateRect(MetricsLabel, nullptr, FALSE);
        }
    }

    auto SessionWindow::ShowEmbeddedRender(unsigned TargetId)
        -> void
    {
        Implementation->InvokeSyncOnUiThread(
            [&] { Implementation->ShowEmbeddedRenderOnUi(TargetId); });
    }

    auto SessionWindow::SetEmbeddedDisplaySize(unsigned TargetId, unsigned Width, unsigned Height)
        -> void
    {
        if (!TargetId || Width < 64 || Height < 64)
        {
            return;
        }
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask(
                [Lifetime, TargetId, Width, Height]()
                { Lifetime->EmbeddedSizes[TargetId] = {Width, Height}; });
            return;
        }
        Lifetime->EmbeddedSizes[TargetId] = {Width, Height};
    }

    auto SessionWindow::State::HideEmbeddedRenderOnUi(unsigned TargetId)
        -> void
    {
        const auto It = EmbeddedRenderers.find(TargetId);
        if (It == EmbeddedRenderers.end())
        {
            return;
        }
        if (ActiveEmbeddedDisplay == TargetId)
        {
            ShowEmbeddedRenderOnUi(0);
        }
        if (It->second)
        {
            ShowWindow(It->second, SW_HIDE);
        }
    }

    auto SessionWindow::HideEmbeddedRender(unsigned TargetId)
        -> void
    {
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask([Lifetime, TargetId]() { Lifetime->HideEmbeddedRenderOnUi(TargetId); });
            return;
        }
        Lifetime->HideEmbeddedRenderOnUi(TargetId);
    }

    auto SessionWindow::State::RemoveEmbeddedRenderOnUi(unsigned TargetId)
        -> void
    {
        EmbeddedSizes.erase(TargetId);
        const auto It = EmbeddedRenderers.find(TargetId);
        if (It == EmbeddedRenderers.end())
        {
            return;
        }
        if (ActiveEmbeddedDisplay == TargetId)
        {
            ShowEmbeddedRenderOnUi(0);
        }
        if (It->second)
        {
            DestroyWindow(It->second);
        }
        EmbeddedRenderers.erase(It);
    }

    auto SessionWindow::RemoveEmbeddedRender(unsigned TargetId)
        -> void
    {
        const auto Lifetime = Implementation;
        if (!Lifetime->OnUiThread())
        {
            (void)Lifetime->PostUiTask([Lifetime, TargetId]() { Lifetime->RemoveEmbeddedRenderOnUi(TargetId); });
            return;
        }
        Lifetime->RemoveEmbeddedRenderOnUi(TargetId);
    }

    auto SessionWindow::ActiveEmbeddedDisplay() const
        -> unsigned
    {
        return Implementation->ActiveEmbeddedDisplayAtomic.load(std::memory_order_acquire);
    }
} // namespace lr::windows
