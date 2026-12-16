#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <ranges>
#include <utility>

namespace lr::windows
{
    LRESULT CALLBACK SessionWindow::State::ControlProc(HWND Target, UINT Message, WPARAM WParam,
        LPARAM LParam, UINT_PTR, DWORD_PTR Ref)
    {
        auto& Self = *reinterpret_cast<State*>(Ref);
        const auto Lifetime = Self.shared_from_this();
        if (GetDlgCtrlID(Target) == detail::BitrateSliderId)
        {
            switch (Message)
            {
            case WM_ERASEBKGND:
                return TRUE;
            case WM_PRINTCLIENT:
                Self.DrawBitrateSlider(Target, reinterpret_cast<HDC>(WParam));
                return 0;
            case WM_PAINT:
            {
                PAINTSTRUCT Paint{};
                const auto Dc = BeginPaint(Target, &Paint);
                Self.DrawBitrateSlider(Target, Dc);
                EndPaint(Target, &Paint);
                return 0;
            }
            case WM_LBUTTONDBLCLK:
            case WM_LBUTTONDOWN:
            {
                if (!IsWindowEnabled(Target) || !Self.PanelOpen || !Self.CanControl())
                {
                    return 0;
                }
                SetFocus(Target);
                SetCapture(Target);
                const auto Rail = Self.BitrateRail(Target);
                const int Max = std::max(1, static_cast<int>(SendMessageW(Target, TBM_GETRANGEMAX, 0, 0)));
                const int Value = static_cast<int>(SendMessageW(Target, TBM_GETPOS, 0, 0));
                const int X = GET_X_LPARAM(LParam);
                const int Delta = X - Rail.left - MulDiv(Value, Rail.right - Rail.left, Max);
                Self.BitrateGrabOffset = std::abs(Delta) <= Self.Scaled(8) ? Delta : 0;
                Self.AdjustingBitrate = true;
                Self.TrackBitrate(Target, X, false);
                return 0;
            }
            case WM_MOUSEMOVE:
            case WM_LBUTTONUP:
                if (Self.BitrateDragX >= 0 && GetCapture() == Target)
                {
                    Self.TrackBitrate(Target, GET_X_LPARAM(LParam), Message == WM_LBUTTONUP);
                    return 0;
                }
                break;
            case WM_CANCELMODE:
            case WM_CAPTURECHANGED:
                if (Self.BitrateDragX >= 0)
                {
                    Self.CancelBitrateDrag();
                }
                break;
            case WM_KILLFOCUS:
            case WM_SETFOCUS:
                InvalidateRect(Target, nullptr, FALSE);
                break;
            }
        }
        if (Message == WM_ERASEBKGND && (GetWindowLongPtrW(Target, GWL_STYLE) & BS_OWNERDRAW))
        {
            return TRUE;
        }
        if (Message == WM_MOUSEACTIVATE && Self.IsMenuPopup(GetParent(Target)))
        {
            return MA_NOACTIVATE;
        }
        if (Message == WM_NCHITTEST &&
            std::ranges::find(Self.CaptionButtons, Target) != Self.CaptionButtons.end())
        {
            return HTTRANSPARENT;
        }
        const auto Tab = static_cast<unsigned>(GetDlgCtrlID(Target)) - detail::FirstTabId;
        if (Tab < Self.Displays.size() && Tab < MaxSessionDisplays)
        {
            if (const auto Result = Self.HandleTabMouseMessage(Target, Tab, Message, LParam))
            {
                return *Result;
            }
        }
        if (Self.Shortcut(Message, WParam, LParam))
        {
            return 0;
        }
        if (Message == WM_KEYDOWN && Self.HandleControlKeyDown(Target, WParam))
        {
            return 0;
        }
        if (Message == WM_MOUSEWHEEL && Target == Self.Report)
        {
            Self.ScrollReport(GET_WHEEL_DELTA_WPARAM(WParam));
            return 0;
        }
        if (Message == WM_MOUSEMOVE && Self.IsMenuPopup(GetParent(Target)) &&
            !(WParam & (MK_LBUTTON | MK_RBUTTON)))
        {
            POINT Pointer{GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
            ClientToScreen(Target, &Pointer);
            const HWND Container = GetParent(Target);
            if (Container == Self.Panel)
            {
                Self.HoverMenuRow(static_cast<unsigned>(GetDlgCtrlID(Target)), Pointer);
            }
            else if (Container == Self.SubPanel)
            {
                Self.HoverSubmenuRow(static_cast<unsigned>(GetDlgCtrlID(Target)), Pointer);
            }
            else if (Container == Self.LeafPanel)
            {
                Self.StopLeafHover();
            }
        }
        if (Message == WM_LBUTTONUP && Target == Self.Control(detail::DisplayListId) &&
            Self.Page == detail::PanelPage::Displays)
        {
            const auto Item = SendMessageW(Target, LB_ITEMFROMPOINT, 0, LParam);
            const auto Result = DefSubclassProc(Target, Message, WParam, LParam);
            if (!HIWORD(Item) && SendMessageW(Target, LB_SETCURSEL, LOWORD(Item), 0) != LB_ERR)
            {
                Self.Command(detail::DisplayApplyId);
            }
            return Result;
        }
        if (Message == WM_MOUSEMOVE && Self.HoveredButton != Target &&
            (GetWindowLongPtrW(Target, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW)
        {
            const HWND Previous = std::exchange(Self.HoveredButton, Target);
            if (Previous)
            {
                InvalidateRect(Previous, nullptr, FALSE);
            }
            InvalidateRect(Target, nullptr, FALSE);
            TRACKMOUSEEVENT Leave{sizeof(Leave), TME_LEAVE, Target, 0};
            TrackMouseEvent(&Leave);
        }
        else if (Message == WM_MOUSELEAVE && Self.HoveredButton == Target)
        {
            Self.HoveredButton = nullptr;
            InvalidateRect(Target, nullptr, FALSE);
        }
        if (Message == WM_NCDESTROY)
        {
            RemoveWindowSubclass(Target, ControlProc, 1);
        }
        return DefSubclassProc(Target, Message, WParam, LParam);
    }

    LRESULT CALLBACK SessionWindow::State::RendererProc(HWND Hwnd, UINT Message, WPARAM WParam,
        LPARAM LParam)
    {
        if (Message == WM_NCCREATE)
        {
            const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
            SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Create->lpCreateParams));
        }
        if (Message == WM_ERASEBKGND)
        {
            return TRUE;
        }
        if (Message == WM_PAINT)
        {
            PAINTSTRUCT Ps{};
            BeginPaint(Hwnd, &Ps);
            EndPaint(Hwnd, &Ps);
            if (auto* Self = reinterpret_cast<State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA)))
            {
                Self->RequestVideoExpose();
            }
            return 0;
        }
        return DefWindowProcW(Hwnd, Message, WParam, LParam);
    }

    LRESULT CALLBACK SessionWindow::State::ScreenProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
    {
        if (Message == WM_NCCREATE)
        {
            const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
            SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Create->lpCreateParams));
        }
        auto* Self = reinterpret_cast<State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
        if (!Self)
        {
            return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }
        const auto Lifetime = Self->shared_from_this();
        switch (Message)
        {
        case WM_INPUTLANGCHANGE:
            DisableSurfaceIme(Hwnd);
            return 0;
        case WM_IME_SETCONTEXT:
        case WM_IME_STARTCOMPOSITION:
        case WM_IME_COMPOSITION:
        case WM_IME_ENDCOMPOSITION:
        case WM_IME_CHAR:
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_ACTIVATE;
        case WM_NCHITTEST:
            if (Self->IntegratedFrame && !Self->Fullscreen &&
                Self->CaptionHit({GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)}) != HTCLIENT)
            {
                return HTTRANSPARENT;
            }
            break;
        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP:
            if (Self->HandleTouch(Message, WParam))
            {
                return 0;
            }
            break;
        case WM_POINTERCAPTURECHANGED:
            if (Self->Touch.Contains(GET_POINTERID_WPARAM(WParam)))
            {
                Self->Release();
                return 0;
            }
            break;
        case WM_POINTERLEAVE:
            if (!IS_POINTER_INRANGE_WPARAM(WParam) && Self->Touch.Contains(GET_POINTERID_WPARAM(WParam)))
            {
                Self->Release();
                return 0;
            }
            break;
        case WM_SETCURSOR:
            if (LOWORD(LParam) == HTCLIENT && !Self->PanelOpen && !Self->ExternalPanelOpen)
            {
                if (Self->LastInputTouch || Self->GameMouseLocked)
                {
                    SetCursor(nullptr);
                }
                else
                {
                    SetCursor(Self->ResolveRemoteCursor());
                }
                return TRUE;
            }
            break;
        case WM_INPUT:
            if (Self->GameMouseLocked)
            {
                Self->HandleRawMouseInput(LParam);
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (Self->Captured.any())
            {
                Self->Release();
            }
            return 0;
        case WM_KILLFOCUS:
        case WM_CANCELMODE:
            Self->Release();
            return 0;
        case WM_MOUSEMOVE:
            Self->HandleScreenMouseMove(WParam, LParam);
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
        case WM_MBUTTONUP:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK:
        case WM_XBUTTONUP:
            return Self->HandleScreenMouseButton(Hwnd, Message, WParam, LParam);
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            Self->HandleWheel(Message, WParam, LParam);
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP:
            Self->HandleScreenKey(Message, WParam, LParam);
            return 0;
        case WM_CHAR:
        case WM_SYSCHAR:
            return 0;
        }
        return DefWindowProcW(Hwnd, Message, WParam, LParam);
    }

    LRESULT CALLBACK SessionWindow::State::ModeScrollProc(HWND Hwnd, UINT Message, WPARAM WParam,
        LPARAM LParam)
    {
        if (Message == WM_NCCREATE)
        {
            const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
            SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Create->lpCreateParams));
            return TRUE;
        }
        auto* Self = reinterpret_cast<SessionWindow::State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
        if (!Self)
        {
            return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }
        const auto Lifetime = Self->shared_from_this();
        switch (Message)
        {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ACTIVATE:
            if (LOWORD(WParam) == WA_INACTIVE)
            {
                const HWND Other = reinterpret_cast<HWND>(LParam);
                if (Other != Self->Window && !Self->IsMenuPopup(Other) && !Self->IsToolPopup(Other))
                {
                    Self->DismissPanel(false);
                }
            }
            return 0;
        case WM_ERASEBKGND:
            return TRUE;
        case WM_PRINTCLIENT:
        {
            RECT Rc{};
            GetClientRect(Hwnd, &Rc);
            Self->PaintModeScroll(reinterpret_cast<HDC>(WParam), Rc.right, Rc.bottom);
            return 0;
        }
        case WM_PAINT:
        {
            PAINTSTRUCT Ps{};
            const HDC Dc = BeginPaint(Hwnd, &Ps);
            RECT Rc{};
            GetClientRect(Hwnd, &Rc);
            Self->PaintModeScroll(Dc, std::max(1L, Rc.right - Rc.left), std::max(1L, Rc.bottom - Rc.top));
            EndPaint(Hwnd, &Ps);
            return 0;
        }
        case WM_MOUSEWHEEL:
        {
            const int Delta = GET_WHEEL_DELTA_WPARAM(WParam);
            const int Step = Self->ModeRowHeight() * 2;
            const int Before = Self->ModeScrollY;
            Self->ModeScrollY -= MulDiv(Delta, Step, WHEEL_DELTA);
            Self->ClampModeScroll();
            if (Self->ModeScrollY != Before)
            {
                InvalidateRect(Hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSEMOVE:
        {
            Self->StopLeafHover();
            RECT Rc{};
            GetClientRect(Hwnd, &Rc);
            const int W = Rc.right - Rc.left;
            const int H = Rc.bottom - Rc.top;
            const int X = GET_X_LPARAM(LParam);
            const int Y = GET_Y_LPARAM(LParam);
            if (Self->ModeThumbDragging)
            {
                const int MaxScroll = Self->ModeMaxScroll();
                const RECT Thumb = Self->ModeThumbRect(W, H);
                const int TrackH =
                    std::max(1, H - 2 * Self->Scaled(4) - static_cast<int>(Thumb.bottom - Thumb.top));
                const int Dy = Y - Self->ModeThumbDragStartY;
                Self->ModeScrollY = Self->ModeThumbDragStartScroll + MulDiv(Dy, MaxScroll, TrackH);
                Self->ClampModeScroll();
                InvalidateRect(Hwnd, nullptr, FALSE);
                return 0;
            }
            const bool OnBar = Self->ModeMaxScroll() > 0 && X >= W - Self->Scaled(12);
            const int RowH = Self->ModeRowHeight();
            const int Idx = OnBar ? -1 : (Y + Self->ModeScrollY) / RowH;
            const int ValidIdx =
                (Idx >= 0 && static_cast<std::size_t>(Idx) < Self->SortedModes.size()) ? Idx : -1;
            if (ValidIdx != Self->ModeHoverIdx || OnBar != Self->ModeScrollbarHover)
            {
                Self->ModeHoverIdx = ValidIdx;
                Self->ModeScrollbarHover = OnBar;
                InvalidateRect(Hwnd, nullptr, FALSE);
            }
            TRACKMOUSEEVENT Leave{sizeof(Leave), TME_LEAVE, Hwnd, 0};
            TrackMouseEvent(&Leave);
            return 0;
        }
        case WM_MOUSELEAVE:
            if (Self->ModeHoverIdx != -1 || Self->ModeScrollbarHover)
            {
                Self->ModeHoverIdx = -1;
                Self->ModeScrollbarHover = false;
                InvalidateRect(Hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN:
        {
            RECT Rc{};
            GetClientRect(Hwnd, &Rc);
            const int W = Rc.right - Rc.left;
            const int X = GET_X_LPARAM(LParam);
            const int Y = GET_Y_LPARAM(LParam);
            if (Self->ModeMaxScroll() > 0 && X >= W - Self->Scaled(12))
            {
                Self->ModeThumbDragging = true;
                Self->ModeThumbDragStartY = Y;
                Self->ModeThumbDragStartScroll = Self->ModeScrollY;
                SetCapture(Hwnd);
                InvalidateRect(Hwnd, nullptr, FALSE);
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONUP:
        {
            if (Self->ModeThumbDragging)
            {
                Self->ModeThumbDragging = false;
                ReleaseCapture();
                InvalidateRect(Hwnd, nullptr, FALSE);
                return 0;
            }
            RECT Rc{};
            GetClientRect(Hwnd, &Rc);
            const int W = Rc.right - Rc.left;
            const int X = GET_X_LPARAM(LParam);
            const int Y = GET_Y_LPARAM(LParam);
            if (Self->ModeMaxScroll() > 0 && X >= W - Self->Scaled(12))
            {
                return 0;
            }
            const int Idx = (Y + Self->ModeScrollY) / Self->ModeRowHeight();
            if (Idx >= 0 && static_cast<std::size_t>(Idx) < Self->SortedModes.size())
            {
                Self->ChooseScreenMode(Idx);
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            Self->ModeThumbDragging = false;
            return 0;
        }
        return DefWindowProcW(Hwnd, Message, WParam, LParam);
    }

    LRESULT CALLBACK SessionWindow::State::PanelProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
    {
        if (Message == WM_NCCREATE)
        {
            const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
            SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Create->lpCreateParams));
            return TRUE;
        }
        auto* Self = reinterpret_cast<SessionWindow::State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
        const HWND Owner = Self ? Self->Window : GetWindow(Hwnd, GW_OWNER);
        switch (Message)
        {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ACTIVATE:
            if (Self && LOWORD(WParam) == WA_INACTIVE)
            {
                const HWND Other = reinterpret_cast<HWND>(LParam);
                if (Other != Self->Window && !Self->IsMenuPopup(Other) && !Self->IsToolPopup(Other))
                {
                    Self->DismissPanel(false);
                }
            }
            return 0;
        case WM_HSCROLL:
            if (Self && reinterpret_cast<HWND>(LParam) == Self->Control(detail::BitrateSliderId))
            {
                Self->AdjustBitrate(LOWORD(WParam));
                return 0;
            }
            break;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
        case WM_COMMAND:
        case WM_DRAWITEM:
            if (Owner)
            {
                return SendMessageW(Owner, Message, WParam, LParam);
            }
            break;
        case WM_ERASEBKGND:
            if (Self)
            {
                Self->PaintPanelBackground(Hwnd, reinterpret_cast<HDC>(WParam));
                return TRUE;
            }
            break;
        case WM_MOUSEMOVE:
            if (Self)
            {
                if (Hwnd == Self->SubPanel)
                {
                    Self->StopSubmenuHover();
                }
                else if (Hwnd == Self->LeafPanel)
                {
                    Self->StopLeafHover();
                }
            }
            break;
        }
        return DefWindowProcW(Hwnd, Message, WParam, LParam);
    }

    LRESULT CALLBACK SessionWindow::State::WindowProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
    {
        if (Message == WM_NCCREATE)
        {
            const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
            auto* InitState = static_cast<SessionWindow::State*>(Create->lpCreateParams);
            InitState->Window = Hwnd;
            SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(InitState));
        }
        auto* Self = reinterpret_cast<SessionWindow::State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
        if (!Self)
        {
            return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }
        const auto Lifetime = Self->shared_from_this();
        switch (Message)
        {
        case WM_NCCALCSIZE:
            if (Self->IntegratedFrame && !Self->Fullscreen)
            {
                auto* Area = WParam ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(LParam)->rgrc[0]
                                    : reinterpret_cast<RECT*>(LParam);
                MONITORINFO Monitor{sizeof(Monitor)};
                RECT Work{};
                if (IsZoomed(Hwnd) &&
                    GetMonitorInfoW(MonitorFromRect(Area, MONITOR_DEFAULTTONEAREST), &Monitor) &&
                    IntersectRect(&Work, Area, &Monitor.rcWork))
                {
                    *Area = Work;
                }
                return 0;
            }
            break;
        case WM_NCHITTEST:
            if (Self->IntegratedFrame && !Self->Fullscreen)
            {
                return Self->CaptionHit({GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)});
            }
            break;
        case WM_NCMOUSEMOVE:
            if (Self->IntegratedFrame && !Self->Fullscreen)
            {
                Self->SetCaptionHover(WParam);
                TRACKMOUSEEVENT Track{sizeof(Track), TME_LEAVE | TME_NONCLIENT, Hwnd, 0};
                TrackMouseEvent(&Track);
            }
            break;
        case WM_NCMOUSELEAVE:
            Self->SetCaptionHover(HTNOWHERE);
            break;
        case WM_NCLBUTTONDOWN:
            if (Self->IntegratedFrame && !Self->Fullscreen && Self->CaptionButton(WParam))
            {
                Self->CaptionPress = WParam;
                Self->SetCaptionHover(WParam);
                SetCapture(Hwnd);
                return 0;
            }
            break;
        case WM_NCLBUTTONDBLCLK:
            if (Self->IntegratedFrame && !Self->Fullscreen && Self->CaptionButton(WParam))
            {
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (std::exchange(Self->CaptionPress, HTNOWHERE) != HTNOWHERE)
            {
                Self->SetCaptionHover(HTNOWHERE);
            }
            break;
        case WM_ENTERSIZEMOVE:
            Self->InitialFitPending = false;
            Self->MovingWindow = true;
            if (Self->PanelOpen)
            {
                Self->DismissPanel(false);
            }
            Self->Release();
            break;
        case WM_EXITSIZEMOVE:
            Self->MovingWindow = false;
            Self->SyncHiddenEmbeddedRendererSizes();
            Self->RequestVideoExpose();
            if (!Self->PanelOpen && !Self->ExternalPanelOpen)
            {
                Self->FocusLocal(Self->Surface);
            }
            break;
        case WM_MOUSEMOVE:
        case WM_LBUTTONUP:
            if (Self->CaptionPress != HTNOWHERE)
            {
                POINT Point{GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
                ClientToScreen(Hwnd, &Point);
                const auto Hit = Self->CaptionHit(Point);
                Self->SetCaptionHover(Hit);
                if (Message == WM_LBUTTONUP)
                {
                    const auto Press = std::exchange(Self->CaptionPress, HTNOWHERE);
                    ReleaseCapture();
                    if (Press == Hit)
                    {
                        Self->RunCaptionButton(Hit);
                    }
                }
                return 0;
            }
            if (Message == WM_MOUSEMOVE && Self->RevealAtTop(WParam, LParam))
            {
                return 0;
            }
            break;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            if (Self->HandleWheel(Message, WParam, LParam))
            {
                return 0;
            }
            break;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (Self->Shortcut(Message, WParam, LParam))
            {
                return 0;
            }
            break;
        case detail::FlushMouseMessage:
            if (Self->Moves.OnMessage(WParam == Self->InputEpoch))
            {
                Self->FlushMove();
            }
            return 0;
        case detail::OpenSessionOptionsMessage:
            Self->OpenSessionOptions(static_cast<unsigned>(WParam), static_cast<std::uint64_t>(LParam));
            return 0;
        case detail::RemoteCursorMessage:
            Self->ApplyRemoteCursor(static_cast<CursorShapeId>(WParam));
            return 0;
        case detail::UiTaskMessage:
            Self->DrainUiTasks();
            return 0;
        case detail::CoalescedUpdateMessage:
            Self->DrainPendingUpdate();
            return 0;
        case WM_TIMER:
            if (WParam == detail::CaptionTimer)
            {
                if (!Self->Fullscreen)
                {
                    Self->UpdateCaptionText();
                }
                return 0;
            }
            if (WParam == detail::SubmenuHoverTimer)
            {
                Self->CommitSubmenuHover();
                return 0;
            }
            if (WParam == detail::LeafHoverTimer)
            {
                Self->CommitLeafHover();
                return 0;
            }
            if (WParam == detail::FullscreenDockTimer)
            {
                Self->ExpireDock();
                return 0;
            }
            if (WParam == detail::MoveFlushTimer)
            {
                Self->FlushMove();
                return 0;
            }
            break;
        case WM_CANCELMODE:
            Self->CaptionPress = HTNOWHERE;
            Self->SetCaptionHover(HTNOWHERE);
            Self->Release();
            break;
        case WM_ENABLE:
            if (!WParam)
            {
                Self->Release();
                Self->DismissPanel(false);
            }
            break;
        case WM_DROPFILES:
            Self->HandleDropFiles(reinterpret_cast<HDROP>(WParam));
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(LParam)->ptMinTrackSize = {Self->Scaled(400), Self->Scaled(410)};
            return 0;
        case WM_SIZE:
            if (!Self->Fullscreen && (WParam == SIZE_MAXIMIZED || WParam == SIZE_MINIMIZED))
            {
                Self->InitialFitPending = false;
            }
            if (Self->Renderer)
            {
                Self->Layout();
            }
            if (WParam == SIZE_MAXIMIZED || WParam == SIZE_RESTORED)
            {
                Self->SyncHiddenEmbeddedRendererSizes();
            }
            if (WParam == SIZE_MINIMIZED)
            {
                Self->DismissPanel(false);
                Self->Release();
            }
            return 0;
        case WM_DPICHANGED:
        {
            Self->RefreshCachedDpi();
            const auto* Rect = reinterpret_cast<RECT*>(LParam);
            SetWindowPos(Hwnd, nullptr, Rect->left, Rect->top, Rect->right - Rect->left,
                Rect->bottom - Rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
            if (Self->Surface)
            {
                Self->ApplyCaptionFrame();
                Self->ApplyFont();
                Self->Layout();
                Self->SyncHiddenEmbeddedRendererSizes();
            }
            return 0;
        }
        case WM_DISPLAYCHANGE:
            Self->CachedLocalMonitor = nullptr;
            break;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_DWMCOLORIZATIONCOLORCHANGED:
        case WM_THEMECHANGED:
            Self->ApplyTheme();
            break;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
            return Self->HandleCtlColor(Message, reinterpret_cast<HDC>(WParam),
                reinterpret_cast<HWND>(LParam));
        case WM_DRAWITEM:
            if (Self->HandleDrawItem(Hwnd, WParam, LParam))
            {
                return TRUE;
            }
            break;
        case WM_ERASEBKGND:
            Self->PaintWindowBackground(Hwnd, reinterpret_cast<HDC>(WParam));
            return TRUE;
        case WM_ACTIVATE:
            if (LOWORD(WParam) == WA_INACTIVE)
            {
                const HWND Other = reinterpret_cast<HWND>(LParam);
                if (Self->IsMenuPopup(Other) || Self->IsToolPopup(Other))
                {
                    return 0;
                }
                Self->LocalKeys.reset();
                Self->Release();
                if (!Self->ToolPane)
                {
                    Self->DismissPanel(false);
                }
            }
            else
            {
                Self->FocusVideoOrRetry();
            }
            return 0;
        case WM_SETFOCUS:
            Self->FocusVideoOrRetry();
            return 0;
        case WM_COMMAND:
            if (HIWORD(WParam) == BN_CLICKED)
            {
                Self->Command(LOWORD(WParam));
            }
            return 0;
        case WM_CLOSE:
            Self->RequestClose();
            return 0;
        case WM_NCDESTROY:
            Self->RemoveKeyboardHook();
            Self->WindowHandle.store(nullptr, std::memory_order_release);
            Self->SurfaceHandle.store(nullptr, std::memory_order_release);
            Self->RendererHandle.store(nullptr, std::memory_order_release);
            SetWindowLongPtrW(Hwnd, GWLP_USERDATA, 0);
            Self->Moves = {};
            Self->Renderer = nullptr;
            Self->ToolPane = nullptr;
            Self->Surface = nullptr;
            Self->Panel = nullptr;
            Self->Window = nullptr;
            if (Self->DedicatedThread)
            {
                PostQuitMessage(0);
            }
            break;
        }
        return DefWindowProcW(Hwnd, Message, WParam, LParam);
    }
} // namespace lr::windows
