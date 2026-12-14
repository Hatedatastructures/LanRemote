#include "PhoneWire.hpp"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace lr::phone::detail
{
    namespace
    {
        constexpr wchar_t PhoneWindowClass[] = L"LanRemote.PhoneControlWindow";
        constexpr wchar_t PhoneStageClass[] = L"LanRemote.PhoneControlStage";

        constexpr int BarHeight = 40;
        constexpr int NavHeight = 36;
        constexpr UINT MsgSyncState = WM_APP + 10;
        constexpr UINT MsgForceClose = WM_APP + 11;

        constexpr int IdBtnPower = 1001;
        constexpr int IdBtnBack = 1002;
        constexpr int IdBtnHome = 1003;
        constexpr int IdBtnRecents = 1004;
        constexpr int IdBtnVolUp = 1005;
        constexpr int IdBtnVolDown = 1006;
        constexpr int IdBtnPaste = 1007;

        // Standard Android KeyEvent keycodes
        constexpr std::uint16_t AndroidKeyHome = 3;
        constexpr std::uint16_t AndroidKeyBack = 4;
        constexpr std::uint16_t AndroidKeyVolUp = 24;
        constexpr std::uint16_t AndroidKeyVolDown = 25;
        constexpr std::uint16_t AndroidKeyDel = 67;
        constexpr std::uint16_t AndroidKeyEnter = 66;
        constexpr std::uint16_t AndroidKeySpace = 62;
        constexpr std::uint16_t AndroidKeyTab = 61;
        constexpr std::uint16_t AndroidKeyEsc = 111;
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

        auto UpdateState(std::wstring Status, unsigned VideoWidth, unsigned VideoHeight,
            bool ScreenOff, bool CanScreenOff)
            -> void
        {
            {
                std::scoped_lock Lock(StateMtx_);
                PendingStatus_ = std::move(Status);
                PendingW_ = VideoWidth;
                PendingH_ = VideoHeight;
                PendingScreenOff_ = ScreenOff;
                PendingCanScreenOff_ = CanScreenOff;
            }
            if (HWND W = Window_.load(std::memory_order_acquire))
            {
                PostMessageW(W, MsgSyncState, 0, 0);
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
                Wc.hInstance = GetModuleHandleW(nullptr);
                Wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
                Wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
                Wc.lpfnWndProc = &PhoneWindow::MainProc;
                Wc.lpszClassName = PhoneWindowClass;
                RegisterClassExW(&Wc);

                WNDCLASSEXW Sc{};
                Sc.cbSize = sizeof(Sc);
                Sc.hInstance = GetModuleHandleW(nullptr);
                Sc.hCursor = LoadCursorW(nullptr, IDC_HAND);
                Sc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
                Sc.lpfnWndProc = &PhoneWindow::StageProc;
                Sc.lpszClassName = PhoneStageClass;
                RegisterClassExW(&Sc);
            });
        }

        auto RunUiThread(std::mutex& ReadyMtx, std::condition_variable& ReadyCv, bool& Ready)
            -> void
        {
            RegisterClasses();
            Font_ = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            const DWORD Style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
            RECT InitRc{0, 0, 420, 820};
            AdjustWindowRectEx(&InitRc, Style, FALSE, 0);
            HWND Wnd = CreateWindowExW(0, PhoneWindowClass, Title_.c_str(), Style,
                CW_USEDEFAULT, CW_USEDEFAULT, InitRc.right - InitRc.left, InitRc.bottom - InitRc.top,
                nullptr, nullptr, GetModuleHandleW(nullptr), this);
            if (Wnd)
            {
                const BOOL DarkAttr = DarkTheme_ ? TRUE : FALSE;
                (void)DwmSetWindowAttribute(Wnd, 20, &DarkAttr, sizeof(DarkAttr));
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
            while (GetMessageW(&Msg, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&Msg);
                DispatchMessageW(&Msg);
            }
            Window_.store(nullptr, std::memory_order_release);
            RenderHwnd_.store(nullptr, std::memory_order_release);
            if (Font_)
            {
                DeleteObject(Font_);
                Font_ = nullptr;
            }
            if (!ClosedNotified_.exchange(true) && Callbacks_.OnClosed)
            {
                Callbacks_.OnClosed();
            }
        }

        auto CreateChildControls(HWND Parent)
            -> void
        {
            const HINSTANCE Inst = GetModuleHandleW(nullptr);
            StatusLabel_ = CreateWindowExW(0, L"STATIC", L"正在连接手机…",
                WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS,
                10, 6, 260, 28, Parent, nullptr, Inst, nullptr);
            BtnPower_ = CreateWindowExW(0, L"BUTTON", L"息屏控制",
                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                280, 6, 110, 28, Parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdBtnPower)), Inst, nullptr);

            Stage_ = CreateWindowExW(0, PhoneStageClass, nullptr,
                WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                0, BarHeight, 420, 740, Parent, nullptr, Inst, this);
            RenderHwnd_.store(Stage_, std::memory_order_release);

            const auto MakeNav = [&](int Id, const wchar_t* Label) -> HWND
            {
                HWND B = CreateWindowExW(0, L"BUTTON", Label, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                    0, 0, 56, 28, Parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(Id)), Inst, nullptr);
                if (Font_) SendMessageW(B, WM_SETFONT, reinterpret_cast<WPARAM>(Font_), FALSE);
                return B;
            };
            NavButtons_[0] = MakeNav(IdBtnBack, L"返回");
            NavButtons_[1] = MakeNav(IdBtnHome, L"主页");
            NavButtons_[2] = MakeNav(IdBtnRecents, L"多任务");
            NavButtons_[3] = MakeNav(IdBtnVolDown, L"音-");
            NavButtons_[4] = MakeNav(IdBtnVolUp, L"音+");
            NavButtons_[5] = MakeNav(IdBtnPaste, L"粘贴");

            if (Font_)
            {
                SendMessageW(StatusLabel_, WM_SETFONT, reinterpret_cast<WPARAM>(Font_), FALSE);
                SendMessageW(BtnPower_, WM_SETFONT, reinterpret_cast<WPARAM>(Font_), FALSE);
            }
            Layout(Parent);
        }

        auto PassThroughRendererInput()
            -> void
        {
            if (!Stage_)
            {
                return;
            }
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

        auto Layout(HWND Parent)
            -> void
        {
            RECT Rc{};
            GetClientRect(Parent, &Rc);
            const int W = std::max(260, static_cast<int>(Rc.right));
            const int H = std::max(240, static_cast<int>(Rc.bottom));
            const int PowerW = 92;
            MoveWindow(StatusLabel_, 10, 6, std::max(80, W - PowerW - 24), BarHeight - 12, TRUE);
            MoveWindow(BtnPower_, W - PowerW - 8, 6, PowerW, BarHeight - 12, TRUE);

            const int StageH = std::max(120, H - BarHeight - NavHeight);
            MoveWindow(Stage_, 0, BarHeight, W, StageH, TRUE);

            const int Count = static_cast<int>(NavButtons_.size());
            const int Gap = 6;
            const int BtnW = std::max(40, (W - Gap * (Count + 1)) / Count);
            const int Top = BarHeight + StageH + 4;
            for (int i = 0; i < Count; ++i)
            {
                MoveWindow(NavButtons_[i], Gap + i * (BtnW + Gap), Top, BtnW, NavHeight - 8, TRUE);
            }
            if (Callbacks_.OnExpose)
            {
                Callbacks_.OnExpose();
            }
            PassThroughRendererInput();
        }

        auto FitAspectForVideo(HWND Parent, unsigned VideoW, unsigned VideoH)
            -> void
        {
            if (VideoW < 64 || VideoH < 64)
            {
                return;
            }
            const bool Landscape = VideoW > VideoH;
            if (FittedOnce_ && LastLandscape_ == Landscape)
            {
                return;
            }
            FittedOnce_ = true;
            LastLandscape_ = Landscape;
            RECT Work{};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &Work, 0);
            const int MaxH = std::max(480, static_cast<int>((Work.bottom - Work.top) * 0.84));
            const int MaxW = std::max(420, static_cast<int>((Work.right - Work.left) * 0.82));
            int TargetStageH = Landscape ? std::min(560, MaxH - BarHeight - NavHeight)
                                         : std::min(780, MaxH - BarHeight - NavHeight);
            int TargetStageW = static_cast<int>(std::round(
                static_cast<double>(TargetStageH) * static_cast<double>(VideoW) / static_cast<double>(VideoH)));
            if (TargetStageW > MaxW)
            {
                TargetStageW = MaxW;
                TargetStageH = static_cast<int>(std::round(
                    static_cast<double>(TargetStageW) * static_cast<double>(VideoH) / static_cast<double>(VideoW)));
            }
            TargetStageW = std::max(340, TargetStageW);
            TargetStageH = std::max(280, TargetStageH);
            RECT Frame{0, 0, TargetStageW, TargetStageH + BarHeight + NavHeight};
            AdjustWindowRectEx(&Frame, static_cast<DWORD>(GetWindowLongPtrW(Parent, GWL_STYLE)), FALSE, 0);
            SetWindowPos(Parent, nullptr, 0, 0, Frame.right - Frame.left, Frame.bottom - Frame.top,
                SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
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
            if (VideoW_ >= 64 && VideoH_ >= 64)
            {
                const double VideoAspect = static_cast<double>(VideoW_) / static_cast<double>(VideoH_);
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
            if (!Self)
            {
                return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            }
            switch (Msg)
            {
            case WM_PARENTNOTIFY:
                if (LOWORD(WParam) == WM_CREATE && LParam != 0)
                {
                    EnableWindow(reinterpret_cast<HWND>(LParam), FALSE);
                }
                return 0;
            case WM_LBUTTONDOWN:
                SetFocus(GetParent(Hwnd));
                SetCapture(Hwnd);
                Self->PointerDown_ = true;
                if (Self->Callbacks_.OnTouch)
                {
                    const auto [Nx, Ny] = Self->MapStagePoint(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                    Self->Callbacks_.OnTouch(0 /* ACTION_DOWN */, Nx, Ny);
                }
                return 0;
            case WM_MOUSEMOVE:
                if (Self->PointerDown_ && Self->Callbacks_.OnTouch)
                {
                    const auto [Nx, Ny] = Self->MapStagePoint(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                    Self->Callbacks_.OnTouch(2 /* ACTION_MOVE */, Nx, Ny);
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
                        Self->Callbacks_.OnTouch(1 /* ACTION_UP */, Nx, Ny);
                    }
                }
                return 0;
            case WM_RBUTTONUP:
                if (Self->Callbacks_.OnKey)
                {
                    Self->Callbacks_.OnKey(AndroidKeyBack, 2, 0);
                }
                return 0;
            case WM_MOUSEWHEEL:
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
                if (Self->Callbacks_.OnExpose)
                {
                    Self->Callbacks_.OnExpose();
                }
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
            if (!Self)
            {
                return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            }
            switch (Msg)
            {
            case WM_CREATE:
                Self->CreateChildControls(Hwnd);
                SetTimer(Hwnd, 1, 250, nullptr);
                return 0;
            case WM_TIMER:
                if (WParam == 1)
                {
                    Self->PassThroughRendererInput();
                }
                return 0;
            case WM_SIZE:
                Self->Layout(Hwnd);
                return 0;
            case MsgSyncState:
            {
                std::wstring Status;
                unsigned W = 0;
                unsigned H = 0;
                bool Off = false;
                bool CanOff = false;
                {
                    std::scoped_lock Lock(Self->StateMtx_);
                    Status = Self->PendingStatus_;
                    W = Self->PendingW_;
                    H = Self->PendingH_;
                    Off = Self->PendingScreenOff_;
                    CanOff = Self->PendingCanScreenOff_;
                }
                Self->VideoW_ = W;
                Self->VideoH_ = H;
                Self->ScreenOff_ = Off;
                SetWindowTextW(Self->StatusLabel_, Status.c_str());
                SetWindowTextW(Self->BtnPower_, Off ? L"点亮手机" : L"息屏控制");
                EnableWindow(Self->BtnPower_, CanOff ? TRUE : FALSE);
                Self->FitAspectForVideo(Hwnd, W, H);
                Self->PassThroughRendererInput();
                return 0;
            }
            case MsgForceClose:
                DestroyWindow(Hwnd);
                return 0;
            case WM_COMMAND:
                switch (LOWORD(WParam))
                {
                case IdBtnPower:
                    if (Self->Callbacks_.OnTogglePower)
                    {
                        Self->Callbacks_.OnTogglePower(Self->ScreenOff_);
                    }
                    break;
                case IdBtnBack:
                    if (Self->Callbacks_.OnKey) Self->Callbacks_.OnKey(AndroidKeyBack, 2, 0);
                    break;
                case IdBtnHome:
                    if (Self->Callbacks_.OnKey) Self->Callbacks_.OnKey(AndroidKeyHome, 2, 0);
                    break;
                case IdBtnRecents:
                    if (Self->Callbacks_.OnKey) Self->Callbacks_.OnKey(AndroidKeyAppSwitch, 2, 0);
                    break;
                case IdBtnVolUp:
                    if (Self->Callbacks_.OnKey) Self->Callbacks_.OnKey(AndroidKeyVolUp, 2, 0);
                    break;
                case IdBtnVolDown:
                    if (Self->Callbacks_.OnKey) Self->Callbacks_.OnKey(AndroidKeyVolDown, 2, 0);
                    break;
                case IdBtnPaste:
                    if (Self->Callbacks_.OnPasteText)
                    {
                        if (auto Text = ReadClipboardUtf8(Hwnd); !Text.empty())
                        {
                            Self->Callbacks_.OnPasteText(std::move(Text));
                        }
                    }
                    break;
                default:
                    break;
                }
                SetFocus(Hwnd);
                return 0;
            case WM_KEYDOWN:
                if ((GetKeyState(VK_CONTROL) & 0x8000) && WParam == 'V')
                {
                    if (Self->Callbacks_.OnPasteText)
                    {
                        if (auto Text = ReadClipboardUtf8(Hwnd); !Text.empty())
                        {
                            Self->Callbacks_.OnPasteText(std::move(Text));
                        }
                    }
                    return 0;
                }
                if (const auto Ak = MapVirtualKeyToAndroid(WParam); Ak != 0 && Self->Callbacks_.OnKey)
                {
                    const std::uint8_t Meta = (GetKeyState(VK_SHIFT) & 0x8000) ? 1u : 0u;
                    Self->Callbacks_.OnKey(Ak, 0 /* ACTION_DOWN */, Meta);
                    return 0;
                }
                break;
            case WM_KEYUP:
                if (const auto Ak = MapVirtualKeyToAndroid(WParam); Ak != 0 && Self->Callbacks_.OnKey)
                {
                    const std::uint8_t Meta = (GetKeyState(VK_SHIFT) & 0x8000) ? 1u : 0u;
                    Self->Callbacks_.OnKey(Ak, 1 /* ACTION_UP */, Meta);
                    return 0;
                }
                break;
            case WM_CLOSE:
                DestroyWindow(Hwnd);
                return 0;
            case WM_DESTROY:
                KillTimer(Hwnd, 1);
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

        HWND StatusLabel_ = nullptr;
        HWND BtnPower_ = nullptr;
        HWND Stage_ = nullptr;
        std::array<HWND, 6> NavButtons_{};
        HFONT Font_ = nullptr;

        std::mutex StateMtx_;
        std::wstring PendingStatus_;
        unsigned PendingW_ = 0;
        unsigned PendingH_ = 0;
        bool PendingScreenOff_ = false;
        bool PendingCanScreenOff_ = false;

        unsigned VideoW_ = 0;
        unsigned VideoH_ = 0;
        bool ScreenOff_ = false;
        bool PointerDown_ = false;
        bool FittedOnce_ = false;
        bool LastLandscape_ = false;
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

    auto UpdatePhoneWindowState(const std::shared_ptr<PhoneWindow>& Win, std::wstring Status,
        unsigned VideoWidth, unsigned VideoHeight, bool ScreenOff, bool CanScreenOff)
        -> void
    {
        if (Win)
        {
            Win->UpdateState(std::move(Status), VideoWidth, VideoHeight, ScreenOff, CanScreenOff);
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
