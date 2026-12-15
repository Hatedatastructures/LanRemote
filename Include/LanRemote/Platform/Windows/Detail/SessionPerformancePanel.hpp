#pragma once

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include "SessionStyle.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace lr::windows::detail
{

    class SessionPerformancePanel
    {
        static constexpr int Capacity = 48;
        std::deque<SessionMetrics> Samples;

        static std::wstring Number(double Value, int Precision)
        {
            std::wostringstream Out;
            Out << std::fixed << std::setprecision(Precision) << Value;
            return Out.str();
        }

        static std::wstring Reading(double Value, int Precision, const wchar_t* Unit)
        {
            if (Value < 0)
                return L"--";
            const double Step = Precision == 2 ? 0.01 : 0.1;
            const auto Text =
                Value > 0 && Value < Step ? L"<" + Number(Step, Precision) : Number(Value, Precision);
            return Text + L" " + Unit;
        }

        static void FillAreaUnderPolyline(GlassSurface& Surf, const std::vector<std::pair<float, float>>& Pts,
            int BaselineY, int PlotTopY, COLORREF Color, std::uint8_t TopAlpha) noexcept
        {
            if (Pts.size() < 2 || BaselineY <= PlotTopY)
                return;
            const float Height = static_cast<float>(std::max(1, BaselineY - PlotTopY));
            for (std::size_t I = 0; I + 1 < Pts.size(); ++I)
            {
                const float X0 = Pts[I].first, Y0 = Pts[I].second;
                const float X1 = Pts[I + 1].first, Y1 = Pts[I + 1].second;
                // 相邻线段按像素中心划分半开区间，避免接缝被重复混合。
                const int StartX = std::max(0, static_cast<int>(std::ceil(X0 - 0.5f)));
                const int EndX = std::min(Surf.Width, static_cast<int>(std::ceil(X1 - 0.5f)));
                const float SpanX = std::max(0.001f, X1 - X0);
                for (int X = StartX; X < EndX; ++X)
                {
                    const float T = std::clamp((X + 0.5f - X0) / SpanX, 0.0f, 1.0f);
                    const float CurveY = Y0 + (Y1 - Y0) * T;
                    const int StartY = std::max(PlotTopY, static_cast<int>(std::floor(CurveY)));
                    const int EndY = std::min(Surf.Height - 1, BaselineY);
                    for (int Y = StartY; Y <= EndY; ++Y)
                    {
                        const float Norm = 1.0f - std::clamp((Y - PlotTopY) / Height, 0.0f, 1.0f);
                        const auto A = static_cast<std::uint8_t>(std::clamp(Norm * Norm * TopAlpha, 0.0f, 255.0f));
                        if (A > 0)
                            Surf.BlendPixel(X, Y, Color, A);
                    }
                }
            }
        }

    public:
        void Clear()
        {
            Samples.clear();
        }

        bool Record(SessionMetrics Sample)
        {
            for (auto* Value : {&Sample.SendFps, &Sample.ReceiveFps, &Sample.RtpMbps,
                     &Sample.MediaRttMs, &Sample.SignalingRttMs})
            {
                if (!std::isfinite(*Value) || *Value < 0)
                    *Value = -1;
            }
            if (!Samples.empty() &&
                (Sample.Frames < Samples.back().Frames || Sample.Dropped < Samples.back().Dropped))
                Clear();

            const auto Previous = Samples.empty() ? SessionMetrics{} : Samples.back();
            if (Sample.SendFps <= 0 && Sample.ReceiveFps <= 0 && Sample.RtpMbps <= 0 &&
                Previous.SendFps < 0 && Previous.ReceiveFps < 0 && Previous.RtpMbps < 0)
                Sample.SendFps = Sample.ReceiveFps = Sample.RtpMbps = -1;
            if (Sample == Previous)
                return false;
            if (Samples.size() == Capacity)
                Samples.pop_front();
            Samples.push_back(Sample);
            return true;
        }

        std::wstring Readings() const
        {
            const auto Sample = Samples.empty() ? SessionMetrics{} : Samples.back();
            const auto Count = [&](std::uint64_t Value) -> std::wstring
            {
                if (!Sample.Frames && !Sample.Dropped)
                    return L"等待采样";
                return std::to_wstring(Value) + L" 帧";
            };
            return L"视频帧率\r\n发送帧率\t" + Reading(Sample.SendFps, 1, L"fps") + L"\r\n接收帧率\t" +
                Reading(Sample.ReceiveFps, 1, L"fps") + L"\r\n\r\n网络传输\r\nRTP 接收\t" +
                Reading(Sample.RtpMbps, 2, L"Mbps") + L"\r\n媒体 RTT\t" +
                Reading(Sample.MediaRttMs, 1, L"ms") + L"\r\n\r\n帧计数\r\n累计接收\t" +
                Count(Sample.Frames) + L"\r\n呈现丢帧\t" + Count(Sample.Dropped);
        }

        void DrawDashboard(HWND Owner, HDC Dc, RECT Box, int Dpi, HFONT Font, HFONT SmallFont, HFONT MetricFont,
            const SessionPalette& Colors, bool Dark, std::wstring_view DeviceName, std::wstring_view StatusText,
            unsigned VideoW, unsigned VideoH) const
        {
            const int W = std::max(1, static_cast<int>(Box.right - Box.left));
            const int H = std::max(1, static_cast<int>(Box.bottom - Box.top));
            const auto Dip = [Dpi](int N) { return MulDiv(N, Dpi ? Dpi : 96, 96); };
            GlassSurface Surf(Dc, W, H, false, Colors.Field);
            const auto Latest = Samples.empty() ? SessionMetrics{} : Samples.back();
            const auto Small = SmallFont ? SmallFont : Font;
            const auto Large = MetricFont ? MetricFont : Font;
            constexpr UINT Line = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
            const int Pad = Dip(12);
            const bool Compact = H < Dip(285);
            const int Intro = std::min(H / 4, Dip(Compact ? 44 : 58));
            const int Footer = H - std::min(H / 4, Dip(Compact ? 46 : 64));
            const bool Contrast = HighContrast();
            const bool Sending = Latest.ReceiveFps < 0 && Latest.SendFps >= 0;
            const bool Signaling = Latest.MediaRttMs < 0 && Latest.SignalingRttMs >= 0;
            const auto Resolution = VideoW && VideoH
                ? std::to_wstring(VideoW) + L" × " + std::to_wstring(VideoH)
                : std::wstring{};
            std::wstring Route(StatusText);
            if (!Resolution.empty() && Route.ends_with(L" · " + Resolution))
                Route.resize(Route.size() - Resolution.size() - 3);

            // 设备与画面信息固定在图表上方，长设备名只在自己的列内截断。
            Surf.FillRoundRect({Dip(4), 0, W - Dip(4), Intro}, static_cast<float>(Dip(8)), Colors.Canvas, 255);
            const int Split = W - std::min(W * 2 / 5, Dip(119));
            const int Mid = Intro / 2;
            const int Inset = Pad + Dip(4);
            Surf.RenderText(Owner, Font, DeviceName.empty() ? L"远程设备" : std::wstring(DeviceName).c_str(),
                {Inset, Dip(4), Split, Mid + Dip(2)}, Colors.Text, Line);
            Surf.RenderText(Owner, Small, Route.empty() ? L"等待连接" : Route.c_str(),
                {Inset, Mid, Split, Intro - Dip(3)}, Colors.Muted, Line);
            Surf.RenderText(Owner, Font, Resolution.empty() ? L"—" : Resolution.c_str(),
                {Split, Dip(4), W - Inset, Mid + Dip(2)}, Colors.Text, Line | DT_RIGHT);
            Surf.RenderText(Owner, Small, Latest.Codec.empty() ? L"—" : Latest.Codec.c_str(),
                {Split, Mid, W - Inset, Intro - Dip(3)}, Colors.Muted, Line | DT_RIGHT);

            struct Metric
            {
                const wchar_t* Name;
                double SessionMetrics::*Field;
                const wchar_t* Unit;
                int Precision;
                COLORREF Color;
            };
            const std::array<Metric, 3> Metrics{{
                {Sending ? L"发送帧率" : L"接收帧率", Sending ? &SessionMetrics::SendFps : &SessionMetrics::ReceiveFps,
                    L"fps", 1, Colors.Accent},
                {Signaling ? L"信令往返延迟" : L"媒体往返延迟",
                    Signaling ? &SessionMetrics::SignalingRttMs : &SessionMetrics::MediaRttMs,
                    L"ms", 1, Dark ? Tint(0x55DBBC) : Tint(0x008568)},
                {L"接收码率", &SessionMetrics::RtpMbps, L"Mbps", 2, Dark ? Tint(0xBCA5FF) : Tint(0x7855CB)},
            }};
            for (int I = 0; I < 3; ++I)
            {
                const auto& Item = Metrics[I];
                const auto Ink = Contrast ? Colors.Text : Item.Color;
                const int Top = Intro + MulDiv(I, Footer - Intro, 3);
                const int Bottom = Intro + MulDiv(I + 1, Footer - Intro, 3);
                const int Center = (Top + Bottom) / 2;
                const int Graph = std::clamp(W * 2 / 5, Dip(133), Dip(158));
                const bool ShowTrend = W - Graph > Dip(72) && Bottom - Top > Dip(35);
                const int End = ShowTrend ? Graph - Dip(6) : W - Pad;
                const auto Text = Reading(Latest.*(Item.Field), Item.Precision, Item.Unit);
                if (I != 0)
                    Surf.FillRoundRect({Pad, Top, W - Pad, Top + 1}, 0, Colors.Edge, 160);
                if (Bottom - Top < Dip(40))
                {
                    Surf.RenderText(Owner, Small, Item.Name, {Pad, Top, W / 2, Bottom}, Colors.Muted, Line);
                    Surf.RenderText(Owner, Small, Text.c_str(), {W / 2, Top, W - Pad, Bottom}, Colors.Text,
                        Line | DT_RIGHT);
                    continue;
                }
                const int LabelY = Center - Dip(Compact ? 9 : 13);
                Surf.FillCircle(static_cast<float>(Pad + Dip(3)), static_cast<float>(LabelY),
                    static_cast<float>(Dip(3)), Ink);
                Surf.RenderText(Owner, Small, Item.Name, {Pad + Dip(11), LabelY - Dip(10), End, LabelY + Dip(10)},
                    Colors.Muted, Line);
                Surf.RenderText(Owner, Compact ? Font : Large, Text.c_str(),
                    {Pad, Center - Dip(3), End, Center + Dip(Compact ? 19 : 25)}, Colors.Text, Line);
                if (ShowTrend)
                {
                    const int Radius = std::min((Bottom - Top) / 3, Dip(21));
                    DrawTrend(Surf, {Graph, Center - Radius, W - Inset, Center + Radius}, Item.Field,
                        Ink, Colors.Edge, Dip(2));
                }
            }

            const bool Counted = Latest.Frames || Latest.Dropped;
            const std::array<std::pair<const wchar_t*, std::wstring>, 3> Stats{{
                {Sending ? L"接收帧率" : L"发送帧率", Reading(Sending ? Latest.ReceiveFps : Latest.SendFps, 1, L"fps")},
                {L"累计接收", Counted ? std::to_wstring(Latest.Frames) + L" 帧" : L"—"},
                {L"呈现丢帧", Counted ? std::to_wstring(Latest.Dropped) + L" 帧" : L"—"},
            }};
            Surf.FillRoundRect({Dip(4), Footer, W - Dip(4), H - Dip(2)}, static_cast<float>(Dip(8)), Colors.Canvas, 255);
            const int Half = (H + Footer) / 2;
            for (int I = 0; I < 3; ++I)
            {
                const int X = W * I / 3, Right = W * (I + 1) / 3;
                if (I)
                    Surf.FillRoundRect({X, Footer + Dip(12), X + 1, H - Dip(12)}, 0, Colors.Edge, 255);
                Surf.RenderText(Owner, Small, Stats[I].first, {X, Footer + Dip(4), Right, Half},
                    Colors.Muted, Line | DT_CENTER);
                Surf.RenderText(Owner, Compact ? Small : Font, Stats[I].second.c_str(),
                    {X, Half - Dip(2), Right, H - Dip(6)}, Colors.Text, Line | DT_CENTER);
            }
            Surf.BlitTo(Dc, Box.left, Box.top);
        }

    private:
        // 每行使用独立量程。缺测时断开折线，切换到信令或发送指标时不拼接不同来源。
        void DrawTrend(GlassSurface& Surf, RECT Plot, double SessionMetrics::*Field,
            COLORREF Ink, COLORREF Edge, int Stroke) const
        {
            double Low = -1, High = -1;
            for (const auto& Sample : Samples)
            {
                const double V = Sample.*Field;
                if (V < 0)
                    continue;
                Low = Low < 0 ? V : std::min(Low, V);
                High = std::max(High, V);
            }
            Surf.FillRoundRect({Plot.left, Plot.bottom, Plot.right, Plot.bottom + 1}, 0, Edge, 170);
            if (High < 0)
                return;
            const double Span = std::max({High - Low, High * 0.1, 1.0});
            const double Min = std::max(0.0, (Low + High) / 2 - Span * 0.65);
            const float Width = static_cast<float>(Plot.right - Plot.left);
            const float Height = static_cast<float>(Plot.bottom - Plot.top);
            std::vector<std::pair<float, float>> Points;
            Points.reserve(Samples.size());
            const auto Flush = [&]()
            {
                FillAreaUnderPolyline(Surf, Points, Plot.bottom, Plot.top, Ink, 52);
                for (std::size_t I = 1; I < Points.size(); ++I)
                    Surf.StrokeLine(Points[I - 1].first, Points[I - 1].second, Points[I].first, Points[I].second,
                        std::max(1.2f, Stroke * 0.78f), Ink);
                if (Points.size() == 1)
                    Surf.FillCircle(Points.front().first, Points.front().second, Stroke * 0.8f, Ink);
                Points.clear();
            };
            int Slot = Capacity - static_cast<int>(Samples.size());
            for (const auto& Sample : Samples)
            {
                const float X = Plot.left + Width * Slot++ / (Capacity - 1);
                const double V = Sample.*Field;
                if (V < 0)
                {
                    Flush();
                    continue;
                }
                const float Y = Plot.bottom - Height * static_cast<float>((V - Min) / (Span * 1.3));
                Points.emplace_back(X, Y);
            }
            if (!Points.empty())
                Surf.FillCircle(Points.back().first, Points.back().second, Stroke * 1.55f, Ink);
            Flush();
        }
    };

} // namespace lr::windows::detail
