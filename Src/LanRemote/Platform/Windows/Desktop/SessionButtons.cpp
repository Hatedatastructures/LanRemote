#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ranges>
#include <string>

namespace lr::windows
{
    auto SessionWindow::State::DrawPopupButton(const DRAWITEMSTRUCT& Item,
        const ButtonDrawFlags& Flags) const
        -> void
    {
        // 1/2/3 级弹出菜单按钮统一使用 GlassSurface 合成绘制，保证圆角与中等字重一致。
        const int W = Item.rcItem.right - Item.rcItem.left;
        const int H = Item.rcItem.bottom - Item.rcItem.top;
        detail::GlassSurface Canvas(Item.hDC, W, H, PopupGlassActive(), Colors.Field);
        RECT Card{0, 0, W, H};
        const bool PillCell = Flags.RateCell || Flags.BitrateCell || Flags.ScaleCell;
        if (Flags.Danger && Flags.Hot)
        {
            Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)), RGB(196, 43, 28),
                DarkTheme ? 56 : 28);
        }
        else if (Flags.Selected)
        {
            Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                DarkTheme ? RGB(96, 205, 255) : RGB(0, 103, 192),
                PillCell ? (DarkTheme ? 64 : 36) : (DarkTheme ? 40 : 22));
            if (!PillCell)
            {
                RECT Pill{Scaled(2), Scaled(7), Scaled(5), H - Scaled(7)};
                Canvas.FillRoundRect(Pill, static_cast<float>(Scaled(2)), Colors.Accent, 255);
            }
        }
        else if (Flags.Hot && Flags.Enabled)
        {
            Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), DarkTheme ? 26 : 16);
        }
        else if (PillCell)
        {
            Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), DarkTheme ? 12 : 8);
        }
        const COLORREF Ink = !Flags.Enabled ? Colors.Disabled
            : Flags.Danger                  ? Colors.Danger
            : Flags.Selected                ? Colors.OnSelection
                                            : Colors.Text;
        RECT TextRect{0, 0, W, H};
        if (const wchar_t Glyph = ButtonGlyph(Flags.Id); Glyph && IconFont && !PillCell)
        {
            const wchar_t Mark[2]{Glyph, 0};
            RECT MarkBox{Scaled(10), 0, Scaled(27), H};
            Canvas.RenderText(GetParent(Item.hwndItem), IconFont, Mark, MarkBox, Ink,
                DT_VCENTER | DT_SINGLELINE | DT_CENTER | DT_NOPREFIX);
            TextRect.left = Scaled(34);
        }
        else
        {
            TextRect.left = Scaled(PillCell ? 4 : 10);
        }
        TextRect.right = W - Scaled(PillCell ? 4 : 10);

        wchar_t Label[96]{};
        GetWindowTextW(Item.hwndItem, Label, static_cast<int>(std::size(Label)));
        if (Flags.RateCell)
        {
            swprintf_s(Label, L"%u", detail::FrameRates[Flags.Id - detail::FirstRateId]);
        }
        const bool OpensMenu = detail::MenuPage(Flags.Id) != detail::PanelPage::Menu ||
            detail::LeafMenuPage(Flags.Id) != detail::PanelPage::Menu ||
            Flags.Id == detail::QualityOptionsId || Flags.Id == detail::DisplayOptionsId ||
            Flags.Id == detail::FilesId;
        if (OpensMenu && Flags.Enabled && !PillCell)
        {
            RECT Arrow{TextRect.right - Scaled(12), 0, TextRect.right, H};
            Canvas.RenderText(GetParent(Item.hwndItem), Font, L"›", Arrow, Colors.Muted,
                DT_VCENTER | DT_SINGLELINE | DT_CENTER | DT_NOPREFIX);
            TextRect.right = Arrow.left - Scaled(4);
        }
        const auto Detail = ButtonDetail(Flags.Id);
        if (!Detail.empty() && !PillCell)
        {
            RECT ValBox{std::max(TextRect.left + Scaled(76), TextRect.right - Scaled(116)), 0, TextRect.right,
                H};
            Canvas.RenderText(GetParent(Item.hwndItem), SmallFont ? SmallFont : Font, Detail.c_str(), ValBox,
                Flags.Enabled ? Colors.Muted : Colors.Disabled,
                DT_VCENTER | DT_SINGLELINE | DT_RIGHT | DT_END_ELLIPSIS | DT_NOPREFIX);
            TextRect.right = ValBox.left - Scaled(6);
        }
        Canvas.RenderText(GetParent(Item.hwndItem), Font, Label, TextRect, Ink,
            DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX | (PillCell ? DT_CENTER : DT_LEFT));
        Canvas.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
    }

    auto SessionWindow::State::DrawCaptionBarButton(const DRAWITEMSTRUCT& Item,
        const ButtonDrawFlags& Flags) const
        -> void
    {
        const int W = Item.rcItem.right - Item.rcItem.left;
        const int H = Item.rcItem.bottom - Item.rcItem.top;
        detail::GlassSurface Glass(Item.hDC, W, H, MicaActive, Colors.Chrome);
        const bool ActiveMenu = Flags.Dock && PanelOpen;
        const bool TabSelected = Flags.IsTab && Flags.ActiveTab;
        const bool ShowHover = Flags.Hot || ActiveMenu;
        if (Flags.FrameButton)
        {
            if (Flags.Hot)
            {
                const int PadX = Scaled(4);
                const int PadY = Scaled(4);
                RECT Box{PadX, PadY, std::max(PadX + 1, W - PadX), std::max(PadY + 1, H - PadY)};
                const float PillRad = static_cast<float>(Scaled(5));
                if (Flags.Id == detail::CaptionCloseId)
                {
                    Glass.FillRoundRect(Box, PillRad, RGB(196, 43, 28), 255);
                }
                else
                {
                    Glass.FillRoundRect(Box, PillRad, DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0),
                        DarkTheme ? 26 : 18);
                }
            }
            // 极简小巧的 Win11 细线三键图标（9px 细矢量描边）。
            const COLORREF Stroke =
                (Flags.Id == detail::CaptionCloseId && Flags.Hot) ? RGB(255, 255, 255) : Colors.Text;
            const float Cx = W * 0.5f;
            const float Cy = H * 0.5f;
            const float Half = Scaled(9) * 0.5f;
            const float Thick = std::max(1.0f, Scaled(10) / 10.0f);
            if (Flags.Id == detail::CaptionMinId)
            {
                Glass.StrokeLine(Cx - Half, Cy + 0.5f, Cx + Half, Cy + 0.5f, Thick, Stroke);
            }
            else if (Flags.Id == detail::CaptionMaxId)
            {
                if (IsZoomed(Window))
                {
                    const float S = Half * 0.85f;
                    const float Off = static_cast<float>(Scaled(2));
                    Glass.StrokeLine(Cx - S, Cy - S + Off, Cx + S - Off, Cy - S + Off, Thick, Stroke);
                    Glass.StrokeLine(Cx + S - Off, Cy - S + Off, Cx + S - Off, Cy + S, Thick, Stroke);
                    Glass.StrokeLine(Cx + S - Off, Cy + S, Cx - S, Cy + S, Thick, Stroke);
                    Glass.StrokeLine(Cx - S, Cy + S, Cx - S, Cy - S + Off, Thick, Stroke);
                    Glass.StrokeLine(Cx - S + Off, Cy - S, Cx + S, Cy - S, Thick, Stroke);
                    Glass.StrokeLine(Cx + S, Cy - S, Cx + S, Cy + S - Off, Thick, Stroke);
                }
                else
                {
                    Glass.StrokeLine(Cx - Half, Cy - Half, Cx + Half, Cy - Half, Thick, Stroke);
                    Glass.StrokeLine(Cx + Half, Cy - Half, Cx + Half, Cy + Half, Thick, Stroke);
                    Glass.StrokeLine(Cx + Half, Cy + Half, Cx - Half, Cy + Half, Thick, Stroke);
                    Glass.StrokeLine(Cx - Half, Cy + Half, Cx - Half, Cy - Half, Thick, Stroke);
                }
            }
            else if (Flags.Id == detail::CaptionCloseId)
            {
                Glass.StrokeLine(Cx - Half, Cy - Half, Cx + Half, Cy + Half, Thick, Stroke);
                Glass.StrokeLine(Cx + Half, Cy - Half, Cx - Half, Cy + Half, Thick, Stroke);
            }
            Glass.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
            return;
        }

        // 顶栏按钮（控制中心 / 主显示器 / +）：静止态与窗体底色/透明融合，悬停或点击浮现圆角底板。
        if (ShowHover)
        {
            RECT Pill{0, 0, W, H};
            const std::uint8_t Alpha = (Item.itemState & ODS_SELECTED) ? (DarkTheme ? 40 : 32)
                                                                       : (DarkTheme ? 26 : 20);
            Glass.FillRoundRect(Pill, static_cast<float>(Scaled(6)),
                DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), Alpha);
        }
        else if (TabSelected && Displays.size() > 1)
        {
            RECT Pill{0, 0, W, H};
            Glass.FillRoundRect(Pill, static_cast<float>(Scaled(6)),
                DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), DarkTheme ? 18 : 14);
        }

        const COLORREF LabelInk = !Flags.Enabled ? Colors.Disabled : Colors.Text;
        if (Flags.Id == detail::NewDisplayId)
        {
            const float Cx = W * 0.5f;
            const float Cy = H * 0.5f;
            const float Half = static_cast<float>(Scaled(4));
            const float Thick = std::max(1.0f, Scaled(10) / 10.0f);
            Glass.StrokeLine(Cx - Half, Cy, Cx + Half, Cy, Thick, LabelInk);
            Glass.StrokeLine(Cx, Cy - Half, Cx, Cy + Half, Thick, LabelInk);
        }
        else
        {
            wchar_t Label[96]{};
            GetWindowTextW(Item.hwndItem, Label, static_cast<int>(std::size(Label)));
            RECT TextBox{Scaled(8), 0, W - Scaled(8), H};
            if (Flags.Dock)
            {
                const wchar_t Gear[2]{ButtonGlyph(detail::SessionMenuId), 0};
                RECT GearBox{Scaled(8), 0, Scaled(24), H};
                Glass.RenderText(Window, IconFont, Gear, GearBox, LabelInk,
                    DT_VCENTER | DT_SINGLELINE | DT_CENTER | DT_NOPREFIX);
                TextBox.left = Scaled(28);
                TextBox.right = W - Scaled(6);
                Glass.RenderText(Window, Font, Label, TextBox, LabelInk,
                    DT_VCENTER | DT_SINGLELINE | DT_LEFT | DT_NOPREFIX);
            }
            else
            {
                const bool ClosableVirtual = Flags.IsTab && Flags.TabIndex < Displays.size() &&
                    Displays[Flags.TabIndex].IsVirtual && !Displays[Flags.TabIndex].Primary &&
                    Callbacks.RemoveExtendedDisplay;
                if (ClosableVirtual)
                {
                    TextBox.right = std::max<LONG>(TextBox.left + Scaled(20), W - Scaled(22));
                    const float Xc = static_cast<float>(W - Scaled(11));
                    const float Yc = H * 0.5f;
                    const float R = static_cast<float>(Scaled(3));
                    const float T = std::max(1.0f, Scaled(10) / 10.0f);
                    Glass.StrokeLine(Xc - R, Yc - R, Xc + R, Yc + R, T, Colors.Muted);
                    Glass.StrokeLine(Xc + R, Yc - R, Xc - R, Yc + R, T, Colors.Muted);
                }
                const std::wstring Text = Flags.DetachedTab ? std::wstring(Label) + L" ↗" : Label;
                Glass.RenderText(Window, SmallFont ? SmallFont : Font, Text.c_str(), TextBox, LabelInk,
                    DT_VCENTER | DT_SINGLELINE | (ClosableVirtual ? DT_LEFT : DT_CENTER) | DT_END_ELLIPSIS |
                        DT_NOPREFIX);
            }
        }
        Glass.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
    }

    auto SessionWindow::State::DrawStandardButton(const DRAWITEMSTRUCT& Item,
        const ButtonDrawFlags& Flags) const
        -> void
    {
        const auto Background =
            Flags.Dock || Flags.FrameButton || Flags.IsTab || Flags.Id == detail::NewDisplayId
            ? Colors.Chrome
            : Flags.Id == detail::RetryId ? Colors.Canvas
                                          : Colors.Field;
        const auto Face = !Flags.Enabled || (Flags.IconOnly && !Flags.Hot) ? Background
            : Flags.Danger && !Flags.Exit                                  ? Colors.DangerFill
            : Flags.Accent                                                 ? Colors.Accent
            : Flags.Selected                                               ? Colors.Selection
            : Flags.Hot                                                    ? Colors.Hover
            : Flags.Dock || Flags.IsTab || Flags.CommandRow                ? Colors.Field
                                                                           : Colors.Canvas;
        const auto Ink = !Flags.Enabled ? Colors.Disabled
            : Flags.Danger              ? Colors.Danger
            : Flags.Accent              ? Colors.OnAccent
            : Flags.Selected            ? Colors.OnSelection
                                        : Colors.Text;
        const auto Border = Flags.Focused                                                        ? Colors.Accent
            : Flags.Danger || Flags.IconOnly || Flags.Accent || Flags.CommandRow || Flags.IsTab ? Face
                                                                                                : Colors.Edge;

        const auto Dc = Item.hDC;
        const auto Saved = SaveDC(Dc);
        auto Rect = Item.rcItem;
        detail::Fill(Dc, Rect, Background);
        detail::RoundedBox(Dc, Rect, Scaled(6), Face, Border);
        if (Flags.Selected && Flags.CommandRow && !Flags.RateCell && !Flags.BitrateCell && !Flags.ScaleCell)
        {
            RECT Indicator{Rect.left + Scaled(2), Rect.top + Scaled(7), Rect.left + Scaled(5),
                Rect.bottom - Scaled(7)};
            detail::RoundedBox(Dc, Indicator, Scaled(2), Colors.Accent, Colors.Accent);
        }
        SetBkMode(Dc, TRANSPARENT);
        SetTextColor(Dc, Ink);
        constexpr UINT Single = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
        if (const wchar_t Glyph = ButtonGlyph(Flags.Id); Glyph && IconFont)
        {
            SelectObject(Dc, IconFont);
            auto Mark = Rect;
            if (!Flags.IconOnly)
            {
                Mark.left += Scaled(10);
                Mark.right = Mark.left + Scaled(17);
            }
            DrawTextW(Dc, &Glyph, 1, &Mark, Single | DT_CENTER);
            if (Flags.IconOnly)
            {
                RestoreDC(Dc, Saved);
                return;
            }
            Rect.left = Mark.right + Scaled(7);
        }
        else
        {
            Rect.left += Scaled(Flags.RateCell || Flags.BitrateCell || Flags.ScaleCell ? 4 : 8);
        }
        Rect.right -= Scaled(Flags.RateCell || Flags.BitrateCell || Flags.ScaleCell ? 4 : 8);

        wchar_t Label[96]{};
        GetWindowTextW(Item.hwndItem, Label, static_cast<int>(std::size(Label)));
        if (Flags.RateCell)
        {
            swprintf_s(Label, L"%u", detail::FrameRates[Flags.Id - detail::FirstRateId]);
        }
        if (Font)
        {
            SelectObject(Dc, Font);
        }
        const auto Detail = ButtonDetail(Flags.Id);
        if (Flags.CommandRow)
        {
            const bool OpensMenu = detail::MenuPage(Flags.Id) != detail::PanelPage::Menu ||
                Flags.Id == detail::ClipboardId || Flags.Id == detail::TouchId ||
                Flags.Id == detail::QualityOptionsId || Flags.Id == detail::DisplayOptionsId ||
                Flags.Id == detail::FilesId || Flags.Id == detail::ScreenSizesId;
            if (OpensMenu && Flags.Enabled)
            {
                auto Arrow = Rect;
                Arrow.left = Arrow.right - Scaled(13);
                SetTextColor(Dc, Colors.Muted);
                DrawTextW(Dc, L"›", 1, &Arrow, Single | DT_CENTER);
                Rect.right = Arrow.left - Scaled(5);
            }
            if (!Detail.empty())
            {
                auto Value = Rect;
                Value.left = std::max(Value.left + Scaled(86), Value.right - Scaled(132));
                SetTextColor(Dc, Flags.Enabled ? Colors.Muted : Colors.Disabled);
                DrawTextW(Dc, Detail.c_str(), -1, &Value, Single | DT_RIGHT);
                Rect.right = Value.left - Scaled(8);
            }
            SetTextColor(Dc, Ink);
            DrawTextW(Dc, Label, -1, &Rect,
                Single | (Flags.RateCell || Flags.BitrateCell || Flags.ScaleCell ? DT_CENTER : 0));
        }
        else if (!Detail.empty() && Item.rcItem.bottom - Item.rcItem.top >= Scaled(42))
        {
            auto Title = Rect;
            Title.top += Scaled(5);
            Title.bottom = (Rect.top + Rect.bottom) / 2 + Scaled(2);
            DrawTextW(Dc, Label, -1, &Title, Single);
            auto Subtitle = Rect;
            Subtitle.top = Title.bottom - Scaled(2);
            Subtitle.bottom -= Scaled(4);
            SetTextColor(Dc, Flags.Enabled ? Colors.Muted : Colors.Disabled);
            DrawTextW(Dc, Detail.c_str(), -1, &Subtitle, Single);
        }
        else
        {
            const std::wstring Text = Flags.DetachedTab ? std::wstring(Label) + L" ↗" : Label;
            DrawTextW(Dc, Text.c_str(), -1, &Rect,
                Single | (Flags.Id == detail::RetryId || Flags.IsTab || Flags.Primary ? DT_CENTER : DT_LEFT));
        }
        RestoreDC(Dc, Saved);
    }

    auto SessionWindow::State::ButtonGlyph(unsigned Id) const
        -> wchar_t
    {
        switch (Id)
        {
        case detail::CaptionMinId:
            return L'\ue921';
        case detail::CaptionMaxId:
            return IsZoomed(Window) ? L'\ue923' : L'\ue922';
        case detail::CaptionCloseId:
            return L'\ue8bb';
        case detail::SessionMenuId:
            return L'\ue713';
        case detail::ToolsId:
            return L'\ue712';
        case detail::WindowId:
            return L'\ue737';
        case detail::SecurityId:
            return L'\ue72e';
        case detail::PeripheralsId:
            return L'\ue88e';
        case detail::NewDisplayId:
            return L'\ue710';
        case detail::PanelBackId:
            return L'\ue72b';
        case detail::FullscreenId:
            return Fullscreen ? L'\ue73f' : L'\ue740';
        case detail::DisconnectId:
            return L'\ue7e8';
        case detail::QualityId:
            return L'\ue714';
        case detail::DisplayId:
            return L'\ue7f4';
        case detail::AudioId:
            return AudioMuted ? L'\ue74f' : L'\ue767';
        case detail::ClipboardId:
            return L'\ue8c8';
        case detail::FilesId:
            return L'\ue8b7';
        case detail::TouchId:
            return L'\ue815';
        case detail::DetailsId:
            return L'\ue946';
        case detail::PrivacyBlankId:
            return L'\ued1a';
        case detail::ScreenshotId:
            return L'\ue722';
        case detail::RecordId:
            return Recording ? L'\ue71a' : L'\ue7c8';
        case detail::TrueColorId:
            return L'\ue790';
        case detail::FullFpsId:
            return L'\ue945';
        case detail::FullBitrateId:
            return L'\ue9d9';
        default:
            return 0;
        }
    }

    auto SessionWindow::State::ButtonDetail(unsigned Id) const
        -> std::wstring
    {
        switch (Id)
        {
        case detail::QualityId:
            return VideoWidth && VideoHeight
                ? std::to_wstring(VideoWidth) + L" × " + std::to_wstring(VideoHeight)
                : L"连接后可调整";
        case detail::DisplayId:
        {
            const auto Screen = std::ranges::find_if(Displays,
                [this](const DisplayMode& Mode) { return IsCurrentDisplay(Mode); });
            return Screen == Displays.end() ? L"默认显示器" : DisplayName(*Screen);
        }
        case detail::AudioId:
            return !AudioShared ? L"未共享" : AudioMuted ? L"已静音" : L"播放中";
        case detail::SourceSizeId:
            return SizeLabel(ModeOptions ? ModeOptions->Original : SourceSize);
        case detail::LocalSizeId:
            return SizeLabel(LocalScreenSize());
        case detail::ScreenSizesId:
            return ModeOptions ? L"" : L"需被控端授权";
        case detail::FollowRateId:
            return MaxFps ? std::to_wstring(MaxFps) + L" 帧/秒" : L"";
        case detail::FullscreenId:
            return L"F11";
        case detail::ClipboardId:
            return ClipboardSync ? L"自动同步" : L"";
        case detail::TouchId:
            return Trackpad ? L"触控板" : L"直接触控";
        case detail::TouchDirectId:
            return L"点按画面 · 单指拖动";
        case detail::TouchpadId:
            return RelativePointer ? L"单指移动指针 · 双指滚动" : L"需要对端支持相对指针";
        case detail::WindowId:
            return Fullscreen ? L"全屏" : L"窗口";
        case detail::SecurityId:
            return ViewOnly ? L"仅观看" : L"可操作";
        case detail::FirstQualityId:
            return Callbacks.QualityProfile ? L"按需节能 · 默认" : L"1080p · 60";
        case detail::FullFpsId:
            return FullFps ? L"恒定满帧" : L"静止保持目标帧率";
        case detail::FullBitrateId:
            return FullBitrate ? L"恒定 CBR" : L"满码防拖拽模糊";
        case detail::FirstQualityId + 1:
            return Callbacks.QualityProfile ? L"H.264" : L"45 Mbps";
        case detail::FirstQualityId + 2:
            return L"720p · 30";
        case detail::FirstQualityId + 3:
            return L"H.264";
        default:
            return {};
        }
    }

    auto SessionWindow::State::DrawButton(const DRAWITEMSTRUCT& Item) const
        -> bool
    {
        if (Item.CtlType != ODT_BUTTON)
        {
            return false;
        }
        ButtonDrawFlags Flags{};
        Flags.Id = Item.CtlID;
        // 键盘焦点可见：鼠标点击不闪蓝色焦点框，Tab 键盘导航清晰显示焦点环。
        Flags.Focused = (Item.itemState & ODS_FOCUS) != 0 && (Item.itemState & ODS_NOFOCUSRECT) == 0;
        Flags.Enabled = (Item.itemState & ODS_DISABLED) == 0;
        Flags.FrameButton = Flags.Id >= detail::CaptionMinId && Flags.Id <= detail::CaptionCloseId;
        Flags.Hot = Flags.Enabled &&
            ((Item.itemState & ODS_SELECTED) || HoveredButton == Item.hwndItem ||
                CaptionButton(CaptionHover) == Item.hwndItem);
        Flags.Exit = Flags.Id == detail::DisconnectId;
        Flags.Danger = Flags.Exit || (Flags.Id == detail::CaptionCloseId && Flags.Hot);
        Flags.Primary = Flags.Id == detail::RetryId || Flags.Id == detail::DisplayApplyId;
        Flags.Dock = Flags.Id == detail::SessionMenuId;
        Flags.IsTab = Flags.Id >= detail::FirstTabId && Flags.Id < detail::NewDisplayId;
        Flags.TabIndex = Flags.IsTab ? Flags.Id - detail::FirstTabId : MaxSessionDisplays;
        Flags.ActiveTab = Flags.TabIndex < Displays.size() && IsCurrentDisplay(Displays[Flags.TabIndex]);
        Flags.DetachedTab = Flags.TabIndex < Displays.size() &&
            std::ranges::find(DetachedDisplays, Displays[Flags.TabIndex].Id) != DetachedDisplays.end();
        Flags.RateCell = Flags.Id >= detail::FirstRateId && Flags.Id < detail::FirstBitrateId;
        Flags.BitrateCell = Flags.Id >= detail::FirstBitrateId && Flags.Id <= detail::LastQualityId;
        Flags.ScaleCell = Flags.Id >= detail::FirstScaleId &&
            Flags.Id - detail::FirstScaleId < detail::ScreenScaleSteps.size();
        const bool ChosenRate =
            (Flags.RateCell && detail::FrameRates[Flags.Id - detail::FirstRateId] == ConfiguredFps) ||
            (Flags.Id == detail::FollowRateId && !ConfiguredFps);
        const bool ChosenBitrate = Flags.BitrateCell &&
            detail::Bitrates[Flags.Id - detail::FirstBitrateId] == ConfiguredKbps;
        const bool ChosenScale = Flags.ScaleCell && ScaleOptions &&
            detail::ScreenScaleSteps[Flags.Id - detail::FirstScaleId] == ScaleOptions->Current;
        Flags.InPopup = IsMenuPopup(GetParent(Item.hwndItem));
        Flags.Selected = ChosenRate || ChosenBitrate || ChosenScale ||
            (PanelOpen &&
                (Flags.Dock || Flags.Id == detail::MenuAction(Page) ||
                    Flags.Id == detail::LeafAction(LeafPage))) ||
            (Flags.Id == detail::TouchDirectId && !Trackpad) ||
            (Flags.Id == detail::TouchpadId && Trackpad) || Flags.ActiveTab ||
            (Flags.Id == detail::PrivacyBlankId && PrivacyBlank) ||
            (Flags.Id == detail::RecordId && Recording) || (Flags.Id == detail::TrueColorId && TrueColor) ||
            (Flags.Id == detail::VoiceMicId && VoiceUplinkActive) ||
            (Flags.Id == detail::FullFpsId && FullFps) ||
            (Flags.Id == detail::FullBitrateId && FullBitrate) ||
            (Callbacks.QualityProfile &&
                ((Flags.Id == detail::FirstQualityId && Quality == QualityMode::Performance &&
                     !FullFps && !FullBitrate) ||
                    (Flags.Id == detail::FirstQualityId + 1 && Quality == QualityMode::Compatibility)));
        Flags.IconOnly =
            Flags.Id == detail::PanelBackId || Flags.FrameButton || Flags.Id == detail::NewDisplayId;
        Flags.Accent = Flags.Primary && Flags.Enabled && !Flags.Hot;
        Flags.CommandRow = Flags.InPopup && !Flags.IconOnly && !Flags.Primary;

        if (Flags.InPopup && !Flags.IconOnly)
        {
            DrawPopupButton(Item, Flags);
            return true;
        }
        const bool InCaptionBar =
            (Flags.Dock || Flags.FrameButton || Flags.IsTab || Flags.Id == detail::NewDisplayId) &&
            !Fullscreen;
        if (InCaptionBar)
        {
            DrawCaptionBarButton(Item, Flags);
            return true;
        }
        DrawStandardButton(Item, Flags);
        return true;
    }
} // namespace lr::windows
