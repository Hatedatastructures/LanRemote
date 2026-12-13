#include "WindowChrome.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <flutter/standard_method_codec.h>
#include <windowsx.h>

#include <algorithm>
#include <utility>

namespace
{
    constexpr UINT_PTR KViewSubclass = 1;
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
    constexpr DWORD KSystemBackdropType = 38;
    constexpr DWORD KBackdropNone = 1;       // DWMSBT_NONE
    constexpr DWORD KBackdropMica = 2;       // DWMSBT_MAINWINDOW (Windows 11 原生设置透明效果 Mica)
#else
    constexpr DWORD KSystemBackdropType = DWMWA_SYSTEMBACKDROP_TYPE;
    constexpr DWORD KBackdropNone = DWMSBT_NONE;
    constexpr DWORD KBackdropMica = DWMSBT_MAINWINDOW;
#endif

    bool ReadSystemTransparencyEnabled()
    {
        HIGHCONTRASTW Contrast{sizeof(Contrast)};
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(Contrast), &Contrast, 0) &&
            (Contrast.dwFlags & HCF_HIGHCONTRASTON))
        {
            return false;
        }
        DWORD Value = 1;
        DWORD Size = sizeof(Value);
        if (RegGetValueW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &Value, &Size) == ERROR_SUCCESS)
        {
            return Value != 0;
        }
        return true;
    }

    int ButtonIndex(LRESULT Hit)
    {
        switch (Hit)
        {
        case HTMINBUTTON:
            return 1;
        case HTCLOSE:
            return 3;
        default:
            return 0;
        }
    }

    POINT MousePoint(LPARAM Lparam)
    {
        return {GET_X_LPARAM(Lparam), GET_Y_LPARAM(Lparam)};
    }
} // namespace

WindowChrome::WindowChrome(HWND Window, HWND View, flutter::BinaryMessenger* Messenger)
    : Window(Window), View(View),
      Channel(Messenger, "lanremote/window_chrome", &flutter::StandardMethodCodec::GetInstance())
{
    Channel.SetMethodCallHandler(
        [this](const auto& Call, auto Result)
        {
            if (Call.method_name() == "layout")
            {
                const auto* Values =
                    Call.arguments() ? std::get_if<flutter::EncodableList>(Call.arguments()) : nullptr;
                if (!Values || Values->size() != 4 ||
                    !std::ranges::all_of(*Values,
                        [](const Value& Value)
                        {
                            const auto* N = std::get_if<int32_t>(&Value);
                            return N && *N >= 0 && *N <= 256;
                        }))
                {
                    Result->Error("invalidLayout", "Expected four non-negative logical dimensions.");
                    return;
                }
                Height = std::get<int32_t>((*Values)[0]);
                ButtonWidth = std::get<int32_t>((*Values)[1]);
                LeadingControl = std::get<int32_t>((*Values)[2]);
                StatusWidth = std::get<int32_t>((*Values)[3]);
                Result->Success(State());
            }
            else if (Call.method_name() == "minimize")
            {
                RunButton(HTMINBUTTON);
                Result->Success();
            }
            else if (Call.method_name() == "maximize")
            {
                // 兼容旧标题栏的命令，固定工作区不切换最大化状态。
                Result->Success();
            }
            else if (Call.method_name() == "close")
            {
                RunButton(HTCLOSE);
                Result->Success();
            }
            else
            {
                Result->NotImplemented();
            }
        });
}

WindowChrome::~WindowChrome()
{
    Channel.SetMethodCallHandler(nullptr);
    if (Enabled && IsWindow(View))
        RemoveWindowSubclass(View, ViewProc, KViewSubclass);
}

void WindowChrome::Enable()
{
    HIGHCONTRASTW Contrast{sizeof(Contrast)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(Contrast), &Contrast, 0) &&
        (Contrast.dwFlags & HCF_HIGHCONTRASTON))
        return;
    Enabled = SetWindowSubclass(View, ViewProc, KViewSubclass, reinterpret_cast<DWORD_PTR>(this));
    if (!Enabled)
        return;
    const DWM_WINDOW_CORNER_PREFERENCE Preference = DWMWCP_ROUND;
    DwmSetWindowAttribute(Window, DWMWA_WINDOW_CORNER_PREFERENCE, &Preference, sizeof(Preference));
    ApplyBackdrop();
}

void WindowChrome::ApplyBackdrop()
{
    TransparencyEnabled_ = ReadSystemTransparencyEnabled();
    // 开启 Win11 真 Mica 透明时，移除 WS_SYSMENU 以避免 DWM 在透明标题栏后方重绘原生残影最小化/关闭按钮；
    // Flutter 自绘标题栏仍通过 WM_NCHITTEST / SC_MINIMIZE / SC_CLOSE 完整驱动窗口交互与圆角阴影。
    const LONG_PTR Style = GetWindowLongPtrW(Window, GWL_STYLE);
    const LONG_PTR DesiredStyle = TransparencyEnabled_ ? (Style & ~WS_SYSMENU) : (Style | WS_SYSMENU);
    if (DesiredStyle != Style)
    {
        SetWindowLongPtrW(Window, GWL_STYLE, DesiredStyle);
    }
    const MARGINS Margins = TransparencyEnabled_ ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(Window, &Margins);
    const DWORD Backdrop = TransparencyEnabled_ ? KBackdropMica : KBackdropNone;
    DwmSetWindowAttribute(Window, KSystemBackdropType, &Backdrop, sizeof(Backdrop));
    SetWindowPos(Window, nullptr, 0, 0, 0, 0,
        SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    InvalidateRect(Window, nullptr, TRUE);
}

WindowChrome::Value WindowChrome::State() const
{
    return Value(flutter::EncodableList{Value(Enabled), Value(false), Value(ButtonIndex(Hovered)),
        Value(ButtonIndex(Pressed))});
}

void WindowChrome::Publish()
{
    Channel.InvokeMethod("state", std::make_unique<Value>(State()));
}

void WindowChrome::SetHovered(LRESULT Hit)
{
    if (!ButtonIndex(Hit))
        Hit = HTNOWHERE;
    if (std::exchange(Hovered, Hit) != Hit)
        Publish();
}

void WindowChrome::RunButton(LRESULT Hit)
{
    if (!IsWindowEnabled(Window))
        return;
    WPARAM Action;
    switch (Hit)
    {
    case HTMINBUTTON:
        Action = SC_MINIMIZE;
        break;
    case HTCLOSE:
        Action = SC_CLOSE;
        break;
    default:
        return;
    }
    PostMessageW(Window, WM_SYSCOMMAND, Action, 0);
}

LRESULT WindowChrome::HitTest(POINT Point) const
{
    RECT Area{};
    GetClientRect(Window, &Area);
    ScreenToClient(Window, &Point);
    if (!PtInRect(&Area, Point))
        return HTNOWHERE;
    const auto Dpi = GetDpiForWindow(Window);
    const auto Scale = [Dpi](int Logical) { return MulDiv(Logical, Dpi ? Dpi : 96, 96); };

    if (Point.y >= Scale(Height))
        return HTCLIENT;
    const auto FromRight = Area.right - Point.x;
    if (FromRight <= Scale(ButtonWidth))
        return HTCLOSE;
    if (FromRight <= Scale(2 * ButtonWidth))
        return HTMINBUTTON;
    if (FromRight <= Scale(2 * ButtonWidth + StatusWidth) || Point.x < Scale(LeadingControl))
        return HTCLIENT;
    return HTCAPTION;
}

LRESULT CALLBACK WindowChrome::ViewProc(HWND View, UINT Message, WPARAM Wparam, LPARAM Lparam, UINT_PTR,
    DWORD_PTR Context)
{
    auto& Chrome = *reinterpret_cast<WindowChrome*>(Context);
    // The Flutter view is a child HWND on the window thread. Pass frame hits to its parent.
    if (Message == WM_NCHITTEST && Chrome.HitTest(MousePoint(Lparam)) != HTCLIENT)
        return HTTRANSPARENT;
    return DefSubclassProc(View, Message, Wparam, Lparam);
}

std::optional<LRESULT> WindowChrome::HandleMessage(UINT Message, WPARAM Wparam, LPARAM Lparam)
{
    if (!Enabled)
        return std::nullopt;
    switch (Message)
    {
    case WM_ERASEBKGND:
        if (TransparencyEnabled_)
            return 1;
        break;
    case WM_SETTINGCHANGE:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
    case WM_THEMECHANGED: {
        bool Relevant = Message != WM_SETTINGCHANGE || Wparam == SPI_SETHIGHCONTRAST;
        if (!Relevant && Lparam != 0)
            Relevant = std::wstring_view(reinterpret_cast<const wchar_t*>(Lparam)) == L"ImmersiveColorSet";
        if (Relevant)
        {
            const bool Next = ReadSystemTransparencyEnabled();
            if (Next != TransparencyEnabled_)
            {
                ApplyBackdrop();
            }
        }
        break;
    }
    case WM_NCCALCSIZE:
        return 0;
    case WM_NCHITTEST:
        return HitTest(MousePoint(Lparam));
    case WM_NCMOUSEMOVE: {
        SetHovered(Wparam);
        if (!TrackingNcMouse_)
        {
            TRACKMOUSEEVENT Track{sizeof(Track), TME_LEAVE | TME_NONCLIENT, Window, 0};
            TrackingNcMouse_ = TrackMouseEvent(&Track) != FALSE;
        }
        break;
    }
    case WM_NCMOUSELEAVE:
        TrackingNcMouse_ = false;
        SetHovered(HTNOWHERE);
        break;
    case WM_NCLBUTTONDOWN:
        if (ButtonIndex(Wparam))
        {
            Pressed = Wparam;
            Hovered = Wparam;
            SetCapture(Window);
            Publish();
            return 0;
        }
        break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
        if (Pressed != HTNOWHERE)
        {
            auto Point = MousePoint(Lparam);
            ClientToScreen(Window, &Point);
            const auto Hit = HitTest(Point);
            if (Message == WM_LBUTTONUP)
            {
                const auto Button = std::exchange(Pressed, HTNOWHERE);
                ReleaseCapture();
                Hovered = ButtonIndex(Hit) ? Hit : HTNOWHERE;
                Publish();
                if (Hit == Button)
                    RunButton(Button);
            }
            else
            {
                SetHovered(Hit);
            }
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        if (std::exchange(Pressed, HTNOWHERE) != HTNOWHERE)
            Publish();
        break;
    }
    return std::nullopt;
}
