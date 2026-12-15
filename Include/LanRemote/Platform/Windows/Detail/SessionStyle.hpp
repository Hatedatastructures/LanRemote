#pragma once

#include <windows.h>
#include <dwmapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace lr::windows::detail
{

    /** @brief 在进程内共享桌面和手机会话使用的 Lucide 字体。 */
    inline auto HasSessionIcons()
        -> bool
    {
        // 进程内共享字体，切换 DPI 或打开第二个会话时无需重复注册。
        struct IconResource
        {
            HANDLE Font = nullptr;

            IconResource()
            {
                const auto Entry = FindResourceW(nullptr, L"LANREMOTE_LUCIDE", MAKEINTRESOURCEW(10));
                if (!Entry)
                {
                    return;
                }
                const auto Data = LockResource(LoadResource(nullptr, Entry));
                const auto Size = SizeofResource(nullptr, Entry);
                if (Data && Size)
                {
                    DWORD Count = 0;
                    Font = AddFontMemResourceEx(Data, Size, nullptr, &Count);
                }
            }

            ~IconResource()
            {
                if (Font)
                {
                    RemoveFontMemResourceEx(Font);
                }
            }
        };
        static const IconResource Resource;
        return Resource.Font != nullptr;
    }

    struct SessionPalette
    {
        COLORREF Chrome, Canvas, Field, Hover, Pressed, Edge, Text, Muted, Disabled;
        COLORREF Accent, OnAccent, Selection, OnSelection;
        COLORREF Danger, DangerFill, Send, Receive;
    };

    constexpr COLORREF Tint(unsigned Rgb)
    {
        return RGB(Rgb >> 16, Rgb >> 8, Rgb);
    }

    inline bool HighContrast()
    {
        HIGHCONTRASTW Contrast{sizeof(Contrast)};
        return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(Contrast), &Contrast, 0) &&
            (Contrast.dwFlags & HCF_HIGHCONTRASTON);
    }

    inline bool SystemTransparencyEnabled()
    {
        DWORD Enabled = 1;
        DWORD Size = sizeof(Enabled);
        if (RegGetValueW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &Enabled, &Size) == ERROR_SUCCESS)
        {
            return Enabled != 0;
        }
        return true;
    }

    // Windows 11 默认浅色与深色 Fluent 2 色阶（顶栏与窗口默认浅色，悬停/按下显现偏深色圆角矩形）。
    inline SessionPalette SelectSessionPalette(bool Dark, bool Contrast)
    {
        if (Contrast)
        {
            const auto Canvas = GetSysColor(COLOR_WINDOW), Text = GetSysColor(COLOR_WINDOWTEXT);
            const auto Face = GetSysColor(COLOR_BTNFACE), Highlight = GetSysColor(COLOR_HIGHLIGHT);
            const auto OnHighlight = GetSysColor(COLOR_HIGHLIGHTTEXT);
            return {Face, Canvas, Canvas, Highlight, Highlight, Text, Text, Text, GetSysColor(COLOR_GRAYTEXT),
                Highlight, OnHighlight, Highlight, OnHighlight, Text, Canvas, Text, Highlight};
        }
        if (Dark)
            return {Tint(0x202020), Tint(0x242424), Tint(0x2C2C2C), Tint(0x383838), Tint(0x424242),
                Tint(0x3D3D3D), Tint(0xFFFFFF), Tint(0xC5C5C5), Tint(0x888888), Tint(0x60CDFF),
                Tint(0x000000), Tint(0x263B4D), Tint(0xFFFFFF), Tint(0xFF99A4), Tint(0x442726),
                Tint(0x60CDFF), Tint(0x6CCB5F)};
        return {Tint(0xF3F3F3), Tint(0xF9F9F9), Tint(0xFFFFFF), Tint(0xE5E5E5), Tint(0xDCDCDC),
            Tint(0xE5E5E5), Tint(0x1A1A1A), Tint(0x606060), Tint(0x9E9E9E), Tint(0x0067C0),
            Tint(0xFFFFFF), Tint(0xEBF3FC), Tint(0x005A9E), Tint(0xC42B1C), Tint(0xFDE7E9),
            Tint(0x0067C0), Tint(0x0F7B0F)};
    }

    inline void Fill(HDC Dc, const RECT& Bounds, COLORREF Color)
    {
        SetDCBrushColor(Dc, Color);
        FillRect(Dc, &Bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    inline void RoundedBox(HDC Dc, const RECT& Bounds, int Radius, COLORREF Fill, COLORREF Edge)
    {
        const auto Saved = SaveDC(Dc);
        SelectObject(Dc, GetStockObject(DC_BRUSH));
        SelectObject(Dc, GetStockObject(DC_PEN));
        SetDCBrushColor(Dc, Fill);
        SetDCPenColor(Dc, Edge);
        RoundRect(Dc, Bounds.left, Bounds.top, Bounds.right, Bounds.bottom, Radius * 2, Radius * 2);
        RestoreDC(Dc, Saved);
    }

    // 32-bit 预乘 ARGB 离屏画布：复用线程局部只增不减 DIB 缓冲池与缓存 UxTheme，
    // 消除每次 WM_DRAWITEM 内核 CreateDIBSection / OpenThemeData 开销，并采用扫描线加速圆角填充。
    struct GlassSurface
    {
        struct ScratchBuffer
        {
            HDC MemDc = nullptr;
            HBITMAP Bitmap = nullptr;
            HGDIOBJ OldBitmap = nullptr;
            std::uint32_t* Pixels = nullptr;
            int CapW = 0;
            int CapH = 0;
            bool InUse = false;

            ~ScratchBuffer()
            {
                if (MemDc)
                {
                    if (OldBitmap)
                        SelectObject(MemDc, OldBitmap);
                    DeleteDC(MemDc);
                }
                if (Bitmap)
                    DeleteObject(Bitmap);
            }

            bool Ensure(HDC Target, int W, int H) noexcept
            {
                if (MemDc && Bitmap && Pixels && CapW >= W && CapH >= H)
                    return true;
                if (MemDc)
                {
                    if (OldBitmap)
                        SelectObject(MemDc, OldBitmap);
                    DeleteDC(MemDc);
                    MemDc = nullptr;
                    OldBitmap = nullptr;
                }
                if (Bitmap)
                {
                    DeleteObject(Bitmap);
                    Bitmap = nullptr;
                    Pixels = nullptr;
                }
                CapW = std::max(std::max(W, CapW), 256);
                CapH = std::max(std::max(H, CapH), 64);
                MemDc = CreateCompatibleDC(Target);
                if (!MemDc)
                    return false;
                BITMAPINFO Bmi{};
                Bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                Bmi.bmiHeader.biWidth = CapW;
                Bmi.bmiHeader.biHeight = -CapH;
                Bmi.bmiHeader.biPlanes = 1;
                Bmi.bmiHeader.biBitCount = 32;
                Bmi.bmiHeader.biCompression = BI_RGB;
                void* Bits = nullptr;
                Bitmap = CreateDIBSection(Target, &Bmi, DIB_RGB_COLORS, &Bits, nullptr, 0);
                if (!Bitmap || !Bits)
                {
                    DeleteDC(MemDc);
                    MemDc = nullptr;
                    return false;
                }
                Pixels = static_cast<std::uint32_t*>(Bits);
                OldBitmap = SelectObject(MemDc, Bitmap);
                return true;
            }
        };

        static ScratchBuffer& Pool() noexcept
        {
            thread_local ScratchBuffer Instance;
            return Instance;
        }

        HDC MemDc = nullptr;
        HBITMAP Bitmap = nullptr;
        HGDIOBJ OldBitmap = nullptr;
        std::uint32_t* Pixels = nullptr;
        int Width = 0;
        int Height = 0;
        int Stride = 0;
        bool Glass = false;
        bool Borrowed = false;

        GlassSurface(HDC Target, int W, int H, bool UseGlass, COLORREF OpaqueBg)
            : Width(std::max(1, W)), Height(std::max(1, H)), Glass(UseGlass)
        {
            auto& Scratch = Pool();
            if (!Scratch.InUse && Scratch.Ensure(Target, Width, Height))
            {
                Scratch.InUse = true;
                Borrowed = true;
                MemDc = Scratch.MemDc;
                Pixels = Scratch.Pixels;
                Stride = Scratch.CapW;
            }
            else
            {
                MemDc = CreateCompatibleDC(Target);
                if (!MemDc)
                    return;
                BITMAPINFO Bmi{};
                Bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                Bmi.bmiHeader.biWidth = Width;
                Bmi.bmiHeader.biHeight = -Height;
                Bmi.bmiHeader.biPlanes = 1;
                Bmi.bmiHeader.biBitCount = 32;
                Bmi.bmiHeader.biCompression = BI_RGB;
                void* Bits = nullptr;
                Bitmap = CreateDIBSection(Target, &Bmi, DIB_RGB_COLORS, &Bits, nullptr, 0);
                if (!Bitmap || !Bits)
                {
                    DeleteDC(MemDc);
                    MemDc = nullptr;
                    return;
                }
                Pixels = static_cast<std::uint32_t*>(Bits);
                Stride = Width;
                OldBitmap = SelectObject(MemDc, Bitmap);
            }
            if (Glass)
            {
                for (int Y = 0; Y < Height; ++Y)
                    std::memset(Pixels + static_cast<std::size_t>(Y) * Stride, 0, static_cast<std::size_t>(Width) * 4u);
            }
            else
            {
                const std::uint32_t FillVal = Premul(OpaqueBg, 255);
                for (int Y = 0; Y < Height; ++Y)
                    std::fill_n(Pixels + static_cast<std::size_t>(Y) * Stride, Width, FillVal);
            }
        }

        ~GlassSurface()
        {
            if (Borrowed)
            {
                Pool().InUse = false;
                return;
            }
            if (MemDc)
            {
                if (OldBitmap)
                    SelectObject(MemDc, OldBitmap);
                DeleteDC(MemDc);
            }
            if (Bitmap)
                DeleteObject(Bitmap);
        }

        static constexpr std::uint32_t Premul(COLORREF C, std::uint8_t A) noexcept
        {
            const unsigned R = (GetRValue(C) * A + 127u) / 255u;
            const unsigned G = (GetGValue(C) * A + 127u) / 255u;
            const unsigned B = (GetBValue(C) * A + 127u) / 255u;
            return (std::uint32_t{A} << 24) | (R << 16) | (G << 8) | B;
        }

        void BlendPixel(int X, int Y, COLORREF C, std::uint8_t A) noexcept
        {
            if (!Pixels || X < 0 || Y < 0 || X >= Width || Y >= Height || A == 0)
                return;
            auto& Dst = Pixels[static_cast<std::size_t>(Y) * static_cast<std::size_t>(Stride) + X];
            if (A == 255)
            {
                Dst = Premul(C, 255);
                return;
            }
            const unsigned Inv = 255u - A;
            const unsigned Da = (Dst >> 24) & 0xFFu;
            const unsigned Dr = (Dst >> 16) & 0xFFu;
            const unsigned Dg = (Dst >> 8) & 0xFFu;
            const unsigned Db = Dst & 0xFFu;
            const unsigned Sr = (GetRValue(C) * A + 127u) / 255u;
            const unsigned Sg = (GetGValue(C) * A + 127u) / 255u;
            const unsigned Sb = (GetBValue(C) * A + 127u) / 255u;
            const unsigned OutA = std::min(255u, A + (Da * Inv + 127u) / 255u);
            const unsigned OutR = std::min(255u, Sr + (Dr * Inv + 127u) / 255u);
            const unsigned OutG = std::min(255u, Sg + (Dg * Inv + 127u) / 255u);
            const unsigned OutB = std::min(255u, Sb + (Db * Inv + 127u) / 255u);
            Dst = (OutA << 24) | (OutR << 16) | (OutG << 8) | OutB;
        }

        void BlendSpan(int X0, int X1, int Y, COLORREF C, std::uint8_t A) noexcept
        {
            if (X0 >= X1 || Y < 0 || Y >= Height || A == 0 || !Pixels)
                return;
            auto* Row = Pixels + static_cast<std::size_t>(Y) * static_cast<std::size_t>(Stride);
            if (A == 255)
            {
                std::fill(Row + X0, Row + X1, Premul(C, 255));
                return;
            }
            const unsigned Inv = 255u - A;
            const unsigned Sr = (GetRValue(C) * A + 127u) / 255u;
            const unsigned Sg = (GetGValue(C) * A + 127u) / 255u;
            const unsigned Sb = (GetBValue(C) * A + 127u) / 255u;
            for (int X = X0; X < X1; ++X)
            {
                const std::uint32_t Dst = Row[X];
                const unsigned Da = (Dst >> 24) & 0xFFu;
                const unsigned Dr = (Dst >> 16) & 0xFFu;
                const unsigned Dg = (Dst >> 8) & 0xFFu;
                const unsigned Db = Dst & 0xFFu;
                const unsigned OutA = std::min(255u, A + (Da * Inv + 127u) / 255u);
                const unsigned OutR = std::min(255u, Sr + (Dr * Inv + 127u) / 255u);
                const unsigned OutG = std::min(255u, Sg + (Dg * Inv + 127u) / 255u);
                const unsigned OutB = std::min(255u, Sb + (Db * Inv + 127u) / 255u);
                Row[X] = (OutA << 24) | (OutR << 16) | (OutG << 8) | OutB;
            }
        }

        void FillRoundRect(const RECT& R, float Radius, COLORREF C, std::uint8_t A) noexcept
        {
            if (!Pixels || A == 0 || R.right <= R.left || R.bottom <= R.top)
                return;
            const int X0 = std::max(0, static_cast<int>(R.left));
            const int Y0 = std::max(0, static_cast<int>(R.top));
            const int X1 = std::min(Width, static_cast<int>(R.right));
            const int Y1 = std::min(Height, static_cast<int>(R.bottom));
            const float Rad = std::min(Radius, std::min((R.right - R.left) * 0.5f, (R.bottom - R.top) * 0.5f));
            const int CeilRad = static_cast<int>(std::ceil(Rad));
            const int InnerX0 = std::clamp(static_cast<int>(R.left) + CeilRad, X0, X1);
            const int InnerX1 = std::clamp(static_cast<int>(R.right) - CeilRad, InnerX0, X1);
            const int InnerY0 = std::clamp(static_cast<int>(R.top) + CeilRad, Y0, Y1);
            const int InnerY1 = std::clamp(static_cast<int>(R.bottom) - CeilRad, InnerY0, Y1);
            // 中部平坦区整行批量填充，彻底避免每像素浮点与 sqrt
            for (int Y = InnerY0; Y < InnerY1; ++Y)
                BlendSpan(X0, X1, Y, C, A);
            const auto FillCornerRow = [&](int Y)
            {
                const float Py = static_cast<float>(Y) + 0.5f;
                const float Dy = Py < R.top + Rad ? (R.top + Rad - Py)
                    : Py > R.bottom - Rad         ? (Py - (R.bottom - Rad))
                                                  : 0.0f;
                const float DySq = Dy * Dy;
                BlendSpan(InnerX0, InnerX1, Y, C, A);
                for (int X = X0; X < InnerX0; ++X)
                {
                    const float Dx = (R.left + Rad) - (static_cast<float>(X) + 0.5f);
                    if (Dx <= 0.0f) { BlendPixel(X, Y, C, A); continue; }
                    const float Dist = std::sqrt(Dx * Dx + DySq);
                    if (Dist <= Rad - 0.5f) BlendPixel(X, Y, C, A);
                    else if (Dist < Rad + 0.5f)
                        BlendPixel(X, Y, C, static_cast<std::uint8_t>(std::clamp((Rad + 0.5f - Dist) * A, 0.0f, 255.0f)));
                }
                for (int X = InnerX1; X < X1; ++X)
                {
                    const float Dx = (static_cast<float>(X) + 0.5f) - (R.right - Rad);
                    if (Dx <= 0.0f) { BlendPixel(X, Y, C, A); continue; }
                    const float Dist = std::sqrt(Dx * Dx + DySq);
                    if (Dist <= Rad - 0.5f) BlendPixel(X, Y, C, A);
                    else if (Dist < Rad + 0.5f)
                        BlendPixel(X, Y, C, static_cast<std::uint8_t>(std::clamp((Rad + 0.5f - Dist) * A, 0.0f, 255.0f)));
                }
            };
            for (int Y = Y0; Y < InnerY0; ++Y) FillCornerRow(Y);
            for (int Y = InnerY1; Y < Y1; ++Y) FillCornerRow(Y);
        }

        void FillCircle(float Cx, float Cy, float Radius, COLORREF C) noexcept
        {
            const int X0 = std::max(0, static_cast<int>(std::floor(Cx - Radius - 1.0f)));
            const int Y0 = std::max(0, static_cast<int>(std::floor(Cy - Radius - 1.0f)));
            const int X1 = std::min(Width, static_cast<int>(std::ceil(Cx + Radius + 1.0f)));
            const int Y1 = std::min(Height, static_cast<int>(std::ceil(Cy + Radius + 1.0f)));
            for (int Y = Y0; Y < Y1; ++Y)
            {
                for (int X = X0; X < X1; ++X)
                {
                    const float Dx = (X + 0.5f) - Cx;
                    const float Dy = (Y + 0.5f) - Cy;
                    const float Dist = std::sqrt(Dx * Dx + Dy * Dy);
                    if (Dist <= Radius - 0.5f)
                        BlendPixel(X, Y, C, 255);
                    else if (Dist < Radius + 0.5f)
                        BlendPixel(X, Y, C, static_cast<std::uint8_t>((Radius + 0.5f - Dist) * 255.0f));
                }
            }
        }

        void StrokeLine(float X0, float Y0, float X1, float Y1, float Thickness, COLORREF C) noexcept
        {
            const float Dx = X1 - X0, Dy = Y1 - Y0;
            const float LenSq = Dx * Dx + Dy * Dy;
            const float Half = Thickness * 0.5f;
            const int MinX = std::max(0, static_cast<int>(std::floor(std::min(X0, X1) - Half - 1.0f)));
            const int MinY = std::max(0, static_cast<int>(std::floor(std::min(Y0, Y1) - Half - 1.0f)));
            const int MaxX = std::min(Width, static_cast<int>(std::ceil(std::max(X0, X1) + Half + 1.0f)));
            const int MaxY = std::min(Height, static_cast<int>(std::ceil(std::max(Y0, Y1) + Half + 1.0f)));
            for (int Y = MinY; Y < MaxY; ++Y)
            {
                for (int X = MinX; X < MaxX; ++X)
                {
                    const float Px = X + 0.5f, Py = Y + 0.5f;
                    const float T = LenSq > 0.0001f
                        ? std::clamp(((Px - X0) * Dx + (Py - Y0) * Dy) / LenSq, 0.0f, 1.0f)
                        : 0.0f;
                    const float Qx = X0 + T * Dx, Qy = Y0 + T * Dy;
                    const float Dist = std::sqrt((Px - Qx) * (Px - Qx) + (Py - Qy) * (Py - Qy));
                    if (Dist <= Half)
                        BlendPixel(X, Y, C, 255);
                    else if (Dist < Half + 0.9f)
                        BlendPixel(X, Y, C, static_cast<std::uint8_t>(((Half + 0.9f - Dist) / 0.9f) * 255.0f));
                }
            }
        }

        void RenderText(HWND RefWnd, HFONT Font, const wchar_t* Text, RECT Bounds, COLORREF Color, UINT Flags) const
        {
            if (!MemDc || !Text || !*Text)
                return;
            const auto PrevFont = Font ? SelectObject(MemDc, Font) : nullptr;
            if (Glass)
            {
                using OpenThemeFn = HTHEME(WINAPI*)(HWND, LPCWSTR);
                using CloseThemeFn = HRESULT(WINAPI*)(HTHEME);
                using DrawThemeTextExFn = HRESULT(WINAPI*)(HTHEME, HDC, int, int, LPCWSTR, int, DWORD, LPRECT,
                    const DTTOPTS*);
                static const auto UxMod = LoadLibraryW(L"uxtheme.dll");
                static const auto OpenTheme =
                    UxMod ? reinterpret_cast<OpenThemeFn>(GetProcAddress(UxMod, "OpenThemeData")) : nullptr;
                static const auto CloseTheme =
                    UxMod ? reinterpret_cast<CloseThemeFn>(GetProcAddress(UxMod, "CloseThemeData")) : nullptr;
                static const auto DrawTextUx = UxMod
                    ? reinterpret_cast<DrawThemeTextExFn>(GetProcAddress(UxMod, "DrawThemeTextEx"))
                    : nullptr;
                if (OpenTheme && DrawTextUx)
                {
                    // 线程局部复用 CompositedWindow 主题句柄，消除每次文字绘制 OpenThemeData/CloseThemeData 开销
                    struct CachedUxTheme
                    {
                        HTHEME Handle = nullptr;
                        CloseThemeFn Closer = nullptr;
                        ~CachedUxTheme()
                        {
                            if (Handle && Closer)
                                Closer(Handle);
                        }
                    };
                    thread_local CachedUxTheme Cached{};
                    if (!Cached.Handle)
                    {
                        Cached.Handle = OpenTheme(nullptr, L"CompositedWindow::Window");
                        if (!Cached.Handle && RefWnd)
                            Cached.Handle = OpenTheme(RefWnd, L"CompositedWindow::Window");
                        Cached.Closer = CloseTheme;
                    }
                    if (Cached.Handle)
                    {
                        DTTOPTS Opts{};
                        Opts.dwSize = sizeof(Opts);
                        Opts.dwFlags = DTT_COMPOSITED | DTT_TEXTCOLOR;
                        Opts.crText = Color;
                        DrawTextUx(Cached.Handle, MemDc, 0, 0, Text, -1, Flags, &Bounds, &Opts);
                        if (PrevFont)
                            SelectObject(MemDc, PrevFont);
                        return;
                    }
                }
            }
            SetBkMode(MemDc, TRANSPARENT);
            SetTextColor(MemDc, Color);
            ::DrawTextW(MemDc, Text, -1, &Bounds, Flags);
            if (Glass && Pixels)
            {
                const int X0 = std::max(0, static_cast<int>(Bounds.left));
                const int Y0 = std::max(0, static_cast<int>(Bounds.top));
                const int X1 = std::min(Width, static_cast<int>(Bounds.right));
                const int Y1 = std::min(Height, static_cast<int>(Bounds.bottom));
                for (int Y = Y0; Y < Y1; ++Y)
                {
                    auto* Row = Pixels + static_cast<std::size_t>(Y) * static_cast<std::size_t>(Stride);
                    for (int X = X0; X < X1; ++X)
                    {
                        const std::uint32_t Px = Row[X];
                        if ((Px & 0x00FFFFFFu) != 0 && (Px >> 24) == 0)
                            Row[X] = Px | 0xFF000000u;
                    }
                }
            }
            if (PrevFont)
                SelectObject(MemDc, PrevFont);
        }

        void BlitTo(HDC Target, int DestX, int DestY) const noexcept
        {
            if (MemDc)
                BitBlt(Target, DestX, DestY, Width, Height, MemDc, 0, 0, SRCCOPY);
        }
    };

    inline void ApplyWin11PopupMaterial(HWND Popup, bool Dark, bool Transparent, COLORREF EdgeColor) noexcept
    {
        if (!Popup)
            return;
        const BOOL DarkMode = Dark ? TRUE : FALSE;
        DwmSetWindowAttribute(Popup, DWMWA_USE_IMMERSIVE_DARK_MODE, &DarkMode, sizeof(DarkMode));
        constexpr DWORD CornerRound = 2u; // DWMWCP_ROUND — 1/2/3 级菜单统一 Win11 圆角
        DwmSetWindowAttribute(Popup, static_cast<DWMWINDOWATTRIBUTE>(33), &CornerRound, sizeof(CornerRound));
        const DWORD Backdrop = Transparent ? 3u /* DWMSBT_TRANSIENTWINDOW (Acrylic) */ : 1u /* DWMSBT_NONE */;
        DwmSetWindowAttribute(Popup, static_cast<DWMWINDOWATTRIBUTE>(38), &Backdrop, sizeof(Backdrop));
        DwmSetWindowAttribute(Popup, DWMWA_BORDER_COLOR, &EdgeColor, sizeof(EdgeColor));
        const MARGINS Margins = Transparent ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, 0, 0};
        DwmExtendFrameIntoClientArea(Popup, &Margins);
    }

} // namespace lr::windows::detail
