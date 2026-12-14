#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>
#include <LanRemote/Media/Endpoint.hpp>

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ranges>
#include <string>
#include <utility>

namespace lr::windows
{
    auto SessionWindow::State::FormatTelemetryText() const
        -> std::wstring
    {
        if (!Ready)
        {
            return {};
        }
        std::wstring Out;
        const double Fps = LatestMetrics.ReceiveFps >= 0.0 ? LatestMetrics.ReceiveFps : LatestMetrics.SendFps;
        if (Fps >= 0.0)
        {
            wchar_t Buf[32]{};
            swprintf_s(Buf, L"%.0f fps", Fps);
            Out += Buf;
        }
        const double Rtt = LatestMetrics.FastInputActive && LatestMetrics.InputRttMs >= 0.0
            ? LatestMetrics.InputRttMs
            : LatestMetrics.MediaRttMs >= 0.0 ? LatestMetrics.MediaRttMs
                                              : LatestMetrics.SignalingRttMs;
        if (Rtt >= 0.0)
        {
            wchar_t Buf[32]{};
            if (Rtt < 10.0)
            {
                swprintf_s(Buf, L"%.1f ms", Rtt);
            }
            else
            {
                swprintf_s(Buf, L"%.0f ms", Rtt);
            }
            if (!Out.empty())
            {
                Out += L"  ·  ";
            }
            Out += Buf;
        }
        if (LatestMetrics.RtpMbps > 0.05)
        {
            wchar_t Buf[32]{};
            swprintf_s(Buf, L"%.1f Mbps", LatestMetrics.RtpMbps);
            if (!Out.empty())
            {
                Out += L"  ·  ";
            }
            Out += Buf;
        }
        if (!LatestMetrics.Codec.empty())
        {
            if (!Out.empty())
            {
                Out += L"  ·  ";
            }
            Out += LatestMetrics.Codec;
        }
        return Out;
    }

    auto SessionWindow::State::DrawCaptionStatus(const DRAWITEMSTRUCT& Item) const
        -> void
    {
        const int W = Item.rcItem.right - Item.rcItem.left;
        const int H = Item.rcItem.bottom - Item.rcItem.top;
        detail::GlassSurface Glass(Item.hDC, W, H, MicaActive, Colors.Chrome);
        const float Radius = Scaled(7) * 0.5f;
        const float Cy = H * 0.5f;
        const auto DotColor = CanRetry ? Colors.Danger
            : Ready                    ? (DarkTheme ? RGB(92, 207, 165) : RGB(15, 138, 95))
                                       : Colors.Muted;
        Glass.FillCircle(Radius + 1.0f, Cy, Radius, DotColor);
        RECT TextRect{static_cast<LONG>(Radius * 2.0f) + Scaled(7), 0, W, H};
        wchar_t Text[40]{};
        GetWindowTextW(Status, Text, static_cast<int>(std::size(Text)));
        Glass.RenderText(Window, CaptionFont ? CaptionFont : Font, Text, TextRect, Colors.Muted,
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        Glass.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
    }

    auto SessionWindow::State::DrawCaptionMetrics(const DRAWITEMSTRUCT& Item) const
        -> void
    {
        const int W = Item.rcItem.right - Item.rcItem.left;
        const int H = Item.rcItem.bottom - Item.rcItem.top;
        detail::GlassSurface Glass(Item.hDC, W, H, MicaActive, Colors.Chrome);
        if (!CachedTelemetry.empty())
        {
            RECT TextRect{0, 0, W, H};
            Glass.RenderText(Window, SmallFont ? SmallFont : CaptionFont, CachedTelemetry.c_str(), TextRect,
                Colors.Muted, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        Glass.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
    }

    auto SessionWindow::State::DrawNotice(const DRAWITEMSTRUCT& Item) const
        -> void
    {
        const auto Dc = Item.hDC;
        const auto Saved = SaveDC(Dc);
        detail::Fill(Dc, Item.rcItem, InputCovered ? Colors.DangerFill : Colors.Canvas);
        SetDCBrushColor(Dc, Colors.Edge);
        FrameRect(Dc, &Item.rcItem, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (Font)
        {
            SelectObject(Dc, Font);
        }
        SetTextColor(Dc, InputCovered ? Colors.Danger : Colors.Text);
        SetBkMode(Dc, TRANSPARENT);
        auto Text = Item.rcItem;
        InflateRect(&Text, -Scaled(6), -Scaled(6));
        DrawTextW(Dc, LastStatus.c_str(), -1, &Text, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        RestoreDC(Dc, Saved);
    }

    auto SessionWindow::State::DrawTransitionStill(const DRAWITEMSTRUCT& Item) const
        -> void
    {
        const int W = std::max<int>(1, Item.rcItem.right - Item.rcItem.left);
        const int H = std::max<int>(1, Item.rcItem.bottom - Item.rcItem.top);
        // 双缓冲绘制过渡定格画面，消除切换瞬间先刷黑再贴图的闪烁。
        HDC MemDc = CreateCompatibleDC(Item.hDC);
        HBITMAP MemBmp = MemDc ? CreateCompatibleBitmap(Item.hDC, W, H) : nullptr;
        if (MemDc && MemBmp)
        {
            const auto OldBmp = SelectObject(MemDc, MemBmp);
            RECT LocalRc{0, 0, W, H};
            FillRect(MemDc, &LocalRc, reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            if (TransitionStill)
            {
                const auto& Still = *TransitionStill;
                const auto Target = FitVideo({0, 0, W, H}, Still.Width, Still.Height);
                BITMAPINFO Bitmap{};
                Bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                Bitmap.bmiHeader.biWidth = static_cast<LONG>(Still.Width);
                Bitmap.bmiHeader.biHeight = -static_cast<LONG>(Still.Height);
                Bitmap.bmiHeader.biPlanes = 1;
                Bitmap.bmiHeader.biBitCount = 32;
                Bitmap.bmiHeader.biCompression = BI_RGB;
                const auto Mode = SetStretchBltMode(MemDc, HALFTONE);
                StretchDIBits(MemDc, Target.X, Target.Y, Target.Width, Target.Height, 0, 0, Still.Width,
                    Still.Height, Still.Pixels.data(), &Bitmap, DIB_RGB_COLORS, SRCCOPY);
                if (Mode)
                {
                    SetStretchBltMode(MemDc, Mode);
                }
            }
            BitBlt(Item.hDC, Item.rcItem.left, Item.rcItem.top, W, H, MemDc, 0, 0, SRCCOPY);
            SelectObject(MemDc, OldBmp);
            DeleteObject(MemBmp);
            DeleteDC(MemDc);
            return;
        }
        if (MemDc)
        {
            DeleteDC(MemDc);
        }
        if (MemBmp)
        {
            DeleteObject(MemBmp);
        }
        FillRect(Item.hDC, &Item.rcItem, reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }

    auto SessionWindow::State::DrawDisplay(const DRAWITEMSTRUCT& Item) const
        -> void
    {
        const auto Mode =
            std::ranges::find(Displays, static_cast<unsigned>(Item.itemData), &DisplayMode::Id);
        const auto Dc = Item.hDC;
        const auto Saved = SaveDC(Dc);
        auto Bounds = Item.rcItem;
        detail::Fill(Dc, Bounds, Colors.Field);
        if (Mode != Displays.end() && Item.itemID != static_cast<UINT>(-1))
        {
            const bool Selected = (Item.itemState & ODS_SELECTED) != 0;
            const auto Background = Selected ? Colors.Selection : Colors.Canvas;
            Bounds.bottom -= Scaled(4);
            detail::RoundedBox(Dc, Bounds, Scaled(7), Background,
                (Item.itemState & ODS_FOCUS) ? Colors.Accent
                    : Selected               ? Background
                                             : Colors.Edge);
            if (Font)
            {
                SelectObject(Dc, Font);
            }
            SetBkMode(Dc, TRANSPARENT);
            SetTextColor(Dc, Selected ? Colors.OnSelection : Colors.Text);
            Bounds.left += Scaled(10);
            Bounds.right -= Scaled(10);
            const auto Label = DisplayName(*Mode) + (IsCurrentDisplay(*Mode) ? L" · 当前" : L"");
            const auto Pixels = std::to_wstring(Mode->Width) + L" × " + std::to_wstring(Mode->Height) +
                (Mode->Refresh >= 15 ? L" @" + std::to_wstring(Mode->Refresh) + L"Hz" : L"") +
                (Mode->Hdr ? L" · HDR" : L"");
            RECT Title = Bounds;
            Title.right = Bounds.left + (Bounds.right - Bounds.left) * 44 / 100;
            constexpr UINT Flags = DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;
            DrawTextW(Dc, Label.c_str(), -1, &Title, Flags);
            Bounds.left = Title.right;
            SetTextColor(Dc, Colors.Muted);
            DrawTextW(Dc, Pixels.c_str(), -1, &Bounds, Flags | DT_RIGHT);
        }
        RestoreDC(Dc, Saved);
    }

    auto SessionWindow::State::PopupGlassActive() const noexcept
        -> bool
    {
        // 1/2/3 级菜单固定使用实底 Win11 弹出材质，透明效果仅作用于远控窗体本身。
        return false;
    }

    auto SessionWindow::State::ModeRowHeight() const noexcept
        -> int
    {
        return Scaled(34);
    }

    auto SessionWindow::State::ModeMaxScroll() const noexcept
        -> int
    {
        if (!ModeScrollView)
        {
            return 0;
        }
        RECT Client{};
        GetClientRect(ModeScrollView, &Client);
        const int ViewH = std::max(1, static_cast<int>(Client.bottom - Client.top));
        const int TotalH = static_cast<int>(SortedModes.size()) * ModeRowHeight();
        return std::max(0, TotalH - ViewH);
    }

    auto SessionWindow::State::ClampModeScroll() noexcept
        -> void
    {
        ModeScrollY = std::clamp(ModeScrollY, 0, ModeMaxScroll());
    }

    auto SessionWindow::State::ModeThumbRect(int W, int H) const noexcept
        -> RECT
    {
        const int TotalH = static_cast<int>(SortedModes.size()) * ModeRowHeight();
        if (TotalH <= H || H <= 0)
        {
            return {};
        }
        const int TrackPad = Scaled(4);
        const int TrackH = std::max(1, H - 2 * TrackPad);
        const int SafeTrackH = std::max(1, TrackH);
        const int ThumbH =
            std::clamp(MulDiv(H, SafeTrackH, TotalH), std::min(Scaled(24), SafeTrackH), SafeTrackH);
        const int MaxScroll = std::max(1, TotalH - H);
        const int TopY = TrackPad + MulDiv(ModeScrollY, TrackH - ThumbH, MaxScroll);
        const int BarW = Scaled(ModeScrollbarHover || ModeThumbDragging ? 5 : 4);
        return {W - BarW - Scaled(2), TopY, W - Scaled(2), TopY + ThumbH};
    }

    auto SessionWindow::State::PaintModeScroll(HDC TargetDc, int W, int H) const
        -> void
    {
        const bool Glass = PopupGlassActive();
        detail::GlassSurface Canvas(TargetDc, W, H, Glass, Colors.Field);
        const int RowH = ModeRowHeight();
        const bool HasBar = static_cast<int>(SortedModes.size()) * RowH > H;
        const int ContentW = W - (HasBar ? Scaled(10) : 0);
        for (std::size_t Index = 0; Index < SortedModes.size(); ++Index)
        {
            const int Top = static_cast<int>(Index) * RowH - ModeScrollY;
            const int Bottom = Top + RowH;
            if (Bottom <= 0 || Top >= H)
            {
                continue;
            }
            const auto Size = SortedModes[Index];
            const bool Active = Size == SourceSize;
            const bool Hover = static_cast<int>(Index) == ModeHoverIdx;
            const bool NativeOrig = ModeOptions && Size == ModeOptions->Original;
            RECT Card{Scaled(2), Top + Scaled(2), ContentW - Scaled(2), Bottom - Scaled(2)};
            if (Active)
            {
                Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                    DarkTheme ? RGB(96, 205, 255) : RGB(0, 103, 192), DarkTheme ? 42 : 24);
                RECT Pill{Card.left + Scaled(2), Card.top + Scaled(7), Card.left + Scaled(5),
                    Card.bottom - Scaled(7)};
                Canvas.FillRoundRect(Pill, static_cast<float>(Scaled(2)), Colors.Accent, 255);
            }
            else if (Hover)
            {
                Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                    DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), DarkTheme ? 26 : 16);
            }
            const auto Label = SizeLabel(Size);
            RECT TextBox{Card.left + Scaled(12), Card.top, Card.right - Scaled(52), Card.bottom};
            Canvas.RenderText(LeafPanel ? LeafPanel : Window, Font, Label.c_str(), TextBox,
                Active ? Colors.OnSelection : Colors.Text, DT_VCENTER | DT_SINGLELINE | DT_LEFT | DT_NOPREFIX);
            if (Active || NativeOrig)
            {
                const wchar_t* Mark = Active ? L"✓ 当前" : L"原生";
                RECT MarkBox{Card.right - Scaled(54), Card.top, Card.right - Scaled(10), Card.bottom};
                Canvas.RenderText(LeafPanel ? LeafPanel : Window, SmallFont ? SmallFont : Font, Mark, MarkBox,
                    Active ? Colors.Accent : Colors.Muted,
                    DT_VCENTER | DT_SINGLELINE | DT_RIGHT | DT_NOPREFIX);
            }
        }
        if (HasBar)
        {
            const RECT Thumb = ModeThumbRect(W, H);
            if (Thumb.bottom > Thumb.top)
            {
                Canvas.FillRoundRect(Thumb, static_cast<float>(Scaled(3)),
                    DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0),
                    ModeThumbDragging ? 140 : (ModeScrollbarHover ? 105 : 64));
            }
        }
        Canvas.BlitTo(TargetDc, 0, 0);
    }

    auto SessionWindow::State::DrawPopupLabel(const DRAWITEMSTRUCT& Item) const
        -> void
    {
        const int W = Item.rcItem.right - Item.rcItem.left;
        const int H = Item.rcItem.bottom - Item.rcItem.top;
        const bool Glass = PopupGlassActive();
        detail::GlassSurface Canvas(Item.hDC, W, H, Glass, Colors.Field);
        wchar_t Text[128]{};
        GetWindowTextW(Item.hwndItem, Text, static_cast<int>(std::size(Text)));
        const unsigned Id = static_cast<unsigned>(Item.CtlID);
        const HFONT UseFont = Id == detail::SubmenuTitleId && HeadingFont ? HeadingFont
            : (Id == detail::ChoiceNoteId ? (SmallFont ? SmallFont : Font) : Font);
        const COLORREF Ink = (Id == detail::SubmenuTitleId) ? Colors.Text : Colors.Muted;
        RECT Box{Scaled(8), 0, W - Scaled(8), H};
        Canvas.RenderText(GetParent(Item.hwndItem), UseFont, Text, Box, Ink,
            DT_VCENTER | DT_SINGLELINE | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
        Canvas.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
    }

    auto SessionWindow::State::DrawScreenMode(const DRAWITEMSTRUCT&) const
        -> void
    {
    }

    auto SessionWindow::State::DrawBitrateSlider(const NMCUSTOMDRAW& Item) const
        -> LRESULT
    {
        if (Item.dwDrawStage != CDDS_PREPAINT)
        {
            return CDRF_DODEFAULT;
        }
        RECT Area{};
        RECT Rail{};
        RECT Thumb{};
        GetClientRect(Item.hdr.hwndFrom, &Area);
        SendMessageW(Item.hdr.hwndFrom, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&Rail));
        SendMessageW(Item.hdr.hwndFrom, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&Thumb));
        const LONG X = (Thumb.left + Thumb.right) / 2;
        const LONG Y = (Area.top + Area.bottom) / 2;
        const int Height = Scaled(2);
        const int Radius = Scaled(5);
        const bool Enabled = IsWindowEnabled(Item.hdr.hwndFrom);
        const auto Accent = Enabled ? Colors.Accent : Colors.Disabled;
        detail::Fill(Item.hdc, Area, Colors.Field);
        detail::RoundedBox(Item.hdc, {Rail.left, Y - Height, Rail.right, Y + Height}, 2 * Height,
            Colors.Edge, Colors.Edge);
        if (X > Rail.left)
        {
            detail::RoundedBox(Item.hdc, {Rail.left, Y - Height, X, Y + Height}, 2 * Height, Accent, Accent);
        }
        if ((Item.uItemState & CDIS_FOCUS) || GetFocus() == Item.hdr.hwndFrom)
        {
            const int Ring = Radius + Scaled(3);
            detail::RoundedBox(Item.hdc, {X - Ring, Y - Ring, X + Ring, Y + Ring}, 2 * Ring, Colors.Field,
                Accent);
        }
        detail::RoundedBox(Item.hdc, {X - Radius, Y - Radius, X + Radius, Y + Radius}, 2 * Radius, Accent,
            Accent);
        return CDRF_SKIPDEFAULT;
    }

    auto SessionWindow::State::PaintPanelBackground(HWND Hwnd, HDC Dc) const
        -> void
    {
        RECT Area{};
        GetClientRect(Hwnd, &Area);
        if (PopupGlassActive())
        {
            // 清空为 alpha=0 黑底以完整透出 DWM Win11 Acrylic 材质。
            FillRect(Dc, &Area, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        }
        else
        {
            detail::Fill(Dc, Area, Colors.Field);
        }
        // 仅在 1 级菜单的「全屏」上方绘制 1px 柔和分组细线。
        if (Hwnd == Panel)
        {
            if (const auto FullscreenBtn = Control(detail::FullscreenId);
                FullscreenBtn && IsWindowVisible(FullscreenBtn))
            {
                RECT BtnRect{};
                if (GetWindowRect(FullscreenBtn, &BtnRect))
                {
                    MapWindowPoints(nullptr, Hwnd, reinterpret_cast<LPPOINT>(&BtnRect), 2);
                    const int SepY = BtnRect.top - Scaled(4);
                    const int W = Area.right - Area.left;
                    detail::GlassSurface LineSurf(Dc, W, 2, PopupGlassActive(), Colors.Field);
                    RECT Line{Scaled(12), 0, W - Scaled(12), 1};
                    LineSurf.FillRoundRect(Line, 0.0f, DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0),
                        DarkTheme ? 28 : 20);
                    LineSurf.BlitTo(Dc, 0, SepY);
                }
            }
        }
    }

    auto SessionWindow::State::PaintWindowBackground(HWND Hwnd, HDC Dc) const
        -> void
    {
        RECT Area{};
        GetClientRect(Hwnd, &Area);
        if (MicaActive && !Fullscreen)
        {
            RECT TopBar{Area.left, Area.top, Area.right,
                std::min(Area.bottom, static_cast<LONG>(Scaled(detail::CaptionHeight)))};
            FillRect(Dc, &TopBar, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            RECT Body{Area.left, TopBar.bottom, Area.right, Area.bottom};
            if (Body.bottom > Body.top)
            {
                detail::Fill(Dc, Body, Colors.Chrome);
            }
        }
        else
        {
            detail::Fill(Dc, Area, Colors.Chrome);
        }
        if (CanRetry)
        {
            detail::RoundedBox(Dc, StageBounds, Scaled(12), Colors.Canvas, Colors.Edge);
        }
    }

    auto SessionWindow::State::HandleCtlColor(UINT Message, HDC Dc, HWND Target) const
        -> LRESULT
    {
        if (Message == WM_CTLCOLORSTATIC && MicaActive && !Fullscreen &&
            (Target == Status || Target == MetricsLabel))
        {
            SetBkMode(Dc, TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetStockObject(NULL_BRUSH));
        }
        const auto Fill = GetParent(Target) == Panel ? Colors.Field
            : Target == Notice                       ? Colors.Canvas
                                                     : Colors.Chrome;
        SetBkColor(Dc, Fill);
        SetTextColor(Dc,
            Target == Status || Target == Control(detail::ChoiceNoteId) ||
                    Target == Control(detail::RateTitleId) || Target == Control(detail::BitrateTitleId)
                ? Colors.Muted
                : Colors.Text);
        SetDCBrushColor(Dc, Fill);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }

    auto SessionWindow::State::HandleDrawItem(HWND Hwnd, WPARAM WParam, LPARAM LParam) const
        -> bool
    {
        const auto& Item = *reinterpret_cast<const DRAWITEMSTRUCT*>(LParam);
        if (WParam == detail::StatusId)
        {
            DrawCaptionStatus(Item);
            return true;
        }
        if (WParam == detail::MetricsId)
        {
            DrawCaptionMetrics(Item);
            return true;
        }
        if (WParam == detail::NoticeId)
        {
            DrawNotice(Item);
            return true;
        }
        if (WParam == detail::TransitionStillId)
        {
            DrawTransitionStill(Item);
            return true;
        }
        if (WParam == detail::DisplayListId)
        {
            DrawDisplay(Item);
            return true;
        }
        if (WParam == detail::RateTitleId || WParam == detail::BitrateTitleId ||
            WParam == detail::ScaleTitleId || WParam == detail::SubmenuTitleId ||
            WParam == detail::ChoiceNoteId)
        {
            DrawPopupLabel(Item);
            return true;
        }
        if (WParam == detail::ModeListId)
        {
            DrawScreenMode(Item);
            return true;
        }
        if (WParam == detail::ChartId)
        {
            Performance.DrawDashboard(SubPanel ? SubPanel : Hwnd, Item.hDC, Item.rcItem,
                GetDpiForWindow(Hwnd), Font, SmallFont, HeadingFont, Colors, DarkTheme, DeviceName,
                LastStatus, VideoWidth, VideoHeight);
            return true;
        }
        return DrawButton(Item);
    }

    auto SessionWindow::State::PopulateDisplays() const
        -> void
    {
        const auto List = Control(detail::DisplayListId);
        SendMessageW(List, LB_RESETCONTENT, 0, 0);
        for (const auto& Mode : Displays)
        {
            const bool Current = IsCurrentDisplay(Mode);
            const auto Label = DisplayName(Mode) + L"   " + std::to_wstring(Mode.Width) + L" × " +
                std::to_wstring(Mode.Height) +
                (Mode.Refresh >= 15 ? L" @" + std::to_wstring(Mode.Refresh) + L"Hz" : L"") +
                (Mode.Hdr ? L" · HDR" : L"") + (Current ? L" · 当前" : L"");
            const auto Index = SendMessageW(List, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(Label.c_str()));
            if (Index < 0)
            {
                continue;
            }
            SendMessageW(List, LB_SETITEMDATA, Index, Mode.Id);
            if (Current || Index == 0)
            {
                SendMessageW(List, LB_SETCURSEL, Index, 0);
            }
        }
    }

    auto SessionWindow::State::PopulateScreenModes()
        -> void
    {
        SortedModes.clear();
        ModeScrollY = 0;
        ModeHoverIdx = -1;
        if (ModeOptions)
        {
            SortedModes = ModeOptions->Sizes;
            // 确保主控端当前物理屏幕分辨率也始终出现在「其他分辨率」列表中。
            if (const auto LocalSz = LocalScreenSize(); LocalSz.Width >= 640 && LocalSz.Height >= 480)
            {
                if (std::ranges::find(SortedModes, LocalSz) == SortedModes.end())
                {
                    SortedModes.push_back(LocalSz);
                }
            }
            std::ranges::sort(SortedModes,
                [](const ScreenSize& A, const ScreenSize& B)
                {
                    const auto Pa = std::uint64_t{A.Width} * A.Height;
                    const auto Pb = std::uint64_t{B.Width} * B.Height;
                    return Pa != Pb ? Pa > Pb : A.Width > B.Width;
                });
            SortedModes.erase(std::unique(SortedModes.begin(), SortedModes.end()), SortedModes.end());
        }
        if (ModeScrollView)
        {
            InvalidateRect(ModeScrollView, nullptr, FALSE);
        }
    }

    auto SessionWindow::State::UpdateReport(bool NewPage)
        -> void
    {
        if (!ReportVisible())
        {
            return;
        }
        std::wstring Text;
        if (ConnectionDetails && Callbacks.Details && !CanRetry)
        {
            const auto Revision = SessionRevision;
            Text = Callbacks.Details();
            if (!Window || !ReportVisible() || !ConnectionDetails || Revision != SessionRevision)
            {
                return;
            }
        }
        if (Text.empty())
        {
            Text = L"设备  " + DeviceName + (CanRetry ? L"\r\n断开原因  " : L"\r\n状态  ") + LastStatus;
            if (VideoWidth && VideoHeight)
            {
                Text += L"\r\n分辨率  " + std::to_wstring(VideoWidth) + L" × " + std::to_wstring(VideoHeight);
            }
            if (!CanRetry)
            {
                Text += L"\r\n\r\n" + Performance.Readings();
            }
        }
        if (!NewPage && Text == LastReport)
        {
            return;
        }
        LastReport = std::move(Text);
        std::wstring Lines;
        Lines.reserve(LastReport.size());
        for (const auto Ch : LastReport)
        {
            if (Ch == L'\n' && (Lines.empty() || Lines.back() != L'\r'))
            {
                Lines.push_back(L'\r');
            }
            Lines.push_back(Ch);
        }
        DWORD Start = 0;
        DWORD End = 0;
        const auto FirstLine = NewPage ? 0 : SendMessageW(Report, EM_GETFIRSTVISIBLELINE, 0, 0);
        if (!NewPage)
        {
            SendMessageW(Report, EM_GETSEL, reinterpret_cast<WPARAM>(&Start), reinterpret_cast<LPARAM>(&End));
        }
        SetWindowTextW(Report, Lines.c_str());
        SendMessageW(Report, EM_SETSEL, Start, End);
        SendMessageW(Report, EM_LINESCROLL, 0,
            FirstLine - SendMessageW(Report, EM_GETFIRSTVISIBLELINE, 0, 0));
    }

    auto SessionWindow::State::ScrollReport(int Delta)
        -> void
    {
        ReportWheelRemainder += Delta;
        const auto Steps = ReportWheelRemainder / WHEEL_DELTA;
        ReportWheelRemainder %= WHEEL_DELTA;
        if (!Steps)
        {
            return;
        }
        UINT Lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &Lines, 0);
        if (Lines == WHEEL_PAGESCROLL)
        {
            for (int Remaining = std::abs(Steps); Remaining > 0; --Remaining)
            {
                SendMessageW(Report, EM_SCROLL, Steps > 0 ? SB_PAGEUP : SB_PAGEDOWN, 0);
            }
        }
        else
        {
            SendMessageW(Report, EM_LINESCROLL, 0, -Steps * static_cast<int>(std::min(Lines, 100u)));
        }
    }
} // namespace lr::windows
