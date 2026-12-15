#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <utility>

namespace lr::windows
{
    namespace
    {
        auto AimingAtSubmenu(POINT Origin, POINT Pointer, const RECT& Menu, int Margin)
            -> bool
        {
            // 双向防误触安全三角：支持子菜单在右侧或左侧展开，鼠标朝子菜单近边斜移时延迟切换。
            const bool TargetRight = Menu.left >= Origin.x;
            const bool TargetLeft = Menu.right <= Origin.x;
            if (!TargetRight && !TargetLeft)
            {
                return false;
            }
            const auto Width = TargetRight ? (std::int64_t{Menu.left} - Origin.x)
                                           : (std::int64_t{Origin.x} - Menu.right);
            const auto Advance = TargetRight ? (std::int64_t{Pointer.x} - Origin.x)
                                             : (std::int64_t{Origin.x} - Pointer.x);
            if (Width <= 0 || Advance <= 0 || Advance > Width)
            {
                return false;
            }
            const auto Y = (std::int64_t{Pointer.y} - Origin.y) * Width;
            return Y >= (std::int64_t{Menu.top} - Margin - Origin.y) * Advance &&
                Y <= (std::int64_t{Menu.bottom} + Margin - Origin.y) * Advance;
        }

        auto HideUnusedChildren(HWND Container, const std::bitset<256>& Visible)
            -> void
        {
            if (!Container)
            {
                return;
            }
            for (auto ChildWindow = GetWindow(Container, GW_CHILD); ChildWindow;
                 ChildWindow = GetWindow(ChildWindow, GW_HWNDNEXT))
            {
                const auto ChildId = static_cast<unsigned>(GetDlgCtrlID(ChildWindow));
                if (ChildId >= Visible.size() || !Visible.test(ChildId))
                {
                    ShowWindow(ChildWindow, SW_HIDE);
                }
            }
        }
    } // namespace

    auto SessionWindow::State::CreatePanelControls(HINSTANCE Instance)
        -> void
    {
        const auto Button = [&](const wchar_t* Label, unsigned Id, HWND Parent)
        {
            const auto Target = Child(L"BUTTON", Label, BS_OWNERDRAW | WS_TABSTOP | WS_CLIPSIBLINGS, Id,
                Parent);
            SetWindowSubclass(Target, ControlProc, 1, reinterpret_cast<DWORD_PTR>(this));
            return Target;
        };
        const std::pair<unsigned, const wchar_t*> Actions[]{
            {detail::PanelBackId, L"返回"},
            {detail::DetailsId, L"连接详情"},
            {detail::QualityId, L"画质"},
            {detail::DisplayId, L"显示器"},
            {detail::WindowId, L"窗口"},
            {detail::AudioId, L"声音"},
            {detail::SecurityId, L"安全"},
            {detail::PeripheralsId, L"外设"},
            {detail::ToolsId, L"更多"},
            {detail::ClipboardId, L"剪贴板"},
            {detail::FilesId, L"文件传输"},
            {detail::FitId, L"按画面比例调整窗口"},
            {detail::MaximizeId, L"最大化或还原"},
            {detail::ViewOnlyId, L"仅观看"},
            {detail::PrivacyBlankId, L"防窥熄屏"},
            {detail::ScreenshotId, L"本地截屏"},
            {detail::RecordId, L"本地录屏"},
            {detail::TrueColorId, L"真彩模式"},
            {detail::FullFpsId, L"高帧率模式"},
            {detail::MuteId, L"静音"},
            {detail::VoiceMicId, L"开启麦克风语音"},
            {detail::DetachId, L"在独立窗口打开副屏"},
            {detail::SourceSizeId, L"跟随被控屏幕"},
            {detail::LocalSizeId, L"匹配主控屏幕"},
            {detail::ScreenSizesId, L"其他分辨率"},
            {detail::MoreScalesId, L"其他缩放"},
            {detail::TouchId, L"触控模式"},
            {detail::TouchDirectId, L"直接触控"},
            {detail::TouchpadId, L"触控板"},
            {detail::ClipboardSendId, L"发送本机剪贴板文本"},
            {detail::ClipboardReadId, L"复制远端剪贴板文本"},
            {detail::ClipboardSyncId, L"自动同步文本"},
            {detail::DisplayApplyId, L"切换"},
            {detail::ReportModeId, L"诊断日志"},
            {detail::FirstQualityId, Callbacks.QualityProfile ? L"标准模式" : L"清晰"},
            {detail::FirstQualityId + 1, Callbacks.QualityProfile ? L"兼容模式" : L"高码率"},
            {detail::FirstQualityId + 2, L"流畅"},
            {detail::FirstQualityId + 3, L"软件兼容"},
            {detail::DisplayOptionsId, L"创建虚拟屏"},
            {detail::CustomBitrateId, L"自定义码率"},
            {detail::SwitchDisplayId, L"切换显示器"},
            {detail::FollowRateId, L"跟随主控刷新率"},
            {detail::FullscreenId, L"全屏"},
            {detail::DisconnectId, L"退出远控"},
        };
        for (const auto& [Id, Label] : Actions)
        {
            const bool IsMain = std::ranges::find(detail::MenuActions, Id) != detail::MenuActions.end();
            const bool IsLeaf = Id == detail::TouchDirectId || Id == detail::TouchpadId ||
                Id == detail::ClipboardSendId || Id == detail::ClipboardReadId ||
                Id == detail::ClipboardSyncId;
            Button(Label, Id, IsMain ? Panel : (IsLeaf ? LeafPanel : SubPanel));
        }
        Child(L"STATIC", L"码率", SS_OWNERDRAW | SS_NOPREFIX, detail::BitrateTitleId, LeafPanel);
        const auto Slider = Child(TRACKBAR_CLASSW, L"码率", WS_TABSTOP | TBS_NOTICKS | WS_CLIPSIBLINGS,
            detail::BitrateSliderId, LeafPanel);
        SendMessageW(Slider, TBM_SETPAGESIZE, 0, 5);
        Child(L"STATIC", L"缩放", SS_OWNERDRAW | SS_NOPREFIX, detail::ScaleTitleId, SubPanel);
        for (unsigned Index = 0; Index < detail::FrameRates.size(); ++Index)
        {
            Button((std::to_wstring(detail::FrameRates[Index]) + L" 帧/秒").c_str(),
                detail::FirstRateId + Index, SubPanel);
        }
        for (unsigned Index = 0; Index < detail::Bitrates.size(); ++Index)
        {
            const auto Label = std::to_wstring(detail::Bitrates[Index] / 1000) + L" Mbps";
            Button(Label.c_str(), detail::FirstBitrateId + Index, LeafPanel);
        }
        for (unsigned Index = 0; Index < detail::ScaleIds.size(); ++Index)
        {
            Button(L"缩放", detail::ScaleIds[Index], Index < detail::InlineScales ? SubPanel : LeafPanel);
        }
        Child(L"STATIC", L"", SS_OWNERDRAW | SS_NOPREFIX, detail::SubmenuTitleId, SubPanel);
        Child(L"STATIC", L"", SS_OWNERDRAW | SS_NOPREFIX | SS_ENDELLIPSIS, detail::ChoiceNoteId, LeafPanel);
        const auto DisplayList = Child(L"LISTBOX", L"远端显示器",
            WS_TABSTOP | WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
            detail::DisplayListId, LeafPanel);
        SetWindowSubclass(DisplayList, ControlProc, 1, reinterpret_cast<DWORD_PTR>(this));
        ModeScrollView = CreateWindowExW(0, detail::ModeScrollClass, L"可用分辨率", WS_CHILD | WS_CLIPSIBLINGS,
            0, 0, 1, 1, LeafPanel, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(detail::ModeListId)),
            Instance, this);
        Chart = Child(L"STATIC", L"近期发送和接收帧率趋势", SS_OWNERDRAW, detail::ChartId, SubPanel);
        Report = Child(L"EDIT", L"", WS_TABSTOP | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            detail::ReportId, SubPanel);
        for (const auto TargetControl : {Report, Slider})
        {
            SetWindowSubclass(TargetControl, ControlProc, 1, reinterpret_cast<DWORD_PTR>(this));
        }
    }

    auto SessionWindow::State::LayoutPanel()
        -> void
    {
        if (!PanelOpen || !Panel)
        {
            if (Panel)
            {
                ShowWindow(Panel, SW_HIDE);
            }
            if (SubPanel)
            {
                ShowWindow(SubPanel, SW_HIDE);
            }
            if (LeafPanel)
            {
                ShowWindow(LeafPanel, SW_HIDE);
            }
            MainMenuBounds = {};
            SubmenuBounds = {};
            LeafBounds = {};
            return;
        }
        detail::MenuLayoutMetrics Metrics{};
        Metrics.Margin = Scaled(8);
        Metrics.Gap = Scaled(2);
        Metrics.RowGap = Scaled(2);
        Metrics.Pad = Scaled(6);
        MONITORINFO Monitor{sizeof(Monitor)};
        Metrics.Work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        if (GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Monitor))
        {
            Metrics.Work = Monitor.rcWork;
        }
        Metrics.WorkW = std::max(1, static_cast<int>(Metrics.Work.right - Metrics.Work.left));
        Metrics.WorkH = std::max(1, static_cast<int>(Metrics.Work.bottom - Metrics.Work.top));
        Metrics.MaxH = std::max(120, Metrics.WorkH - 2 * Metrics.Margin);

        // 1 级菜单（Panel）：紧贴「控制中心」按钮正下方右对齐弹出（全屏时正下方居中弹出）。
        RECT MenuBtnRect{};
        if (!GetWindowRect(MenuButton, &MenuBtnRect))
        {
            GetWindowRect(Window, &MenuBtnRect);
            MenuBtnRect.top += Scaled(detail::CaptionHeight);
            MenuBtnRect.bottom = MenuBtnRect.top;
        }
        const int MainWidth = std::min(Scaled(236), Metrics.WorkW - 2 * Metrics.Margin);
        const int ActionCount = static_cast<int>(detail::MenuActions.size());
        const int GroupGap = Scaled(7);
        const int MainRow = Scaled(34);
        const int MainHeight = std::min(Metrics.MaxH,
            2 * Metrics.Pad + ActionCount * MainRow + (ActionCount - 1) * Metrics.RowGap + GroupGap);
        int MainX = Fullscreen ? (static_cast<int>(MenuBtnRect.left + MenuBtnRect.right) - MainWidth) / 2
                               : static_cast<int>(MenuBtnRect.right) - MainWidth;
        MainX = std::clamp(MainX, static_cast<int>(Metrics.Work.left) + Metrics.Margin,
            std::max(static_cast<int>(Metrics.Work.left) + Metrics.Margin,
                static_cast<int>(Metrics.Work.right) - Metrics.Margin - MainWidth));
        int MainYScreen = static_cast<int>(MenuBtnRect.bottom) + Scaled(4);
        if (MainYScreen + MainHeight > Metrics.Work.bottom - Metrics.Margin)
        {
            MainYScreen = std::max(static_cast<int>(Metrics.Work.top) + Metrics.Margin,
                static_cast<int>(Metrics.Work.bottom) - Metrics.Margin - MainHeight);
        }
        MainMenuBounds = {MainX, MainYScreen, MainX + MainWidth, MainYScreen + MainHeight};
        SetWindowPos(Panel, HWND_TOP, MainX, MainYScreen, MainWidth, MainHeight,
            SWP_NOACTIVATE | SWP_SHOWWINDOW);

        std::bitset<256> Visible;
        int MainY = Metrics.Pad;
        int ActiveRowTop = Metrics.Pad;
        const unsigned ActiveMainId = detail::MenuAction(Page);
        for (const auto Id : detail::MenuActions)
        {
            if (Id == detail::FullscreenId)
            {
                MainY += GroupGap;
            }
            if (Id == ActiveMainId)
            {
                ActiveRowTop = MainY;
            }
            PlaceInPopup(Visible, Panel, Id, Metrics.Pad, MainY, MainWidth - 2 * Metrics.Pad, MainRow);
            MainY += MainRow + Metrics.RowGap;
        }

        // 2 级菜单（SubPanel）：贴靠 1 级触发项；物理屏幕右侧放不下时自动向左侧展开。
        const bool ShowSubmenu = Page != detail::PanelPage::Menu && !ToolPane;
        const bool CanDetach = DisplayStreams && Displays.size() > 1 && Callbacks.DetachDisplay;
        const bool AllowSwitch = Callbacks.SelectDisplay && (Displays.size() > 1 ||
            (!Callbacks.ScreenResolution && !Callbacks.ScreenScale && !Callbacks.OpenDisplays));
        Metrics.DisplayRows = AllowSwitch ? static_cast<int>(std::min<std::size_t>(Displays.size(), 4)) : 0;
        int Rows = 0, Sections = 0;
        const auto Group = [&](int Count)
        {
            if (Count > 0)
            {
                Rows += Count;
                ++Sections;
            }
        };
        switch (Page)
        {
        case detail::PanelPage::Displays:
            if (!Metrics.DisplayRows && LeafPage == detail::PanelPage::ChooseDisplay)
            {
                LeafPage = detail::PanelPage::Menu;
            }
            Group(Callbacks.ScreenResolution ? 3 : 0);
            Group(Callbacks.ScreenScale ? std::clamp(static_cast<int>(ScaleCount()), 1, 6) : 0);
            Group((Metrics.DisplayRows ? 1 : 0) + CanDetach + !!Callbacks.OpenDisplays);
            if (ScaleCount() <= detail::InlineScales && LeafPage == detail::PanelPage::MoreScales)
            {
                LeafPage = detail::PanelPage::Menu;
            }
            break;
        case detail::PanelPage::Presets:
            Group((Callbacks.QualityProfile ? 2 : Callbacks.Quality ? 4 : 0) +
                !!Callbacks.StreamPerformance + !!Callbacks.QuickQuality);
            if (Callbacks.QuickQuality)
            {
                Metrics.RateRows = static_cast<int>(std::ranges::count_if(detail::FrameRates,
                    [this](unsigned Rate) { return Rate <= MaxFps; }));
                Metrics.BitrateRows = static_cast<int>(std::ranges::count_if(detail::Bitrates,
                    [this](unsigned Rate) { return Rate / 1000 <= MaxBitrateMbps; }));
                Group(1 + Metrics.RateRows);
            }
            Group(Callbacks.TrueColor ? 1 : 0);
            break;
        case detail::PanelPage::Tools:
            Group(5);
            break;
        case detail::PanelPage::Peripherals:
            Group(1);
            break;
        default:
            Group(2);
            break;
        }
        Rows = std::max(1, Rows);
        const int Breaks = std::max(0, Sections - 1);
        Metrics.SectionGap = Scaled(7);
        const int Spacing = (Rows - 1) * Metrics.RowGap + Breaks * Metrics.SectionGap;
        Metrics.Row = std::clamp((Metrics.MaxH - 2 * Metrics.Pad - Spacing) / Rows, 1, MainRow);
        const int PreferredSub = Page == detail::PanelPage::Connection ? Scaled(416)
            : 2 * Metrics.Pad + Rows * Metrics.Row + Spacing;
        const int SubWidth = std::min(
            Scaled(ToolPane ? 420 : Page == detail::PanelPage::Connection ? 372
                : Page == detail::PanelPage::Displays || Page == detail::PanelPage::Presets ? 280 : 236),
            Metrics.WorkW - 2 * Metrics.Margin);
        const int SubHeight = std::min(Metrics.MaxH, ToolPane ? Scaled(ToolPaneHeight) : PreferredSub);
        const bool FitsRight = MainMenuBounds.right + Metrics.Gap + SubWidth <= Metrics.Work.right - Metrics.Margin;
        const bool FitsLeft = MainMenuBounds.left - Metrics.Gap - SubWidth >= Metrics.Work.left + Metrics.Margin;
        const bool HasLeaf = !ToolPane &&
            (Page == detail::PanelPage::Displays || Page == detail::PanelPage::Peripherals ||
                Page == detail::PanelPage::Presets || Page == detail::PanelPage::Tools);
        const int ReserveLeaf = Scaled(Page == detail::PanelPage::Displays ? 300 :
            Page == detail::PanelPage::Presets ? 268 : 232);
        const bool CascadeFitsRight =
            MainMenuBounds.right + Metrics.Gap + SubWidth + Metrics.Gap + ReserveLeaf <=
            Metrics.Work.right - Metrics.Margin;
        const bool CascadeFitsLeft =
            MainMenuBounds.left - Metrics.Gap - SubWidth - Metrics.Gap - ReserveLeaf >=
            Metrics.Work.left + Metrics.Margin;
        SubOpensLeft = (!FitsRight && FitsLeft) || (HasLeaf && !CascadeFitsRight && CascadeFitsLeft);
        int SubX = SubOpensLeft ? (MainMenuBounds.left - Metrics.Gap - SubWidth)
                                : (MainMenuBounds.right + Metrics.Gap);
        SubX = std::clamp(SubX, static_cast<int>(Metrics.Work.left) + Metrics.Margin,
            std::max(static_cast<int>(Metrics.Work.left) + Metrics.Margin,
                static_cast<int>(Metrics.Work.right) - Metrics.Margin - SubWidth));
        const int SubY = std::clamp(static_cast<int>(MainMenuBounds.top) + ActiveRowTop - Metrics.Pad,
            static_cast<int>(Metrics.Work.top) + Metrics.Margin,
            std::max(static_cast<int>(Metrics.Work.top) + Metrics.Margin,
                static_cast<int>(Metrics.Work.bottom) - Metrics.Margin - SubHeight));

        if (ToolPane)
        {
            // 虚拟屏设置与 2 级菜单统一为 Win11 顶层弹出面板，遵循相同的边界左右翻转。
            SubmenuBounds = {SubX, SubY, SubX + SubWidth, SubY + SubHeight};
            SetWindowPos(ToolPane, HWND_TOP, SubX, SubY, SubWidth, SubHeight,
                SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            if (SubPanel)
            {
                ShowWindow(SubPanel, SW_HIDE);
            }
            if (LeafPanel)
            {
                ShowWindow(LeafPanel, SW_HIDE);
            }
            LeafBounds = {};
        }
        else if (ShowSubmenu && SubPanel)
        {
            SubmenuBounds = {SubX, SubY, SubX + SubWidth, SubY + SubHeight};
            SetWindowPos(SubPanel, HWND_TOP, SubX, SubY, SubWidth, SubHeight,
                SWP_NOACTIVATE | SWP_SHOWWINDOW);
            LayoutSubmenuContent(Visible, Metrics, SubWidth, SubHeight, CanDetach);
        }
        else if (SubPanel)
        {
            ShowWindow(SubPanel, SW_HIDE);
            SubmenuBounds = {};
        }

        // 3 级菜单（LeafPanel）：与 1/2 级同时共存，跟随展开方向并在物理屏边界自动左右翻转。
        const bool ShowLeaf = ShowSubmenu && LeafPage != detail::PanelPage::Menu && LeafPanel != nullptr;
        if (ShowLeaf)
        {
            LayoutLeafPopup(Visible, Metrics);
        }
        else if (LeafPanel)
        {
            ShowWindow(LeafPanel, SW_HIDE);
            LeafBounds = {};
        }

        HideUnusedChildren(Panel, Visible);
        HideUnusedChildren(SubPanel, Visible);
        HideUnusedChildren(LeafPanel, Visible);
        RedrawWindow(Panel, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        if (ShowSubmenu && SubPanel)
        {
            RedrawWindow(SubPanel, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }
        if (ShowLeaf && LeafPanel)
        {
            RedrawWindow(LeafPanel, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }
    }

    auto SessionWindow::State::CloseToolPane()
        -> void
    {
        ToolRequested = false;
        // 先解除关联，再让 Flutter 线程关闭窗口，避免旧窗口的回调关掉新菜单。
        if (const auto Pane = std::exchange(ToolPane, nullptr))
        {
            ExternalPanelOpen = false;
            PostMessageW(Pane, WM_CLOSE, 0, 0);
        }
    }

    auto SessionWindow::State::DismissPanel(bool RestoreFocus)
        -> void
    {
        if (!std::exchange(PanelOpen, false))
        {
            return;
        }
        StopSubmenuHover();
        StopLeafHover();
        SubmenuOrigin.reset();
        LastMenuPointer.reset();
        LeafOrigin.reset();
        LastSubPointer.reset();
        LeafPage = detail::PanelPage::Menu;
        CancelBitrateDrag();
        CloseToolPane();
        if (LeafPanel)
        {
            ShowWindow(LeafPanel, SW_HIDE);
        }
        if (SubPanel)
        {
            ShowWindow(SubPanel, SW_HIDE);
        }
        if (Panel)
        {
            ShowWindow(Panel, SW_HIDE);
        }
        InvalidateRect(MenuButton, nullptr, FALSE);
        if (RestoreFocus)
        {
            FocusLocal(CanRetry && Callbacks.Retry ? Retry : Surface);
        }
        if (Fullscreen)
        {
            SetTimer(Window, detail::FullscreenDockTimer, 1300, nullptr);
        }
    }

    auto SessionWindow::State::ShowLeafPanel(detail::PanelPage Next)
        -> void
    {
        if (!PanelOpen || ToolPane)
        {
            return;
        }
        StopLeafHover();
        if (LeafPage == Next)
        {
            return;
        }
        if (LeafPage == detail::PanelPage::CustomBitrate)
        {
            CancelBitrateDrag();
        }
        LeafPage = Next;
        if (Next == detail::PanelPage::ScreenSizes)
        {
            PopulateScreenModes();
        }
        UpdatePanelButtons();
        LayoutPanel();
    }

    auto SessionWindow::State::ShowPanel(detail::PanelPage Next, bool TakeFocus)
        -> void
    {
        if (!SessionActive())
        {
            return;
        }
        const auto Revision = SessionRevision;
        if (!PanelOpen)
        {
            Release();
        }
        if (Revision != SessionRevision || !SessionActive())
        {
            return;
        }
        StopSubmenuHover();
        StopLeafHover();
        // 保留父菜单，展开对应的三级选项。
        if (Next == detail::PanelPage::ScreenSizes || Next == detail::PanelPage::MoreScales ||
            Next == detail::PanelPage::Touch ||
            Next == detail::PanelPage::Clipboard)
        {
            const detail::PanelPage ParentPage = Next == detail::PanelPage::ScreenSizes || Next == detail::PanelPage::MoreScales
                ? detail::PanelPage::Displays
                : Next == detail::PanelPage::Touch ? detail::PanelPage::Peripherals
                                                   : detail::PanelPage::Tools;
            if (!PanelOpen || Page != ParentPage)
            {
                PanelOpen = true;
                Page = ParentPage;
                if (ParentPage == detail::PanelPage::Displays)
                {
                    PopulateDisplays();
                }
            }
            ShowLeafPanel(Next);
            return;
        }
        if (!PanelOpen || Next != Page || ToolPane || LeafPage != detail::PanelPage::Menu)
        {
            CloseToolPane();
            CancelBitrateDrag();
            const bool WasOpen = PanelOpen;
            PanelOpen = true;
            Page = Next;
            LeafPage = detail::PanelPage::Menu;
            LeafOrigin.reset();
            LastSubPointer.reset();
            if (Next == detail::PanelPage::Displays)
            {
                PopulateDisplays();
            }
            if (Next == detail::PanelPage::Connection)
            {
                ConnectionDetails = CanRetry;
                SetWindowTextW(Control(detail::ReportModeId), ConnectionDetails ? L"实时概览" : L"诊断日志");
                ReportWheelRemainder = 0;
            }
            UpdatePanelButtons();
            LayoutPanel();
            if (!WasOpen && MenuButton)
            {
                InvalidateRect(MenuButton, nullptr, FALSE);
            }
            if (ReportVisible())
            {
                UpdateReport(true);
            }
        }
        if (!TakeFocus)
        {
            return;
        }
        HWND Target = MenuButton;
        switch (Page)
        {
        case detail::PanelPage::Menu:
            Target = IsWindowEnabled(Control(detail::DisplayId)) ? Control(detail::DisplayId)
                : IsWindowEnabled(Control(detail::QualityId))    ? Control(detail::QualityId)
                                                                 : Control(detail::FullscreenId);
            break;
        case detail::PanelPage::Tools:
            Target = IsWindowEnabled(Control(detail::FilesId)) ? Control(detail::FilesId)
                                                               : Control(detail::DetailsId);
            break;
        case detail::PanelPage::Connection:
            Target = Report;
            break;
        case detail::PanelPage::Window:
            Target = Control(detail::FitId);
            break;
        case detail::PanelPage::Audio:
            Target = IsWindowEnabled(Control(detail::MuteId)) ? Control(detail::MuteId)
                                                              : Control(detail::AudioId);
            break;
        case detail::PanelPage::Security:
            Target = Control(detail::ViewOnlyId);
            break;
        case detail::PanelPage::Peripherals:
            Target = Control(detail::TouchId);
            break;
        case detail::PanelPage::Displays:
            Target = Control(Callbacks.ScreenResolution ? detail::LocalSizeId
                : ScaleCount() ? detail::FirstScaleId
                : IsWindowVisible(Control(detail::SwitchDisplayId)) ? detail::SwitchDisplayId : detail::DisplayOptionsId);
            break;
        case detail::PanelPage::Presets:
            Target = Control(Callbacks.Quality || Callbacks.QualityProfile ? detail::FirstQualityId
                : Callbacks.StreamPerformance ? detail::FullFpsId
                : Callbacks.QuickQuality ? detail::CustomBitrateId : detail::TrueColorId);
            break;
        default:
            break;
        }
        FocusLocal(Target);
    }

    auto SessionWindow::State::StopSubmenuHover()
        -> void
    {
        if (std::exchange(DeferredMenuAction, 0u))
        {
            KillTimer(Window, detail::SubmenuHoverTimer);
        }
    }

    auto SessionWindow::State::StopLeafHover()
        -> void
    {
        if (std::exchange(DeferredLeafAction, 0u))
        {
            KillTimer(Window, detail::LeafHoverTimer);
        }
    }

    auto SessionWindow::State::HoverMenuRow(unsigned Id, POINT ScreenPointer)
        -> void
    {
        if (!PanelOpen || ToolPane)
        {
            return;
        }
        if (std::ranges::find(detail::MenuActions, Id) == detail::MenuActions.end())
        {
            StopSubmenuHover();
            LastMenuPointer.reset();
            SubmenuOrigin.reset();
            return;
        }
        const auto Previous = std::exchange(LastMenuPointer, ScreenPointer);
        if (Id == detail::MenuAction(Page))
        {
            SubmenuOrigin = ScreenPointer;
            StopSubmenuHover();
            return;
        }
        const auto Next = detail::MenuPage(Id);
        if (Next == Page)
        {
            return;
        }
        const bool MovingTowardSub = Previous &&
            (SubOpensLeft ? (ScreenPointer.x < Previous->x) : (ScreenPointer.x > Previous->x));
        if (MovingTowardSub && SubmenuOrigin && !IsRectEmpty(&SubmenuBounds) &&
            AimingAtSubmenu(*SubmenuOrigin, ScreenPointer, SubmenuBounds, Scaled(10)))
        {
            if (DeferredMenuAction)
            {
                DeferredMenuAction = Id;
                return;
            }
            if (SetTimer(Window, detail::SubmenuHoverTimer, 240, nullptr))
            {
                DeferredMenuAction = Id;
                return;
            }
        }
        ShowPanel(Next, false);
        SubmenuOrigin = Next == detail::PanelPage::Menu ? std::nullopt : std::optional(ScreenPointer);
    }

    auto SessionWindow::State::HoverSubmenuRow(unsigned Id, POINT ScreenPointer)
        -> void
    {
        if (!PanelOpen || ToolPane)
        {
            return;
        }
        const auto Previous = std::exchange(LastSubPointer, ScreenPointer);
        const auto TargetLeaf = detail::LeafMenuPage(Id);
        if (TargetLeaf != detail::PanelPage::Menu && Id == detail::LeafAction(LeafPage))
        {
            LeafOrigin = ScreenPointer;
            StopLeafHover();
            return;
        }
        if (TargetLeaf != detail::PanelPage::Menu && IsWindowEnabled(Control(Id)))
        {
            StopLeafHover();
            ShowLeafPanel(TargetLeaf);
            LeafOrigin = ScreenPointer;
            return;
        }
        if (LeafPage == detail::PanelPage::Menu)
        {
            return;
        }
        const bool MovingTowardLeaf = Previous &&
            (LeafOpensLeft ? (ScreenPointer.x < Previous->x) : (ScreenPointer.x > Previous->x));
        if (MovingTowardLeaf && LeafOrigin && !IsRectEmpty(&LeafBounds) &&
            AimingAtSubmenu(*LeafOrigin, ScreenPointer, LeafBounds, Scaled(10)))
        {
            if (DeferredLeafAction)
            {
                DeferredLeafAction = Id;
                return;
            }
            if (SetTimer(Window, detail::LeafHoverTimer, 240, nullptr))
            {
                DeferredLeafAction = Id;
                return;
            }
        }
        ShowLeafPanel(detail::PanelPage::Menu);
        LeafOrigin.reset();
    }

    auto SessionWindow::State::CommitSubmenuHover()
        -> void
    {
        const auto Id = DeferredMenuAction;
        StopSubmenuHover();
        if (!Id || !PanelOpen || ToolPane)
        {
            return;
        }
        POINT Pointer{};
        if (!GetCursorPos(&Pointer) || WindowFromPoint(Pointer) != Control(Id))
        {
            return;
        }
        ShowPanel(detail::MenuPage(Id), false);
        SubmenuOrigin = Pointer;
    }

    auto SessionWindow::State::CommitLeafHover()
        -> void
    {
        const auto Id = DeferredLeafAction;
        StopLeafHover();
        if (!PanelOpen || ToolPane)
        {
            return;
        }
        POINT Pointer{};
        if (!GetCursorPos(&Pointer) || (Id && WindowFromPoint(Pointer) != Control(Id)))
        {
            return;
        }
        const auto TargetLeaf = detail::LeafMenuPage(Id);
        ShowLeafPanel(TargetLeaf);
        LeafOrigin = TargetLeaf == detail::PanelPage::Menu ? std::nullopt : std::optional(Pointer);
    }
} // namespace lr::windows
