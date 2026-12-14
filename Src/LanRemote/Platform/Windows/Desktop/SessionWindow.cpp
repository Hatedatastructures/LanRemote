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

    auto SessionWindow::Create(std::wstring_view Title, void* Icon)
        -> void
    {
        const auto Instance = GetModuleHandleW(nullptr);
        State::RegisterWindowClasses(Instance);
        auto& Self = *Implementation;
        const auto Name = std::wstring(Title);
        constexpr std::wstring_view Prefix = L"LanRemote · ";
        const auto DeviceTitle = Title.starts_with(Prefix) ? Title.substr(Prefix.size()) : Title;
        Self.DeviceName = DeviceTitle.empty() ? L"远端设备" : DeviceTitle;
        Self.InitialFitPending = true;
        Self.ConnectedSince.reset();
        Self.InitialSourceWidth = Self.InitialSourceHeight = 0;
        if (!CreateWindowExW(0, detail::SessionClass, Name.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                CW_USEDEFAULT, CW_USEDEFAULT, 1100, 690, nullptr, nullptr, Instance, &Self))
        {
            throw std::runtime_error("cannot create session window");
        }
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
        State::DisableSurfaceIme(Self.Surface);
        // 渲染子窗口保持禁用状态，确保视频接收端重建子窗口时不影响输入命中测试。
        Self.Renderer = CreateWindowExW(0, detail::RendererClass, nullptr,
            WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 1, 1,
            Self.Surface, nullptr, Instance, nullptr);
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

    auto SessionWindow::Close()
        -> void
    {
        const auto Lifetime = Implementation;
        auto& Self = *Lifetime;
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
        if (Self.IconFont)
        {
            DeleteObject(Self.IconFont);
            Self.IconFont = nullptr;
        }
    }

    auto SessionWindow::Activate()
        -> void
    {
        auto& Self = *Implementation;
        if (Self.Window && (SetForegroundWindow(Self.Window) || GetActiveWindow() == Self.Window))
        {
            Self.FocusLocal(Self.CanRetry                      ? (Self.Callbacks.Retry ? Self.Retry : Self.MenuButton)
                    : Self.ExternalPanelOpen || Self.PanelOpen ? Self.MenuButton
                                                               : Self.Surface);
        }
    }

    auto SessionWindow::Hide()
        -> void
    {
        auto& Self = *Implementation;
        if (Self.Window)
        {
            ShowWindow(Self.Window, SW_HIDE);
        }
    }

    auto SessionWindow::SetExternalPanel(bool Open, bool RestoreFocus)
        -> void
    {
        auto& Self = *Implementation;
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
        auto& Self = *Implementation;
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
        Implementation->Preferences = Preferences;
        Implementation->LocalKeys.reset();
    }

    auto SessionWindow::SetDarkTheme(bool Dark)
        -> void
    {
        auto& Self = *Implementation;
        if (Self.DarkTheme == Dark)
        {
            return;
        }
        Self.DarkTheme = Dark;
        Self.ApplyTheme();
    }

    auto SessionWindow::Update(std::wstring_view Status, unsigned Width, unsigned Height, bool Ready,
        bool CanRetry, const SessionTools& Tools)
        -> void
    {
        const auto Lifetime = Implementation;
        auto& Self = *Lifetime;
        if (!Self.Window)
        {
            return;
        }
        const bool GenerationChanged = Self.ToolsGeneration != Tools.Generation;
        const bool Lost = Self.Ready && !Ready;
        const bool ReadyChanged = Self.Ready != (Ready && !Self.Closing);
        const bool StillChanged = Self.TransitionStill != Tools.TransitionStill;
        const bool RetryChanged = Self.CanRetry != CanRetry && !Self.Closing;
        const bool ResetInput = GenerationChanged || Lost || RetryChanged;
        const bool InputPaused = Ready && Tools.InputPaused;
        const bool ClosePanel = ResetInput && (!Self.ToolPane || CanRetry);
        const bool ReturnFocus = GetFocus() == Self.Retry || (Self.PanelOpen && ClosePanel);
        const bool DisplaysChanged =
            Self.Display != Tools.Display || !std::ranges::equal(Self.Displays, Tools.Displays);
        const bool TabsChanged = DisplaysChanged || Self.DisplayStreams != Tools.DisplayStreams ||
            !std::ranges::equal(Self.DetachedDisplays, Tools.DetachedDisplays);
        const ScreenSize SourceSize{Tools.SourceWidth, Tools.SourceHeight};
        const bool ScreenModesChanged =
            static_cast<bool>(Self.ModeOptions) != (Tools.ScreenModeOptions != nullptr) ||
            (Self.ModeOptions && Tools.ScreenModeOptions &&
                (Self.ModeOptions->Original != Tools.ScreenModeOptions->Original ||
                    Self.ModeOptions->Sizes != Tools.ScreenModeOptions->Sizes));
        const bool ScaleChanged =
            static_cast<bool>(Self.ScaleOptions) != (Tools.ScreenScaleOptions != nullptr) ||
            (Self.ScaleOptions && Tools.ScreenScaleOptions &&
                *Self.ScaleOptions != *Tools.ScreenScaleOptions);
        const bool PanelChanged = ReadyChanged || TabsChanged || ScreenModesChanged || ScaleChanged ||
            Self.SourceRefresh != Tools.SourceRefresh || Self.SourceSize != SourceSize ||
            Self.Quality != Tools.Quality || Self.ConfiguredFps != Tools.ConfiguredFps ||
            Self.ConfiguredKbps != Tools.ConfiguredKbps || Self.MaxFps != Tools.MaxFps ||
            Self.MaxBitrateMbps != Tools.MaxBitrateMbps ||
            Self.ClipboardReady != (Tools.ClipboardReady && Ready) ||
            Self.ClipboardSync != (Tools.ClipboardSync && Ready) ||
            Self.AudioShared != (Tools.AudioShared && Ready) || Self.AudioMuted != Tools.AudioMuted ||
            Self.PrivacyBlank != Tools.PrivacyBlank || Self.Recording != Tools.Recording ||
            Self.TrueColor != Tools.TrueColor || Self.VoiceUplinkActive != Tools.VoiceUplinkActive ||
            Self.FilesAvailable != (Tools.FilesAvailable && Ready) || Self.VideoWidth != Width ||
            Self.VideoHeight != Height || Self.RelativePointer != Tools.RelativePointer;
        if (!ResetInput &&
            ((InputPaused && !Self.InputPaused) ||
                ((Self.Touch.Active() || Self.Captured.any()) &&
                    (Self.VideoWidth != Width || Self.VideoHeight != Height))))
        {
            Self.Release();
        }
        if (ResetInput)
        {
            Self.CaptureCursorVisible.reset();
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
        Self.Ready = Ready && !Self.Closing;
        if (!Self.ConnectedSince && Self.Ready)
        {
            Self.ConnectedSince = Clock::now();
        }
        Self.Quality = Tools.Quality;
        Self.SourceSize = SourceSize;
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
        Self.InputPaused = InputPaused && Self.Ready;
        const bool InputCovered = Self.Ready && Tools.InputCovered;
        const bool InputCoveredChanged = std::exchange(Self.InputCovered, InputCovered) != InputCovered;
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
        Self.Display = Tools.Display;
        if (DisplaysChanged)
        {
            Self.Displays.assign(Tools.Displays.begin(), Tools.Displays.end());
        }
        Self.ToolsGeneration = Tools.Generation;
        Self.FilesAvailable = Tools.FilesAvailable && Self.Ready;
        Self.VideoWidth = Width;
        Self.VideoHeight = Height;
        if (Status.empty())
        {
            Status = CanRetry ? L"连接已结束" : L"正在连接…";
        }
        const bool StatusChanged = !Self.Closing && Self.LastStatus != Status;
        if (StatusChanged)
        {
            Self.LastStatus = Status;
        }
        if ((CanRetry || !Self.Ready || Self.InputCovered) &&
            (StatusChanged || RetryChanged || ReadyChanged || InputCoveredChanged))
        {
            SetWindowTextW(Self.Notice, Self.LastStatus.c_str());
        }
        if (RetryChanged)
        {
            Self.CanRetry = CanRetry;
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
            if (CanRetry)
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
            const bool Relayout = DisplaysChanged || ScreenModesChanged || ScaleChanged;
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
                // UpdateWindow 立即同步重绘缓存 DIB 顶栏指标（<0.2ms），杜绝高频输入期间 WM_PAINT 饥饿。
                InvalidateRect(Self.MetricsLabel, nullptr, FALSE);
                UpdateWindow(Self.MetricsLabel);
            }
        }
        Self.UpdateReport(ResetInput);
    }

    auto SessionWindow::VideoHandle() const
        -> void*
    {
        return Implementation->Surface;
    }

    auto SessionWindow::RenderHandle() const
        -> void*
    {
        return Implementation->Renderer;
    }

    auto SessionWindow::EnsureEmbeddedRender(unsigned TargetId)
        -> void*
    {
        auto& Self = *Implementation;
        if (!Self.Surface || !TargetId)
        {
            return nullptr;
        }
        if (const auto It = Self.EmbeddedRenderers.find(TargetId);
            It != Self.EmbeddedRenderers.end() && It->second)
        {
            return It->second;
        }
        RECT Area{};
        GetClientRect(Self.Surface, &Area);
        const HWND Child = CreateWindowExW(0, detail::RendererClass, nullptr,
            WS_CHILD | WS_DISABLED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, std::max<int>(1, Area.right),
            std::max<int>(1, Area.bottom), Self.Surface, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!Child)
        {
            return nullptr;
        }
        Self.EmbeddedRenderers.emplace(TargetId, Child);
        return Child;
    }

    auto SessionWindow::ShowEmbeddedRender(unsigned TargetId)
        -> void
    {
        auto& Self = *Implementation;
        if (!Self.Surface || !Self.Renderer)
        {
            return;
        }
        const bool ShowSecondary = TargetId != 0 && Self.EmbeddedRenderers.contains(TargetId);
        const unsigned NextActive = ShowSecondary ? TargetId : 0;
        if (Self.ActiveEmbeddedDisplay != NextActive)
        {
            Self.Release();
        }
        Self.ActiveEmbeddedDisplay = NextActive;
        RECT Area{};
        GetClientRect(Self.Surface, &Area);
        const int W = std::max<int>(1, Area.right);
        const int H = std::max<int>(1, Area.bottom);
        // 零黑闪切换：先将目标渲染面置顶并显示（SWP_NOREDRAW 保留前缓冲），再隐藏旧渲染面。
        HWND TargetHwnd = ShowSecondary ? Self.EmbeddedRenderers[TargetId] : Self.Renderer;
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
        if (ShowSecondary && IsWindowVisible(Self.Renderer))
        {
            ShowWindow(Self.Renderer, SW_HIDE);
        }
        for (const auto& [Id, Child] : Self.EmbeddedRenderers)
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
        if (Self.CanControl())
        {
            Self.FocusLocal(Self.Surface);
        }
        // 仅局部重绘标签按钮与状态指标，禁止整窗 RDW_ALLCHILDREN 引发闪烁。
        for (const auto Tab : Self.TabButtons)
        {
            if (Tab && IsWindowVisible(Tab))
            {
                InvalidateRect(Tab, nullptr, FALSE);
            }
        }
        if (Self.MetricsLabel && IsWindowVisible(Self.MetricsLabel))
        {
            InvalidateRect(Self.MetricsLabel, nullptr, FALSE);
        }
    }

    auto SessionWindow::SetEmbeddedDisplaySize(unsigned TargetId, unsigned Width, unsigned Height)
        -> void
    {
        if (!TargetId || Width < 64 || Height < 64)
        {
            return;
        }
        Implementation->EmbeddedSizes[TargetId] = {Width, Height};
    }

    auto SessionWindow::HideEmbeddedRender(unsigned TargetId)
        -> void
    {
        auto& Self = *Implementation;
        const auto It = Self.EmbeddedRenderers.find(TargetId);
        if (It == Self.EmbeddedRenderers.end())
        {
            return;
        }
        if (Self.ActiveEmbeddedDisplay == TargetId)
        {
            ShowEmbeddedRender(0);
        }
        if (It->second)
        {
            ShowWindow(It->second, SW_HIDE);
        }
    }

    auto SessionWindow::RemoveEmbeddedRender(unsigned TargetId)
        -> void
    {
        auto& Self = *Implementation;
        Self.EmbeddedSizes.erase(TargetId);
        const auto It = Self.EmbeddedRenderers.find(TargetId);
        if (It == Self.EmbeddedRenderers.end())
        {
            return;
        }
        if (Self.ActiveEmbeddedDisplay == TargetId)
        {
            ShowEmbeddedRender(0);
        }
        if (It->second)
        {
            DestroyWindow(It->second);
        }
        Self.EmbeddedRenderers.erase(It);
    }

    auto SessionWindow::ActiveEmbeddedDisplay() const
        -> unsigned
    {
        return Implementation->ActiveEmbeddedDisplay;
    }
} // namespace lr::windows
