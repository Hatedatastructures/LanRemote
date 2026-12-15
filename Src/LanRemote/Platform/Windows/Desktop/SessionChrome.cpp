#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ranges>
#include <string>
#include <utility>

namespace lr::windows
{
    auto SessionWindow::State::RefreshCachedDpi()
        -> void
    {
        const UINT Dpi = Window ? GetDpiForWindow(Window) : 96u;
        CachedDpi = Dpi ? Dpi : 96u;
        CachedLocalMonitor = nullptr;
    }

    auto SessionWindow::State::Scaled(int Dip) const
        -> int
    {
        return MulDiv(Dip, static_cast<int>(CachedDpi ? CachedDpi : 96u), 96);
    }

    auto SessionWindow::State::CaptionButtonsWidth() const
        -> int
    {
        return IntegratedFrame && !Fullscreen
            ? Scaled(detail::CaptionButtonWidth) * static_cast<int>(CaptionButtons.size())
            : 0;
    }

    auto SessionWindow::State::ApplyCaptionFrame() const
        -> void
    {
        // 仅将 DWM 透明玻璃帧延展至顶栏区域，视频区保持纯不透明：
        // 既完整保留 Win11 系统原生透明质感，又彻底避免拖拽缩放时对整窗 4K 视频区反复做全屏模糊！
        const MARGINS Margins = IntegratedFrame && !Fullscreen
            ? (MicaActive ? MARGINS{0, 0, Scaled(detail::CaptionHeight), 0} : MARGINS{0, 0, 1, 0})
            : MARGINS{0, 0, 0, 0};
        DwmExtendFrameIntoClientArea(Window, &Margins);
    }

    auto SessionWindow::State::CaptionButton(LRESULT Hit) const
        -> HWND
    {
        const auto Found = std::ranges::find(detail::CaptionHits, Hit);
        return Found == detail::CaptionHits.end()
            ? nullptr
            : CaptionButtons[static_cast<std::size_t>(Found - detail::CaptionHits.begin())];
    }

    auto SessionWindow::State::SetCaptionHover(LRESULT Hit)
        -> void
    {
        const auto Target = CaptionButton(Hit);
        if (!Target)
        {
            Hit = HTNOWHERE;
        }
        const auto Previous = std::exchange(CaptionHover, Hit);
        if (Previous == Hit)
        {
            return;
        }
        if (const auto Button = CaptionButton(Previous))
        {
            InvalidateRect(Button, nullptr, FALSE);
        }
        if (Target)
        {
            InvalidateRect(Target, nullptr, FALSE);
        }
    }

    auto SessionWindow::State::RunCaptionButton(LRESULT Hit)
        -> void
    {
        if (!IsWindowEnabled(Window) || Closing)
        {
            return;
        }
        const auto Action = Hit == HTMINBUTTON ? SC_MINIMIZE
            : Hit == HTCLOSE                   ? SC_CLOSE
            : IsZoomed(Window)                 ? SC_RESTORE
                                               : SC_MAXIMIZE;
        Release();
        if (Window)
        {
            PostMessageW(Window, WM_SYSCOMMAND, Action, 0);
        }
    }

    auto SessionWindow::State::CaptionHit(POINT Point) const
        -> LRESULT
    {
        RECT Area{};
        GetClientRect(Window, &Area);
        ScreenToClient(Window, &Point);
        if (!PtInRect(&Area, Point))
        {
            return HTNOWHERE;
        }
        if (!IsZoomed(Window))
        {
            const auto Dpi = GetDpiForWindow(Window);
            const int Pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, Dpi);
            const int Width = GetSystemMetricsForDpi(SM_CXSIZEFRAME, Dpi) + Pad;
            const int Height = GetSystemMetricsForDpi(SM_CYSIZEFRAME, Dpi) + Pad;
            const int ButtonsLeft = Area.right - CaptionButtonsWidth();
            const int Edge = Scaled(2);
            const bool OnCaptionButtons = Point.y >= 0 && Point.y < Scaled(detail::CaptionHeight) &&
                Point.x >= ButtonsLeft && Point.x < Area.right - Edge;
            if (!OnCaptionButtons)
            {
                const bool Left = Point.x < Width;
                const bool Right = Point.x >= Area.right - Width;
                if (Point.y < Height)
                {
                    return Left ? HTTOPLEFT : Right ? HTTOPRIGHT : HTTOP;
                }
                if (Point.y >= Area.bottom - Height)
                {
                    return Left ? HTBOTTOMLEFT : Right ? HTBOTTOMRIGHT : HTBOTTOM;
                }
                if (Left)
                {
                    return HTLEFT;
                }
                if (Right)
                {
                    return HTRIGHT;
                }
            }
        }
        if (Point.y >= Scaled(detail::CaptionHeight))
        {
            return HTCLIENT;
        }
        const int ButtonsLeft = Area.right - CaptionButtonsWidth();
        if (Point.x >= ButtonsLeft)
        {
            const auto Index = std::min<std::size_t>(
                static_cast<std::size_t>((Point.x - ButtonsLeft) /
                    std::max(1, Scaled(detail::CaptionButtonWidth))),
                detail::CaptionHits.size() - 1);
            return detail::CaptionHits[Index];
        }
        const auto HitChild = [&](HWND ChildWindow)
        {
            if (!ChildWindow || !IsWindowVisible(ChildWindow))
            {
                return false;
            }
            RECT Box{};
            if (!GetWindowRect(ChildWindow, &Box))
            {
                return false;
            }
            MapWindowPoints(nullptr, Window, reinterpret_cast<LPPOINT>(&Box), 2);
            return PtInRect(&Box, Point) != FALSE;
        };
        if (HitChild(MenuButton) || HitChild(NewDisplay))
        {
            return HTCLIENT;
        }
        for (const auto Tab : TabButtons)
        {
            if (HitChild(Tab))
            {
                return HTCLIENT;
            }
        }
        return HTCAPTION;
    }

    auto SessionWindow::State::UpdateCaptionText() const
        -> void
    {
        std::wstring Text;
        if (Closing)
        {
            Text = L"正在退出";
        }
        else if (CanRetry)
        {
            Text = L"连接已结束";
        }
        else if (!Ready)
        {
            Text = ConnectedSince ? L"正在恢复" : L"正在连接";
        }
        else if (ConnectedSince)
        {
            const auto Seconds =
                std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - *ConnectedSince).count();
            wchar_t Time[32]{};
            swprintf_s(Time, L"%02lld:%02lld:%02lld", Seconds / 3600, Seconds / 60 % 60, Seconds % 60);
            Text = Time;
        }
        wchar_t Previous[40]{};
        GetWindowTextW(Status, Previous, static_cast<int>(std::size(Previous)));
        if (Text != Previous)
        {
            SetWindowTextW(Status, Text.c_str());
        }
    }

    auto SessionWindow::State::LocalScreenSize() const
        -> ScreenSize
    {
        const auto Monitor = MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST);
        if (Monitor && Monitor == CachedLocalMonitor && CachedLocalSize.Width >= 640 &&
            CachedLocalSize.Height >= 480)
        {
            return CachedLocalSize;
        }
        if (const auto Info = ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(Monitor));
            Info.Bounds.Width > 0 && Info.Bounds.Height > 0)
        {
            CachedLocalMonitor = Monitor;
            CachedLocalSize = {static_cast<unsigned>(Info.Bounds.Width),
                static_cast<unsigned>(Info.Bounds.Height)};
            return CachedLocalSize;
        }
        MONITORINFO Fallback{sizeof(Fallback)};
        if (!GetMonitorInfoW(Monitor, &Fallback))
        {
            return {};
        }
        const auto& Area = Fallback.rcMonitor;
        CachedLocalMonitor = Monitor;
        CachedLocalSize = {static_cast<unsigned>(Area.right - Area.left),
            static_cast<unsigned>(Area.bottom - Area.top)};
        return CachedLocalSize;
    }

    auto SessionWindow::State::SizeLabel(ScreenSize Size)
        -> std::wstring
    {
        if (!Size.Width || !Size.Height)
        {
            return {};
        }
        return std::to_wstring(Size.Width) + L" × " + std::to_wstring(Size.Height);
    }

    auto SessionWindow::State::DisplayName(const DisplayMode& Mode) const
        -> std::wstring
    {
        if (Mode.IsVirtual)
        {
            if (Mode.Primary)
            {
                return L"虚拟主屏";
            }
            unsigned VirtualIndex = 0;
            unsigned VirtualTotal = 0;
            for (const auto& Entry : Displays)
            {
                if (Entry.IsVirtual && !Entry.Primary)
                {
                    ++VirtualTotal;
                    if (Entry.Id == Mode.Id)
                    {
                        VirtualIndex = VirtualTotal;
                    }
                }
            }
            return VirtualTotal > 1 && VirtualIndex > 0 ? (L"并行虚拟屏 " + std::to_wstring(VirtualIndex))
                                                        : L"并行虚拟屏";
        }
        if (Mode.Primary)
        {
            return L"主显示器";
        }
        unsigned PhysicalIndex = 0;
        for (const auto& Entry : Displays)
        {
            if (!Entry.IsVirtual)
            {
                ++PhysicalIndex;
                if (Entry.Id == Mode.Id)
                {
                    return L"物理副屏 " + std::to_wstring(PhysicalIndex);
                }
            }
        }
        return L"物理副屏 " + std::to_wstring(Mode.Id);
    }

    auto SessionWindow::State::IsCurrentDisplay(const DisplayMode& Mode) const
        -> bool
    {
        const unsigned VisibleDisplay = ActiveEmbeddedDisplay ? ActiveEmbeddedDisplay : Display;
        return Mode.Id == VisibleDisplay || (!VisibleDisplay && Mode.Primary);
    }

    auto SessionWindow::State::ActiveVideoSize() const
        -> std::pair<unsigned, unsigned>
    {
        if (ActiveEmbeddedDisplay != 0)
        {
            if (const auto It = EmbeddedSizes.find(ActiveEmbeddedDisplay);
                It != EmbeddedSizes.end() && It->second.first >= 64 && It->second.second >= 64)
            {
                return It->second;
            }
        }
        return {VideoWidth, VideoHeight};
    }

    auto SessionWindow::State::Child(const wchar_t* Cls, const wchar_t* Label, DWORD Style, unsigned Id,
        HWND Parent) const
        -> HWND
    {
        return CreateWindowExW(0, Cls, Label, WS_CHILD | Style, 0, 0, 1, 1, Parent ? Parent : Window,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(Id)), GetModuleHandleW(nullptr), nullptr);
    }

    auto SessionWindow::State::Control(unsigned Id) const
        -> HWND
    {
        if (Id == detail::ModeListId && ModeScrollView)
        {
            return ModeScrollView;
        }
        if (Panel)
        {
            if (const auto Found = GetDlgItem(Panel, static_cast<int>(Id)))
            {
                return Found;
            }
        }
        if (SubPanel)
        {
            if (const auto Found = GetDlgItem(SubPanel, static_cast<int>(Id)))
            {
                return Found;
            }
        }
        if (LeafPanel)
        {
            if (const auto Found = GetDlgItem(LeafPanel, static_cast<int>(Id)))
            {
                return Found;
            }
        }
        return nullptr;
    }

    auto SessionWindow::State::IsMenuPopup(HWND Target) const noexcept
        -> bool
    {
        return Target && (Target == Panel || Target == SubPanel || Target == LeafPanel);
    }

    auto SessionWindow::State::IsToolPopup(HWND Target) const noexcept
        -> bool
    {
        return ToolPane && Target && (Target == ToolPane || IsChild(ToolPane, Target));
    }

    auto SessionWindow::State::ReportVisible() const
        -> bool
    {
        return PanelOpen && Page == detail::PanelPage::Connection;
    }

    auto SessionWindow::State::HasBundledIcons()
        -> bool
    {
        // 进程内共享字体，切换 DPI 或打开第二个会话时无需重复注册。
        struct IconResource
        {
            HANDLE Font = nullptr;

            IconResource()
            {
                const auto Entry = FindResourceW(nullptr, L"LANREMOTE_LUCIDE", MAKEINTRESOURCEW(10));
                if (!Entry)
                {
                    return;
                }
                const auto Data = LockResource(LoadResource(nullptr, Entry));
                const auto Size = SizeofResource(nullptr, Entry);
                if (Data && Size)
                {
                    DWORD Count = 0;
                    Font = AddFontMemResourceEx(Data, Size, nullptr, &Count);
                }
            }

            ~IconResource()
            {
                if (Font)
                {
                    RemoveFontMemResourceEx(Font);
                }
            }
        };
        static const IconResource Resource;
        return Resource.Font != nullptr;
    }

    auto SessionWindow::State::ApplyFont()
        -> void
    {
        const auto Make = [this](int Size, int Weight, const wchar_t* Face)
        {
            return CreateFontW(-Scaled(Size), 0, 0, 0, Weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, Face);
        };
        // 1/2/3 级菜单与顶栏统一使用中等字重（FW_MEDIUM），显眼清晰、不偏细也不臃肿。
        const auto Replacement = Make(14, FW_MEDIUM, L"Microsoft YaHei UI");
        if (!Replacement)
        {
            return;
        }
        const auto Caption = Make(13, FW_MEDIUM, L"Segoe UI");
        const auto Small = Make(12, FW_MEDIUM, L"Microsoft YaHei UI");
        const auto Heading = Make(15, FW_SEMIBOLD, L"Microsoft YaHei UI");
        const auto Metric = Make(20, FW_SEMIBOLD, L"Segoe UI");
        const auto Glyphs = HasBundledIcons() ? Make(16, FW_NORMAL, L"lucide")
                                               : Make(14, FW_NORMAL, L"Segoe Fluent Icons");
        for (const auto Target : {Status, MetricsLabel, MenuButton, Retry, Notice})
        {
            if (Target)
            {
                SendMessageW(Target, WM_SETFONT, reinterpret_cast<WPARAM>(Replacement), TRUE);
            }
        }
        const auto ApplyPopupFonts = [&](HWND Container)
        {
            if (!Container)
            {
                return;
            }
            for (auto ChildWindow = GetWindow(Container, GW_CHILD); ChildWindow;
                 ChildWindow = GetWindow(ChildWindow, GW_HWNDNEXT))
            {
                const int Id = GetDlgCtrlID(ChildWindow);
                const auto Use = Id == static_cast<int>(detail::SubmenuTitleId) && Heading ? Heading
                                                                                           : Replacement;
                SendMessageW(ChildWindow, WM_SETFONT, reinterpret_cast<WPARAM>(Use), TRUE);
            }
        };
        ApplyPopupFonts(Panel);
        ApplyPopupFonts(SubPanel);
        ApplyPopupFonts(LeafPanel);
        SendMessageW(Report, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
            MAKELPARAM(Scaled(7), Scaled(7)));
        SendMessageW(Control(detail::DisplayListId), LB_SETITEMHEIGHT, 0, Scaled(40));
        const int Tab = 53;
        SendMessageW(Report, EM_SETTABSTOPS, 1, reinterpret_cast<LPARAM>(&Tab));
        if (Font)
        {
            DeleteObject(Font);
        }
        if (CaptionFont)
        {
            DeleteObject(CaptionFont);
        }
        if (SmallFont)
        {
            DeleteObject(SmallFont);
        }
        if (HeadingFont)
        {
            DeleteObject(HeadingFont);
        }
        if (IconFont)
        {
            DeleteObject(IconFont);
        }
        Font = Replacement;
        CaptionFont = Caption;
        SmallFont = Small;
        HeadingFont = Heading;
        if (MetricFont)
        {
            DeleteObject(MetricFont);
        }
        MetricFont = Metric;
        IconFont = Glyphs;
    }

    auto SessionWindow::State::ApplyTheme()
        -> void
    {
        const bool Contrast = detail::HighContrast();
        Colors = detail::SelectSessionPalette(DarkTheme, Contrast);
        if (!Contrast)
        {
            Colors.Chrome = DarkTheme ? detail::Tint(0x1C1F26) : detail::Tint(0xEDF2FA);
        }
        if (!Window)
        {
            return;
        }
        const BOOL Dark = DarkTheme && !Contrast;
        const bool UseCaption = !Contrast;
        const bool UseMica = UseCaption && !Fullscreen && detail::SystemTransparencyEnabled();
        // 和主窗口一样，仅在系统接管标题栏时保留原生按钮，避免透过自绘栏重复合成。
        const auto Style = GetWindowLongPtrW(Window, GWL_STYLE);
        const auto Desired = Fullscreen || UseCaption ? Style & ~static_cast<LONG_PTR>(WS_SYSMENU)
                                                     : Style | WS_SYSMENU;
        const bool FrameChanged = IntegratedFrame != UseCaption || MicaActive != UseMica || Style != Desired;
        if (Style != Desired)
        {
            SetWindowLongPtrW(Window, GWL_STYLE, Desired);
        }
        IntegratedFrame = UseCaption;
        MicaActive = UseMica;
        ApplyCaptionFrame();
        if (FrameChanged)
        {
            SetWindowPos(Window, nullptr, 0, 0, 0, 0,
                SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            UpdateCaptionText();
        }
        const auto Setting = [this](DWMWINDOWATTRIBUTE Attribute, COLORREF Color)
        { DwmSetWindowAttribute(Window, Attribute, &Color, sizeof(Color)); };
        DwmSetWindowAttribute(Window, DWMWA_USE_IMMERSIVE_DARK_MODE, &Dark, sizeof(Dark));
        const DWORD CornerPref = Fullscreen ? 1u /* DWMWCP_DONOTROUND */ : 2u /* DWMWCP_ROUND */;
        DwmSetWindowAttribute(Window, static_cast<DWMWINDOWATTRIBUTE>(33), &CornerPref, sizeof(CornerPref));
        // Mica 仅覆盖标题栏，D3D 视频区域保持不透明。
        const DWORD Backdrop = MicaActive ? 2u /* DWMSBT_MAINWINDOW */ : 1u /* DWMSBT_NONE */;
        DwmSetWindowAttribute(Window, static_cast<DWMWINDOWATTRIBUTE>(38), &Backdrop, sizeof(Backdrop));
        Setting(DWMWA_CAPTION_COLOR, Contrast || MicaActive ? DWMWA_COLOR_DEFAULT : Colors.Chrome);
        Setting(DWMWA_TEXT_COLOR, Contrast ? DWMWA_COLOR_DEFAULT : Colors.Text);
        Setting(DWMWA_BORDER_COLOR, Contrast ? DWMWA_COLOR_DEFAULT : Colors.Edge);
        // 1/2/3 级弹出菜单与虚拟屏设置面板统一采用实底 Win11 材质、统一圆角与边框。
        for (const HWND Popup : {Panel, SubPanel, LeafPanel, ToolPane})
        {
            detail::ApplyWin11PopupMaterial(Popup, Dark != FALSE, false, Colors.Edge);
            if (Popup && IsWindowVisible(Popup))
            {
                RedrawWindow(Popup, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            }
        }
        RedrawWindow(Window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }

    auto SessionWindow::State::RevealAtTop(WPARAM MouseKeys, LPARAM Point)
        -> bool
    {
        constexpr WPARAM Buttons = MK_LBUTTON | MK_RBUTTON | MK_MBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
        if (!Fullscreen || DockVisible || PanelOpen || Captured.any() || (MouseKeys & Buttons))
        {
            return false;
        }
        const int Y = GET_Y_LPARAM(Point);
        const int X = GET_X_LPARAM(Point);
        if (Y < 0 || Y >= Scaled(8) || std::abs(X - StageBounds.right / 2) > Scaled(86) || !SessionActive())
        {
            return false;
        }
        DockVisible = true;
        Layout();
        SetTimer(Window, detail::FullscreenDockTimer, 1300, nullptr);
        return true;
    }

    auto SessionWindow::State::ExpireDock()
        -> void
    {
        if (PanelOpen || CanRetry)
        {
            return;
        }
        POINT Cursor{};
        RECT Dock{};
        GetCursorPos(&Cursor);
        GetWindowRect(MenuButton, &Dock);
        InflateRect(&Dock, Scaled(16), Scaled(10));
        if (PtInRect(&Dock, Cursor))
        {
            return;
        }
        KillTimer(Window, detail::FullscreenDockTimer);
        DockVisible = false;
        if (GetFocus() == MenuButton)
        {
            FocusLocal(Surface);
        }
        Layout();
    }

    auto SessionWindow::State::ToggleFullscreen(bool FromShortcut)
        -> void
    {
        if (FromShortcut && !SessionActive())
        {
            return;
        }
        Release();
        if (FromShortcut && !SessionActive())
        {
            return;
        }
        DismissPanel(false);
        Fullscreen = !Fullscreen;
        DockVisible = false;
        KillTimer(Window, detail::FullscreenDockTimer);
        if (Fullscreen)
        {
            Placement.length = sizeof(Placement);
            GetWindowPlacement(Window, &Placement);
            MONITORINFO Info{sizeof(Info)};
            GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Info);
            SetWindowLongPtrW(Window, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
            ApplyCaptionFrame();
            const auto Rect = Info.rcMonitor;
            SetWindowPos(Window, HWND_TOP, Rect.left, Rect.top, Rect.right - Rect.left,
                Rect.bottom - Rect.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
        }
        else
        {
            const DWORD Frame = IntegratedFrame ? (WS_OVERLAPPEDWINDOW & ~WS_SYSMENU) : WS_OVERLAPPEDWINDOW;
            SetWindowLongPtrW(Window, GWL_STYLE, Frame | WS_VISIBLE | WS_CLIPCHILDREN);
            ApplyCaptionFrame();
            SetWindowPlacement(Window, &Placement);
            SetWindowPos(Window, nullptr, 0, 0, 0, 0,
                SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
            FitInitialWindow();
        }
        SetWindowTextW(Control(detail::FullscreenId), Fullscreen ? L"退出全屏" : L"全屏");
        ApplyTheme();
        Layout();
        FocusLocal(CanRetry && Callbacks.Retry ? Retry : Surface);
        if (Callbacks.FullscreenChanged)
        {
            Callbacks.FullscreenChanged(Fullscreen);
        }
    }

    auto SessionWindow::State::HandleTabMouseMessage(HWND Target, unsigned Tab, UINT Message, LPARAM LParam)
        -> std::optional<LRESULT>
    {
        if (Message == WM_LBUTTONDOWN && CanControl())
        {
            DragDisplay = Displays[Tab].Id;
            DragStart = {GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
            ClientToScreen(Target, &DragStart);
            SetFocus(Target);
            SetCapture(Target);
            return 0;
        }
        if (Message == WM_LBUTTONUP && DragDisplay && GetCapture() == Target)
        {
            const auto Id = std::exchange(DragDisplay, 0u);
            POINT Point{GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
            ClientToScreen(Target, &Point);
            const auto Distance =
                std::max(std::abs(Point.x - DragStart.x), std::abs(Point.y - DragStart.y));
            ScreenToClient(Window, &Point);
            ReleaseCapture();
            if (DisplayStreams && Callbacks.DetachDisplay && Displays.size() > 1 &&
                Distance >= Scaled(10) && !PtInRect(&TabBounds, Point) && CanControl())
            {
                DismissPanel();
                Callbacks.DetachDisplay(Id);
            }
            else if (PtInRect(&TabBounds, Point))
            {
                RECT TabRc{};
                GetClientRect(Target, &TabRc);
                const int LocalX = GET_X_LPARAM(LParam);
                const bool ClosableVirtual = Tab < Displays.size() && Displays[Tab].IsVirtual &&
                    !Displays[Tab].Primary && Callbacks.RemoveExtendedDisplay;
                if (ClosableVirtual && LocalX >= TabRc.right - Scaled(22))
                {
                    DismissPanel();
                    Callbacks.RemoveExtendedDisplay(Id);
                }
                else
                {
                    ChooseDisplay(Id);
                }
            }
            return 0;
        }
        if (Message == WM_RBUTTONUP && DisplayStreams && Callbacks.DetachDisplay && Displays.size() > 1 &&
            CanControl())
        {
            const auto TargetId = Displays[Tab].Id;
            if (TargetId && TargetId != Display)
            {
                DismissPanel();
                Callbacks.DetachDisplay(TargetId);
                return 0;
            }
        }
        if (Message == WM_CAPTURECHANGED)
        {
            DragDisplay = 0;
        }
        return std::nullopt;
    }
} // namespace lr::windows
