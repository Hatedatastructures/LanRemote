#include <LanRemote/Platform/Windows/Detail/Desktop/SessionState.hpp>

#include <windows.h>
#include <imm.h>
#include <shellapi.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace lr::windows
{
    auto SessionWindow::State::SessionActive() const
        -> bool
    {
        const HWND Active = GetActiveWindow();
        return Window && !Closing && !LocalDialog && IsWindowEnabled(Window) && !IsIconic(Window) &&
            (Active == Window || IsMenuPopup(Active) || IsToolPopup(Active));
    }

    auto SessionWindow::State::CanControl() const
        -> bool
    {
        return Ready && !CanRetry && SessionActive();
    }

    auto SessionWindow::State::VideoInputAllowed() const
        -> bool
    {
        return !ViewOnly && !InputPaused && !PanelOpen && !ExternalPanelOpen && !MovingWindow &&
            CanControl() && Surface;
    }

    auto SessionWindow::State::SurfaceFocused() const
        -> bool
    {
        return VideoInputAllowed() && GetFocus() == Surface;
    }

    auto SessionWindow::State::Emit(Input Event)
        -> void
    {
        InputTouched = true;
        if (ActiveEmbeddedDisplay != 0 && Callbacks.InputForDisplay)
        {
            Callbacks.InputForDisplay(Event, ActiveEmbeddedDisplay);
        }
        else if (Callbacks.Input)
        {
            Callbacks.Input(Event);
        }
    }

    auto SessionWindow::State::SetPointerMode(bool TouchInput)
        -> void
    {
        if (LastInputTouch != TouchInput)
        {
            LastInputTouch = TouchInput;
            POINT Cursor{};
            if (GetCursorPos(&Cursor) && WindowFromPoint(Cursor) == Surface)
            {
                SetCursor(TouchInput ? nullptr : ResolveRemoteCursor());
            }
        }
        // PC 桌面鼠标控制使用零延迟本机硬件指针，隐藏被控端画面中的延迟重影指针；
        // 仅在移动端触控板模式或游戏相对鼠标锁定时才启用被控端光标显示。
        const bool Visible = (TouchInput && Trackpad) || GameMouseLocked;
        if (Ready && Visible != CaptureCursorVisible)
        {
            CaptureCursorVisible = Visible;
            Emit({InputKind::CaptureCursor, static_cast<std::uint16_t>(Visible)});
        }
    }

    auto SessionWindow::State::ResolveRemoteCursor() const
        -> HCURSOR
    {
        if (RemoteCursor == CursorShapeId::Hidden)
        {
            return nullptr;
        }
        WORD ResourceId = 32512; // IDC_ARROW
        switch (RemoteCursor)
        {
        case CursorShapeId::IBeam:
            ResourceId = 32513; // IDC_IBEAM
            break;
        case CursorShapeId::Wait:
            ResourceId = 32514; // IDC_WAIT
            break;
        case CursorShapeId::Cross:
            ResourceId = 32515; // IDC_CROSS
            break;
        case CursorShapeId::SizeNwSe:
            ResourceId = 32642; // IDC_SIZENWSE
            break;
        case CursorShapeId::SizeNeSw:
            ResourceId = 32643; // IDC_SIZENESW
            break;
        case CursorShapeId::SizeWe:
            ResourceId = 32644; // IDC_SIZEWE
            break;
        case CursorShapeId::SizeNs:
            ResourceId = 32645; // IDC_SIZENS
            break;
        case CursorShapeId::SizeAll:
            ResourceId = 32646; // IDC_SIZEALL
            break;
        case CursorShapeId::No:
            ResourceId = 32648; // IDC_NO
            break;
        case CursorShapeId::Hand:
            ResourceId = 32649; // IDC_HAND
            break;
        case CursorShapeId::AppStarting:
            ResourceId = 32650; // IDC_APPSTARTING
            break;
        case CursorShapeId::Help:
            ResourceId = 32651; // IDC_HELP
            break;
        case CursorShapeId::UpArrow:
            ResourceId = 32516; // IDC_UPARROW
            break;
        default:
            ResourceId = 32512; // IDC_ARROW
            break;
        }
        return LoadCursorW(nullptr, MAKEINTRESOURCEW(ResourceId));
    }

    auto SessionWindow::State::ApplyRemoteCursor(CursorShapeId Shape)
        -> void
    {
        if (RemoteCursor == Shape)
        {
            return;
        }
        RemoteCursor = Shape;
        if (!Surface || PanelOpen || ExternalPanelOpen || LastInputTouch || GameMouseLocked)
        {
            return;
        }
        POINT Cursor{};
        if (GetCursorPos(&Cursor))
        {
            const HWND Under = WindowFromPoint(Cursor);
            if (Under == Surface || (Under && GetParent(Under) == Surface))
            {
                SetCursor(ResolveRemoteCursor());
            }
        }
    }

    auto SessionWindow::State::SetGameMouseLock(bool Locked)
        -> void
    {
        if (Locked && (!Surface || !VideoInputAllowed()))
        {
            Locked = false;
        }
        if (GameMouseLocked == Locked)
        {
            return;
        }
        GameMouseLocked = Locked;
        if (Locked)
        {
            if (!RawMouseRegistered && Surface)
            {
                RAWINPUTDEVICE Device{};
                Device.usUsagePage = 0x01;
                Device.usUsage = 0x02;
                Device.dwFlags = 0;
                Device.hwndTarget = Surface;
                RawMouseRegistered = RegisterRawInputDevices(&Device, 1, sizeof(Device)) != FALSE;
            }
            RECT Clip{};
            if (Surface && GetClientRect(Surface, &Clip))
            {
                MapWindowPoints(Surface, nullptr, reinterpret_cast<LPPOINT>(&Clip), 2);
                ClipCursor(&Clip);
            }
            SetCursor(nullptr);
        }
        else
        {
            ClipCursor(nullptr);
            if (RawMouseRegistered && Surface)
            {
                RAWINPUTDEVICE Device{};
                Device.usUsagePage = 0x01;
                Device.usUsage = 0x02;
                Device.dwFlags = RIDEV_REMOVE;
                Device.hwndTarget = nullptr;
                RegisterRawInputDevices(&Device, 1, sizeof(Device));
                RawMouseRegistered = false;
            }
            if (Surface)
            {
                SetCursor(ResolveRemoteCursor());
            }
        }
        if (Ready)
        {
            const bool Visible = (LastInputTouch && Trackpad) || GameMouseLocked;
            if (Visible != CaptureCursorVisible)
            {
                CaptureCursorVisible = Visible;
                Emit({InputKind::CaptureCursor, static_cast<std::uint16_t>(Visible)});
            }
        }
    }

    auto SessionWindow::State::Release(bool NotifyPeer)
        -> void
    {
        SetGameMouseLock(false);
        const auto Epoch = ++InputEpoch;
        const bool HadInput = std::exchange(InputTouched, false) || PendingMove.has_value();
        PendingMove.reset();
        Touch.Reset();
        Captured.reset();
        PressedKeys.reset();
        PasteKeys.clear();
        if (NotifyPeer && Ready && HadInput && Callbacks.Input)
        {
            Callbacks.Input({InputKind::Release});
        }
        if (Epoch == InputEpoch && Captured.none() && Surface && GetCapture() == Surface)
        {
            ReleaseCapture();
        }
    }

    auto SessionWindow::State::FlushMove()
        -> void
    {
        if (MovePosted)
        {
            MovePosted = false;
        }
        auto Move = std::exchange(PendingMove, std::nullopt);
        if (Move && VideoInputAllowed())
        {
            LastMoveEmit = Clock::now();
            Emit(*Move);
        }
    }

    auto SessionWindow::State::ScheduleMove()
        -> void
    {
        if (MovePosted || !PendingMove)
        {
            return;
        }
        // 零定时器延迟合并：严禁使用 SetTimer(..., 3)（Windows 会向上对齐到 10~15.625ms 导致拖动发黏）；
        // 改用 PostMessageW 在当前消息循环下一拍立即冲刷，延迟 <0.5ms 且完整保留高频鼠标合并能力。
        MovePosted = PostMessageW(Window, detail::FlushMouseMessage, InputEpoch, 0) != 0;
        if (!MovePosted)
        {
            FlushMove();
        }
    }

    auto SessionWindow::State::OnMoveMessage(UINT_PTR Epoch)
        -> void
    {
        MovePosted = false;
        if (Epoch == InputEpoch)
        {
            FlushMove();
        }
        else
        {
            // 仅新消息可投递新的焦点/会话周期内的移动事件。
            ScheduleMove();
        }
    }

    auto SessionWindow::State::SendOrdered(Input Event)
        -> void
    {
        const auto Epoch = InputEpoch;
        FlushMove();
        if (Epoch == InputEpoch && VideoInputAllowed())
        {
            Emit(Event);
        }
    }

    auto SessionWindow::State::FocusLocal(HWND Target) const
        -> void
    {
        if (SessionActive() && Target && IsWindowVisible(Target) && IsWindowEnabled(Target))
        {
            SetFocus(Target);
        }
    }

    auto SessionWindow::State::FocusVideoOrRetry() const
        -> void
    {
        if (!PanelOpen && !ExternalPanelOpen)
        {
            FocusLocal(CanRetry ? (Callbacks.Retry ? Retry : MenuButton) : Surface);
        }
    }

    auto SessionWindow::State::Focusables() const
        -> std::vector<HWND>
    {
        std::vector<HWND> Order;
        const auto Add = [&](HWND Target)
        {
            if (IsWindowVisible(Target) && IsWindowEnabled(Target))
            {
                Order.push_back(Target);
            }
        };
        if (PanelOpen)
        {
            for (const auto Id : {detail::PanelBackId, detail::DisplayId, detail::QualityId,
                     detail::WindowId, detail::AudioId, detail::SecurityId, detail::PeripheralsId,
                     detail::ToolsId, detail::FitId, detail::MaximizeId, detail::MuteId, detail::VoiceMicId,
                     detail::ViewOnlyId, detail::PrivacyBlankId, detail::ScreenshotId, detail::RecordId,
                     detail::TrueColorId, detail::FullFpsId, detail::DetachId,
                     detail::SourceSizeId, detail::LocalSizeId,
                     detail::ScreenSizesId, detail::ModeListId, detail::FilesId, detail::ClipboardId,
                     detail::TouchId, detail::DetailsId, detail::TouchDirectId, detail::TouchpadId,
                     detail::DisplayListId, detail::DisplayApplyId, detail::ClipboardSendId,
                     detail::ClipboardReadId, detail::ClipboardSyncId, detail::ReportModeId,
                     detail::ReportId, detail::FirstQualityId, detail::FirstQualityId + 1,
                     detail::FirstQualityId + 2, detail::FirstQualityId + 3, detail::FollowRateId,
                     detail::DisplayOptionsId, detail::FullscreenId,
                     detail::DisconnectId})
            {
                Add(Control(Id));
            }
            Add(Control(detail::SwitchDisplayId));
            Add(Control(detail::CustomBitrateId));
            for (unsigned Index = static_cast<unsigned>(detail::FrameRates.size()); Index > 0; --Index)
            {
                Add(Control(detail::FirstRateId + Index - 1));
            }
            Add(Control(detail::BitrateSliderId));
            for (unsigned Id = detail::FirstBitrateId; Id <= detail::LastQualityId; ++Id)
            {
                Add(Control(Id));
            }
            Add(Control(detail::MoreScalesId));
            for (const auto Id : detail::ScaleIds)
            {
                Add(Control(Id));
            }
        }
        else
        {
            Add(MenuButton);
            for (const auto Tab : TabButtons)
            {
                Add(Tab);
            }
            Add(NewDisplay);
            Add(Retry);
            Add(Surface);
        }
        return Order;
    }

    auto SessionWindow::State::HandleDropFiles(HDROP Drop)
        -> void
    {
        if (Ready && Callbacks.DropFile)
        {
            const UINT Count = DragQueryFileW(Drop, 0xFFFFFFFFu, nullptr, 0);
            for (UINT Index = 0; Index < Count; ++Index)
            {
                const UINT Chars = DragQueryFileW(Drop, Index, nullptr, 0);
                if (!Chars)
                {
                    continue;
                }
                std::wstring Path(Chars, L'\0');
                if (DragQueryFileW(Drop, Index, Path.data(), Chars + 1))
                {
                    std::error_code Err;
                    if (std::filesystem::is_regular_file(Path, Err))
                    {
                        Callbacks.DropFile(std::filesystem::path(std::move(Path)));
                    }
                }
            }
        }
        DragFinish(Drop);
    }

    auto SessionWindow::State::DisableSurfaceIme(HWND Target)
        -> void
    {
        if (Target)
        {
            // 扫描码直接透传给被控端，禁用观看端本地输入法组合。
            ImmAssociateContextEx(Target, nullptr, 0);
        }
    }
} // namespace lr::windows
