#pragma once

/** @file
 * @brief Windows 会话窗口类名、控件标识、定时器、自定义消息与菜单页面常量。
 */

#include <LanRemote/Core/Quality.hpp>

#include <windows.h>

#include <array>
#include <cstdint>

namespace lr::windows::detail
{
    inline constexpr wchar_t SessionClass[] = L"LanRemote.Session";
    inline constexpr wchar_t ScreenClass[] = L"LanRemote.Video";
    inline constexpr wchar_t RendererClass[] = L"LanRemote.VideoRenderer";
    inline constexpr wchar_t PanelClass[] = L"LanRemote.SessionPanel";
    inline constexpr wchar_t ModeScrollClass[] = L"LanRemote.ModeScroll";

    inline constexpr unsigned FullscreenId = 100;
    inline constexpr unsigned QualityId = 101;
    inline constexpr unsigned DetailsId = 102;
    inline constexpr unsigned SessionMenuId = 103;
    inline constexpr unsigned DisconnectId = 105;
    inline constexpr unsigned StatusId = 108;
    inline constexpr unsigned ReportId = 109;
    inline constexpr unsigned RetryId = 110;
    inline constexpr unsigned NoticeId = 111;
    inline constexpr unsigned ChartId = 112;
    inline constexpr unsigned ReportModeId = 113;
    inline constexpr unsigned ToolsId = 117;
    inline constexpr unsigned DisplayId = 118;
    inline constexpr unsigned AudioId = 119;
    inline constexpr unsigned ClipboardId = 120;
    inline constexpr unsigned FilesId = 121;
    inline constexpr unsigned DisplayListId = 123;
    inline constexpr unsigned DisplayApplyId = 124;
    inline constexpr unsigned ClipboardSendId = 125;
    inline constexpr unsigned ClipboardReadId = 126;
    inline constexpr unsigned ClipboardSyncId = 127;
    inline constexpr unsigned PanelBackId = 128;
    inline constexpr unsigned ChoiceNoteId = 130;
    inline constexpr unsigned FirstQualityId = 131;
    inline constexpr unsigned TouchId = 135;
    inline constexpr unsigned TouchDirectId = 136;
    inline constexpr unsigned TouchpadId = 137;
    inline constexpr unsigned CaptionMinId = 139;
    inline constexpr unsigned CaptionMaxId = 140;
    inline constexpr unsigned CaptionCloseId = 141;
    inline constexpr unsigned DisplayOptionsId = 146;
    inline constexpr unsigned SubmenuTitleId = 147;
    inline constexpr unsigned WindowId = 148;
    inline constexpr unsigned SecurityId = 149;
    inline constexpr unsigned PeripheralsId = 150;
    inline constexpr unsigned MuteId = 151;
    inline constexpr unsigned FitId = 152;
    inline constexpr unsigned MaximizeId = 153;
    inline constexpr unsigned ViewOnlyId = 154;
    inline constexpr unsigned DetachId = 155;
    inline constexpr unsigned CustomBitrateId = 156;
    inline constexpr unsigned SwitchDisplayId = 172;
    inline constexpr unsigned BitrateTitleId = 157;
    inline constexpr unsigned FirstRateId = 158;
    inline constexpr unsigned FirstBitrateId = 166;
    inline constexpr unsigned BitrateSliderId = 169;

    inline constexpr std::array<unsigned, 8> FrameRates{30, 60, 90, 120, 144, 165, 180, 240};
    inline constexpr std::array<unsigned, 3> Bitrates{50000, 200000, 500000};
    inline constexpr unsigned LastQualityId =
        FirstBitrateId + static_cast<unsigned>(Bitrates.size()) - 1;

    inline constexpr unsigned FollowRateId = 171;
    inline constexpr unsigned SourceSizeId = 174;
    inline constexpr unsigned LocalSizeId = 175;
    inline constexpr unsigned ModeListId = 176;
    inline constexpr unsigned ScreenSizesId = 177;
    inline constexpr unsigned ScaleTitleId = 179;
    inline constexpr unsigned MoreScalesId = 178;
    inline constexpr unsigned FirstScaleId = 180;
    inline constexpr unsigned PrivacyBlankId = 188;
    inline constexpr unsigned ScreenshotId = 189;
    inline constexpr unsigned RecordId = 190;
    inline constexpr unsigned TrueColorId = 191;
    inline constexpr unsigned VoiceMicId = 192;
    inline constexpr unsigned FullFpsId = 193;

    // 协议最多报告 16 档，前五档直接显示，剩余档位沿用三级菜单。
    inline constexpr unsigned InlineScales = 5;
    inline constexpr std::array<unsigned, 16> ScaleIds{
        FirstScaleId, 181, 182, 183, 184, 206, 207, 208, 209, 210, 211, 212, 213, 214, 215, 216};

    inline constexpr unsigned TransitionStillId = 200;
    inline constexpr unsigned MetricsId = 205;
    inline constexpr unsigned FirstTabId = 220;
    inline constexpr unsigned NewDisplayId = FirstTabId + MaxSessionDisplays;

    inline constexpr std::array<LRESULT, 3> CaptionHits{HTMINBUTTON, HTMAXBUTTON, HTCLOSE};

    inline constexpr UINT FlushMouseMessage = WM_APP + 1;
    inline constexpr UINT OpenSessionOptionsMessage = WM_APP + 2;
    inline constexpr UINT RemoteCursorMessage = WM_APP + 3;
    inline constexpr UINT UiTaskMessage = WM_APP + 4;
    inline constexpr UINT CoalescedUpdateMessage = WM_APP + 5;

    inline constexpr UINT_PTR FullscreenDockTimer = 1;
    inline constexpr UINT_PTR SubmenuHoverTimer = 2;
    inline constexpr UINT_PTR CaptionTimer = 3;
    inline constexpr UINT_PTR LeafHoverTimer = 4;
    inline constexpr UINT_PTR MoveFlushTimer = 5;

    // 顶栏高度与控件布局参数。
    inline constexpr int CaptionHeight = 34;
    inline constexpr int CaptionInset = 10;
    inline constexpr int MenuWidth = 104;
    inline constexpr int MenuHeight = 26;
    inline constexpr int MenuTop = (CaptionHeight - MenuHeight) / 2;
    inline constexpr int CaptionButtonWidth = 42;

    /** @brief 控制中心 1/2/3 级弹出菜单布局共享度量参数。 */
    struct MenuLayoutMetrics
    {
        int Margin = 0;
        int Gap = 0;
        int RowGap = 0;
        int Pad = 0;
        int Row = 0;
        int SectionGap = 0;
        int DisplayRows = 0;
        int RateRows = 0;
        int BitrateRows = 0;
        RECT Work{};
        int WorkW = 1;
        int WorkH = 1;
        int MaxH = 120;
    };

    /** @brief 控制中心 1/2/3 级弹出菜单页标识。 */
    enum class PanelPage
    {
        Menu,
        Displays,
        ScreenSizes,
        MoreScales,
        ChooseDisplay,
        CustomBitrate,
        Presets,
        Window,
        Audio,
        Security,
        Peripherals,
        Tools,
        Connection,
        Clipboard,
        Touch
    };

    inline constexpr std::array MenuActions{DisplayId, QualityId, WindowId, AudioId, SecurityId,
        PeripheralsId, ToolsId, FullscreenId, DisconnectId};

    /**
     * @brief 返回 1 级控制中心条目对应的 2 级菜单页。
     * @param Id 1 级菜单按钮控件标识。
     * @return 对应 2 级菜单页，无子菜单时返回 PanelPage::Menu。
     */
    [[nodiscard]] constexpr auto MenuPage(unsigned Id)
        -> PanelPage
    {
        switch (Id)
        {
        case DisplayId:
            return PanelPage::Displays;
        case QualityId:
            return PanelPage::Presets;
        case WindowId:
            return PanelPage::Window;
        case AudioId:
            return PanelPage::Audio;
        case SecurityId:
            return PanelPage::Security;
        case PeripheralsId:
            return PanelPage::Peripherals;
        case ToolsId:
            return PanelPage::Tools;
        default:
            return PanelPage::Menu;
        }
    }

    /**
     * @brief 返回 2/3 级菜单页所属的 1 级触发按钮标识。
     * @param Page 当前菜单页。
     * @return 对应 1 级按钮控件标识，主菜单页返回 0。
     */
    [[nodiscard]] constexpr auto MenuAction(PanelPage Page)
        -> unsigned
    {
        switch (Page)
        {
        case PanelPage::Displays:
        case PanelPage::ScreenSizes:
        case PanelPage::MoreScales:
            return DisplayId;
        case PanelPage::Presets:
            return QualityId;
        case PanelPage::Window:
            return WindowId;
        case PanelPage::Audio:
            return AudioId;
        case PanelPage::Security:
            return SecurityId;
        case PanelPage::Peripherals:
        case PanelPage::Touch:
            return PeripheralsId;
        case PanelPage::Tools:
        case PanelPage::Clipboard:
        case PanelPage::Connection:
            return ToolsId;
        default:
            return 0;
        }
    }

    /**
     * @brief 返回 2 级菜单条目对应的 3 级弹出页。
     * @param Id 2 级菜单按钮控件标识。
     * @return 对应 3 级菜单页，非三级入口返回 PanelPage::Menu。
     */
    [[nodiscard]] constexpr auto LeafMenuPage(unsigned Id)
        -> PanelPage
    {
        switch (Id)
        {
        case CustomBitrateId:
            return PanelPage::CustomBitrate;
        case SwitchDisplayId:
            return PanelPage::ChooseDisplay;
        case MoreScalesId:
            return PanelPage::MoreScales;
        case ScreenSizesId:
            return PanelPage::ScreenSizes;
        case TouchId:
            return PanelPage::Touch;
        case ClipboardId:
            return PanelPage::Clipboard;
        default:
            return PanelPage::Menu;
        }
    }

    /**
     * @brief 返回 3 级菜单页对应的 2 级触发按钮标识。
     * @param Leaf 当前 3 级菜单页。
     * @return 对应 2 级按钮控件标识，无三级页时返回 0。
     */
    [[nodiscard]] constexpr auto LeafAction(PanelPage Leaf)
        -> unsigned
    {
        switch (Leaf)
        {
        case PanelPage::CustomBitrate:
            return CustomBitrateId;
        case PanelPage::ChooseDisplay:
            return SwitchDisplayId;
        case PanelPage::MoreScales:
            return MoreScalesId;
        case PanelPage::ScreenSizes:
            return ScreenSizesId;
        case PanelPage::Touch:
            return TouchId;
        case PanelPage::Clipboard:
            return ClipboardId;
        default:
            return 0;
        }
    }
} // namespace lr::windows::detail
