#include "PhoneWire.hpp"
#include "PhoneMirror.hpp"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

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
        using Microsoft::WRL::ComPtr;

        constexpr wchar_t PhoneWindowClass[] = L"LanRemote.PhoneControlWindow";
        constexpr wchar_t PhoneStageClass[] = L"LanRemote.PhoneControlStage";

        constexpr int BaseTopBarH = 44;
        constexpr int BaseDockH = 46;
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

        enum class PillId
        {
            None = 0,
            VirtualToggle,
            AppLauncher,
            QualityMode,
            FpsMode,
            AudioToggle,
            PowerToggle,
            DimToggle,
            NavBack,
            NavHome,
            NavRecents,
            NavVolDown,
            NavVolUp,
            NavPaste,
            NavRefresh,
        };

        struct PillItem
        {
            PillId Id = PillId::None;
            D2D1_RECT_F Rect{};
            std::wstring Label;
            bool Accent = false;
            bool Emerald = false;
            bool Enabled = true;
            bool Muted = false;
        };

        struct ThemePalette
        {
            COLORREF CaptionRgb;
            D2D1_COLOR_F ChromeBg;
            D2D1_COLOR_F Divider;
            D2D1_COLOR_F PillBg;
            D2D1_COLOR_F PillHover;
            D2D1_COLOR_F PillPress;
            D2D1_COLOR_F PillBorder;
            D2D1_COLOR_F TextPrimary;
            D2D1_COLOR_F TextSecondary;
            D2D1_COLOR_F AccentBg;
            D2D1_COLOR_F AccentHover;
            D2D1_COLOR_F EmeraldBg;
            D2D1_COLOR_F EmeraldHover;
            D2D1_COLOR_F DotEmerald;
            D2D1_COLOR_F DotSky;
            D2D1_COLOR_F DotAmber;
            D2D1_COLOR_F ChipBg;
        };

        auto MakePalette(bool Dark)
            -> ThemePalette
        {
            if (Dark)
            {
                return {
                    RGB(22, 25, 34),
                    D2D1::ColorF(0x161922),
                    D2D1::ColorF(0x2A3040),
                    D2D1::ColorF(0x212634),
                    D2D1::ColorF(0x2D3447),
                    D2D1::ColorF(0x363F56),
                    D2D1::ColorF(0x353D52),
                    D2D1::ColorF(0xF3F5F9),
                    D2D1::ColorF(0x9BA6BC),
                    D2D1::ColorF(0x2563EB),
                    D2D1::ColorF(0x3B82F6),
                    D2D1::ColorF(0x059669),
                    D2D1::ColorF(0x10B981),
                    D2D1::ColorF(0x10B981),
                    D2D1::ColorF(0x38BDF8),
                    D2D1::ColorF(0xF59E0B),
                    D2D1::ColorF(0x1E2330),
                };
            }
            return {
                RGB(246, 248, 252),
                D2D1::ColorF(0xF6F8FC),
                D2D1::ColorF(0xE2E7F0),
                D2D1::ColorF(0xFFFFFF),
                D2D1::ColorF(0xEEF2F9),
                D2D1::ColorF(0xE2E8F4),
                D2D1::ColorF(0xD8E0EC),
                D2D1::ColorF(0x111827),
                D2D1::ColorF(0x526075),
                D2D1::ColorF(0x0067C0),
                D2D1::ColorF(0x1A78CF),
                D2D1::ColorF(0x0F7B58),
                D2D1::ColorF(0x15946B),
                D2D1::ColorF(0x10B981),
                D2D1::ColorF(0x0284C7),
                D2D1::ColorF(0xD97706),
                D2D1::ColorF(0xEBEEF5),
            };
        }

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

        auto FormatFixed1(double Val)
            -> std::wstring
        {
            wchar_t Buf[32]{};
            std::swprintf(Buf, std::size(Buf), L"%.1f", Val);
            return Buf;
        }

        auto PtInRectF(const D2D1_RECT_F& Rc, float X, float Y)
            -> bool
        {
            return X >= Rc.left && X <= Rc.right && Y >= Rc.top && Y <= Rc.bottom;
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
            D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, D2dFactory_.GetAddressOf());
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(DwriteFactory_.GetAddressOf()));

            const DWORD Style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
            RECT InitRc{0, 0, 480, 860};
            AdjustWindowRectEx(&InitRc, Style, FALSE, 0);
            HWND Wnd = CreateWindowExW(0, PhoneWindowClass, Title_.c_str(), Style,
                CW_USEDEFAULT, CW_USEDEFAULT, InitRc.right - InitRc.left, InitRc.bottom - InitRc.top,
                nullptr, nullptr, GetModuleHandleW(nullptr), this);
            if (Wnd)
            {
                ApplyWin11Chrome(Wnd);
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
            while (GetMessageW(&Msg, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&Msg);
                DispatchMessageW(&Msg);
            }
            AppDrawer_.reset();
            ReleaseD2d();
            DwriteFactory_.Reset();
            D2dFactory_.Reset();
            Window_.store(nullptr, std::memory_order_release);
            RenderHwnd_.store(nullptr, std::memory_order_release);
            CoUninitialize();
            if (!ClosedNotified_.exchange(true) && Callbacks_.OnClosed)
            {
                Callbacks_.OnClosed();
            }
        }

        auto ApplyWin11Chrome(HWND Wnd)
            -> void
        {
            Dpi_ = GetDpiForWindow(Wnd);
            if (Dpi_ == 0) Dpi_ = 96;
            const auto Pal = MakePalette(DarkTheme_);
            const BOOL DarkAttr = DarkTheme_ ? TRUE : FALSE;
            (void)DwmSetWindowAttribute(Wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &DarkAttr, sizeof(DarkAttr));
            const DWORD CornerPref = 2 /* DWMWCP_ROUND */;
            (void)DwmSetWindowAttribute(Wnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &CornerPref, sizeof(CornerPref));
            COLORREF Caption = Pal.CaptionRgb;
            (void)DwmSetWindowAttribute(Wnd, 35 /* DWMWA_CAPTION_COLOR */, &Caption, sizeof(Caption));
            const COLORREF TextCol = DarkTheme_ ? RGB(243, 245, 249) : RGB(17, 24, 39);
            (void)DwmSetWindowAttribute(Wnd, 36 /* DWMWA_TEXT_COLOR */, &TextCol, sizeof(TextCol));
            CreateTextFormats();
        }

        auto CreateTextFormats()
            -> void
        {
            TextMain_.Reset();
            TextPill_.Reset();
            TextMono_.Reset();
            if (!DwriteFactory_) return;
            (void)DwriteFactory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"zh-CN", TextMain_.GetAddressOf());
            (void)DwriteFactory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_MEDIUM,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"zh-CN", TextPill_.GetAddressOf());
            (void)DwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-US", TextMono_.GetAddressOf());
            if (TextMain_)
            {
                TextMain_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                TextMain_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
            if (TextPill_)
            {
                TextPill_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                TextPill_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                TextPill_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
            if (TextMono_)
            {
                TextMono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                TextMono_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
        }

        auto EnsureD2d(HWND Hwnd)
            -> bool
        {
            if (RenderTarget_) return true;
            if (!D2dFactory_) return false;
            RECT Rc{};
            GetClientRect(Hwnd, &Rc);
            const auto Size = D2D1::SizeU(
                static_cast<UINT32>(std::max<LONG>(1, Rc.right - Rc.left)),
                static_cast<UINT32>(std::max<LONG>(1, Rc.bottom - Rc.top)));
            auto Props = D2D1::RenderTargetProperties();
            Props.dpiX = static_cast<float>(Dpi_);
            Props.dpiY = static_cast<float>(Dpi_);
            const HRESULT Hr = D2dFactory_->CreateHwndRenderTarget(
                Props, D2D1::HwndRenderTargetProperties(Hwnd, Size, D2D1_PRESENT_OPTIONS_IMMEDIATELY),
                RenderTarget_.GetAddressOf());
            if (FAILED(Hr)) return false;
            RenderTarget_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
            RenderTarget_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), Brush_.GetAddressOf());
            return true;
        }

        auto ReleaseD2d()
            -> void
        {
            Brush_.Reset();
            RenderTarget_.Reset();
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
            const int W = std::max(320, static_cast<int>(Rc.right));
            const int H = std::max(260, static_cast<int>(Rc.bottom));
            const int TopH = ScalePx(BaseTopBarH);
            const int DockH = ScalePx(BaseDockH);
            const int StageH = std::max(120, H - TopH - DockH);
            if (Stage_)
            {
                MoveWindow(Stage_, 0, TopH, W, StageH, TRUE);
            }
            if (RenderTarget_)
            {
                RenderTarget_->Resize(D2D1::SizeU(static_cast<UINT32>(W), static_cast<UINT32>(H)));
            }
            RebuildPills(static_cast<float>(W) * 96.0f / static_cast<float>(Dpi_),
                static_cast<float>(H) * 96.0f / static_cast<float>(Dpi_));
            if (Callbacks_.OnExpose)
            {
                Callbacks_.OnExpose();
            }
            PassThroughRendererInput();
            InvalidateRect(Parent, nullptr, FALSE);
        }

        auto RebuildPills(float DipW, float DipH)
            -> void
        {
            Pills_.clear();
            const float TopMid = BaseTopBarH * 0.5f;
            const float PillH = 28.0f;
            const float TopY = TopMid - PillH * 0.5f;
            float RightX = DipW - 12.0f;

            // Top-right pills (right to left)
            const auto AddTopRight = [&](PillId Id, std::wstring Label, float Width, bool Accent, bool Emerald,
                bool Enabled, bool Muted = false)
            {
                const float Left = RightX - Width;
                Pills_.push_back({Id, D2D1::RectF(Left, TopY, RightX, TopY + PillH),
                    std::move(Label), Accent, Emerald, Enabled, Muted});
                RightX = Left - 7.0f;
            };

            const std::wstring AudioLabel = Telemetry_.AudioEnabled ? L"声音" : L"静音";
            const float AudioWidth = DipW < 410.0f ? 42.0f : 48.0f;

            if (Telemetry_.VirtualDisplayActive)
            {
                AddTopRight(PillId::VirtualToggle, L"回主屏", 64.0f, false, true, Telemetry_.Connected);

                AddTopRight(PillId::AudioToggle, AudioLabel, AudioWidth, false, false,
                    Telemetry_.Connected, !Telemetry_.AudioEnabled);

                const std::wstring FpsLabel = std::to_wstring(Telemetry_.TargetFpsSetting) + L" Hz";
                AddTopRight(PillId::FpsMode, FpsLabel, 58.0f, false, false, Telemetry_.Connected);

                const wchar_t* PresetName = FlexCustomSize_ ? L"自适应"
                    : (VirtualPreset_ == 1 ? L"2K横"
                        : (VirtualPreset_ == 2 ? L"竖屏" : L"1080p横"));
                AddTopRight(PillId::QualityMode, PresetName, 64.0f, false, false, Telemetry_.Connected);

                AddTopRight(PillId::AppLauncher, L"应用", 52.0f, true, false, Telemetry_.Connected);
            }
            else
            {
                const bool Compact = DipW < (Telemetry_.CanDim ? 520.0f : 435.0f);
                const std::wstring PowerLabel = Telemetry_.ScreenOff ? (Compact ? L"点亮" : L"点亮手机")
                    : (Compact ? L"息屏" : L"息屏控制");
                AddTopRight(PillId::PowerToggle, PowerLabel, Compact ? 42.0f : 82.0f,
                    !Telemetry_.ScreenOff, Telemetry_.ScreenOff, Telemetry_.Connected && Telemetry_.CanScreenOff);
                if (Telemetry_.CanDim)
                {
                    const auto DimLabel = Telemetry_.Dim ? (Compact ? L"恢复" : L"恢复亮度")
                        : (Compact ? L"暗屏" : L"暗屏高刷");
                    AddTopRight(PillId::DimToggle, DimLabel, Compact ? 42.0f : 78.0f,
                        Telemetry_.Dim, false, Telemetry_.Connected);
                }

                AddTopRight(PillId::AudioToggle, AudioLabel, AudioWidth, false, false,
                    Telemetry_.Connected, !Telemetry_.AudioEnabled);

                const bool ShowRate = Compact && Telemetry_.ScreenOff && Telemetry_.PresentFps >= 0;
                const std::wstring FpsLabel = ShowRate
                    ? std::to_wstring(static_cast<int>(Telemetry_.PresentFps + 0.5)) + L"帧"
                    : std::to_wstring(Telemetry_.TargetFpsSetting) + (Compact ? L"" : L" Hz");
                AddTopRight(PillId::FpsMode, FpsLabel, Compact ? 36.0f : 58.0f, false, false, Telemetry_.Connected);

                const bool Automatic = Quality_ == MirrorQuality::Automatic;
                const bool HighFps = Quality_ == MirrorQuality::HighFps;
                const auto ReceivedEdge = std::max(Telemetry_.VideoWidth, Telemetry_.VideoHeight);
                const bool Limited = Telemetry_.MirrorSourceEdge > ReceivedEdge + 7 && !HighFps && !Automatic;
                const auto QualityLabel = Automatic ? L"自动" :
                    (HighFps ? (Compact ? L"2K" : L"2K高帧") : (Limited ? L"降载" : L"原画"));
                AddTopRight(PillId::QualityMode, QualityLabel, Compact ? 40.0f : (HighFps ? 60.0f : 48.0f),
                    Automatic, false, Telemetry_.Connected);

                AddTopRight(PillId::VirtualToggle, L"虚拟屏", Compact ? 52.0f : 62.0f, false, false, Telemetry_.Connected);
            }
            TopStatusRightLimit_ = RightX - 6.0f;

            // Bottom dock pills (centered sleek dock)
            struct DockSpec { PillId Id; const wchar_t* Label; float W; };
            const std::array<DockSpec, 7> Specs{{
                {PillId::NavBack, L"‹ 返回", 64.0f},
                {PillId::NavHome, L"⌂ 主页", 64.0f},
                {PillId::NavRecents, L"▢ 任务", 64.0f},
                {PillId::NavVolDown, L"音 －", 54.0f},
                {PillId::NavVolUp, L"音 ＋", 54.0f},
                {PillId::NavPaste, L"粘贴", 52.0f},
                {PillId::NavRefresh, L"刷新", 52.0f},
            }};
            constexpr float Gap = 7.0f;
            float TotalW = 0.0f;
            for (const auto& S : Specs) TotalW += S.W;
            TotalW += Gap * static_cast<float>(Specs.size() - 1);
            const float Scale = TotalW > (DipW - 20.0f) ? (DipW - 20.0f) / TotalW : 1.0f;
            float CurX = std::max(10.0f, (DipW - TotalW * Scale) * 0.5f);
            const float DockTop = DipH - BaseDockH + (BaseDockH - 30.0f) * 0.5f;
            for (const auto& S : Specs)
            {
                const float W = S.W * Scale;
                Pills_.push_back({S.Id, D2D1::RectF(CurX, DockTop, CurX + W, DockTop + 30.0f),
                    S.Label, false, false, Telemetry_.Connected});
                CurX += W + Gap * Scale;
            }
        }

        auto PaintChrome(HWND Hwnd)
            -> void
        {
            PAINTSTRUCT Ps{};
            BeginPaint(Hwnd, &Ps);
            if (!EnsureD2d(Hwnd))
            {
                EndPaint(Hwnd, &Ps);
                return;
            }
            const auto Pal = MakePalette(DarkTheme_);
            const auto Size = RenderTarget_->GetSize();
            const float DipW = Size.width;
            const float DipH = Size.height;
            RebuildPills(DipW, DipH);

            RenderTarget_->BeginDraw();
            // Top bar background
            Brush_->SetColor(Pal.ChromeBg);
            RenderTarget_->FillRectangle(D2D1::RectF(0, 0, DipW, static_cast<float>(BaseTopBarH)), Brush_.Get());
            // Bottom dock background
            RenderTarget_->FillRectangle(D2D1::RectF(0, DipH - BaseDockH, DipW, DipH), Brush_.Get());
            // Subtle hairline dividers
            Brush_->SetColor(Pal.Divider);
            RenderTarget_->FillRectangle(D2D1::RectF(0, BaseTopBarH - 1.0f, DipW, static_cast<float>(BaseTopBarH)),
                Brush_.Get());
            RenderTarget_->FillRectangle(D2D1::RectF(0, DipH - BaseDockH, DipW, DipH - BaseDockH + 1.0f),
                Brush_.Get());

            // Top-left status dot + telemetry summary
            const float DotX = 18.0f;
            const float DotY = BaseTopBarH * 0.5f;
            const auto DotCol = !Telemetry_.Connected ? Pal.DotAmber
                : (Telemetry_.VirtualDisplayActive
                    ? D2D1::ColorF(0.51f, 0.55f, 0.97f, 1.0f)
                    : (Telemetry_.ScreenOff ? Pal.DotEmerald : Pal.DotSky));
            Brush_->SetColor(D2D1::ColorF(DotCol.r, DotCol.g, DotCol.b, 0.24f));
            RenderTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(DotX, DotY), 7.5f, 7.5f), Brush_.Get());
            Brush_->SetColor(DotCol);
            RenderTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(DotX, DotY), 4.0f, 4.0f), Brush_.Get());

            const float TextLeft = 32.0f;
            const float TextRight = std::max(TextLeft, TopStatusRightLimit_);
            if (Telemetry_.Connected && Telemetry_.VideoWidth >= 64)
            {
                std::wstring MainText = Telemetry_.VirtualDisplayActive
                    ? L"独立虚拟屏"
                    : (Telemetry_.ScreenOff ? L"真息屏" : (Telemetry_.Dim ? L"暗屏中" : L"亮屏中"));
                std::wstring Meta;
                const float AvailW = TextRight - TextLeft;
                if (AvailW >= 340.0f)
                {
                    Meta = std::wstring(L" · ")
                        + std::to_wstring(Telemetry_.VideoWidth) + L"×" +
                        std::to_wstring(Telemetry_.VideoHeight);
                }
                if (Telemetry_.Fps >= 0.5)
                {
                    const bool NativePresent = Telemetry_.PresentFps >= 0;
                    const double Rate = NativePresent ? Telemetry_.PresentFps : Telemetry_.Fps;
                    Meta += NativePresent ? L" · 呈现 " : L" · 收 ";
                    Meta += std::to_wstring(static_cast<int>(Rate + 0.5)) + L" fps";
                }
                if (AvailW >= 220.0f && Telemetry_.BitrateMbps >= 0.1)
                {
                    Meta += L" · " + FormatFixed1(Telemetry_.BitrateMbps) + L" Mbps";
                }
                if (Telemetry_.RttMs > 0)
                {
                    Meta += L" · RTT " + std::to_wstring(Telemetry_.RttMs) + L" ms";
                }
                if (Telemetry_.UsbFastPath && AvailW >= 165.0f)
                {
                    Meta += L" · USB";
                }
                if (AvailW >= 390.0f)
                {
                    Meta += Telemetry_.IsHevc ? L" · HEVC" : L" · H.264";
                }

                const std::wstring Full = MainText + Meta;
                if (TextMain_)
                {
                    Brush_->SetColor(Pal.TextPrimary);
                    RenderTarget_->DrawTextW(Full.c_str(), static_cast<UINT32>(Full.size()), TextMain_.Get(),
                        D2D1::RectF(TextLeft, 0.0f, TextRight, static_cast<float>(BaseTopBarH)),
                        Brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }
            else if (TextMain_)
            {
                const std::wstring Msg = Telemetry_.StatusText.empty() ? L"正在连接手机…" : Telemetry_.StatusText;
                Brush_->SetColor(Pal.TextSecondary);
                RenderTarget_->DrawTextW(Msg.c_str(), static_cast<UINT32>(Msg.size()), TextMain_.Get(),
                    D2D1::RectF(TextLeft, 0.0f, TextRight, static_cast<float>(BaseTopBarH)),
                    Brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }

            // Draw all modern Fluent rounded pills
            for (const auto& Pill : Pills_)
            {
                const bool Hovered = Pill.Enabled && Pill.Id == HoveredPill_;
                const bool Pressed = Pill.Enabled && Pill.Id == PressedPill_;
                const auto Rounded = D2D1::RoundedRect(Pill.Rect, 7.0f, 7.0f);

                D2D1_COLOR_F Fill = Pal.PillBg;
                D2D1_COLOR_F TextCol = Pal.TextPrimary;
                bool DrawBorder = true;
                if (Pill.Emerald && Pill.Enabled)
                {
                    Fill = Pressed ? Pal.EmeraldBg : (Hovered ? Pal.EmeraldHover : Pal.EmeraldBg);
                    TextCol = D2D1::ColorF(D2D1::ColorF::White);
                    DrawBorder = false;
                }
                else if (Pill.Accent && Pill.Enabled)
                {
                    Fill = Pressed ? Pal.AccentBg : (Hovered ? Pal.AccentHover : Pal.AccentBg);
                    TextCol = D2D1::ColorF(D2D1::ColorF::White);
                    DrawBorder = false;
                }
                else
                {
                    Fill = Pressed ? Pal.PillPress : (Hovered ? Pal.PillHover : Pal.PillBg);
                    TextCol = (Pill.Enabled && !Pill.Muted) ? Pal.TextPrimary : Pal.TextSecondary;
                }
                if (!Pill.Enabled)
                {
                    Fill.a = 0.55f;
                    TextCol.a = 0.55f;
                }

                Brush_->SetColor(Fill);
                RenderTarget_->FillRoundedRectangle(Rounded, Brush_.Get());
                if (DrawBorder)
                {
                    Brush_->SetColor(Pal.PillBorder);
                    RenderTarget_->DrawRoundedRectangle(Rounded, Brush_.Get(), 1.0f);
                }
                if (TextPill_)
                {
                    Brush_->SetColor(TextCol);
                    RenderTarget_->DrawTextW(Pill.Label.c_str(), static_cast<UINT32>(Pill.Label.size()),
                        TextPill_.Get(), Pill.Rect, Brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }

            const HRESULT Hr = RenderTarget_->EndDraw();
            if (Hr == D2DERR_RECREATE_TARGET)
            {
                ReleaseD2d();
            }
            EndPaint(Hwnd, &Ps);
        }

        auto HitTestPill(int ClientX, int ClientY) const
            -> PillId
        {
            const float DipX = static_cast<float>(ClientX) * 96.0f / static_cast<float>(Dpi_);
            const float DipY = static_cast<float>(ClientY) * 96.0f / static_cast<float>(Dpi_);
            for (const auto& Pill : Pills_)
            {
                if (Pill.Enabled && PtInRectF(Pill.Rect, DipX, DipY))
                {
                    return Pill.Id;
                }
            }
            return PillId::None;
        }

        auto CurrentVirtualPresetSpec() const
            -> std::tuple<std::uint16_t, std::uint16_t, std::uint16_t>
        {
            if (VirtualPreset_ == 1) return {2160u, 1344u, 320u}; // 2K 横屏 (16:10 120fps)
            if (VirtualPreset_ == 2) return {1080u, 2160u, 380u}; // 1080p 竖屏
            return {1920u, 1080u, 280u};                          // 1080p 桌面横屏 (16:9 120fps)
        }

        auto ToggleAppDrawer(HWND Hwnd)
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
            POINT Anchor{ScalePx(360), ScalePx(BaseTopBarH)};
            for (const auto& P : Pills_)
            {
                if (P.Id == PillId::AppLauncher)
                {
                    Anchor.x = ScalePx(static_cast<int>(P.Rect.right));
                    Anchor.y = ScalePx(static_cast<int>(P.Rect.bottom));
                    break;
                }
            }
            ClientToScreen(Hwnd, &Anchor);
            ShowPhoneAppDrawer(AppDrawer_.get(), Anchor.x, Anchor.y, Dpi_);
        }

        auto TriggerPill(HWND Hwnd, PillId Id)
            -> void
        {
            switch (Id)
            {
            case PillId::VirtualToggle:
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
            case PillId::AppLauncher:
                ToggleAppDrawer(Hwnd);
                break;
            case PillId::DimToggle:
                if (Telemetry_.CanDim && Callbacks_.OnToggleDim)
                {
                    Callbacks_.OnToggleDim(!Telemetry_.Dim);
                }
                break;
            case PillId::PowerToggle:
                if (Callbacks_.OnTogglePower) Callbacks_.OnTogglePower(Telemetry_.ScreenOff);
                break;
            case PillId::AudioToggle:
                Telemetry_.AudioEnabled = !Telemetry_.AudioEnabled;
                if (Callbacks_.OnToggleAudio) Callbacks_.OnToggleAudio(Telemetry_.AudioEnabled);
                InvalidateRect(Hwnd, nullptr, FALSE);
                break;
            case PillId::QualityMode:
                if (Telemetry_.VirtualDisplayActive)
                {
                    if (Callbacks_.OnVirtualDisplay)
                    {
                        VirtualPreset_ = static_cast<std::uint8_t>((VirtualPreset_ + 1u) % 3u);
                        FlexCustomSize_ = false;
                        LastDispatchedFlexW_ = 0;
                        LastDispatchedFlexH_ = 0;
                        AllowVirtualAutoFit_ = true;
                        FittedOnce_ = false;
                        const auto [W, H, Dpi] = CurrentVirtualPresetSpec();
                        Callbacks_.OnVirtualDisplay(W, H, Dpi, Telemetry_.TargetFpsSetting, 36000u);
                        InvalidateRect(Hwnd, nullptr, FALSE);
                    }
                }
                else if (Callbacks_.OnStreamConfig)
                {
                    Quality_ = Quality_ == MirrorQuality::Automatic ? MirrorQuality::Native :
                        (Quality_ == MirrorQuality::Native ? MirrorQuality::HighFps : MirrorQuality::Automatic);
                    ApplyMirrorQuality(Hwnd, false);
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                break;
            case PillId::FpsMode:
            {
                std::uint8_t NextFps = 144;
                if (Telemetry_.TargetFpsSetting >= 144) NextFps = 120;
                else if (Telemetry_.TargetFpsSetting >= 120) NextFps = 90;
                else if (Telemetry_.TargetFpsSetting >= 90) NextFps = 60;
                else NextFps = 144;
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
            case PillId::NavBack:
                if (Callbacks_.OnKey) Callbacks_.OnKey(AndroidKeyBack, 2, 0);
                break;
            case PillId::NavHome:
                if (Telemetry_.VirtualDisplayActive)
                {
                    // 独立虚拟屏下按「主页」直接弹出应用启动器，避免无副屏桌面的黑屏困惑
                    ToggleAppDrawer(Hwnd);
                }
                else if (Callbacks_.OnKey)
                {
                    Callbacks_.OnKey(AndroidKeyHome, 2, 0);
                }
                break;
            case PillId::NavRecents:
                if (Callbacks_.OnKey) Callbacks_.OnKey(AndroidKeyAppSwitch, 2, 0);
                break;
            case PillId::NavVolDown:
                if (Callbacks_.OnKey) Callbacks_.OnKey(AndroidKeyVolDown, 2, 0);
                break;
            case PillId::NavVolUp:
                if (Callbacks_.OnKey) Callbacks_.OnKey(AndroidKeyVolUp, 2, 0);
                break;
            case PillId::NavPaste:
                if (Callbacks_.OnPasteText)
                {
                    if (auto Text = ReadClipboardUtf8(Hwnd); !Text.empty())
                    {
                        Callbacks_.OnPasteText(std::move(Text));
                    }
                }
                break;
            case PillId::NavRefresh:
                if (Callbacks_.OnRequestKeyframe) Callbacks_.OnRequestKeyframe();
                break;
            default:
                break;
            }
        }

        auto ComputeChromeOverhead(HWND Parent) const
            -> std::pair<int, int>
        {
            const DWORD Style = static_cast<DWORD>(GetWindowLongPtrW(Parent, GWL_STYLE));
            const DWORD ExStyle = static_cast<DWORD>(GetWindowLongPtrW(Parent, GWL_EXSTYLE));
            RECT Frame{0, 0, 100, 100};
            if (!AdjustWindowRectExForDpi(&Frame, Style, FALSE, ExStyle, Dpi_))
            {
                AdjustWindowRectEx(&Frame, Style, FALSE, ExStyle);
            }
            const int NcW = (Frame.right - Frame.left) - 100;
            const int NcH = (Frame.bottom - Frame.top) - 100;
            return {NcW, NcH + ScalePx(BaseTopBarH) + ScalePx(BaseDockH)};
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

            const auto [ExtraW, ExtraH] = ComputeChromeOverhead(Parent);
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

        auto SnapSizingRect(HWND Parent, WPARAM Edge, RECT* Rc) const
            -> void
        {
            if (!Rc || Telemetry_.VideoWidth < 64 || Telemetry_.VideoHeight < 64) return;
            const double Aspect = static_cast<double>(Telemetry_.VideoWidth) / static_cast<double>(Telemetry_.VideoHeight);
            const auto [ExtraW, ExtraH] = ComputeChromeOverhead(Parent);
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
                if (Self->Callbacks_.OnKey) Self->Callbacks_.OnKey(AndroidKeyBack, 2, 0);
                return 0;
            case WM_MBUTTONUP:
                if (Self->Callbacks_.OnKey) Self->Callbacks_.OnKey(AndroidKeyHome, 2, 0);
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
            case WM_CREATE:
                Self->CreateStage(Hwnd);
                SetTimer(Hwnd, TimerInputPassThrough, 250, nullptr);
                return 0;
            case WM_DPICHANGED:
            {
                Self->Dpi_ = HIWORD(WParam);
                Self->ReleaseD2d();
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
                    Self->SnapSizingRect(Hwnd, WParam, reinterpret_cast<RECT*>(LParam));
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
                Self->PaintChrome(Hwnd);
                return 0;
            case WM_MOUSEMOVE:
            {
                if (!Self->TrackingMouse_)
                {
                    TRACKMOUSEEVENT Tme{sizeof(Tme), TME_LEAVE, Hwnd, 0};
                    TrackMouseEvent(&Tme);
                    Self->TrackingMouse_ = true;
                }
                const auto Hit = Self->HitTestPill(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                if (Hit != Self->HoveredPill_)
                {
                    Self->HoveredPill_ = Hit;
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                SetCursor(LoadCursorW(nullptr, Hit != PillId::None ? IDC_HAND : IDC_ARROW));
                return 0;
            }
            case WM_MOUSELEAVE:
                Self->TrackingMouse_ = false;
                if (Self->HoveredPill_ != PillId::None || Self->PressedPill_ != PillId::None)
                {
                    Self->HoveredPill_ = PillId::None;
                    Self->PressedPill_ = PillId::None;
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_LBUTTONDOWN:
            {
                const auto Hit = Self->HitTestPill(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                if (Hit != PillId::None)
                {
                    Self->PressedPill_ = Hit;
                    SetCapture(Hwnd);
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                return 0;
            }
            case WM_LBUTTONUP:
            {
                if (Self->PressedPill_ != PillId::None)
                {
                    const auto Target = Self->PressedPill_;
                    Self->PressedPill_ = PillId::None;
                    ReleaseCapture();
                    const auto Hit = Self->HitTestPill(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam));
                    InvalidateRect(Hwnd, nullptr, FALSE);
                    if (Hit == Target)
                    {
                        Self->TriggerPill(Hwnd, Target);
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
                if ((GetKeyState(VK_CONTROL) & 0x8000) && WParam == 'V')
                {
                    Self->TriggerPill(Hwnd, PillId::NavPaste);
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
        ComPtr<ID2D1Factory> D2dFactory_;
        ComPtr<IDWriteFactory> DwriteFactory_;
        ComPtr<ID2D1HwndRenderTarget> RenderTarget_;
        ComPtr<ID2D1SolidColorBrush> Brush_;
        ComPtr<IDWriteTextFormat> TextMain_;
        ComPtr<IDWriteTextFormat> TextPill_;
        ComPtr<IDWriteTextFormat> TextMono_;

        std::mutex StateMtx_;
        PhoneTelemetry PendingTelemetry_;
        PhoneTelemetry Telemetry_;
        std::vector<PhoneAppEntry> PendingApps_;
        std::shared_ptr<PhoneAppDrawer> AppDrawer_;
        MirrorQuality Quality_ = MirrorQuality::Automatic;
        std::uint16_t MirrorLimit_ = 0;
        std::uint8_t VirtualPreset_ = 0;
        std::vector<PillItem> Pills_;
        float TopStatusRightLimit_ = 200.0f;
        PillId HoveredPill_ = PillId::None;
        PillId PressedPill_ = PillId::None;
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
