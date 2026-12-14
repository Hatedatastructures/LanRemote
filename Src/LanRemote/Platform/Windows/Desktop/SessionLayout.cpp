#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>

#include <windows.h>

#include <algorithm>
#include <bitset>
#include <ranges>
#include <string_view>

namespace lr::windows
{
    auto SessionWindow::State::PlaceInPopup(std::bitset<256>& Visible, HWND Container, unsigned Id,
        int Left, int Y, int W, int H) const
        -> void
    {
        const auto ChildWindow = Control(Id);
        if (!ChildWindow)
        {
            return;
        }
        if (GetParent(ChildWindow) != Container)
        {
            SetParent(ChildWindow, Container);
        }
        if (Id < Visible.size())
        {
            Visible.set(Id);
        }
        MoveWindow(ChildWindow, Left, Y, std::max(1, W), std::max(1, H), TRUE);
        if (!(GetWindowLongPtrW(ChildWindow, GWL_STYLE) & WS_VISIBLE))
        {
            ShowWindow(ChildWindow, SW_SHOWNA);
        }
    }

    auto SessionWindow::State::PlaceGrid(std::bitset<256>& Visible, HWND Container, unsigned First,
        int Count, int Columns, int Row, int Y, int Pad, int BodyWidth, int RowGap) const
        -> void
    {
        for (int Index = 0; Index < Count; ++Index)
        {
            const int Column = Index % Columns;
            const int Left = Pad + BodyWidth * Column / Columns;
            const int Right = Pad + BodyWidth * (Column + 1) / Columns;
            PlaceInPopup(Visible, Container, First + Index, Left, Y + Index / Columns * (Row + RowGap),
                Right - Left - RowGap, Row);
        }
    }

    auto SessionWindow::State::FitInitialWindow()
        -> void
    {
        if (!InitialFitPending || !InitialSourceWidth || !InitialSourceHeight || Fullscreen ||
            IsIconic(Window) || IsZoomed(Window))
        {
            return;
        }
        MONITORINFO Monitor{sizeof(Monitor)};
        RECT Current{};
        if (!GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Monitor) ||
            !GetWindowRect(Window, &Current))
        {
            return;
        }
        RECT Frame{};
        if (!IntegratedFrame &&
            !AdjustWindowRectExForDpi(&Frame, static_cast<DWORD>(GetWindowLongPtrW(Window, GWL_STYLE)),
                FALSE, static_cast<DWORD>(GetWindowLongPtrW(Window, GWL_EXSTYLE)), GetDpiForWindow(Window)))
        {
            return;
        }
        const int FrameWidth = Frame.right - Frame.left;
        const int FrameHeight = Frame.bottom - Frame.top + Scaled(detail::CaptionHeight);
        const auto& Work = Monitor.rcWork;
        const int WorkWidth = Work.right - Work.left;
        const int WorkHeight = Work.bottom - Work.top;
        if (WorkWidth <= FrameWidth || WorkHeight <= FrameHeight)
        {
            return;
        }
        const int LimitWidth =
            static_cast<int>(std::min(InitialSourceWidth, static_cast<unsigned>(WorkWidth - FrameWidth)));
        const int LimitHeight =
            static_cast<int>(std::min(InitialSourceHeight, static_cast<unsigned>(WorkHeight - FrameHeight)));
        const auto Video = FitVideo({0, 0, LimitWidth, LimitHeight}, InitialSourceWidth, InitialSourceHeight);
        const int Width =
            std::clamp(Video.Width + FrameWidth, std::min(Scaled(400), WorkWidth), WorkWidth);
        const int Height =
            std::clamp(Video.Height + FrameHeight, std::min(Scaled(410), WorkHeight), WorkHeight);
        const auto Left = std::clamp(Current.left, Work.left, Work.right - Width);
        const auto Top = std::clamp(Current.top, Work.top, Work.bottom - Height);
        InitialFitPending = false;
        if (!SetWindowPos(Window, nullptr, Left, Top, Width, Height, SWP_NOACTIVATE | SWP_NOZORDER))
        {
            InitialFitPending = true;
        }
    }

    auto SessionWindow::State::WrappedHeight(std::wstring_view Text, int Width, int MaxLines) const
        -> int
    {
        const auto Dc = GetDC(Window);
        if (!Dc)
        {
            return Scaled(20);
        }
        const auto Previous = Font ? SelectObject(Dc, Font) : nullptr;
        TEXTMETRICW Metrics{};
        GetTextMetricsW(Dc, &Metrics);
        RECT Bounds{0, 0, std::max(1, Width), 0};
        DrawTextW(Dc, Text.data(), static_cast<int>(Text.size()), &Bounds,
            DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
        if (Previous)
        {
            SelectObject(Dc, Previous);
        }
        ReleaseDC(Window, Dc);
        const int Line = std::max(1L, Metrics.tmHeight);
        return std::clamp(static_cast<int>(Bounds.bottom), Line, MaxLines * Line);
    }

    auto SessionWindow::State::LayoutCaption(int Width)
        -> bool
    {
        const auto SetTextIfChanged = [](HWND Target, const wchar_t* Text)
        {
            if (!Target)
            {
                return;
            }
            wchar_t Current[128]{};
            GetWindowTextW(Target, Current, static_cast<int>(std::size(Current)));
            if (std::wstring_view(Current) != Text)
            {
                SetWindowTextW(Target, Text);
            }
        };
        const auto DeferItem = [](HDWP& Batch, HWND Target, HWND InsertAfter, int X, int Y, int W, int H,
                                   bool Visible)
        {
            if (!Target)
            {
                return;
            }
            const bool WasVisible = IsWindowVisible(Target) != FALSE;
            if (!Visible)
            {
                if (WasVisible)
                {
                    if (Batch)
                    {
                        Batch = DeferWindowPos(Batch, Target, nullptr, 0, 0, 0, 0,
                            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
                    }
                    else
                    {
                        ShowWindow(Target, SW_HIDE);
                    }
                }
                return;
            }
            UINT Flags = SWP_NOACTIVATE | (WasVisible ? 0u : SWP_SHOWWINDOW) |
                (InsertAfter ? 0u : SWP_NOZORDER);
            if (Batch)
            {
                Batch = DeferWindowPos(Batch, Target, InsertAfter, X, Y, std::max(1, W), std::max(1, H),
                    Flags);
            }
            else
            {
                SetWindowPos(Target, InsertAfter, X, Y, std::max(1, W), std::max(1, H), Flags);
            }
        };

        // 单次原子 DeferWindowPos 批处理全部顶栏子窗口，消除拖拽缩放时逐控件 MoveWindow 重排抖动。
        HDWP Batch = BeginDeferWindowPos(static_cast<int>(8 + TabButtons.size()));
        const int Pad = Scaled(detail::CaptionInset);
        const int Height = Scaled(detail::CaptionHeight);
        const int ControlWidth = Scaled(detail::MenuWidth);
        const int ButtonsWidth = CaptionButtonsWidth();
        const int DockLeft =
            Fullscreen ? (Width - ControlWidth) / 2 : Width - ButtonsWidth - Pad - ControlWidth;
        const bool ShowMenu = !Fullscreen || DockVisible || PanelOpen || CanRetry;
        DeferItem(Batch, MenuButton, HWND_TOP, DockLeft, Scaled(detail::MenuTop), ControlWidth,
            Scaled(detail::MenuHeight), ShowMenu);

        const int ButtonWidth = Scaled(detail::CaptionButtonWidth);
        int ButtonLeft = Width - ButtonsWidth;
        for (const auto Button : CaptionButtons)
        {
            DeferItem(Batch, Button, nullptr, ButtonLeft, 0, ButtonWidth, Height, ButtonsWidth != 0);
            if (ButtonsWidth)
            {
                ButtonLeft += ButtonWidth;
            }
        }
        if (ButtonsWidth)
        {
            SetTextIfChanged(CaptionButtons[1], IsZoomed(Window) ? L"还原窗口" : L"最大化");
        }

        if (Fullscreen)
        {
            TabBounds = {};
            DeferItem(Batch, Status, nullptr, 0, 0, 1, 1, false);
            DeferItem(Batch, MetricsLabel, nullptr, 0, 0, 1, 1, false);
            for (const auto Tab : TabButtons)
            {
                DeferItem(Batch, Tab, nullptr, 0, 0, 1, 1, false);
            }
            DeferItem(Batch, NewDisplay, nullptr, 0, 0, 1, 1, false);
            if (Batch)
            {
                EndDeferWindowPos(Batch);
            }
            return false;
        }

        // 紧凑单行顶栏：[● 时间] [主显示器] [屏2] ... [+] [帧率 · 延迟 · 速度 · 编码] [控制中心] [─ ▢ ×]
        const int StatusW = std::min(std::max(1, DockLeft - 2 * Pad), Scaled(Ready ? 84 : 132));
        DeferItem(Batch, Status, nullptr, Pad, 0, StatusW, Height, true);

        const int Gap = Scaled(4);
        const int TabH = Scaled(detail::MenuHeight);
        const int TabTop = Scaled(detail::MenuTop);
        int CursorX = Pad + StatusW + Scaled(6);
        const int TabsStartX = CursorX;
        // 分辨率切换过渡期间保留顶栏标签可见（仅禁用交互），避免顶栏闪烁跳动。
        const bool ShowTabs = (Ready || TransitionStill != nullptr) &&
            (!Displays.empty() || Callbacks.CreateExtendedDisplay || Callbacks.OpenDisplays);
        const int Count = static_cast<int>(Displays.size());
        const auto ExtendVirtualCount = std::ranges::count_if(Displays,
            [](const DisplayMode& D) { return D.IsVirtual && !D.Primary; });
        const bool ShowAddButton = ExtendVirtualCount < 9 && Displays.size() < MaxSessionDisplays &&
            static_cast<bool>(Callbacks.CreateExtendedDisplay || Callbacks.OpenDisplays);
        const int AddW = ShowAddButton ? Scaled(26) : 0;
        const int MaxTabsRight = DockLeft - Scaled(10);
        // 多屏（>3 个标签）时自动收紧标签宽度，确保顶配 10 屏 + 「+」按钮流畅排列不遮挡。
        const int AvailTabsW = std::max(1, MaxTabsRight - TabsStartX - AddW - (ShowAddButton ? Gap : 0));
        const int PerTabCap = Count > 3
            ? std::max(Scaled(54), (AvailTabsW - Gap * std::max(0, Count - 1)) / std::max(1, Count))
            : Scaled(120);
        int VisibleTabRight = TabsStartX;
        for (int Index = 0; Index < static_cast<int>(TabButtons.size()); ++Index)
        {
            const auto Target = TabButtons[Index];
            if (!ShowTabs || Index >= Count)
            {
                DeferItem(Batch, Target, nullptr, 0, 0, 1, 1, false);
                continue;
            }
            const auto Name = DisplayName(Displays[Index]);
            SetTextIfChanged(Target, Name.c_str());
            if ((IsWindowEnabled(Target) != FALSE) != Ready)
            {
                EnableWindow(Target, Ready);
            }
            const bool ClosableVirtual =
                Displays[Index].IsVirtual && !Displays[Index].Primary && Callbacks.RemoveExtendedDisplay;
            const int NaturalTabW = Scaled(Name.size() <= 4 ? 72 : 86) + (ClosableVirtual ? Scaled(20) : 0);
            const int TabW = std::min(NaturalTabW, PerTabCap);
            if (CursorX + TabW + AddW > MaxTabsRight)
            {
                DeferItem(Batch, Target, nullptr, 0, 0, 1, 1, false);
                continue;
            }
            DeferItem(Batch, Target, HWND_TOP, CursorX, TabTop, TabW, TabH, true);
            CursorX += TabW + Gap;
            VisibleTabRight = CursorX;
        }
        TabBounds = VisibleTabRight > TabsStartX
            ? RECT{TabsStartX, TabTop, VisibleTabRight, TabTop + TabH}
            : RECT{};
        if (ShowTabs && ShowAddButton && CursorX + AddW <= MaxTabsRight)
        {
            if ((IsWindowEnabled(NewDisplay) != FALSE) != Ready)
            {
                EnableWindow(NewDisplay, Ready);
            }
            DeferItem(Batch, NewDisplay, HWND_TOP, CursorX, TabTop, AddW, TabH, true);
            CursorX += AddW + Gap;
        }
        else
        {
            DeferItem(Batch, NewDisplay, nullptr, 0, 0, 1, 1, false);
        }

        if (MetricsLabel)
        {
            const int MetricsLeft = CursorX + Scaled(4);
            const int MetricsRight = DockLeft - Scaled(10);
            const bool ShowMetrics = Ready && MetricsRight - MetricsLeft >= Scaled(96);
            DeferItem(Batch, MetricsLabel, nullptr, MetricsLeft, 0, MetricsRight - MetricsLeft, Height,
                ShowMetrics);
        }
        if (Batch)
        {
            EndDeferWindowPos(Batch);
        }
        return !InputCovered && !Fullscreen;
    }

    auto SessionWindow::State::SyncHiddenEmbeddedRendererSizes()
        -> void
    {
        if (!Surface)
        {
            return;
        }
        RECT Area{};
        GetClientRect(Surface, &Area);
        const int W = std::max<int>(1, Area.right);
        const int H = std::max<int>(1, Area.bottom);
        for (const auto& [DispId, ChildWindow] : EmbeddedRenderers)
        {
            if (!ChildWindow || DispId == ActiveEmbeddedDisplay)
            {
                continue;
            }
            RECT ChildRc{};
            GetClientRect(ChildWindow, &ChildRc);
            if (ChildRc.right != W || ChildRc.bottom != H)
            {
                SetWindowPos(ChildWindow, nullptr, 0, 0, W, H, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
            }
        }
        if (ActiveEmbeddedDisplay != 0 && Renderer)
        {
            RECT RenRc{};
            GetClientRect(Renderer, &RenRc);
            if (RenRc.right != W || RenRc.bottom != H)
            {
                SetWindowPos(Renderer, nullptr, 0, 0, W, H, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
            }
        }
    }

    auto SessionWindow::State::Layout()
        -> void
    {
        RECT Area{};
        GetClientRect(Window, &Area);
        const int Width = Area.right;
        const int Bottom = Area.bottom;
        if (!Width || !Bottom)
        {
            return;
        }
        const int Pad = Scaled(12);
        const int Gap = Scaled(6);
        const int Toolbar = Fullscreen ? 0 : Scaled(detail::CaptionHeight);
        const bool CaptionShowsStatus = LayoutCaption(Width);

        const RECT Video{0, Toolbar, Width, std::max(Toolbar, Bottom)};
        if (!EqualRect(&StageBounds, &Video))
        {
            if (Touch.Active() || Captured.any())
            {
                Release();
            }
            StageBounds = Video;
            const int VidH = Video.bottom - Video.top;
            SetWindowPos(Surface, nullptr, 0, Video.top, Width, VidH,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
            // 拖拽缩放期间仅同步缩放当前可见渲染面，隐藏的并行副屏延迟至 WM_EXITSIZEMOVE 或切入时缩放。
            HWND ActiveRender = Renderer;
            if (ActiveEmbeddedDisplay != 0)
            {
                if (const auto It = EmbeddedRenderers.find(ActiveEmbeddedDisplay);
                    It != EmbeddedRenderers.end() && It->second)
                {
                    ActiveRender = It->second;
                }
            }
            if (ActiveRender)
            {
                SetWindowPos(ActiveRender, nullptr, 0, 0, Width, VidH,
                    SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
                RequestVideoExpose();
            }
        }
        ShowWindow(Surface, CanRetry ? SW_HIDE : SW_SHOWNA);
        if (TransitionStill && !CanRetry)
        {
            SetWindowPos(TransitionCover, HWND_TOP, 0, Video.top, Width, Video.bottom - Video.top,
                SWP_NOACTIVATE | SWP_SHOWWINDOW);
            InvalidateRect(TransitionCover, nullptr, FALSE);
        }
        else
        {
            ShowWindow(TransitionCover, SW_HIDE);
        }
        ShowWindow(Retry, CanRetry ? SW_SHOWNA : SW_HIDE);
        const bool InputNotice = Ready && InputCovered && !CaptionShowsStatus;
        const bool ShowNotice = CanRetry || (!Ready && Fullscreen) || InputNotice;
        ShowWindow(Notice, ShowNotice ? SW_SHOWNA : SW_HIDE);
        if (ShowNotice)
        {
            const int NoteWidth = std::clamp(Width - 2 * Pad, 1, Scaled(520));
            const int Space = Video.bottom - Video.top;
            const int RetryHeight = CanRetry ? Scaled(36) : 0;
            const int Height =
                std::min(WrappedHeight(LastStatus, NoteWidth - 2 * Gap, InputNotice ? 2 : 12) + 2 * Gap,
                    std::max(0, Space - RetryHeight - 3 * Gap));
            const int Top = InputNotice
                ? std::max(Video.top, Video.bottom - Height - Pad)
                : Video.top + std::max(0, (Space - Height - Gap - RetryHeight) / 2);
            SetWindowPos(Notice, HWND_TOP, (Width - NoteWidth) / 2, Top, NoteWidth, Height, SWP_NOACTIVATE);
            if (CanRetry)
            {
                SetWindowPos(Retry, HWND_TOP, (Width - Scaled(120)) / 2, Top + Height + Gap, Scaled(120),
                    RetryHeight, SWP_NOACTIVATE);
            }
        }
        LayoutPanel();
        if (Toolbar > 0 && (Width != LastCaptionWidth || !Ready || CanRetry))
        {
            RECT BarRc{0, 0, Width, Toolbar};
            InvalidateRect(Window, &BarRc, TRUE);
        }
        LastCaptionWidth = Width;
        if (CanRetry)
        {
            InvalidateRect(Window, &StageBounds, TRUE);
        }
    }

    auto SessionWindow::State::LayoutSubmenuContent(std::bitset<256>& Visible,
        const detail::MenuLayoutMetrics& Metrics, int SubWidth, int SubHeight, bool CanDetach) const
        -> void
    {
        const int Header = Scaled(32);
        const int CompactHeight = Scaled(30);
        const int Pad = Metrics.Pad;
        const int RowGap = Metrics.RowGap;
        const int BodyWidth = SubWidth - 2 * Pad;
        const bool ShowTitle = Page == detail::PanelPage::Connection;
        if (ShowTitle)
        {
            SetWindowTextW(Control(detail::SubmenuTitleId), L"连接详情");
            PlaceInPopup(Visible, SubPanel, detail::SubmenuTitleId, Pad + Scaled(4), Scaled(4),
                BodyWidth - Scaled(4), Header - Scaled(4));
        }
        const int Content = ShowTitle ? Header : Pad;
        const int BodyBottom = SubHeight - Pad;
        const int Body = std::max(1, BodyBottom - Content);
        const auto TwoRows = [&](unsigned First, unsigned Second)
        {
            const int Row = std::max(1, std::min(Scaled(38), (Body - RowGap) / 2));
            PlaceInPopup(Visible, SubPanel, First, Pad, Content, BodyWidth, Row);
            PlaceInPopup(Visible, SubPanel, Second, Pad, Content + Row + RowGap, BodyWidth, Row);
        };
        switch (Page)
        {
        case detail::PanelPage::Tools:
        {
            const int Row = std::clamp((Body - 4 * RowGap) / 5, 1, Scaled(34));
            PlaceInPopup(Visible, SubPanel, detail::FilesId, Pad, Content, BodyWidth, Row);
            PlaceInPopup(Visible, SubPanel, detail::ClipboardId, Pad, Content + (Row + RowGap),
                BodyWidth, Row);
            PlaceInPopup(Visible, SubPanel, detail::ScreenshotId, Pad, Content + 2 * (Row + RowGap),
                BodyWidth, Row);
            PlaceInPopup(Visible, SubPanel, detail::RecordId, Pad, Content + 3 * (Row + RowGap),
                BodyWidth, Row);
            PlaceInPopup(Visible, SubPanel, detail::DetailsId, Pad, Content + 4 * (Row + RowGap),
                BodyWidth, Row);
            break;
        }
        case detail::PanelPage::Window:
            TwoRows(detail::FitId, detail::MaximizeId);
            break;
        case detail::PanelPage::Peripherals:
            PlaceInPopup(Visible, SubPanel, detail::TouchId, Pad, Content, BodyWidth, Body);
            break;
        case detail::PanelPage::Audio:
            TwoRows(detail::MuteId, detail::VoiceMicId);
            break;
        case detail::PanelPage::Security:
            TwoRows(detail::ViewOnlyId, detail::PrivacyBlankId);
            break;
        case detail::PanelPage::Connection:
        {
            const int HeaderHeight = Callbacks.Details && !CanRetry ? CompactHeight + Pad : 0;
            if (HeaderHeight)
            {
                PlaceInPopup(Visible, SubPanel, detail::ReportModeId, Pad, Content, Scaled(104),
                    CompactHeight);
            }
            const int Y = Content + HeaderHeight;
            const unsigned TargetId = (!ConnectionDetails && !CanRetry) ? detail::ChartId : detail::ReportId;
            PlaceInPopup(Visible, SubPanel, TargetId, Pad, Y, BodyWidth, std::max(1, BodyBottom - Y));
            break;
        }
        case detail::PanelPage::Displays:
        {
            const int Count = static_cast<int>(CanDetach) + static_cast<int>(!!Callbacks.OpenDisplays) +
                (Callbacks.ScreenResolution ? 3 : 0) + (Callbacks.ScreenScale ? 3 : 0);
            // 严格自顶向下无重叠布局：切换分辨率导致工作区变紧凑时，绝不让显示器列表与下方控件重叠。
            const int MinListH = Scaled(36);
            const int AvailForFooter = std::max(0, Body - MinListH - RowGap);
            const int Row = Count > 0
                ? std::min(CompactHeight, std::max(Scaled(22), AvailForFooter / Count - RowGap))
                : CompactHeight;
            const int Footer = Count * (Row + RowGap);
            const int ListH = std::max(Scaled(28), Body - Footer - (Count > 0 ? RowGap : 0));
            PlaceInPopup(Visible, SubPanel, detail::DisplayListId, Pad, Content, BodyWidth, ListH);
            int Y = Content + ListH + RowGap;
            const auto PlaceRow = [&](unsigned Id)
            {
                PlaceInPopup(Visible, SubPanel, Id, Pad, Y, BodyWidth, Row);
                Y += Row + RowGap;
            };
            if (Callbacks.ScreenResolution)
            {
                PlaceRow(detail::SourceSizeId);
                PlaceRow(detail::LocalSizeId);
                PlaceRow(detail::ScreenSizesId);
            }
            if (Callbacks.ScreenScale)
            {
                PlaceRow(detail::ScaleTitleId);
                PlaceGrid(Visible, SubPanel, detail::FirstScaleId,
                    static_cast<int>(detail::ScreenScaleSteps.size()), 3, Row, Y, Pad, BodyWidth, RowGap);
                Y += 2 * (Row + RowGap);
            }
            if (CanDetach)
            {
                PlaceRow(detail::DetachId);
            }
            if (Callbacks.OpenDisplays)
            {
                PlaceRow(detail::DisplayOptionsId);
            }
            break;
        }
        case detail::PanelPage::Presets:
        {
            const int Presets = Callbacks.QualityProfile ? 2 : Callbacks.Quality ? 4 : 0;
            const bool HasPerfModes = static_cast<bool>(Callbacks.StreamPerformance);
            const int Groups = Callbacks.QuickQuality ? 7 : 0;
            const bool HasTrueColor = static_cast<bool>(Callbacks.TrueColor);
            const bool HasCustom = Callbacks.Configure && !Callbacks.QuickQuality;
            const int Count = std::max(1,
                Presets + static_cast<int>(HasPerfModes) + Groups + static_cast<int>(HasTrueColor) +
                    static_cast<int>(HasCustom));
            const int Row = std::clamp((Body - (Count - 1) * RowGap) / Count, 1, Scaled(32));
            int Y = Content;
            const auto PlaceRow = [&](unsigned Id)
            {
                PlaceInPopup(Visible, SubPanel, Id, Pad, Y, BodyWidth, Row);
                Y += Row + RowGap;
            };
            if (Presets > 0)
            {
                PlaceRow(detail::FirstQualityId);
            }
            if (HasPerfModes)
            {
                PlaceRow(detail::FullFpsId);
            }
            for (int Index = 1; Index < Presets; ++Index)
            {
                PlaceRow(detail::FirstQualityId + Index);
            }
            if (Callbacks.QuickQuality)
            {
                PlaceRow(detail::RateTitleId);
                PlaceRow(detail::FollowRateId);
                PlaceGrid(Visible, SubPanel, detail::FirstRateId,
                    static_cast<int>(detail::FrameRates.size()), 4, Row, Y, Pad, BodyWidth, RowGap);
                Y += 2 * (Row + RowGap);
                PlaceRow(detail::BitrateTitleId);
                PlaceRow(detail::BitrateSliderId);
                PlaceGrid(Visible, SubPanel, detail::FirstBitrateId,
                    static_cast<int>(detail::Bitrates.size()), 3, Row, Y, Pad, BodyWidth, RowGap);
                Y += Row + RowGap;
            }
            if (HasTrueColor)
            {
                PlaceRow(detail::TrueColorId);
            }
            if (HasCustom)
            {
                PlaceRow(detail::QualityOptionsId);
            }
            break;
        }
        default:
            break;
        }
    }

    auto SessionWindow::State::LayoutLeafPopup(std::bitset<256>& Visible,
        const detail::MenuLayoutMetrics& Metrics)
        -> void
    {
        const int Margin = Metrics.Margin;
        const int Gap = Metrics.Gap;
        const int RowGap = Metrics.RowGap;
        const int Pad = Metrics.Pad;
        const RECT& Work = Metrics.Work;
        const int LeafWidth = Scaled(LeafPage == detail::PanelPage::ScreenSizes ? 228 : 232);
        const int ModeRows = static_cast<int>(std::clamp<std::size_t>(SortedModes.size(), 1, 9));
        const int LeafPrefH = LeafPage == detail::PanelPage::ScreenSizes ? (16 + ModeRows * 34)
            : LeafPage == detail::PanelPage::Touch                       ? 88
                                                                         : 154;
        const int LeafHeight = std::min(Metrics.MaxH, Scaled(LeafPrefH));
        const bool RightFits = SubmenuBounds.right + Gap + LeafWidth <= Work.right - Margin;
        const bool LeftFits = SubmenuBounds.left - Gap - LeafWidth >= Work.left + Margin;
        if (!RightFits && !LeftFits)
        {
            // 全屏或窄屏下左右均紧贴边缘时，平移 2 级子菜单腾出空间，避免 3 级菜单重叠遮挡。
            const int RightRoom = static_cast<int>(Work.right) - Margin - SubmenuBounds.right;
            const int LeftRoom = SubmenuBounds.left - (static_cast<int>(Work.left) + Margin);
            LeafOpensLeft = LeftRoom > RightRoom;
            const int SubW = SubmenuBounds.right - SubmenuBounds.left;
            const int SubH = SubmenuBounds.bottom - SubmenuBounds.top;
            const int NewSubX = !LeafOpensLeft
                ? std::max(static_cast<int>(Work.left) + Margin,
                      static_cast<int>(Work.right) - Margin - LeafWidth - Gap - SubW)
                : std::min(static_cast<int>(Work.right) - Margin - SubW,
                      static_cast<int>(Work.left) + Margin + LeafWidth + Gap);
            SubmenuBounds.left = NewSubX;
            SubmenuBounds.right = NewSubX + SubW;
            SetWindowPos(SubPanel, HWND_TOP, NewSubX, SubmenuBounds.top, SubW, SubH,
                SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        else
        {
            LeafOpensLeft = SubOpensLeft ? LeftFits : (!RightFits && LeftFits);
        }
        int LeafX = 0;
        if (LeafOpensLeft)
        {
            if (!SubOpensLeft && MainMenuBounds.left - Gap - LeafWidth >= Work.left + Margin)
            {
                LeafX = MainMenuBounds.left - Gap - LeafWidth;
            }
            else
            {
                LeafX = SubmenuBounds.left - Gap - LeafWidth;
            }
        }
        else
        {
            LeafX = SubmenuBounds.right + Gap;
        }
        LeafX = std::clamp(LeafX, static_cast<int>(Work.left) + Margin,
            std::max(static_cast<int>(Work.left) + Margin, static_cast<int>(Work.right) - Margin - LeafWidth));
        int AnchorY = SubmenuBounds.top;
        if (const auto Trigger = Control(detail::LeafAction(LeafPage)); Trigger && IsWindowVisible(Trigger))
        {
            RECT Tr{};
            if (GetWindowRect(Trigger, &Tr))
            {
                AnchorY = Tr.top - Pad;
            }
        }
        const int LeafY = std::clamp(AnchorY, static_cast<int>(Work.top) + Margin,
            std::max(static_cast<int>(Work.top) + Margin, static_cast<int>(Work.bottom) - Margin - LeafHeight));
        LeafBounds = {LeafX, LeafY, LeafX + LeafWidth, LeafY + LeafHeight};
        SetWindowPos(LeafPanel, HWND_TOP, LeafX, LeafY, LeafWidth, LeafHeight, SWP_NOACTIVATE | SWP_SHOWWINDOW);

        const int LeafBodyW = LeafWidth - 2 * Pad;
        const int LeafBodyH = std::max(1, LeafHeight - 2 * Pad);
        if (LeafPage == detail::PanelPage::ScreenSizes && ModeScrollView)
        {
            if (detail::ModeListId < Visible.size())
            {
                Visible.set(detail::ModeListId);
            }
            MoveWindow(ModeScrollView, Pad, Pad, LeafBodyW, LeafBodyH, TRUE);
            ShowWindow(ModeScrollView, SW_SHOWNA);
            ClampModeScroll();
            InvalidateRect(ModeScrollView, nullptr, FALSE);
        }
        else if (LeafPage == detail::PanelPage::Touch)
        {
            const int Row = std::max(1, std::min(Scaled(36), (LeafBodyH - RowGap) / 2));
            PlaceInPopup(Visible, LeafPanel, detail::TouchDirectId, Pad, Pad, LeafBodyW, Row);
            PlaceInPopup(Visible, LeafPanel, detail::TouchpadId, Pad, Pad + Row + RowGap, LeafBodyW,
                Row);
        }
        else if (LeafPage == detail::PanelPage::Clipboard)
        {
            const int NoteH = Scaled(26);
            const int Row = std::max(1, std::min(Scaled(36), (LeafBodyH - NoteH - 3 * RowGap) / 3));
            PlaceInPopup(Visible, LeafPanel, detail::ChoiceNoteId, Pad, Pad, LeafBodyW, NoteH);
            PlaceInPopup(Visible, LeafPanel, detail::ClipboardSendId, Pad, Pad + NoteH + RowGap,
                LeafBodyW, Row);
            PlaceInPopup(Visible, LeafPanel, detail::ClipboardReadId, Pad,
                Pad + NoteH + Row + 2 * RowGap, LeafBodyW, Row);
            PlaceInPopup(Visible, LeafPanel, detail::ClipboardSyncId, Pad,
                Pad + NoteH + 2 * Row + 3 * RowGap, LeafBodyW, Row);
        }
    }
} // namespace lr::windows
