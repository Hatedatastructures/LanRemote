#pragma once

#include <windows.h>
#include <dwmapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <cstddef>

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

            ScratchBuffer() = default;
            ScratchBuffer(const ScratchBuffer&) = delete;
            ScratchBuffer& operator=(const ScratchBuffer&) = delete;

            ~ScratchBuffer()
            {
                Reset();
            }

            auto Reset() noexcept -> void
            {
                if (MemDc)
                {
                    if (OldBitmap)
                        SelectObject(MemDc, OldBitmap);
                    DeleteDC(MemDc);
                }
                if (Bitmap)
                    DeleteObject(Bitmap);
                MemDc = nullptr;
                OldBitmap = nullptr;
                Bitmap = nullptr;
                Pixels = nullptr;
            }

            auto Ensure(HDC Target, int W, int H) noexcept -> bool
            {
                if (Pixels && CapW >= W && CapH >= H)
                    return true;
                Reset();
                CapW = std::max(W, CapW);
                CapH = std::max(H, CapH);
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
                if (Bitmap && Bits)
                    OldBitmap = SelectObject(MemDc, Bitmap);
                if (!OldBitmap)
                {
                    Reset();
                    return false;
                }
                Pixels = static_cast<std::uint32_t*>(Bits);
                return true;
            }
        };

        static ScratchBuffer& Pool() noexcept
        {
            thread_local ScratchBuffer Instance;
            return Instance;
        }

        HDC MemDc = nullptr;
        std::uint32_t* Pixels = nullptr;
        int Width = 0;
        int Height = 0;
        int Stride = 0;
        bool Glass = false;

        GlassSurface(HDC Target, int W, int H, bool UseGlass, COLORREF OpaqueBg)
            : Width(std::max(1, W)), Height(std::max(1, H)), Glass(UseGlass)
        {
            auto& Shared = Pool();
            Borrowed_ = !Shared.InUse &&
                Shared.Ensure(Target, std::max(256, Width), std::max(64, Height));
            if (Borrowed_)
                Shared.InUse = true;
            else if (!Local_.Ensure(Target, Width, Height))
                return;
            auto& Surface = Borrowed_ ? Shared : Local_;
            MemDc = Surface.MemDc;
            Pixels = Surface.Pixels;
            Stride = Surface.CapW;
            const auto Background = Glass ? 0u : Premul(OpaqueBg, 255);
            for (int Y = 0; Y < Height; ++Y)
                std::fill_n(Pixels + static_cast<std::size_t>(Y) * Stride, Width, Background);
        }

        ~GlassSurface()
        {
            if (Borrowed_)
                Pool().InUse = false;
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
            if (!Pixels || X < 0 || Y < 0 || X >= Width || Y >= Height || !A)
                return;
            auto& Dst = Pixels[static_cast<std::size_t>(Y) * Stride + X];
            Dst = A == 255 ? Premul(C, 255) : Composite(Dst, Premul(C, A), 255u - A);
        }

        void BlendSpan(int X0, int X1, int Y, COLORREF C, std::uint8_t A) noexcept
        {
            X0 = std::max(0, X0);
            X1 = std::min(Width, X1);
            if (X0 >= X1 || Y < 0 || Y >= Height || !A || !Pixels)
                return;
            auto* Row = Pixels + static_cast<std::size_t>(Y) * Stride;
            if (A == 255)
            {
                std::fill(Row + X0, Row + X1, Premul(C, 255));
                return;
            }
            const auto Src = Premul(C, A);
#if defined(_M_X64) || defined(__SSE2__)
            // 每个半字的中间值不超过 65153。高半乘以 257 后恰好得到除以 255 的四舍五入结果。
            const auto Foreground = _mm_set1_epi32(static_cast<int>(Src));
            const auto Inverse = _mm_set1_epi16(static_cast<short>(255 - A));
            const auto Scale = [Inverse](__m128i Values)
            {
                const auto Product = _mm_mullo_epi16(Values, Inverse);
                return _mm_mulhi_epu16(_mm_add_epi16(Product, _mm_set1_epi16(128)), _mm_set1_epi16(257));
            };
            for (; X1 - X0 >= 4; X0 += 4)
            {
                const auto Background = _mm_loadu_si128(reinterpret_cast<const __m128i*>(Row + X0));
                const auto Low = Scale(_mm_unpacklo_epi8(Background, _mm_setzero_si128()));
                const auto High = Scale(_mm_unpackhi_epi8(Background, _mm_setzero_si128()));
                const auto Mixed = _mm_add_epi8(Foreground, _mm_packus_epi16(Low, High));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(Row + X0), Mixed);
            }
#endif
            for (int X = X0; X < X1; ++X)
                Row[X] = Composite(Row[X], Src, 255u - A);
        }

        void FillRoundRect(const RECT& R, float Radius, COLORREF C, std::uint8_t A) noexcept
        {
            if (!Pixels || A == 0 || R.right <= R.left || R.bottom <= R.top)
                return;
            const int X0 = std::max(0, static_cast<int>(R.left));
            const int Y0 = std::max(0, static_cast<int>(R.top));
            const int X1 = std::min(Width, static_cast<int>(R.right));
            const int Y1 = std::min(Height, static_cast<int>(R.bottom));
            if (X0 >= X1 || Y0 >= Y1)
                return;
            const auto Diameter = std::min(R.right - R.left, R.bottom - R.top);
            const float Rad = std::clamp(Radius, 0.0f, Diameter * 0.5f);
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
                const auto Edge = [&](int X, float Dx)
                {
                    if (Dx <= 0)
                    {
                        BlendPixel(X, Y, C, A);
                        return;
                    }
                    const auto Distance = std::sqrt(Dx * Dx + DySq);
                    if (Distance <= Rad - 0.5f)
                        BlendPixel(X, Y, C, A);
                    else if (Distance < Rad + 0.5f)
                    {
                        const auto Alpha = std::clamp((Rad + 0.5f - Distance) * A, 0.0f, 255.0f);
                        BlendPixel(X, Y, C, static_cast<std::uint8_t>(Alpha));
                    }
                };
                for (int X = X0; X < InnerX0; ++X)
                    Edge(X, (R.left + Rad) - (static_cast<float>(X) + 0.5f));
                for (int X = InnerX1; X < X1; ++X)
                    Edge(X, (static_cast<float>(X) + 0.5f) - (R.right - Rad));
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
                        if (SUCCEEDED(DrawTextUx(Cached.Handle, MemDc, 0, 0, Text, -1, Flags, &Bounds, &Opts)))
                        {
                            if (PrevFont)
                                SelectObject(MemDc, PrevFont);
                            return;
                        }
                    }
                }
            }
            SetBkMode(MemDc, TRANSPARENT);
            SetTextColor(MemDc, Color);
            ::DrawTextW(MemDc, Text, -1, &Bounds, Flags);
            // GDI 会将绘制过的 32 位 DIB 文字像素的 alpha 清零。先等本线程完成绘制再补齐。
            if (Pixels)
            {
                GdiFlush();
                const int X0 = std::max(0, static_cast<int>(Bounds.left));
                const int Y0 = std::max(0, static_cast<int>(Bounds.top));
                const int X1 = std::min(Width, static_cast<int>(Bounds.right));
                const int Y1 = std::min(Height, static_cast<int>(Bounds.bottom));
                for (int Y = Y0; Y < Y1; ++Y)
                {
                    auto* Row = Pixels + static_cast<std::size_t>(Y) * static_cast<std::size_t>(Stride);
                    if (!Glass)
                    {
                        for (int X = X0; X < X1; ++X)
                            Row[X] |= 0xff000000u;
                        continue;
                    }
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

    private:
        // 各 16 位半字分别计算一个颜色通道，等价于 (通道 * Inv + 127) / 255。
        static constexpr auto Composite(std::uint32_t Dst, std::uint32_t Src, unsigned Inv) noexcept
            -> std::uint32_t
        {
            const auto Scale = [Inv](std::uint32_t Channels)
            {
                constexpr std::uint32_t Mask = 0x00ff00ffu;
                const auto Pairs = (Channels & Mask) * Inv + 0x00800080u;
                return ((Pairs + ((Pairs >> 8) & Mask)) >> 8) & Mask;
            };
            return Src + Scale(Dst) + (Scale(Dst >> 8) << 8);
        }

        ScratchBuffer Local_;
        bool Borrowed_ = false;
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
