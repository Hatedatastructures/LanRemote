/** @file
 * @brief 仅向带有 FrameCheck 双色标识的本进程远控窗口投递点击，测量返回画面变色时间。
 */
#include <LanRemote/PhoneControl/PhoneControl.hpp>
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    auto CALLBACK FindStage(HWND Window, LPARAM Data)
        -> BOOL
    {
        DWORD Process = 0;
        GetWindowThreadProcessId(Window, &Process);
        if (Process == GetCurrentProcessId())
        {
            HWND Stage = FindWindowExW(Window, nullptr, L"LanRemote.PhoneControlStage", nullptr);
            if (Stage)
            {
                *reinterpret_cast<HWND*>(Data) = Stage;
                return FALSE;
            }
        }
        return TRUE;
    }

    auto ReadMarker(HWND Stage, POINT& Mid)
        -> int
    {
        RECT Bounds{};
        if (!IsWindowVisible(Stage) || !GetClientRect(Stage, &Bounds) || Bounds.right < 100)
        {
            return -1;
        }
        Mid = {Bounds.right / 2, Bounds.bottom / 2};
        POINT Origin = Mid;
        ClientToScreen(Stage, &Origin);
        if (GetAncestor(WindowFromPoint(Origin), GA_ROOT) != GetAncestor(Stage, GA_ROOT))
        {
            static int Obscured = 0;
            if (++Obscured % 20 == 1)
            {
                std::printf("obscured %ld,%ld %ldx%ld\n", Origin.x, Origin.y, Bounds.right, Bounds.bottom);
                const HWND Parent = GetAncestor(Stage, GA_ROOT);
                RECT Outer{};
                GetWindowRect(Parent, &Outer);
                const int X = std::max(0L, (GetSystemMetrics(SM_CXSCREEN) - Outer.right + Outer.left) / 2);
                SetWindowPos(Parent, HWND_TOPMOST, X, 12, 0, 0, SWP_NOSIZE);
            }
            return -1;
        }
        static long MarkerWidth = 0;
        static long MarkerX = 0;
        int Offset = MarkerWidth ? MarkerWidth : Bounds.right / 2;
        if (MarkerWidth)
        {
            Origin.x += MarkerX - Mid.x;
            Mid.x = MarkerX;
        }
        HDC Desktop = GetDC(nullptr);
        HDC Copy = CreateCompatibleDC(Desktop);
        HBITMAP Strip = CreateCompatibleBitmap(Desktop, Offset * 2 + 1, 1);
        auto Prior = SelectObject(Copy, Strip);
        BitBlt(Copy, 0, 0, Offset * 2 + 1, 1, Desktop, Origin.x - Offset, Origin.y, SRCCOPY);
        if (!MarkerWidth)
        {
            // A floating test activity can be off centre. Match both colour bands before using the coordinates.
            int Blue = -1;
            int Yellow = -1;
            for (int X = 0; X < Bounds.right; X += 4)
            {
                const auto Pixel = GetPixel(Copy, X, 0);
                if (GetBValue(Pixel) > 180 && GetRValue(Pixel) < 60 && GetGValue(Pixel) < 110)
                {
                    Blue = X;
                }
                if (Blue >= 0 && GetRValue(Pixel) > 200 && GetGValue(Pixel) > 180 &&
                    GetBValue(Pixel) < 60 && X - Blue > 50)
                {
                    Yellow = X;
                    break;
                }
            }
            if (Blue >= 0 && Yellow >= 0)
            {
                MarkerWidth = (Yellow - Blue) * 4 / 5;
                MarkerX = (Yellow + Blue) / 2;
            }
        }
        const auto Left = GetPixel(Copy, 0, 0);
        const auto Middle = GetPixel(Copy, Offset, 0);
        const auto Right = GetPixel(Copy, 2 * Offset, 0);
        SelectObject(Copy, Prior);
        DeleteObject(Strip);
        DeleteDC(Copy);
        ReleaseDC(nullptr, Desktop);
        if (GetBValue(Left) < 160 || GetRValue(Left) > 90 || GetBValue(Right) > 90 ||
            GetRValue(Right) < 165 || GetGValue(Right) < 145)
        {
            if (Mid.x == MarkerX && Offset == MarkerWidth) MarkerWidth = 0;
            return -1;
        }
        return GetGValue(Middle) > 200 ? 1 : (GetGValue(Middle) < 55 ? 0 : -1);
    }

    // Only inspect a single scan line inside the foreground test window. Never save image data.
    auto SampleMotion(HWND Stage)
        -> bool
    {
        RECT Bounds{};
        GetClientRect(Stage, &Bounds);
        const int Width = Bounds.right;
        POINT Origin{0, Bounds.bottom / 2};
        ClientToScreen(Stage, &Origin);
        HDC Screen = GetDC(nullptr);
        HDC Copy = CreateCompatibleDC(Screen);
        BITMAPINFO Info{};
        Info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        Info.bmiHeader.biWidth = Width;
        Info.bmiHeader.biHeight = -1;
        Info.bmiHeader.biBitCount = 32;
        Info.bmiHeader.biPlanes = 1;
        void* Pixels = nullptr;
        auto Bitmap = CreateDIBSection(Screen, &Info, DIB_RGB_COLORS, &Pixels, nullptr, 0);
        auto Old = SelectObject(Copy, Bitmap);
        const auto Green = [&](int X) { return static_cast<unsigned char*>(Pixels)[4 * X + 1]; };
        const auto Start = Clock::now();
        auto Last = Start;
        int Previous = -1;
        unsigned Reads = 0;
        unsigned Received = 0;
        double Noise = 0;
        double Contrast = 0;
        double Shimmer = 0;
        unsigned ObscuredCharts = 0;
        double CodeError = 0;
        unsigned CodeSamples = 0;
        std::vector<int> PriorLine(Width, -1);
        std::vector<double> Responses;
        auto Changed = Start;
        bool Right = false;
        bool Pending = false;
        int Missed = 0;
        std::vector<double> Gaps;
        const LPARAM Down = MAKELPARAM(Width / 2, Bounds.bottom / 2);
        bool Drag = false;
        while (Pixels && Clock::now() - Start < std::chrono::seconds(6))
        {
            const POINT Centre{Origin.x + Width / 2, Origin.y};
            if (GetAncestor(WindowFromPoint(Centre), GA_ROOT) != GetAncestor(Stage, GA_ROOT)) break;
            if (!BitBlt(Copy, 0, 0, Width, 1, Screen, Origin.x, Origin.y, SRCCOPY)) break;
            GdiFlush();
            if (Green(Width / 3) > 125 || Green(Width * 2 / 3) < 160)
            {
                // 编码器重建可能短暂黑屏。保留该间隔，标记消失时暂停投递。
                if (Clock::now() - Last > std::chrono::milliseconds(500))
                {
                    break;
                }
                continue;
            }
            if (!Drag)
            {
                PostMessageW(Stage, WM_LBUTTONDOWN, MK_LBUTTON, Down);
                Drag = true;
            }
            const double Phase = std::chrono::duration<double>(Clock::now() - Start).count() * 14.0;
            const int Y = static_cast<int>(Bounds.bottom * (0.50 + 0.27 * std::sin(Phase)));
            const auto Poll = Clock::now();
            const int Marker = Green(Width * 4 / 100);
            const bool Matches = Right ? Marker > 195 : Marker < 55;
            if (Pending && Matches)
            {
                Responses.push_back(std::chrono::duration<double, std::milli>(Poll - Changed).count());
                Pending = false;
            }
            if (Poll - Changed >= std::chrono::milliseconds(230))
            {
                if (Pending)
                {
                    ++Missed;
                }
                Right = Marker < 128;
                Changed = Poll;
                Pending = Marker > 195 || Marker < 55;
            }
            PostMessageW(Stage, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(Width * (Right ? 6 : 4) / 10, Y));
            ++Reads;
            int Stamp = 0;
            for (int Bit = 0; Bit < 7; ++Bit)
            {
                Stamp |= (Green(Width * (9 + 2 * Bit) / 100) > 128 ? 1 : 0) << Bit;
            }
            if (Previous == Stamp) continue;
            const auto Now = Clock::now();
            if (Previous != -1)
            {
                Gaps.push_back(std::chrono::duration<double, std::milli>(Now - Last).count());
            }
            Last = Now;
            Previous = Stamp;
            ++Received;
            // 逐帧切换的黑白条内部应为 16 或 237。避开缩放边缘，统计亮度偏差。
            for (int Bit = 0; Bit < 7; ++Bit)
            {
                const int CentreX = Width * (9 + 2 * Bit) / 100;
                const int Expected = (Stamp & (1 << Bit)) ? 237 : 16;
                for (int X = CentreX - Width / 250; X <= CentreX + Width / 250; ++X)
                {
                    CodeError += std::abs(Green(X) - Expected);
                    ++CodeSamples;
                }
            }
            const auto Visible = [&](int Percent)
            {
                const POINT Point{Origin.x + Width * Percent / 100, Origin.y};
                return GetAncestor(WindowFromPoint(Point), GA_ROOT) == GetAncestor(Stage, GA_ROOT);
            };
            if (!Visible(79) || !Visible(82) || !Visible(85) || !Visible(91) || !Visible(94))
            {
                ++ObscuredCharts;
                continue;
            }
            for (const int Begin : {79, 88})
            {
                double Sum = 0;
                double Sum2 = 0;
                int Count = 0;
                for (int X = Width * Begin / 100; X < Width * (Begin + 6) / 100; ++X)
                {
                    const double G = Green(X);
                    if (Begin == 88 && PriorLine[X] >= 0)
                    {
                        Shimmer += std::abs(G - PriorLine[X]) / (Width * 94 / 100 - Width * 88 / 100);
                    }
                    PriorLine[X] = static_cast<int>(G);
                    Sum += G;
                    Sum2 += G * G;
                    ++Count;
                }
                const double Sigma = std::sqrt(std::max(0.0, Sum2 / Count - (Sum / Count) * (Sum / Count)));
                (Begin == 79 ? Noise : Contrast) += Sigma;
            }
        }
        if (Drag)
        {
            SendMessageW(Stage, WM_LBUTTONUP, 0, Down);
        }
        const double Duration = std::chrono::duration<double>(Clock::now() - Start).count();
        SelectObject(Copy, Old);
        DeleteObject(Bitmap);
        DeleteDC(Copy);
        ReleaseDC(nullptr, Screen);
        if (Duration < 5.95 || Gaps.empty())
        {
            std::printf("Interrupted after %.2fs, %u samples, %u changes\n", Duration, Reads, Received);
            return false;
        }
        const auto Charts = Received - ObscuredCharts;
        if (ObscuredCharts)
        {
            std::printf("Obscured chart frames=%u of %u\n", ObscuredCharts, Received);
        }
        if (Responses.size() > 1)
        {
            std::sort(Responses.begin(), Responses.end());
            std::printf("DRAG n=%zu p50=%.2f p95=%.2f missed=%d lineDelta=%.3f\n",
                Responses.size(), Responses[Responses.size() / 2], Responses[(Responses.size() * 95 - 1) / 100],
                Missed, Charts > 1 ? Shimmer / (Charts - 1) : -1.0);
        }
        std::printf("LEVEL codeMAE=%.3f samples=%u\n", CodeError / CodeSamples, CodeSamples);
        std::sort(Gaps.begin(), Gaps.end());
        std::printf("MOTION screen=%.1f polls=%.1f gap95=%.2f maxGap=%.2f darkSD=%.2f lineSD=%.2f\n",
            Received / Duration, Reads / Duration, Gaps[(Gaps.size() - 1) * 95 / 100],
            Gaps.back(), Charts ? Noise / Charts : -1.0, Charts ? Contrast / Charts : -1.0);
        return true;
    }

    auto Measure(HWND Stage)
        -> int
    {
        POINT Mid{};
        const auto Deadline = Clock::now() + std::chrono::seconds(8);
        while (ReadMarker(Stage, Mid) < 0)
        {
            if (Clock::now() >= Deadline || !IsWindow(Stage))
            {
                std::puts("Marker not visible, no input sent");
                return 3;
            }
            Sleep(80);
        }
        Sleep(1500);
        ReadMarker(Stage, Mid);
        if (GetEnvironmentVariableW(L"LR_TEST_NATIVE", nullptr, 0))
        {
            HWND Parent = GetAncestor(Stage, GA_ROOT);
            RECT Client{};
            GetClientRect(Parent, &Client);
            const int Dpi = GetDpiForWindow(Parent);
            const int Dip = MulDiv(Client.right, 96, Dpi);
            const int FromEdge = Dip < 520 ? 222 : 330;
            const LPARAM Quality = MAKELPARAM(Client.right - MulDiv(FromEdge, Dpi, 96), MulDiv(22, Dpi, 96));
            PostMessageW(Parent, WM_LBUTTONDOWN, MK_LBUTTON, Quality);
            PostMessageW(Parent, WM_LBUTTONUP, 0, Quality);
            Sleep(1600);
        }
        if (GetEnvironmentVariableW(L"LR_TEST_DIM", nullptr, 0))
        {
            HWND Parent = GetAncestor(Stage, GA_ROOT);
            RECT Client{};
            GetClientRect(Parent, &Client);
            const int Dpi = GetDpiForWindow(Parent);
            const int Dip = MulDiv(Client.right, 96, Dpi);
            const int FromEdge = Dip < 520 ? 82 : 140;
            const LPARAM Dim = MAKELPARAM(Client.right - MulDiv(FromEdge, Dpi, 96), MulDiv(22, Dpi, 96));
            PostMessageW(Parent, WM_LBUTTONDOWN, MK_LBUTTON, Dim);
            PostMessageW(Parent, WM_LBUTTONUP, 0, Dim);
            Sleep(1800);
        }
        std::vector<double> Times;
        for (int Index = 0; Index < 20; ++Index)
        {
            int Before = ReadMarker(Stage, Mid);
            for (int Retry = 0; Before < 0 && Retry < 12; ++Retry)
            {
                Sleep(35);
                Before = ReadMarker(Stage, Mid);
            }
            if (Before < 0)
            {
                std::puts("Missing marker, stopped");
                return 4;
            }
            const auto Start = Clock::now();
            SendMessageW(Stage, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(Mid.x, Mid.y));
            Sleep(6);
            SendMessageW(Stage, WM_LBUTTONUP, 0, MAKELPARAM(Mid.x, Mid.y));
            while (ReadMarker(Stage, Mid) != 1 - Before)
            {
                if (Clock::now() - Start > std::chrono::milliseconds(1300))
                {
                    std::puts("Timeout waiting for response");
                    return 5;
                }
                Sleep(1);
            }
            const auto Elapsed = std::chrono::duration<double, std::milli>(Clock::now() - Start);
            Times.push_back(Elapsed.count());
            std::printf("click %d %.2f ms\n", Index + 1, Elapsed.count());
            Sleep(100 + (Index * 17) % 55);
        }
        if (!SampleMotion(Stage)) std::puts("Motion sample unavailable");
        std::sort(Times.begin(), Times.end());
        std::printf("RESULT n=20 p50=%.2f p95=%.2f max=%.2f ms\n", (Times[9]+Times[10])/2, Times[18], Times[19]);
        return 0;
    }
}

auto main(int Argc, char** Argv)
    -> int
{
    if (Argc != 2) return 1;
    const auto Target = lr::IPv4::Parse(Argv[1]);
    if (!Target) return 1;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    lr::phone::PhoneController Controller;
    lr::phone::PhoneConnectOptions Options;
    Options.Address = *Target;
    Options.PhoneName = "FrameCheck";
    Options.ClientName = "LanRemote FrameCheck";
    Options.StartScreenOff = GetEnvironmentVariableW(L"LR_TEST_SCREEN_OFF", nullptr, 0) > 0;
    Options.OnStatus = [](std::string Status) { std::printf("status %s\n", Status.c_str()); };
    Controller.Connect(std::move(Options));
    HWND Stage = nullptr;
    for (int Attempt = 0; Attempt < 50 && !Stage; ++Attempt)
    {
        Sleep(80);
        EnumWindows(FindStage, reinterpret_cast<LPARAM>(&Stage));
    }
    if (!Stage) return 2;
    SetWindowPos(GetAncestor(Stage, GA_ROOT), HWND_TOPMOST, 40, 30, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    int Result = Measure(Stage);
    if (Result == 0 && GetEnvironmentVariableW(L"LR_TEST_POWER_CYCLE", nullptr, 0))
    {
        HWND Parent = GetAncestor(Stage, GA_ROOT);
        for (int Phase = 1; Phase <= 2 && Result == 0; ++Phase)
        {
            RECT Client{};
            GetClientRect(Parent, &Client);
            const int Dpi = GetDpiForWindow(Parent);
            const LPARAM Power = MAKELPARAM(Client.right - MulDiv(32, Dpi, 96), MulDiv(22, Dpi, 96));
            std::printf("POWER_PHASE %d\n", Phase);
            PostMessageW(Parent, WM_LBUTTONDOWN, MK_LBUTTON, Power);
            PostMessageW(Parent, WM_LBUTTONUP, 0, Power);
            Sleep(500);
            Result = Measure(Stage);
        }
    }
    Sleep(120);
    Controller.Disconnect();
    return Result;
}
