#include "PhoneWire.hpp"
#include "PhoneMirror.hpp"

#include "PhoneChrome.hpp"

#include <windowsx.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace lr::phone::detail
{
    namespace
    {
        using Action = PhoneAction;

        constexpr wchar_t PhoneWindowClass[] = L"LanRemote.PhoneControlWindow";
        constexpr wchar_t PhoneStageClass[] = L"LanRemote.PhoneControlStage";

        constexpr int BaseTopBarH = PhoneChrome::Top;
        constexpr int BaseDockH = PhoneChrome::Dock;
        constexpr UINT MsgSyncState = WM_APP + 10;
        constexpr UINT MsgForceClose = WM_APP + 11;
        constexpr UINT MsgSyncApps = WM_APP + 12;
        constexpr UINT_PTR TimerInputPassThrough = 1;
        constexpr UINT_PTR TimerFlexResize = 2;
        constexpr UINT_PTR TimerMirrorResize = 3;

        constexpr std::uint16_t AndroidKeyHome = 3;
        constexpr std::uint16_t AndroidKeyBack = 4;
        constexpr std::uint16_t AndroidKeyVolUp = 24;
        constexpr std::uint16_t AndroidKeyVolDown = 25;
        constexpr std::uint16_t AndroidKeyDel = 67;
        constexpr std::uint16_t AndroidKeyEnter = 66;
        constexpr std::uint16_t AndroidKeySpace = 62;
        constexpr std::uint16_t AndroidKeyTab = 61;
        constexpr std::uint16_t AndroidKeyAppSwitch = 187;

        auto ReadClipboardUtf8(HWND Owner)
            -> std::string
        {
            if (!OpenClipboard(Owner))
            {
                return {};
            }
            std::string Result;
            if (HANDLE Data = GetClipboardData(CF_UNICODETEXT))
            {
                if (const auto* Wide = static_cast<const wchar_t*>(GlobalLock(Data)))
                {
                    const int Needed = WideCharToMultiByte(CP_UTF8, 0, Wide, -1, nullptr, 0, nullptr, nullptr);
                    if (Needed > 1)
                    {
                        Result.resize(static_cast<std::size_t>(Needed - 1));
                        WideCharToMultiByte(CP_UTF8, 0, Wide, -1, Result.data(), Needed, nullptr, nullptr);
                    }
                    GlobalUnlock(Data);
                }
            }
            CloseClipboard();
            return Result;
        }

        auto MapVirtualKeyToAndroid(WPARAM Vk)
            -> std::uint16_t
        {
            if (Vk >= '0' && Vk <= '9')
            {
                return static_cast<std::uint16_t>(7 + (Vk - '0'));
            }
            if (Vk >= 'A' && Vk <= 'Z')
            {
                return static_cast<std::uint16_t>(29 + (Vk - 'A'));
            }
            switch (Vk)
            {
            case VK_BACK: return AndroidKeyDel;
            case VK_RETURN: return AndroidKeyEnter;
            case VK_SPACE: return AndroidKeySpace;
            case VK_TAB: return AndroidKeyTab;
            case VK_ESCAPE: return AndroidKeyBack;
            case VK_UP: return 19;
            case VK_DOWN: return 20;
            case VK_LEFT: return 21;
            case VK_RIGHT: return 22;
            case VK_HOME: return AndroidKeyHome;
            default: return 0;
            }
        }

    } // namespace

    class PhoneWindow : public std::enable_shared_from_this<PhoneWindow>
    {
    public:
        PhoneWindow(std::wstring Title, bool DarkTheme, PhoneWindowCallbacks Callbacks)
            : Title_(std::move(Title)), DarkTheme_(DarkTheme), Callbacks_(std::move(Callbacks))
        {
        }

        ~PhoneWindow()
        {
            Close();
        }

        auto Start()
            -> void
        {
            std::mutex ReadyMtx;
            std::condition_variable ReadyCv;
            bool Ready = false;
            auto Self = shared_from_this();
            UiThread_ = std::thread([Self, &ReadyMtx, &ReadyCv, &Ready]
            {
                Self->RunUiThread(ReadyMtx, ReadyCv, Ready);
            });
            std::unique_lock Lock(ReadyMtx);
            ReadyCv.wait(Lock, [&] { return Ready; });
        }

        [[nodiscard]] auto RenderHwnd() const noexcept
            -> void*
        {
            return RenderHwnd_.load(std::memory_order_acquire);
        }

        auto UpdateState(PhoneTelemetry Telemetry)
            -> void
        {
            {
                std::scoped_lock Lock(StateMtx_);
                PendingTelemetry_ = std::move(Telemetry);
            }
            if (HWND W = Window_.load(std::memory_order_acquire))
            {
                PostMessageW(W, MsgSyncState, 0, 0);
            }
        }

        auto UpdateApps(std::vector<PhoneAppEntry> Apps)
            -> void
        {
            {
                std::scoped_lock Lock(StateMtx_);
                PendingApps_ = std::move(Apps);
            }
            if (HWND W = Window_.load(std::memory_order_acquire))
            {
                PostMessageW(W, MsgSyncApps, 0, 0);
            }
        }

        auto Close()
            -> void
        {
            if (HWND W = Window_.load(std::memory_order_acquire))
            {
                PostMessageW(W, MsgForceClose, 0, 0);
            }
            if (UiThread_.joinable() && UiThread_.get_id() != std::this_thread::get_id())
            {
                UiThread_.join();
            }
        }

    private:
        static auto RegisterClasses()
            -> void
        {
            static std::once_flag Once;
            std::call_once(Once, []
            {
                WNDCLASSEXW Wc{};
                Wc.cbSize = sizeof(Wc);
                Wc.style = CS_HREDRAW | CS_VREDRAW;
                Wc.hInstance = GetModuleHandleW(nullptr);
                Wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
                Wc.hbrBackground = nullptr;
                Wc.lpfnWndProc = &PhoneWindow::MainProc;
                Wc.lpszClassName = PhoneWindowClass;
                RegisterClassExW(&Wc);

                WNDCLASSEXW Sc{};
                Sc.cbSize = sizeof(Sc);
                Sc.hInstance = GetModuleHandleW(nullptr);
                Sc.hCursor = LoadCursorW(nullptr, IDC_HAND);
                Sc.hbrBackground = CreateSolidBrush(RGB(12, 14, 20));
                Sc.lpfnWndProc = &PhoneWindow::StageProc;
                Sc.lpszClassName = PhoneStageClass;
                RegisterClassExW(&Sc);
            });
        }

        auto ScalePx(int Base) const
            -> int
        {
            return MulDiv(Base, static_cast<int>(Dpi_), 96);
        }

        auto RunUiThread(std::mutex& ReadyMtx, std::condition_variable& ReadyCv, bool& Ready)
            -> void
        {
            (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            RegisterClasses();
            const DWORD Style = (WS_OVERLAPPEDWINDOW & ~WS_SYSMENU) | WS_CLIPCHILDREN;
            const std::wstring Caption = L"LanRemote 手机远控 · " + Title_;
            HWND Wnd = CreateWindowExW(0, PhoneWindowClass, Caption.c_str(), Style,
                CW_USEDEFAULT, CW_USEDEFAULT, 480, 860,
                nullptr, nullptr, GetModuleHandleW(nullptr), this);
            if (Wnd)
            {
                Chrome_.Invoke = [this, Wnd](Action Id) { Trigger(Wnd, Id); };
                AppDrawer_ = CreatePhoneAppDrawer(Wnd, DarkTheme_, [this](std::string Comp)
                {
                    if (Callbacks_.OnLaunchApp) Callbacks_.OnLaunchApp(std::move(Comp));
                });
                Window_.store(Wnd, std::memory_order_release);
                ShowWindow(Wnd, SW_SHOWNORMAL);
                UpdateWindow(Wnd);
            }
            {
                std::scoped_lock Lock(ReadyMtx);
                Ready = true;
            }
            ReadyCv.notify_all();

            MSG Msg{};
            while (Wnd && GetMessageW(&Msg, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&Msg);
                DispatchMessageW(&Msg);
            }
            AppDrawer_.reset();
            Window_.store(nullptr, std::memory_order_release);
            RenderHwnd_.store(nullptr, std::memory_order_release);
            CoUninitialize();
            if (!ClosedNotified_.exchange(true) && Callbacks_.OnClosed)
            {
                Callbacks_.OnClosed();
            }
        }

        auto PassThroughRendererInput()
            -> void
        {
            if (!Stage_) return;
            EnumChildWindows(
                Stage_,
                [](HWND Child, LPARAM) -> BOOL
                {
                    if (IsWindowEnabled(Child))
                    {
                        EnableWindow(Child, FALSE);
                    }
                    return TRUE;
                },
                0);
        }

        auto CreateStage(HWND Parent)
            -> void
        {
            Stage_ = CreateWindowExW(0, PhoneStageClass, nullptr,
                WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                0, ScalePx(BaseTopBarH), 480, 760, Parent, nullptr, GetModuleHandleW(nullptr), this);
            RenderHwnd_.store(Stage_, std::memory_order_release);
            Layout(Parent);
        }

        auto Layout(HWND Parent)
            -> void
        {
            RECT Rc{};
            GetClientRect(Parent, &Rc);
            const int W = std::max(1, static_cast<int>(Rc.right));
            const int H = std::max(1, static_cast<int>(Rc.bottom));
            const int TopH = ScalePx(BaseTopBarH);
            const int DockH = ScalePx(BaseDockH);
            const int StageH = std::max(120, H - TopH - DockH);
            if (Stage_)
            {
                MoveWindow(Stage_, 0, TopH, W, StageH, TRUE);
            }
            Chrome_.Layout(W, H);
            if (Callbacks_.OnExpose)
            {
                Callbacks_.OnExpose();
            }
            PassThroughRendererInput();
            InvalidateRect(Parent, nullptr, FALSE);
        }

        auto CurrentVirtualPresetSpec() const
            -> std::tuple<std::uint16_t, std::uint16_t, std::uint16_t>
        {
            if (VirtualPreset_ == 1) return {2160u, 1344u, 320u}; // 2K 横屏 (16:10 120fps)
            if (VirtualPreset_ == 2) return {1080u, 2160u, 380u}; // 1080p 竖屏
            return {1920u, 1080u, 280u};                          // 1080p 桌面横屏 (16:9 120fps)
        }

        auto ToggleAppDrawer()
            -> void
        {
            if (!AppDrawer_) return;
            if (IsPhoneAppDrawerVisible(AppDrawer_.get()))
            {
                HidePhoneAppDrawer(AppDrawer_.get());
                return;
            }
            if (Callbacks_.OnRequestApps)
            {
                Callbacks_.OnRequestApps();
            }
            const auto Anchor = Chrome_.Anchor();
            ShowPhoneAppDrawer(AppDrawer_.get(), Anchor.x, Anchor.y, Dpi_);
        }

        auto Trigger(HWND Hwnd, Action Id)
            -> void
        {
            switch (Id)
            {
            case Action::Control:
                HidePhoneAppDrawer(AppDrawer_.get());
                Chrome_.ToggleMenu(Quality_, FlexCustomSize_ ? -1 : VirtualPreset_);
                break;
            case Action::Close:
                PostMessageW(Hwnd, WM_CLOSE, 0, 0);
                break;
            case Action::Minimize:
                ShowWindow(Hwnd, SW_MINIMIZE);
                break;
            case Action::Maximize:
                ShowWindow(Hwnd, IsZoomed(Hwnd) ? SW_RESTORE : SW_MAXIMIZE);
                break;
            case Action::Virtual:
                HidePhoneAppDrawer(AppDrawer_.get());
                FlexCustomSize_ = false;
                LastDispatchedFlexW_ = 0;
                LastDispatchedFlexH_ = 0;
                KillTimer(Hwnd, TimerMirrorResize);
                if (Callbacks_.OnVirtualDisplay)
                {
                    if (Telemetry_.VirtualDisplayActive)
                    {
                        ApplyMirrorQuality(Hwnd, true);
                    }
                    else
                    {
                        const auto [W, H, Dpi] = CurrentVirtualPresetSpec();
                        Callbacks_.OnVirtualDisplay(W, H, Dpi, Telemetry_.TargetFpsSetting, 36000u);
                    }
                }
                break;
            case Action::Apps:
                ToggleAppDrawer();
                break;
            case Action::Dim:
                if (Telemetry_.CanDim && !Telemetry_.Dim && Callbacks_.OnToggleDim)
                {
                    // 手机端先设置临时亮度再点亮面板，避免先发亮屏命令造成闪亮。
                    Callbacks_.OnToggleDim(true);
                }
                break;
            case Action::Normal:
                if (Telemetry_.ScreenOff && Callbacks_.OnTogglePower)
                {
                    Callbacks_.OnTogglePower(true);
                }
                else if (Telemetry_.Dim && Callbacks_.OnToggleDim)
                {
                    Callbacks_.OnToggleDim(false);
                }
                break;
            case Action::Off:
                if (Telemetry_.CanScreenOff && !Telemetry_.ScreenOff && Callbacks_.OnTogglePower)
                {
                    Callbacks_.OnTogglePower(false);
                }
                break;
            case Action::Audio:
                Telemetry_.AudioEnabled = !Telemetry_.AudioEnabled;
                if (Callbacks_.OnToggleAudio) Callbacks_.OnToggleAudio(Telemetry_.AudioEnabled);
                InvalidateRect(Hwnd, nullptr, FALSE);
                break;
            case Action::Landscape:
            case Action::Wide:
            case Action::Portrait:
                if (Telemetry_.VirtualDisplayActive && Callbacks_.OnVirtualDisplay)
                {
                    VirtualPreset_ = Id == Action::Wide ? 1 : Id == Action::Portrait ? 2 : 0;
                    FlexCustomSize_ = false;
                    LastDispatchedFlexW_ = 0;
                    LastDispatchedFlexH_ = 0;
                    AllowVirtualAutoFit_ = true;
                    FittedOnce_ = false;
                    const auto [W, H, Dpi] = CurrentVirtualPresetSpec();
                    Callbacks_.OnVirtualDisplay(W, H, Dpi, Telemetry_.TargetFpsSetting, 36000u);
                }
                break;
            case Action::Auto:
            case Action::Native:
            case Action::High:
                if (!Telemetry_.VirtualDisplayActive)
                {
                    Quality_ = Id == Action::Auto ? MirrorQuality::Automatic :
                        Id == Action::Native ? MirrorQuality::Native : MirrorQuality::HighFps;
                    ApplyMirrorQuality(Hwnd, Id == Action::Native);
                }
                break;
            case Action::Fps60:
            case Action::Fps90:
            case Action::Fps120:
            case Action::Fps144:
            {
                const std::uint8_t NextFps = Id == Action::Fps60 ? 60 : Id == Action::Fps90 ? 90 :
                    Id == Action::Fps120 ? 120 : 144;
                Telemetry_.TargetFpsSetting = NextFps;
                if (Telemetry_.VirtualDisplayActive && Callbacks_.OnVirtualDisplay)
                {
                    std::uint16_t W = 1920u;
                    std::uint16_t H = 1080u;
                    std::uint16_t Dpi = 280u;
                    if (Telemetry_.VideoWidth >= 480 && Telemetry_.VideoHeight >= 480)
                    {
                        W = static_cast<std::uint16_t>(std::clamp<unsigned>(Telemetry_.VideoWidth, 480u, 2880u) & ~7u);
                        H = static_cast<std::uint16_t>(std::clamp<unsigned>(Telemetry_.VideoHeight, 480u, 2880u) & ~7u);
                        const int ShortSide = std::min<int>(W, H);
                        Dpi = static_cast<std::uint16_t>(
                            std::clamp(static_cast<int>(std::lround(ShortSide * 0.27)), 220, 420));
                    }
                    else
                    {
                        std::tie(W, H, Dpi) = CurrentVirtualPresetSpec();
                    }
                    Callbacks_.OnVirtualDisplay(W, H, Dpi, NextFps, 36000u);
                }
                else if (Callbacks_.OnStreamConfig)
                {
                    ApplyMirrorQuality(Hwnd, true);
                }
                InvalidateRect(Hwnd, nullptr, FALSE);
                break;
            }
            case Action::Back:
                if (Callbacks_.OnKey) Callbacks_.OnKey(AndroidKeyBack, 2, 0);
                break;
            case Action::Home:
                if (Telemetry_.VirtualDisplayActive)
                {
                    // 独立虚拟屏下按「主页」直接弹出应用启动器，避免无副屏桌面的黑屏困惑
                    ToggleAppDrawer();
                }
                else if (Callbacks_.OnKey)
                {
                    Callbacks_.OnKey(AndroidKeyHome, 2, 0);
                }
                break;
            case Action::Recents:
                if (Callbacks_.OnKey) Callbacks_.OnKey(AndroidKeyAppSwitch, 2, 0);
                break;
            case Action::Down:
                if (Callbacks_.OnKey) Callbacks_.OnKey(AndroidKeyVolDown, 2, 0);
                break;
            case Action::Up:
                if (Callbacks_.OnKey) Callbacks_.OnKey(AndroidKeyVolUp, 2, 0);
                break;
            case Action::Paste:
                if (Callbacks_.OnPasteText)
                {
                    if (auto Text = ReadClipboardUtf8(Hwnd); !Text.empty())
                    {
                        Callbacks_.OnPasteText(std::move(Text));
                    }
                }
                break;
            case Action::Refresh:
                if (Callbacks_.OnRequestKeyframe) Callbacks_.OnRequestKeyframe();
                break;
            default:
                break;
            }
        }

        auto ComputeChromeOverhead() const
            -> std::pair<int, int>
        {
            return {0, ScalePx(BaseTopBarH) + ScalePx(BaseDockH)};
        }

        auto DispatchFlexResize(HWND Hwnd)
            -> void
        {
            if (!Stage_ || !Telemetry_.VirtualDisplayActive || !Telemetry_.Connected ||
                !Callbacks_.OnResizeVirtualDisplay || IsIconic(Hwnd))
            {
                return;
            }
            RECT Rc{};
            GetClientRect(Stage_, &Rc);
            const int RawW = static_cast<int>(Rc.right - Rc.left);
            const int RawH = static_cast<int>(Rc.bottom - Rc.top);
            if (RawW < 240 || RawH < 240) return;

            const auto Align8 = [](int Val) -> std::uint16_t
            {
                const int Clamped = std::clamp(Val, 480, 2880);
                return static_cast<std::uint16_t>((Clamped + 4) & ~7);
            };
            const std::uint16_t TargetW = Align8(RawW);
            const std::uint16_t TargetH = Align8(RawH);
            if ((std::abs(static_cast<int>(TargetW) - static_cast<int>(Telemetry_.VideoWidth)) < 16 &&
                 std::abs(static_cast<int>(TargetH) - static_cast<int>(Telemetry_.VideoHeight)) < 16) ||
                (TargetW == LastDispatchedFlexW_ && TargetH == LastDispatchedFlexH_))
            {
                return;
            }
            LastDispatchedFlexW_ = TargetW;
            LastDispatchedFlexH_ = TargetH;
            FlexCustomSize_ = true;
            const int ShortSide = std::min<int>(TargetW, TargetH);
            const auto TargetDpi = static_cast<std::uint16_t>(
                std::clamp(static_cast<int>(std::lround(ShortSide * 0.27)), 220, 420));
            AllowVirtualAutoFit_ = false;
            Callbacks_.OnResizeVirtualDisplay(TargetW, TargetH, TargetDpi);
            InvalidateRect(Hwnd, nullptr, FALSE);
        }

        auto ApplyMirrorQuality(HWND Parent, bool Force)
            -> void
        {
            if (!Stage_ || !Callbacks_.OnStreamConfig || !Telemetry_.Connected || IsIconic(Parent))
            {
                return;
            }
            RECT StageRect{};
            GetClientRect(Stage_, &StageRect);
            const auto Edge = static_cast<unsigned>(std::max(StageRect.right, StageRect.bottom));
            const auto Limit = MirrorLimit(Quality_, Edge, Telemetry_.MirrorSourceEdge, MirrorLimit_);
            if (Force || Limit != MirrorLimit_)
            {
                MirrorLimit_ = Limit;
                Callbacks_.OnStreamConfig(Limit, Telemetry_.TargetFpsSetting, Limit == 1920 ? 28000u : 36000u);
            }
        }

        auto FitAspectForVideo(HWND Parent, unsigned VideoW, unsigned VideoH)
            -> void
        {
            if (VideoW < 64 || VideoH < 64 || IsZoomed(Parent) || IsIconic(Parent)) return;
            if (Telemetry_.VirtualDisplayActive != LastFittedVirtual_)
            {
                LastFittedVirtual_ = Telemetry_.VirtualDisplayActive;
                FittedOnce_ = false;
                AllowVirtualAutoFit_ = true;
            }
            // flex-display (scrcpy v4/v5.1): 虚拟屏下窗口尺寸完全归用户掌控，除首次进入或点击预设外绝不反弹回固定比例！
            if (Telemetry_.VirtualDisplayActive && !AllowVirtualAutoFit_)
            {
                return;
            }
            const double Aspect = static_cast<double>(VideoW) / static_cast<double>(VideoH);
            if (FittedOnce_ && std::abs(Aspect - LastFittedAspect_) < 0.015) return;
            FittedOnce_ = true;
            LastFittedAspect_ = Aspect;
            AllowVirtualAutoFit_ = false;

            MONITORINFO Mi{sizeof(Mi)};
            RECT Work{};
            if (HMONITOR Mon = MonitorFromWindow(Parent, MONITOR_DEFAULTTONEAREST);
                Mon && GetMonitorInfoW(Mon, &Mi))
            {
                Work = Mi.rcWork;
            }
            else
            {
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &Work, 0);
            }

            const auto [ExtraW, ExtraH] = ComputeChromeOverhead();
            const int WorkW = std::max(480, static_cast<int>(Work.right - Work.left));
            const int WorkH = std::max(480, static_cast<int>(Work.bottom - Work.top));
            const int MaxStageW = std::max(260, static_cast<int>(WorkW * 0.86) - ExtraW);
            const int MaxStageH = std::max(260, static_cast<int>(WorkH * 0.86) - ExtraH);

            const bool Landscape = VideoW > VideoH;
            int TargetStageH = Landscape
                ? std::min(ScalePx(660), MaxStageH)
                : std::min(ScalePx(840), MaxStageH);
            int TargetStageW = static_cast<int>(std::lround(static_cast<double>(TargetStageH) * Aspect));
            if (TargetStageW > MaxStageW)
            {
                TargetStageW = MaxStageW;
                TargetStageH = static_cast<int>(std::lround(static_cast<double>(TargetStageW) / Aspect));
            }
            // 窄屏竖屏手机按真实画面比例等比放大到刚好容纳底部导航栏，彻底消除左右黑边！
            const int MinClientW = ScalePx(340);
            if (TargetStageW < MinClientW)
            {
                const int ScaledH = static_cast<int>(std::lround(static_cast<double>(MinClientW) / Aspect));
                if (ScaledH <= MaxStageH)
                {
                    TargetStageW = MinClientW;
                    TargetStageH = ScaledH;
                }
            }

            const int NewW = TargetStageW + ExtraW;
            const int NewH = TargetStageH + ExtraH;
            RECT Cur{};
            GetWindowRect(Parent, &Cur);
            const int CenterX = (Cur.left + Cur.right) / 2;
            const int CenterY = (Cur.top + Cur.bottom) / 2;
            int NewX = CenterX - NewW / 2;
            int NewY = CenterY - NewH / 2;
            NewX = std::clamp(NewX, static_cast<int>(Work.left), std::max<int>(Work.left, Work.right - NewW));
            NewY = std::clamp(NewY, static_cast<int>(Work.top), std::max<int>(Work.top, Work.bottom - NewH));
            SuppressFlexResize_ = true;
            SetWindowPos(Parent, nullptr, NewX, NewY, NewW, NewH, SWP_NOZORDER | SWP_NOACTIVATE);
            SuppressFlexResize_ = false;
        }

        auto SnapSizingRect(WPARAM Edge, RECT* Rc) const
            -> void
        {
            if (!Rc || Telemetry_.VideoWidth < 64 || Telemetry_.VideoHeight < 64) return;
            const double Aspect = static_cast<double>(Telemetry_.VideoWidth) / static_cast<double>(Telemetry_.VideoHeight);
            const auto [ExtraW, ExtraH] = ComputeChromeOverhead();
            const int MinStageW = ScalePx(280);
            const int MinStageH = ScalePx(220);

            int StageW = std::max(MinStageW, static_cast<int>(Rc->right - Rc->left) - ExtraW);
            int StageH = std::max(MinStageH, static_cast<int>(Rc->bottom - Rc->top) - ExtraH);
            const bool WidthDriven = Edge == WMSZ_LEFT || Edge == WMSZ_RIGHT;
            if (WidthDriven)
            {
                StageH = std::max(MinStageH, static_cast<int>(std::lround(static_cast<double>(StageW) / Aspect)));
            }
            else
            {
                StageW = std::max(MinStageW, static_cast<int>(std::lround(static_cast<double>(StageH) * Aspect)));
                if (StageW == MinStageW)
                {
                    StageH = std::max(MinStageH, static_cast<int>(std::lround(static_cast<double>(StageW) / Aspect)));
                }
            }
            const int TotalW = StageW + ExtraW;
            const int TotalH = StageH + ExtraH;
            if (Edge == WMSZ_LEFT || Edge == WMSZ_TOPLEFT || Edge == WMSZ_BOTTOMLEFT)
            {
                Rc->left = Rc->right - TotalW;
            }
            else
            {
                Rc->right = Rc->left + TotalW;
            }
            if (Edge == WMSZ_TOP || Edge == WMSZ_TOPLEFT || Edge == WMSZ_TOPRIGHT)
            {
                Rc->top = Rc->bottom - TotalH;
            }
            else
            {
                Rc->bottom = Rc->top + TotalH;
            }
        }

        auto MapStagePoint(int ClientX, int ClientY) const
            -> std::pair<std::uint16_t, std::uint16_t>
        {
            RECT Rc{};
            GetClientRect(Stage_, &Rc);
            const double StageW = std::max(1.0, static_cast<double>(Rc.right));
            const double StageH = std::max(1.0, static_cast<double>(Rc.bottom));
            double VideoL = 0.0;
            double VideoT = 0.0;
            double VideoW = StageW;
            double VideoH = StageH;
            if (Telemetry_.VideoWidth >= 64 && Telemetry_.VideoHeight >= 64)
            {
                const double VideoAspect =
                    static_cast<double>(Telemetry_.VideoWidth) / static_cast<double>(Telemetry_.VideoHeight);
                const double StageAspect = StageW / StageH;
                if (StageAspect > VideoAspect)
                {
                    VideoW = StageH * VideoAspect;
                    VideoL = (StageW - VideoW) * 0.5;
                }
                else
                {
                    VideoH = StageW / VideoAspect;
                    VideoT = (StageH - VideoH) * 0.5;
                }
            }
            const double Nx = std::clamp((ClientX - VideoL) / std::max(1.0, VideoW), 0.0, 1.0);
            const double Ny = std::clamp((ClientY - VideoT) / std::max(1.0, VideoH), 0.0, 1.0);
            return {static_cast<std::uint16_t>(std::lround(Nx * 65535.0)),
                static_cast<std::uint16_t>(std::lround(Ny * 65535.0))};
        }

        static LRESULT CALLBACK StageProc(HWND Hwnd, UINT Msg, WPARAM WParam, LPARAM LParam)
        {
            auto* Self = reinterpret_cast<PhoneWindow*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
            if (Msg == WM_NCCREATE)
            {
                auto* Cs = reinterpret_cast<CREATESTRUCTW*>(LParam);
                SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Cs->lpCreateParams));
                return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            }
            if (!Self) return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            switch (Msg)
            {
            case WM_NCHITTEST:
            {
                const auto Hit = Self->Chrome_.FrameHit({GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)});
                return Hit == HTCLIENT ? HTCLIENT : HTTRANSPARENT;
            }
            case WM_RBUTTONDOWN:
            case WM_MBUTTONDOWN:
                if (Self->Chrome_.Visible())
                {
                    Self->Chrome_.Hide();
                    Self->SkipButtonUp_ = Msg == WM_RBUTTONDOWN ? WM_RBUTTONUP : WM_MBUTTONUP;
                    return 0;
                }
                Self->SkipButtonUp_ = 0;
                break;
            case WM_PARENTNOTIFY:
                if (LOWORD(WParam) == WM_CREATE && LParam != 0)
                {
                    EnableWindow(reinterpret_cast<HWND>(LParam), FALSE);
                }
                return 0;
            case WM_LBUTTONDOWN:
                if (Self->Chrome_.Visible())
                {
                    Self->Chrome_.Hide();
                    return 0;
                }
                SetFocus(GetParent(Hwnd));
                SetCapture(Hwnd);
                Self->PointerDown_ = true;
                if (Self->Callbacks_.OnTouch)
                {
                    const auto [Nx, Ny] = Self->MapStagePoint(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                    Self->Callbacks_.OnTouch(0, Nx, Ny);
                }
                return 0;
            case WM_MOUSEMOVE:
                if (Self->PointerDown_ && Self->Callbacks_.OnTouch)
                {
                    const auto [Nx, Ny] = Self->MapStagePoint(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                    Self->Callbacks_.OnTouch(2, Nx, Ny);
                }
                return 0;
            case WM_LBUTTONUP:
                if (Self->PointerDown_)
                {
                    Self->PointerDown_ = false;
                    ReleaseCapture();
                    if (Self->Callbacks_.OnTouch)
                    {
                        const auto [Nx, Ny] = Self->MapStagePoint(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                        Self->Callbacks_.OnTouch(1, Nx, Ny);
                    }
                }
                return 0;
            case WM_RBUTTONUP:
            case WM_MBUTTONUP:
                if (std::exchange(Self->SkipButtonUp_, 0u) != Msg && Self->Callbacks_.OnKey)
                {
                    Self->Callbacks_.OnKey(Msg == WM_RBUTTONUP ? AndroidKeyBack : AndroidKeyHome, 2, 0);
                }
                return 0;
            case WM_MOUSEWHEEL:
                if (Self->Chrome_.Visible()) return 0;
                if (Self->Callbacks_.OnScroll)
                {
                    POINT Pt{GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
                    ScreenToClient(Hwnd, &Pt);
                    const auto [Nx, Ny] = Self->MapStagePoint(Pt.x, Pt.y);
                    Self->Callbacks_.OnScroll(Nx, Ny, static_cast<std::int16_t>(GET_WHEEL_DELTA_WPARAM(WParam)));
                }
                return 0;
            case WM_PAINT:
            {
                PAINTSTRUCT Ps{};
                BeginPaint(Hwnd, &Ps);
                EndPaint(Hwnd, &Ps);
                if (Self->Callbacks_.OnExpose) Self->Callbacks_.OnExpose();
                return 0;
            }
            default:
                break;
            }
            return DefWindowProcW(Hwnd, Msg, WParam, LParam);
        }

        static LRESULT CALLBACK MainProc(HWND Hwnd, UINT Msg, WPARAM WParam, LPARAM LParam)
        {
            auto* Self = reinterpret_cast<PhoneWindow*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
            if (Msg == WM_NCCREATE)
            {
                auto* Cs = reinterpret_cast<CREATESTRUCTW*>(LParam);
                SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Cs->lpCreateParams));
                return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            }
            if (!Self) return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            switch (Msg)
            {
            case WM_COMMAND:
                if (LParam || HIWORD(WParam)) break;
                if (LOWORD(WParam) == static_cast<WORD>(Action::Control))
                {
                    Self->Trigger(Hwnd, Action::Control);
                    return Self->Chrome_.Visible();
                }
                return Self->Chrome_.MenuCommand(static_cast<Action>(LOWORD(WParam)));
            case WM_NCCALCSIZE:
            {
                auto* Area = WParam ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(LParam)->rgrc[0]
                                    : reinterpret_cast<RECT*>(LParam);
                MONITORINFO Monitor{sizeof(Monitor)};
                RECT Work{};
                if (IsZoomed(Hwnd) && GetMonitorInfoW(MonitorFromRect(Area, MONITOR_DEFAULTTONEAREST), &Monitor)
                    && IntersectRect(&Work, Area, &Monitor.rcWork))
                {
                    *Area = Work;
                }
                return 0;
            }
            case WM_NCHITTEST:
                return Self->Chrome_.FrameHit({GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)});
            case WM_ACTIVATE:
                if (LOWORD(WParam) == WA_INACTIVE) Self->Chrome_.Hide();
                break;
            case WM_NCLBUTTONDOWN:
            case WM_CANCELMODE:
                Self->Chrome_.Hide();
                break;
            case WM_SETTINGCHANGE:
            case WM_THEMECHANGED:
                Self->Chrome_.Configure(Hwnd, Self->Dpi_);
                Self->Layout(Hwnd);
                break;
            case WM_CREATE:
                Self->Dpi_ = GetDpiForWindow(Hwnd);
                Self->Chrome_.Configure(Hwnd, Self->Dpi_);
                Self->CreateStage(Hwnd);
                SetTimer(Hwnd, TimerInputPassThrough, 250, nullptr);
                return 0;
            case WM_DPICHANGED:
            {
                Self->Dpi_ = HIWORD(WParam);
                Self->Chrome_.Configure(Hwnd, Self->Dpi_);
                if (const auto* Suggested = reinterpret_cast<const RECT*>(LParam))
                {
                    Self->SuppressFlexResize_ = true;
                    SetWindowPos(Hwnd, nullptr, Suggested->left, Suggested->top,
                        Suggested->right - Suggested->left, Suggested->bottom - Suggested->top,
                        SWP_NOZORDER | SWP_NOACTIVATE);
                    Self->SuppressFlexResize_ = false;
                }
                Self->Layout(Hwnd);
                return 0;
            }
            case WM_TIMER:
                if (WParam == TimerInputPassThrough) Self->PassThroughRendererInput();
                else if (WParam == TimerMirrorResize)
                {
                    KillTimer(Hwnd, TimerMirrorResize);
                    if (!Self->Telemetry_.VirtualDisplayActive && !Self->InSizeMove_)
                    {
                        Self->ApplyMirrorQuality(Hwnd, false);
                    }
                }
                else if (WParam == TimerFlexResize)
                {
                    KillTimer(Hwnd, TimerFlexResize);
                    Self->DispatchFlexResize(Hwnd);
                }
                return 0;
            case WM_ENTERSIZEMOVE:
                Self->InSizeMove_ = true;
                KillTimer(Hwnd, TimerMirrorResize);
                KillTimer(Hwnd, TimerFlexResize);
                return 0;
            case WM_EXITSIZEMOVE:
                Self->InSizeMove_ = false;
                KillTimer(Hwnd, TimerFlexResize);
                if (Self->Telemetry_.VirtualDisplayActive && Self->Telemetry_.Connected)
                {
                    Self->DispatchFlexResize(Hwnd);
                }
                else if (Self->Quality_ == MirrorQuality::Automatic && Self->Telemetry_.MirrorSourceEdge)
                {
                    SetTimer(Hwnd, TimerMirrorResize, 350, nullptr);
                }
                return 0;
            case WM_SIZING:
                if (!Self->Telemetry_.VirtualDisplayActive)
                {
                    Self->SnapSizingRect(WParam, reinterpret_cast<RECT*>(LParam));
                    return TRUE;
                }
                return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            case WM_GETMINMAXINFO:
            {
                if (auto* Mmi = reinterpret_cast<MINMAXINFO*>(LParam))
                {
                    Mmi->ptMinTrackSize.x = Self->ScalePx(350);
                    Mmi->ptMinTrackSize.y = Self->ScalePx(320);
                }
                return 0;
            }
            case WM_SIZE:
                Self->Chrome_.Hide();
                if (WParam == SIZE_MINIMIZED) return 0;
                Self->Layout(Hwnd);
                if (WParam != SIZE_MINIMIZED && !Self->InSizeMove_ && !Self->SuppressFlexResize_ &&
                    Self->Telemetry_.VirtualDisplayActive && Self->Telemetry_.Connected)
                {
                    SetTimer(Hwnd, TimerFlexResize, 220, nullptr);
                }
                else if (WParam != SIZE_MINIMIZED && !Self->InSizeMove_ && !Self->Telemetry_.VirtualDisplayActive &&
                    Self->Telemetry_.MirrorSourceEdge && Self->Quality_ == MirrorQuality::Automatic)
                {
                    SetTimer(Hwnd, TimerMirrorResize, 350, nullptr);
                }
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
            {
                PAINTSTRUCT Ps{};
                Self->Chrome_.Paint(BeginPaint(Hwnd, &Ps));
                EndPaint(Hwnd, &Ps);
                return 0;
            }
            case WM_PRINTCLIENT:
                Self->Chrome_.Paint(reinterpret_cast<HDC>(WParam));
                return 0;
            case WM_MOUSEMOVE:
            {
                if (!Self->TrackingMouse_)
                {
                    TRACKMOUSEEVENT Tme{sizeof(Tme), TME_LEAVE, Hwnd, 0};
                    TrackMouseEvent(&Tme);
                    Self->TrackingMouse_ = true;
                }
                const auto Hit = Self->Chrome_.Hit(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                if (Hit != Self->Chrome_.Hover)
                {
                    Self->Chrome_.Hover = Hit;
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                SetCursor(LoadCursorW(nullptr, Hit != Action::None ? IDC_HAND : IDC_ARROW));
                return 0;
            }
            case WM_CAPTURECHANGED:
                Self->Chrome_.Press = Action::None;
                InvalidateRect(Hwnd, nullptr, FALSE);
                return 0;
            case WM_MOUSELEAVE:
                Self->TrackingMouse_ = false;
                if (Self->Chrome_.Hover != Action::None || Self->Chrome_.Press != Action::None)
                {
                    Self->Chrome_.Hover = Action::None;
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_LBUTTONDOWN:
            {
                const auto Hit = Self->Chrome_.Hit(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                if (Hit != Action::None)
                {
                    if (Hit != Action::Control) Self->Chrome_.Hide();
                    Self->Chrome_.Press = Hit;
                    SetCapture(Hwnd);
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                return 0;
            }
            case WM_LBUTTONUP:
            {
                if (Self->Chrome_.Press != Action::None)
                {
                    const auto Target = Self->Chrome_.Press;
                    Self->Chrome_.Press = Action::None;
                    ReleaseCapture();
                    const auto Hit = Self->Chrome_.Hit(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                    InvalidateRect(Hwnd, nullptr, FALSE);
                    if (Hit == Target)
                    {
                        Self->Trigger(Hwnd, Target);
                    }
                }
                return 0;
            }
            case MsgSyncState:
            {
                PhoneTelemetry Next;
                {
                    std::scoped_lock Lock(Self->StateMtx_);
                    Next = Self->PendingTelemetry_;
                }
                if (!Next.MirrorSourceEdge)
                {
                    Self->MirrorLimit_ = 0;
                }
                if (!Self->Telemetry_.MirrorSourceEdge && Next.MirrorSourceEdge && !Next.VirtualDisplayActive)
                {
                    const auto Edge = std::max(Next.VideoWidth, Next.VideoHeight);
                    if (Edge == 2048 && Next.MirrorSourceEdge > 2160)
                    {
                        Self->MirrorLimit_ = 2160;
                    }
                    else if ((Edge == 1920 || Edge == 2160) && Next.MirrorSourceEdge > Edge + 7)
                    {
                        Self->MirrorLimit_ = static_cast<std::uint16_t>(Edge);
                    }
                }
                if (Next.MirrorSourceEdge && !Next.VirtualDisplayActive &&
                    (!Self->Telemetry_.MirrorSourceEdge || Self->Telemetry_.VirtualDisplayActive))
                {
                    SetTimer(Hwnd, TimerMirrorResize, 350, nullptr);
                }
                Self->Telemetry_ = std::move(Next);
                Self->Chrome_.Update();
                Self->FitAspectForVideo(Hwnd, Self->Telemetry_.VideoWidth, Self->Telemetry_.VideoHeight);
                Self->PassThroughRendererInput();
                InvalidateRect(Hwnd, nullptr, FALSE);
                return 0;
            }
            case MsgSyncApps:
            {
                std::vector<PhoneAppEntry> Apps;
                {
                    std::scoped_lock Lock(Self->StateMtx_);
                    Apps = std::move(Self->PendingApps_);
                }
                SetPhoneAppDrawerItems(Self->AppDrawer_.get(), Apps);
                return 0;
            }
            case MsgForceClose:
                DestroyWindow(Hwnd);
                return 0;
            case WM_KEYDOWN:
                if (Self->Chrome_.MenuKey(WParam))
                {
                    Self->MenuKeyUp_ = WParam;
                    return 0;
                }
                if ((GetKeyState(VK_CONTROL) & 0x8000) && WParam == 'V')
                {
                    Self->Trigger(Hwnd, Action::Paste);
                    return 0;
                }
                if (const auto Ak = MapVirtualKeyToAndroid(WParam); Ak != 0 && Self->Callbacks_.OnKey)
                {
                    const std::uint8_t Meta = (GetKeyState(VK_SHIFT) & 0x8000) ? 1u : 0u;
                    Self->Callbacks_.OnKey(Ak, 0, Meta);
                    return 0;
                }
                break;
            case WM_KEYUP:
                if (Self->MenuKeyUp_ == WParam)
                {
                    Self->MenuKeyUp_ = 0;
                    return 0;
                }
                if (const auto Ak = MapVirtualKeyToAndroid(WParam); Ak != 0 && Self->Callbacks_.OnKey)
                {
                    const std::uint8_t Meta = (GetKeyState(VK_SHIFT) & 0x8000) ? 1u : 0u;
                    Self->Callbacks_.OnKey(Ak, 1, Meta);
                    return 0;
                }
                break;
            case WM_CLOSE:
                DestroyWindow(Hwnd);
                return 0;
            case WM_DESTROY:
                KillTimer(Hwnd, TimerInputPassThrough);
                KillTimer(Hwnd, TimerMirrorResize);
                KillTimer(Hwnd, TimerFlexResize);
                PostQuitMessage(0);
                return 0;
            default:
                break;
            }
            return DefWindowProcW(Hwnd, Msg, WParam, LParam);
        }

        std::wstring Title_;
        bool DarkTheme_ = false;
        PhoneWindowCallbacks Callbacks_;
        std::thread UiThread_;
        std::atomic<HWND> Window_{nullptr};
        std::atomic<HWND> RenderHwnd_{nullptr};
        std::atomic_bool ClosedNotified_{false};

        UINT Dpi_ = 96;
        HWND Stage_ = nullptr;
        std::mutex StateMtx_;
        PhoneTelemetry PendingTelemetry_;
        PhoneTelemetry Telemetry_;
        std::vector<PhoneAppEntry> PendingApps_;
        std::shared_ptr<PhoneAppDrawer> AppDrawer_;
        MirrorQuality Quality_ = MirrorQuality::Automatic;
        std::uint16_t MirrorLimit_ = 0;
        std::uint8_t VirtualPreset_ = 0;
        PhoneChrome Chrome_{Telemetry_, Title_, DarkTheme_};
        WPARAM MenuKeyUp_ = 0;
        UINT SkipButtonUp_ = 0;
        bool TrackingMouse_ = false;
        bool PointerDown_ = false;
        bool FittedOnce_ = false;
        double LastFittedAspect_ = 0.0;
        bool LastFittedVirtual_ = false;
        bool AllowVirtualAutoFit_ = false;
        bool FlexCustomSize_ = false;
        std::uint16_t LastDispatchedFlexW_ = 0;
        std::uint16_t LastDispatchedFlexH_ = 0;
        bool InSizeMove_ = false;
        bool SuppressFlexResize_ = false;
    };

    auto CreatePhoneWindow(std::wstring Title, bool DarkTheme, PhoneWindowCallbacks Callbacks)
        -> std::shared_ptr<PhoneWindow>
    {
        auto Win = std::make_shared<PhoneWindow>(std::move(Title), DarkTheme, std::move(Callbacks));
        Win->Start();
        return Win;
    }

    auto PhoneWindowRenderHwnd(const std::shared_ptr<PhoneWindow>& Win)
        -> void*
    {
        return Win ? Win->RenderHwnd() : nullptr;
    }

    auto UpdatePhoneWindowState(const std::shared_ptr<PhoneWindow>& Win, PhoneTelemetry Telemetry)
        -> void
    {
        if (Win)
        {
            Win->UpdateState(std::move(Telemetry));
        }
    }

    auto UpdatePhoneAppList(const std::shared_ptr<PhoneWindow>& Win, std::vector<PhoneAppEntry> Apps)
        -> void
    {
        if (Win)
        {
            Win->UpdateApps(std::move(Apps));
        }
    }

    auto ClosePhoneWindow(const std::shared_ptr<PhoneWindow>& Win)
        -> void
    {
        if (Win)
        {
            Win->Close();
        }
    }
} // namespace lr::phone::detail
