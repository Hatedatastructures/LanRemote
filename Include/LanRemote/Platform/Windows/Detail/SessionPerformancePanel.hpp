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

        static void StrokeBorder(GlassSurface& Surf, const RECT& R, float Radius, COLORREF Color,
            std::uint8_t Alpha) noexcept
        {
            if (!Surf.Pixels || R.right <= R.left || R.bottom <= R.top)
                return;
            const int X0 = std::max(0, static_cast<int>(R.left));
            const int Y0 = std::max(0, static_cast<int>(R.top));
            const int X1 = std::min(Surf.Width, static_cast<int>(R.right));
            const int Y1 = std::min(Surf.Height, static_cast<int>(R.bottom));
            const float Rad = std::min(Radius, std::min((R.right - R.left) * 0.5f, (R.bottom - R.top) * 0.5f));
            const int Pad = static_cast<int>(std::ceil(Rad)) + 1;
            const int SkipX0 = std::clamp(static_cast<int>(R.left) + Pad, X0, X1);
            const int SkipX1 = std::clamp(static_cast<int>(R.right) - Pad, SkipX0, X1);
            const int SkipY0 = std::clamp(static_cast<int>(R.top) + Pad, Y0, Y1);
            const int SkipY1 = std::clamp(static_cast<int>(R.bottom) - Pad, SkipY0, Y1);
            const auto DrawPixel = [&](int X, int Y, float Dy)
            {
                const float Px = static_cast<float>(X) + 0.5f;
                const float Py = static_cast<float>(Y) + 0.5f;
                const float Dx = Px < R.left + Rad ? (R.left + Rad - Px)
                    : Px > R.right - Rad           ? (Px - (R.right - Rad))
                                                   : 0.0f;
                float DistFromEdge = 0.0f;
                if (Dx > 0.0f && Dy > 0.0f)
                {
                    DistFromEdge = std::abs(std::sqrt(Dx * Dx + Dy * Dy) - (Rad - 0.5f));
                }
                else
                {
                    const float EdgeDist = std::min({Px - R.left, R.right - Px, Py - R.top, R.bottom - Py});
                    DistFromEdge = std::abs(EdgeDist - 0.5f);
                }
                if (DistFromEdge < 0.85f)
                {
                    const float Cov = std::clamp(1.0f - DistFromEdge / 0.85f, 0.0f, 1.0f);
                    Surf.BlendPixel(X, Y, Color, static_cast<std::uint8_t>(Cov * Alpha));
                }
            };
            // 仅扫描卡片边框带，完全跳过内部 95%+ 空白像素
            for (int Y = Y0; Y < Y1; ++Y)
            {
                const float Py = static_cast<float>(Y) + 0.5f;
                const float Dy = Py < R.top + Rad ? (R.top + Rad - Py)
                    : Py > R.bottom - Rad         ? (Py - (R.bottom - Rad))
                                                  : 0.0f;
                if (Y >= SkipY0 && Y < SkipY1)
                {
                    for (int X = X0; X < std::min(X1, static_cast<int>(R.left) + 2); ++X) DrawPixel(X, Y, Dy);
                    for (int X = std::max(X0, static_cast<int>(R.right) - 2); X < X1; ++X) DrawPixel(X, Y, Dy);
                }
                else
                {
                    for (int X = X0; X < X1; ++X) DrawPixel(X, Y, Dy);
                }
            }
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
                const int StartX = std::max(0, static_cast<int>(std::floor(std::min(X0, X1))));
                const int EndX = std::min(Surf.Width - 1, static_cast<int>(std::ceil(std::max(X0, X1))));
                const float SpanX = std::max(0.001f, X1 - X0);
                for (int X = StartX; X <= EndX; ++X)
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
            for (auto* Value : {&Sample.SendFps, &Sample.ReceiveFps, &Sample.RtpMbps, &Sample.MediaRttMs})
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

        void DrawDashboard(HWND Owner, HDC Dc, RECT Box, int Dpi, HFONT Font, HFONT SmallFont, HFONT Heading,
            const SessionPalette& Colors, bool Dark, std::wstring_view DeviceName, std::wstring_view StatusText,
            unsigned VideoW, unsigned VideoH) const
        {
            const int W = std::max(1, static_cast<int>(Box.right - Box.left));
            const int H = std::max(1, static_cast<int>(Box.bottom - Box.top));
            const auto Dip = [Dpi](int N) { return MulDiv(N, Dpi ? Dpi : 96, 96); };

            GlassSurface Surf(Dc, W, H, false, Colors.Field);
            const auto Latest = Samples.empty() ? SessionMetrics{} : Samples.back();
            const double LiveFps = Latest.ReceiveFps >= 0 ? Latest.ReceiveFps : Latest.SendFps;
            const double LiveRtt = Latest.MediaRttMs >= 0 ? Latest.MediaRttMs : Latest.SignalingRttMs;

            const COLORREF CardBg = Dark ? Tint(0x32353B) : Tint(0xF6F7F9);
            const COLORREF CardBorder = Dark ? Tint(0x454952) : Tint(0xE4E7EC);
            const COLORREF FpsColor = Dark ? RGB(52, 211, 153) : RGB(16, 163, 117);
            const COLORREF RttColor = LiveRtt < 0 ? Colors.Muted
                : LiveRtt <= 20.0                 ? (Dark ? RGB(52, 211, 153) : RGB(16, 163, 117))
                : LiveRtt <= 50.0                 ? (Dark ? RGB(251, 191, 36) : RGB(217, 119, 6))
                                                  : (Dark ? RGB(248, 113, 113) : RGB(220, 38, 38));
            const COLORREF MbpsColor = Dark ? RGB(96, 165, 250) : RGB(37, 99, 235);
            const COLORREF CodecColor = Dark ? RGB(192, 132, 252) : RGB(124, 58, 237);

            const int Gap = Dip(8);
            const int CardH = Dip(58);
            const int HalfW = (W - Gap) / 2;

            struct KpiCard
            {
                const wchar_t* Title;
                std::wstring Value;
                std::wstring Sub;
                COLORREF Dot;
            };
            const std::wstring FpsVal = LiveFps >= 0 ? (Number(LiveFps, 0) + L" fps") : L"--";
            const std::wstring FpsSub = Latest.SendFps >= 0 ? (L"发送 " + Number(Latest.SendFps, 0) + L" fps") : L"等待画面";
            const std::wstring RttVal = LiveRtt >= 0 ? (Number(LiveRtt, LiveRtt < 10.0 ? 1 : 0) + L" ms") : L"--";
            const std::wstring RttSub = LiveRtt < 0 ? L"测量中"
                : LiveRtt <= 15.0                   ? L"极速直连"
                : LiveRtt <= 40.0                   ? L"连接稳定"
                                                    : L"网络波动";
            const std::wstring RateVal = Latest.RtpMbps >= 0 ? (Number(Latest.RtpMbps, 1) + L" Mbps") : L"--";
            const std::wstring RateSub = Latest.Dropped > 0
                ? (L"丢帧 " + std::to_wstring(Latest.Dropped))
                : L"零丢帧传输";
            const std::wstring CodecVal = !Latest.Codec.empty() ? Latest.Codec : L"硬件加速";
            const std::wstring SizeSub = (VideoW && VideoH)
                ? (std::to_wstring(VideoW) + L" × " + std::to_wstring(VideoH))
                : L"协商画面中";

            const std::array<KpiCard, 4> Cards{{
                {L"实时帧率", FpsVal, FpsSub, FpsColor},
                {L"端到端延迟", RttVal, RttSub, RttColor},
                {L"实时码率", RateVal, RateSub, MbpsColor},
                {L"编码格式", CodecVal, SizeSub, CodecColor},
            }};

            // 1. 2×2 现代 KPI 指标卡片
            for (int I = 0; I < 4; ++I)
            {
                const int Col = I % 2;
                const int Row = I / 2;
                const int X = Col == 0 ? 0 : HalfW + Gap;
                const int Y = Row * (CardH + Gap);
                const int Cw = Col == 0 ? HalfW : (W - X);
                const RECT Card{X, Y, X + Cw, Y + CardH};
                Surf.FillRoundRect(Card, static_cast<float>(Dip(9)), CardBg, 255);
                StrokeBorder(Surf, Card, static_cast<float>(Dip(9)), CardBorder, 255);

                const int PadX = Dip(11);
                Surf.FillCircle(static_cast<float>(X + PadX + Dip(3)), static_cast<float>(Y + Dip(14)),
                    static_cast<float>(Dip(3)), Cards[I].Dot);
                RECT TitleRc{X + PadX + Dip(10), Y + Dip(5), X + Cw - PadX, Y + Dip(22)};
                Surf.RenderText(Owner, SmallFont ? SmallFont : Font, Cards[I].Title, TitleRc, Colors.Muted,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                RECT ValRc{X + PadX, Y + Dip(21), X + Cw - PadX, Y + Dip(42)};
                Surf.RenderText(Owner, Heading ? Heading : Font, Cards[I].Value.c_str(), ValRc, Colors.Text,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                RECT SubRc{X + PadX, Y + Dip(40), X + Cw - PadX, Y + CardH - Dip(3)};
                Surf.RenderText(Owner, SmallFont ? SmallFont : Font, Cards[I].Sub.c_str(), SubRc, Colors.Muted,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            }

            // 2. 内建抗锯齿实时折线图卡片（帧率主曲线 + 渐变面积填充 + 延迟辅助曲线）
            int CursorY = 2 * CardH + 2 * Gap;
            const int InfoCardH = Dip(132);
            const int ChartH = std::max(Dip(116), H - CursorY - InfoCardH - Gap);
            const RECT ChartCard{0, CursorY, W, std::min(H, CursorY + ChartH)};
            Surf.FillRoundRect(ChartCard, static_cast<float>(Dip(10)), CardBg, 255);
            StrokeBorder(Surf, ChartCard, static_cast<float>(Dip(10)), CardBorder, 255);

            const int ChartPad = Dip(12);
            RECT ChartTitle{ChartPad, ChartCard.top + Dip(8), W - Dip(132), ChartCard.top + Dip(26)};
            Surf.RenderText(Owner, Font, L"实时帧率与延迟趋势", ChartTitle, Colors.Text,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            // 右上角图例
            const int LegY = ChartCard.top + Dip(17);
            const int LegRttX = W - Dip(54);
            const int LegFpsX = W - Dip(116);
            Surf.FillCircle(static_cast<float>(LegFpsX), static_cast<float>(LegY), static_cast<float>(Dip(3)), FpsColor);
            RECT FpsLegRc{LegFpsX + Dip(6), ChartCard.top + Dip(8), LegRttX - Dip(6), ChartCard.top + Dip(26)};
            Surf.RenderText(Owner, SmallFont ? SmallFont : Font, L"帧率", FpsLegRc, Colors.Muted,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            const COLORREF RttCurveColor = Dark ? RGB(251, 191, 36) : RGB(217, 119, 6);
            Surf.FillCircle(static_cast<float>(LegRttX), static_cast<float>(LegY), static_cast<float>(Dip(3)), RttCurveColor);
            RECT RttLegRc{LegRttX + Dip(6), ChartCard.top + Dip(8), W - ChartPad, ChartCard.top + Dip(26)};
            Surf.RenderText(Owner, SmallFont ? SmallFont : Font, L"延迟", RttLegRc, Colors.Muted,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            const RECT Plot{Dip(34), ChartCard.top + Dip(32), W - Dip(12), ChartCard.bottom - Dip(14)};
            double PeakFps = -1.0;
            double PeakRtt = -1.0;
            for (const auto& S : Samples)
            {
                const double F = S.ReceiveFps >= 0 ? S.ReceiveFps : S.SendFps;
                PeakFps = std::max(PeakFps, F);
                const double R = S.MediaRttMs >= 0 ? S.MediaRttMs : S.SignalingRttMs;
                PeakRtt = std::max(PeakRtt, R);
            }

            if (PeakFps < 0 || Plot.right <= Plot.left + 8 || Plot.bottom <= Plot.top + 8)
            {
                Surf.RenderText(Owner, SmallFont ? SmallFont : Font, L"正在采集实时性能曲线…", Plot, Colors.Muted,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            else
            {
                const double FpsCeiling = PeakFps <= 60.0 ? 60.0
                    : PeakFps <= 120.0                    ? 120.0
                    : PeakFps <= 144.0                    ? 144.0
                                                          : std::ceil(PeakFps / 30.0) * 30.0;
                const double RttCeiling = std::max(25.0, std::ceil(std::max(PeakRtt, 1.0) / 10.0) * 10.0);

                // 3 条柔和水平参考线与左侧刻度
                const COLORREF GridCol = Dark ? RGB(255, 255, 255) : RGB(0, 0, 0);
                for (int Step = 0; Step < 3; ++Step)
                {
                    const int Gy = Plot.top + MulDiv(Step, Plot.bottom - Plot.top, 2);
                    RECT LineRc{Plot.left, Gy, Plot.right, Gy + 1};
                    Surf.FillRoundRect(LineRc, 0.0f, GridCol, Dark ? 18 : 14);
                    const double TickVal = FpsCeiling * (2 - Step) / 2.0;
                    RECT TickRc{Dip(4), Gy - Dip(8), Plot.left - Dip(5), Gy + Dip(8)};
                    Surf.RenderText(Owner, SmallFont ? SmallFont : Font, Number(TickVal, 0).c_str(), TickRc,
                        Colors.Muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }

                std::vector<std::pair<float, float>> FpsPts;
                std::vector<std::pair<float, float>> RttPts;
                FpsPts.reserve(Samples.size());
                RttPts.reserve(Samples.size());
                const int BaseSlot = Capacity - static_cast<int>(Samples.size());
                for (int I = 0; I < static_cast<int>(Samples.size()); ++I)
                {
                    const auto& S = Samples[static_cast<std::size_t>(I)];
                    const float X = static_cast<float>(Plot.left) +
                        static_cast<float>(BaseSlot + I) * static_cast<float>(Plot.right - Plot.left) /
                            static_cast<float>(Capacity - 1);
                    const double F = S.ReceiveFps >= 0 ? S.ReceiveFps : S.SendFps;
                    if (F >= 0)
                    {
                        const float Y = static_cast<float>(Plot.bottom) -
                            static_cast<float>(std::clamp(F / FpsCeiling, 0.0, 1.0) * (Plot.bottom - Plot.top));
                        FpsPts.emplace_back(X, Y);
                    }
                    const double R = S.MediaRttMs >= 0 ? S.MediaRttMs : S.SignalingRttMs;
                    if (R >= 0)
                    {
                        const float Y = static_cast<float>(Plot.bottom) -
                            static_cast<float>(std::clamp(R / RttCeiling, 0.0, 1.0) * (Plot.bottom - Plot.top));
                        RttPts.emplace_back(X, Y);
                    }
                }

                // 帧率曲线下方渐变填充 + 抗锯齿主折线
                FillAreaUnderPolyline(Surf, FpsPts, Plot.bottom, Plot.top, FpsColor, Dark ? 56 : 44);
                const float StrokeW = std::max(1.6f, static_cast<float>(Dip(2)));
                for (std::size_t I = 0; I + 1 < RttPts.size(); ++I)
                {
                    Surf.StrokeLine(RttPts[I].first, RttPts[I].second, RttPts[I + 1].first, RttPts[I + 1].second,
                        std::max(1.2f, StrokeW * 0.75f), RttCurveColor);
                }
                for (std::size_t I = 0; I + 1 < FpsPts.size(); ++I)
                {
                    Surf.StrokeLine(FpsPts[I].first, FpsPts[I].second, FpsPts[I + 1].first, FpsPts[I + 1].second,
                        StrokeW, FpsColor);
                }
                if (!FpsPts.empty())
                {
                    const auto& End = FpsPts.back();
                    Surf.FillCircle(End.first, End.second, static_cast<float>(Dip(3)), FpsColor);
                }
                if (!RttPts.empty())
                {
                    const auto& End = RttPts.back();
                    Surf.FillCircle(End.first, End.second, static_cast<float>(Dip(2)), RttCurveColor);
                }
            }

            // 3. 结构化连接详情信息卡片（替代原先粗糙的 Win32 多行 EDIT 文本框）
            const int InfoTop = ChartCard.bottom + Gap;
            if (H - InfoTop >= Dip(72))
            {
                const RECT InfoCard{0, InfoTop, W, H};
                Surf.FillRoundRect(InfoCard, static_cast<float>(Dip(10)), CardBg, 255);
                StrokeBorder(Surf, InfoCard, static_cast<float>(Dip(10)), CardBorder, 255);

                const std::wstring DevStr(DeviceName.empty() ? L"远端设备" : DeviceName);
                const std::wstring StatStr(StatusText.empty() ? L"已连接" : StatusText);
                const std::wstring FrameSummary = (Latest.Frames || Latest.Dropped)
                    ? (std::to_wstring(Latest.Frames) + L" 帧 / 丢 " + std::to_wstring(Latest.Dropped))
                    : L"等待采样";
                const std::wstring FpsPair = (Latest.SendFps >= 0 || Latest.ReceiveFps >= 0)
                    ? (Reading(Latest.SendFps, 1, L"") + L" / " + Reading(Latest.ReceiveFps, 1, L"fps"))
                    : L"等待采样";

                const std::array<std::pair<const wchar_t*, std::wstring>, 4> Rows{{
                    {L"被控设备", DevStr},
                    {L"连接状态", StatStr},
                    {L"发送 / 接收", FpsPair},
                    {L"累计 / 丢帧", FrameSummary},
                }};
                const int InnerPad = Dip(12);
                const int RowCount = static_cast<int>(Rows.size());
                const int UsableH = std::max(1, static_cast<int>(InfoCard.bottom - InfoCard.top) - Dip(12));
                const int RowH = std::max(1, UsableH / RowCount);
                const COLORREF SepCol = Dark ? RGB(255, 255, 255) : RGB(0, 0, 0);
                for (int I = 0; I < RowCount; ++I)
                {
                    const int Ry = InfoCard.top + Dip(6) + I * RowH;
                    if (I > 0)
                    {
                        RECT Sep{InnerPad, Ry, W - InnerPad, Ry + 1};
                        Surf.FillRoundRect(Sep, 0.0f, SepCol, Dark ? 16 : 12);
                    }
                    RECT KeyRc{InnerPad, Ry, Dip(98), Ry + RowH};
                    RECT ValRc{Dip(102), Ry, W - InnerPad, Ry + RowH};
                    Surf.RenderText(Owner, SmallFont ? SmallFont : Font, Rows[I].first, KeyRc, Colors.Muted,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                    Surf.RenderText(Owner, SmallFont ? SmallFont : Font, Rows[I].second.c_str(), ValRc, Colors.Text,
                        DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                }
            }

            Surf.BlitTo(Dc, Box.left, Box.top);
        }

        void Draw(HDC Dc, RECT Box, int Dpi, HFONT Font, HFONT Heading, const SessionPalette& Colors) const
        {
            DrawDashboard(nullptr, Dc, Box, Dpi, Font, Font, Heading, Colors, false, L"", L"", 0, 0);
        }
    };

} // namespace lr::windows::detail
