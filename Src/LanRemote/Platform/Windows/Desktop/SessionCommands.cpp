#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <ranges>
#include <string>
#include <utility>

namespace lr::windows
{
    auto SessionWindow::State::HandleDetachDisplayCommand()
        -> void
    {
        if (!DisplayStreams || !Callbacks.DetachDisplay || Displays.size() <= 1)
        {
            return;
        }
        unsigned TargetId = 0;
        if (const auto List = Control(detail::DisplayListId))
        {
            const auto Selected = SendMessageW(List, LB_GETCURSEL, 0, 0);
            if (Selected != LB_ERR)
            {
                const auto Cand = static_cast<unsigned>(SendMessageW(List, LB_GETITEMDATA, Selected, 0));
                if (Cand && Cand != Display)
                {
                    TargetId = Cand;
                }
            }
        }
        if (!TargetId)
        {
            for (const auto& Mode : Displays)
            {
                if (Mode.Id != Display &&
                    std::ranges::find(DetachedDisplays, Mode.Id) == DetachedDisplays.end())
                {
                    TargetId = Mode.Id;
                    break;
                }
            }
        }
        if (!TargetId)
        {
            for (const auto& Mode : Displays)
            {
                if (Mode.Id != Display)
                {
                    TargetId = Mode.Id;
                    break;
                }
            }
        }
        if (TargetId)
        {
            DismissPanel();
            Callbacks.DetachDisplay(TargetId);
        }
    }

    auto SessionWindow::State::ScaleCount() const -> unsigned
    {
        return ScaleOptions ? static_cast<unsigned>(std::min(ScaleOptions->Values.size(), detail::ScaleIds.size())) : 0;
    }

    auto SessionWindow::State::ScaleValue(unsigned Id) const -> unsigned
    {
        const auto It = std::ranges::find(detail::ScaleIds, Id);
        const auto Index = static_cast<unsigned>(It - detail::ScaleIds.begin());
        return Index < ScaleCount() ? ScaleOptions->Values[Index] : 0;
    }

    auto SessionWindow::State::HandleIndexedPanelCommand(unsigned Id)
        -> void
    {
        if (const auto Scale = ScaleValue(Id); Scale && Page == detail::PanelPage::Displays &&
            Callbacks.ScreenScale && IsWindowVisible(Control(Id)) && IsWindowEnabled(Control(Id)))
        {
            DismissPanel();
            if (CanControl())
            {
                Callbacks.ScreenScale(Scale);
            }
            return;
        }
        if (Page == detail::PanelPage::Presets && Callbacks.QualityProfile &&
            (Id == detail::FirstQualityId || Id == detail::FirstQualityId + 1))
        {
            const bool NeedProfileSwitch = Id != detail::FirstQualityId || Quality != QualityMode::Performance;
            if (NeedProfileSwitch)
            {
                DismissPanel();
            }
            if (CanControl())
            {
                if (Callbacks.StreamPerformance && FullFps)
                {
                    FullFps = false;
                    FullBitrate = false;
                    UpdatePanelButtons();
                    if (SubPanel)
                    {
                        InvalidateRect(SubPanel, nullptr, FALSE);
                    }
                    Callbacks.StreamPerformance(false, false);
                }
                if (NeedProfileSwitch)
                {
                    Callbacks.QualityProfile(
                        Id == detail::FirstQualityId ? AutomaticQuality : CompatibilityQuality);
                }
            }
            return;
        }
        if (Page == detail::PanelPage::Presets && Callbacks.QuickQuality && Id >= detail::FirstRateId &&
            Id <= detail::LastQualityId)
        {
            const bool FrameRate = Id < detail::FirstBitrateId;
            const auto Value = FrameRate ? detail::FrameRates[Id - detail::FirstRateId]
                                         : detail::Bitrates[Id - detail::FirstBitrateId];
            if (FrameRate && Value <= MaxFps)
            {
                DismissPanel();
                if (CanControl())
                {
                    Callbacks.QuickQuality(Value, std::nullopt);
                }
            }
            else if (!FrameRate && Value <= MaxBitrateMbps * 1000u && Value != ConfiguredKbps)
            {
                const auto Slider = Control(detail::BitrateSliderId);
                SendMessageW(Slider, TBM_SETPOS, FALSE, Value / 1000);
                InvalidateRect(Slider, nullptr, FALSE);
                AdjustBitrate(TB_ENDTRACK);
            }
            return;
        }
        constexpr std::array Presets{VideoConfig{}, HighBitrate, Balanced, Compatible};
        if (Page == detail::PanelPage::Presets && Id >= detail::FirstQualityId &&
            Id - detail::FirstQualityId < Presets.size() && Callbacks.Quality)
        {
            DismissPanel();
            if (CanControl())
            {
                Callbacks.Quality(Presets[Id - detail::FirstQualityId]);
            }
        }
    }

    auto SessionWindow::State::ChooseDisplay(unsigned Id)
        -> void
    {
        const auto Screen = std::ranges::find(Displays, Id, &DisplayMode::Id);
        if (Screen == Displays.end() || !CanControl() || !Callbacks.SelectDisplay)
        {
            return;
        }
        DismissPanel();
        if (!IsCurrentDisplay(*Screen) && CanControl())
        {
            Callbacks.SelectDisplay(Id);
        }
        if (CanControl())
        {
            FocusLocal(Surface);
        }
    }

    auto SessionWindow::State::StepDisplay(int Delta)
        -> void
    {
        if (Displays.size() < 2 || !CanControl())
        {
            return;
        }
        const auto Current = std::ranges::find_if(Displays,
            [this](const DisplayMode& Mode) { return IsCurrentDisplay(Mode); });
        const auto Count = static_cast<int>(Displays.size());
        const auto Index = static_cast<int>(Current - Displays.begin());
        ChooseDisplay(Displays[(Index + Count + Delta) % Count].Id);
    }

    auto SessionWindow::State::ChooseScreenMode(int Index)
        -> void
    {
        if (!ModeOptions || !Callbacks.ScreenResolution || !CanControl())
        {
            return;
        }
        if (Index < 0)
        {
            Index = ModeHoverIdx;
        }
        if (Index < 0 || static_cast<std::size_t>(Index) >= SortedModes.size())
        {
            return;
        }
        const auto Size = SortedModes[static_cast<std::size_t>(Index)];
        DismissPanel();
        if (CanControl())
        {
            Callbacks.ScreenResolution(Size);
        }
    }

    auto SessionWindow::State::ConfiguredBitrateMbps() const
        -> unsigned
    {
        return std::min(MaxBitrateMbps, (ConfiguredKbps + 500) / 1000);
    }

    auto SessionWindow::State::SetBitrateLabel(unsigned Mbps) const
        -> void
    {
        const auto Label = Mbps ? L"码率 · " + std::to_wstring(Mbps) + L" Mbps" : L"码率 · 自动";
        const auto Title = Control(detail::BitrateTitleId);
        wchar_t Previous[64]{};
        GetWindowTextW(Title, Previous, static_cast<int>(std::size(Previous)));
        if (Label != Previous)
        {
            SetWindowTextW(Title, Label.c_str());
        }
    }

    // 指针按物理像素移动，整数 Mbps 仅用于标签与最终提交。
    auto SessionWindow::State::TrackBitrate(HWND Slider, int PointerX, bool Commit) -> void
    {
        const auto Rail = BitrateRail(Slider);
        const int Span = std::max(1L, Rail.right - Rail.left);
        const int Limit = std::max(1, static_cast<int>(SendMessageW(Slider, TBM_GETRANGEMAX, 0, 0)));
        const int Offset = std::clamp(PointerX - BitrateGrabOffset - static_cast<int>(Rail.left), 0, Span);
        const int Position = MulDiv(Offset, Limit, Span);
        if (!Commit && BitrateDragX == Rail.left + Offset)
        {
            return;
        }
        BitrateDragX = Commit ? -1 : Rail.left + Offset;
        const bool Changed = Position != SendMessageW(Slider, TBM_GETPOS, 0, 0);
        if (Changed)
        {
            SendMessageW(Slider, TBM_SETPOS, FALSE, Position);
        }
        InvalidateRect(Slider, nullptr, FALSE);
        if (Commit && GetCapture() == Slider)
        {
            ReleaseCapture();
        }
        if (Changed || Commit)
        {
            AdjustBitrate(Commit ? TB_ENDTRACK : TB_THUMBTRACK);
        }
    }

    auto SessionWindow::State::CancelBitrateDrag() -> void
    {
        AdjustingBitrate = false;
        if (std::exchange(BitrateDragX, -1) < 0)
        {
            return;
        }
        const auto Slider = Control(detail::BitrateSliderId);
        if (Slider && GetCapture() == Slider)
        {
            ReleaseCapture();
        }
        if (Slider)
        {
            SendMessageW(Slider, TBM_SETPOS, FALSE, ConfiguredBitrateMbps());
            SetBitrateLabel(ConfiguredBitrateMbps());
            InvalidateRect(Slider, nullptr, FALSE);
        }
    }

    auto SessionWindow::State::AdjustBitrate(unsigned Action)
        -> void
    {
        if (!PanelOpen || Page != detail::PanelPage::Presets || !Callbacks.QuickQuality || !CanControl())
        {
            CancelBitrateDrag();
            return;
        }
        const auto Position =
            static_cast<unsigned>(SendMessageW(Control(detail::BitrateSliderId), TBM_GETPOS, 0, 0));
        SetBitrateLabel(Position);
        AdjustingBitrate = Action != TB_ENDTRACK;
        if (!AdjustingBitrate && Position != ConfiguredBitrateMbps())
        {
            Callbacks.QuickQuality(std::nullopt, Position * 1000);
        }
    }

    auto SessionWindow::State::UpdatePanelButtons() const
        -> void
    {
        if (!PanelOpen)
        {
            return;
        }
        EnableWindow(Control(detail::QualityId),
            Ready && (Callbacks.Quality || Callbacks.QualityProfile || Callbacks.QuickQuality ||
                         Callbacks.StreamPerformance || Callbacks.TrueColor));
        EnableWindow(Control(detail::DisplayId),
            Ready && (Callbacks.CreateExtendedDisplay || Callbacks.OpenDisplays ||
                         (!Displays.empty() && Callbacks.SelectDisplay)));
        const unsigned ActiveId = ActiveEmbeddedDisplay ? ActiveEmbeddedDisplay : Display;
        const auto ActiveDispIt = std::ranges::find(Displays, ActiveId, &DisplayMode::Id);
        const bool ViewingExtendVirtual =
            ActiveDispIt != Displays.end() && ActiveDispIt->IsVirtual && !ActiveDispIt->Primary;
        const auto ExtendVirtualCount = std::ranges::count_if(Displays,
            [](const DisplayMode& D) { return D.IsVirtual && !D.Primary; });
        const bool CanAddVirtual = ExtendVirtualCount < 9 && Displays.size() < MaxSessionDisplays;
        SetWindowTextW(Control(detail::DisplayOptionsId),
            ViewingExtendVirtual ? L"删除当前虚拟屏" : L"创建虚拟屏");
        EnableWindow(Control(detail::DisplayOptionsId),
            Ready &&
                (ViewingExtendVirtual
                        ? static_cast<bool>(Callbacks.RemoveExtendedDisplay || Callbacks.OpenDisplays)
                        : (CanAddVirtual &&
                              static_cast<bool>(Callbacks.CreateExtendedDisplay || Callbacks.OpenDisplays))));
        EnableWindow(Control(detail::SourceSizeId), Ready && SourceSize.Width && Callbacks.ScreenResolution);
        const bool LocalPhysicalMatch = ModeOptions &&
            std::ranges::find(ModeOptions->Sizes, LocalScreenSize()) != ModeOptions->Sizes.end();
        EnableWindow(Control(detail::LocalSizeId),
            Ready && Callbacks.ScreenResolution && (LocalPhysicalMatch || Callbacks.OpenDisplays));
        EnableWindow(Control(detail::ScreenSizesId),
            Ready && Callbacks.ScreenResolution && ModeOptions && !ModeOptions->Sizes.empty());
        EnableWindow(Control(detail::CustomBitrateId), Ready && Callbacks.QuickQuality);
        EnableWindow(Control(detail::SwitchDisplayId), Ready && !Displays.empty() && Callbacks.SelectDisplay);
        EnableWindow(Control(detail::FollowRateId), Ready && Callbacks.QuickQuality);
        for (unsigned Index = 0; Index < 4; ++Index)
        {
            EnableWindow(Control(detail::FirstQualityId + Index),
                Ready && (Callbacks.Quality || (Index < 2 && Callbacks.QualityProfile)));
        }
        for (unsigned Index = 0; Index < detail::FrameRates.size(); ++Index)
        {
            EnableWindow(Control(detail::FirstRateId + Index),
                Ready && Callbacks.QuickQuality && detail::FrameRates[Index] <= MaxFps);
        }
        const auto Slider = Control(detail::BitrateSliderId);
        EnableWindow(Slider, Ready && Callbacks.QuickQuality);
        const unsigned SafeMaxBitrate = std::max(1u, MaxBitrateMbps);
        if (Slider && !AdjustingBitrate)
        {
            const auto Position = std::min(ConfiguredBitrateMbps(), SafeMaxBitrate);
            if (SendMessageW(Slider, TBM_GETRANGEMAX, 0, 0) != SafeMaxBitrate ||
                SendMessageW(Slider, TBM_GETPOS, 0, 0) != Position)
            {
                SendMessageW(Slider, TBM_SETRANGEMAX, FALSE, SafeMaxBitrate);
                SendMessageW(Slider, TBM_SETPOS, FALSE, Position);
                InvalidateRect(Slider, nullptr, FALSE);
            }
            SetBitrateLabel(Position);
        }
        for (unsigned Index = 0; Index < detail::Bitrates.size(); ++Index)
        {
            EnableWindow(Control(detail::FirstBitrateId + Index),
                Ready && Callbacks.QuickQuality && detail::Bitrates[Index] <= SafeMaxBitrate * 1000u);
        }
        for (const auto Id : detail::ScaleIds)
        {
            const auto Value = ScaleValue(Id);
            EnableWindow(Control(Id), Ready && Callbacks.ScreenScale && Value);
            if (Value)
            {
                const auto Label = L"缩放 " + std::to_wstring(Value) +
                    (ScaleOptions->Recommended == Value ? L"%（推荐）" : L"%");
                SetWindowTextW(Control(Id), Label.c_str());
            }
        }
        EnableWindow(Control(detail::MoreScalesId), Ready && Callbacks.ScreenScale &&
            ScaleCount() > detail::InlineScales);
        SetWindowTextW(Control(detail::ScaleTitleId), L"缩放需被控端允许");
        SetWindowTextW(Control(detail::MaximizeId), IsZoomed(Window) ? L"还原窗口" : L"最大化窗口");
        EnableWindow(Control(detail::DisplayApplyId), Ready && !Displays.empty() && Callbacks.SelectDisplay);
        EnableWindow(Control(detail::AudioId), Ready);
        EnableWindow(Control(detail::MuteId), Ready && AudioShared && Callbacks.MuteAudio);
        EnableWindow(Control(detail::SecurityId), Ready);
        EnableWindow(Control(detail::PeripheralsId), Ready && Callbacks.Input);
        EnableWindow(Control(detail::FitId), Ready && !Fullscreen);
        EnableWindow(Control(detail::MaximizeId), !Fullscreen);
        EnableWindow(Control(detail::DetachId),
            Ready && DisplayStreams && Displays.size() > 1 && Callbacks.DetachDisplay);
        SetWindowTextW(Control(detail::MuteId),
            !AudioShared     ? L"被控端未共享声音"
                : AudioMuted ? L"恢复播放"
                             : L"静音");
        EnableWindow(Control(detail::VoiceMicId), Ready && Callbacks.ToggleVoiceMic);
        SetWindowTextW(Control(detail::VoiceMicId), VoiceUplinkActive ? L"关闭麦克风语音" : L"开启麦克风语音");
        SetWindowTextW(Control(detail::ViewOnlyId), ViewOnly ? L"恢复远控输入" : L"仅观看");
        EnableWindow(Control(detail::PrivacyBlankId), Ready && Callbacks.PrivacyBlank);
        SetWindowTextW(Control(detail::PrivacyBlankId), PrivacyBlank ? L"关闭防窥熄屏" : L"防窥熄屏");
        EnableWindow(Control(detail::ScreenshotId), Ready && Callbacks.Screenshot);
        EnableWindow(Control(detail::RecordId), Ready && Callbacks.ToggleRecording);
        SetWindowTextW(Control(detail::RecordId), Recording ? L"停止录屏 (MP4)" : L"本地录屏");
        EnableWindow(Control(detail::TrueColorId), Ready && Callbacks.TrueColor);
        EnableWindow(Control(detail::FullFpsId), Ready && Callbacks.StreamPerformance);
        EnableWindow(Control(detail::ToolsId), Ready);
        EnableWindow(Control(detail::ClipboardId), Ready);
        EnableWindow(Control(detail::FilesId), Ready && FilesAvailable && Callbacks.Files);
        EnableWindow(Control(detail::TouchId), Ready && Callbacks.Input);
        EnableWindow(Control(detail::TouchDirectId), Ready && Callbacks.Input);
        EnableWindow(Control(detail::TouchpadId), Ready && RelativePointer && Callbacks.Input);
        EnableWindow(Control(detail::ClipboardSendId), ClipboardReady && Callbacks.Clipboard);
        EnableWindow(Control(detail::ClipboardReadId), ClipboardReady && Callbacks.Clipboard);
        EnableWindow(Control(detail::ClipboardSyncId), ClipboardReady && Callbacks.ClipboardSync);
        SetWindowTextW(Control(detail::ChoiceNoteId),
            ClipboardReady ? L"共享文本需由对方在本次会话授权。" : L"剪贴板当前不可用。");
        SetWindowTextW(Control(detail::ClipboardSyncId), ClipboardSync ? L"关闭自动同步" : L"自动同步文本");
    }

    auto SessionWindow::State::OpenDialog(const std::function<void()>& Callback)
        -> void
    {
        if (!Callback || !CanControl())
        {
            return;
        }
        const auto Revision = SessionRevision;
        Release();
        if (Revision != SessionRevision || !CanControl())
        {
            return;
        }
        DismissPanel(false);
        LocalDialog = true;

        struct ResetFlag
        {
            bool& Flag;

            ~ResetFlag()
            {
                Flag = false;
            }
        } Reset{LocalDialog};

        Callback();
    }

    auto SessionWindow::State::OpenSessionOptions(unsigned Id, std::uint64_t Revision)
        -> void
    {
        if (!CanControl() || !PanelOpen || ToolPane || Revision != SessionRevision)
        {
            return;
        }
        if (Id == detail::DisplayOptionsId && Page == detail::PanelPage::Displays)
        {
            const unsigned ActiveId = ActiveEmbeddedDisplay ? ActiveEmbeddedDisplay : Display;
            const auto ActiveDispIt = std::ranges::find(Displays, ActiveId, &DisplayMode::Id);
            const bool ViewingExtendVirtual =
                ActiveDispIt != Displays.end() && ActiveDispIt->IsVirtual && !ActiveDispIt->Primary;
            const auto ExtendVirtualCount = std::ranges::count_if(Displays,
                [](const DisplayMode& D) { return D.IsVirtual && !D.Primary; });
            if (ViewingExtendVirtual && Callbacks.RemoveExtendedDisplay)
            {
                DismissPanel();
                Callbacks.RemoveExtendedDisplay(ActiveId);
            }
            else if (!ViewingExtendVirtual && ExtendVirtualCount < 9 &&
                Displays.size() < MaxSessionDisplays && Callbacks.CreateExtendedDisplay)
            {
                DismissPanel();
                Callbacks.CreateExtendedDisplay();
            }
            else if (Callbacks.OpenDisplays)
            {
                ToolRequested = true;
                Callbacks.OpenDisplays();
            }
        }
    }

    auto SessionWindow::State::RequestClose()
        -> void
    {
        if (Closing)
        {
            return;
        }
        Closing = true;
        Release();
        DismissPanel(false);
        UpdateCaptionText();
        if (Callbacks.Closed)
        {
            Callbacks.Closed();
        }
    }

    auto SessionWindow::State::Command(unsigned Id)
        -> void
    {
        if (Id >= detail::CaptionMinId && Id <= detail::CaptionCloseId && IntegratedFrame && !Fullscreen)
        {
            RunCaptionButton(detail::CaptionHits[Id - detail::CaptionMinId]);
            return;
        }
        if (!SessionActive())
        {
            return;
        }
        if (Id == detail::SessionMenuId)
        {
            if (PanelOpen)
            {
                DismissPanel();
            }
            else
            {
                ShowPanel(detail::PanelPage::Menu);
            }
            return;
        }
        if (Id == detail::RetryId && CanRetry && Callbacks.Retry)
        {
            Release();
            Callbacks.Retry();
            return;
        }
        if (Id >= detail::FirstTabId && Id < detail::NewDisplayId)
        {
            const auto Index = Id - detail::FirstTabId;
            if (Index < Displays.size())
            {
                ChooseDisplay(Displays[Index].Id);
            }
            return;
        }
        if (Id == detail::NewDisplayId && CanControl())
        {
            // 顶栏「主显示器」右侧 + 号：直接一键新建并行扩展虚拟桌面。
            if (Callbacks.CreateExtendedDisplay)
            {
                DismissPanel();
                Callbacks.CreateExtendedDisplay();
            }
            else if (Callbacks.OpenDisplays)
            {
                ShowPanel(detail::PanelPage::Displays);
                PostMessageW(Window, detail::OpenSessionOptionsMessage, detail::DisplayOptionsId,
                    static_cast<LPARAM>(SessionRevision));
            }
            return;
        }
        if (!PanelOpen)
        {
            return;
        }
        StopSubmenuHover();
        switch (Id)
        {
        case detail::FullscreenId:
            ToggleFullscreen();
            return;
        case detail::DisconnectId:
            RequestClose();
            return;
        case detail::DetailsId:
            ShowPanel(detail::PanelPage::Connection);
            return;
        case detail::PanelBackId:
            if (Page == detail::PanelPage::ScreenSizes)
            {
                ShowPanel(detail::PanelPage::Displays);
            }
            else if (Page == detail::PanelPage::Clipboard)
            {
                ShowPanel(detail::PanelPage::Tools);
            }
            else if (Page == detail::PanelPage::Touch)
            {
                ShowPanel(detail::PanelPage::Peripherals);
            }
            else
            {
                ShowPanel(detail::PanelPage::Menu);
            }
            return;
        case detail::ReportModeId:
            if (ReportVisible() && Callbacks.Details)
            {
                ConnectionDetails = !ConnectionDetails;
                SetWindowTextW(Control(detail::ReportModeId), ConnectionDetails ? L"实时概览" : L"诊断日志");
                LayoutPanel();
                UpdateReport(true);
                if (ConnectionDetails)
                {
                    FocusLocal(Report);
                }
            }
            return;
        default:
            break;
        }
        if (!CanControl())
        {
            return;
        }
        switch (Id)
        {
        case detail::QualityId:
            ShowPanel(detail::PanelPage::Presets);
            break;
        case detail::DisplayId:
            ShowPanel(detail::PanelPage::Displays);
            break;
        case detail::DisplayOptionsId:
            // 设置视图会接管焦点并隐藏该按钮，延迟至点击结束后再打开。
            PostMessageW(Window, detail::OpenSessionOptionsMessage, Id, static_cast<LPARAM>(SessionRevision));
            break;
        case detail::CustomBitrateId:
            if (Page == detail::PanelPage::Presets && Callbacks.QuickQuality)
            {
                ShowLeafPanel(detail::PanelPage::CustomBitrate);
            }
            break;
        case detail::SwitchDisplayId:
            if (Page == detail::PanelPage::Displays && !Displays.empty() && Callbacks.SelectDisplay)
            {
                ShowLeafPanel(detail::PanelPage::ChooseDisplay);
            }
            break;
        case detail::FollowRateId:
            if (Page == detail::PanelPage::Presets && Callbacks.QuickQuality)
            {
                DismissPanel();
                if (CanControl())
                {
                    Callbacks.QuickQuality(0u, std::nullopt);
                }
            }
            break;
        case detail::DisplayApplyId:
            if (Page == detail::PanelPage::Displays && Callbacks.SelectDisplay)
            {
                const auto List = Control(detail::DisplayListId);
                const auto Selected = SendMessageW(List, LB_GETCURSEL, 0, 0);
                if (Selected == LB_ERR)
                {
                    break;
                }
                const auto Mode = static_cast<unsigned>(SendMessageW(List, LB_GETITEMDATA, Selected, 0));
                ChooseDisplay(Mode);
            }
            break;
        case detail::SourceSizeId:
        case detail::LocalSizeId:
            if (Callbacks.ScreenResolution && IsWindowEnabled(Control(Id)))
            {
                const auto Size = Id == detail::SourceSizeId ? ScreenSize{} : LocalScreenSize();
                DismissPanel();
                if (CanControl())
                {
                    Callbacks.ScreenResolution(Size);
                }
            }
            break;
        case detail::MoreScalesId:
            if (Page == detail::PanelPage::Displays && ScaleCount() > detail::InlineScales)
            {
                ShowPanel(detail::PanelPage::MoreScales);
            }
            break;
        case detail::ScreenSizesId:
            if (ModeOptions && !ModeOptions->Sizes.empty())
            {
                ShowPanel(detail::PanelPage::ScreenSizes);
            }
            break;
        case detail::DetachId:
            HandleDetachDisplayCommand();
            break;
        case detail::WindowId:
            ShowPanel(detail::PanelPage::Window);
            break;
        case detail::AudioId:
            ShowPanel(detail::PanelPage::Audio);
            break;
        case detail::SecurityId:
            ShowPanel(detail::PanelPage::Security);
            break;
        case detail::PeripheralsId:
            ShowPanel(detail::PanelPage::Peripherals);
            break;
        case detail::MuteId:
            if (AudioShared && Callbacks.MuteAudio)
            {
                Callbacks.MuteAudio(!AudioMuted);
            }
            break;
        case detail::VoiceMicId:
            if (Callbacks.ToggleVoiceMic)
            {
                DismissPanel();
                Callbacks.ToggleVoiceMic(!VoiceUplinkActive);
            }
            break;
        case detail::ViewOnlyId:
            Release();
            ViewOnly = !ViewOnly;
            DismissPanel();
            break;
        case detail::PrivacyBlankId:
            if (Callbacks.PrivacyBlank)
            {
                DismissPanel();
                Callbacks.PrivacyBlank(!PrivacyBlank);
            }
            break;
        case detail::ScreenshotId:
            if (Callbacks.Screenshot)
            {
                DismissPanel();
                Callbacks.Screenshot();
            }
            break;
        case detail::RecordId:
            if (Callbacks.ToggleRecording)
            {
                DismissPanel();
                Callbacks.ToggleRecording();
            }
            break;
        case detail::TrueColorId:
            if (Callbacks.TrueColor)
            {
                DismissPanel();
                Callbacks.TrueColor(!TrueColor);
            }
            break;
        case detail::FullFpsId:
            if (Callbacks.StreamPerformance)
            {
                FullFps = !FullFps;
                FullBitrate = false;
                UpdatePanelButtons();
                if (SubPanel)
                {
                    InvalidateRect(SubPanel, nullptr, FALSE);
                }
                Callbacks.StreamPerformance(FullFps, false);
            }
            break;
        case detail::FitId:
            DismissPanel();
            if (IsZoomed(Window))
            {
                ShowWindow(Window, SW_RESTORE);
            }
            InitialFitPending = true;
            {
                const auto [ActiveW, ActiveH] = ActiveVideoSize();
                InitialSourceWidth = ActiveW;
                InitialSourceHeight = ActiveH;
            }
            FitInitialWindow();
            break;
        case detail::MaximizeId:
            DismissPanel();
            RunCaptionButton(HTMAXBUTTON);
            break;
        case detail::ToolsId:
            ShowPanel(detail::PanelPage::Tools);
            break;
        case detail::ClipboardId:
            ShowPanel(detail::PanelPage::Clipboard);
            break;
        case detail::ClipboardSendId:
        case detail::ClipboardReadId:
            if (ClipboardReady && Callbacks.Clipboard)
            {
                Callbacks.Clipboard(Id == detail::ClipboardReadId);
            }
            break;
        case detail::ClipboardSyncId:
            if (ClipboardReady && Callbacks.ClipboardSync)
            {
                Callbacks.ClipboardSync(!ClipboardSync);
            }
            break;
        case detail::FilesId:
            if (FilesAvailable)
            {
                OpenDialog(Callbacks.Files);
            }
            break;
        case detail::TouchId:
            if (Callbacks.Input)
            {
                ShowPanel(detail::PanelPage::Touch);
            }
            break;
        case detail::TouchDirectId:
        case detail::TouchpadId:
            if (Id == detail::TouchDirectId || RelativePointer)
            {
                Release();
                Trackpad = Id == detail::TouchpadId;
                DismissPanel();
                if (SurfaceFocused())
                {
                    SetPointerMode(!Trackpad);
                }
            }
            break;
        default:
            HandleIndexedPanelCommand(Id);
            break;
        }
    }
} // namespace lr::windows
