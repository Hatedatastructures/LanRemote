#pragma once

#include <LanRemote/Media/DirectLan.hpp>

#include <algorithm>
#include <chrono>
#include <optional>

namespace lr::media::detail
{
    /** @brief 发送端 DirectLan BBR 反馈调码状态（含实测链路瓶颈学习与静止防虚假爬升）。 */
    struct DirectSenderBbr
    {
        double MinRttMs = 999.0;
        Clock::time_point MinRttSince = Clock::now();
        unsigned LastDesiredKbps = 0;
        unsigned BbrKbps = 0;
        unsigned BottleneckKbps = 0;
        Clock::time_point LastBbrChange{};
        unsigned CleanWindows = 0;
        unsigned ProbeWindows = 0;
        unsigned InflateWindows = 0;

        explicit DirectSenderBbr(unsigned InitialDesiredKbps) noexcept
            : LastDesiredKbps(std::clamp(InitialDesiredKbps, 5000u, 500000u)),
              BbrKbps(LastDesiredKbps)
        {
        }

        /** @brief 消费一条接收端反馈并按需返回新目标码率（kbps）。 */
        [[nodiscard]] auto OnFeedback(const DirectLanTransport::FeedbackReport& Feedback,
            unsigned DesiredKbps, unsigned CurrentTargetKbps, Clock::time_point NowCtrl) noexcept
            -> std::optional<unsigned>
        {
            const unsigned MaxTarget = std::clamp(DesiredKbps, 5000u, 500000u);
            if (MaxTarget != LastDesiredKbps)
            {
                LastDesiredKbps = MaxTarget;
                BottleneckKbps = 0;
                CleanWindows = 0;
                ProbeWindows = 0;
                InflateWindows = 0;
                BbrKbps = MaxTarget;
                LastBbrChange = NowCtrl;
            }
            const unsigned FloorKbps = std::min(8000u, MaxTarget);
            BbrKbps = std::min(BbrKbps, MaxTarget);
            const double RttMs = static_cast<double>(Feedback.RttUs) / 1000.0;
            // 15 秒滑动重置 MinRttMs，防止早期极低 RTT 样本导致无线路由轻度漂移后永久误判拥塞。
            if (NowCtrl - MinRttSince >= std::chrono::seconds(15) && RttMs > 0.05)
            {
                MinRttMs = RttMs;
                MinRttSince = NowCtrl;
            }
            else if (RttMs > 0.05 && RttMs < MinRttMs)
            {
                MinRttMs = RttMs;
                MinRttSince = NowCtrl;
            }

            const auto TryApply = [&](unsigned Candidate, bool Urgent) -> std::optional<unsigned>
            {
                if (Candidate == CurrentTargetKbps)
                {
                    return std::nullopt;
                }
                const unsigned Diff = Candidate > CurrentTargetKbps
                    ? (Candidate - CurrentTargetKbps)
                    : (CurrentTargetKbps - Candidate);
                // 正常升码保持 >=5% 滞回与 600ms 冷却避免频繁重配 NVENC；拥塞丢包立即降码止血。
                const bool Significant = CurrentTargetKbps == 0 || Diff * 20u >= CurrentTargetKbps;
                const bool Cooled = Urgent || LastBbrChange == Clock::time_point{} ||
                    NowCtrl - LastBbrChange >= std::chrono::milliseconds(600);
                if (Significant && Cooled)
                {
                    LastBbrChange = NowCtrl;
                    return Candidate;
                }
                return std::nullopt;
            };

            const auto UpdateBottleneck = [&](unsigned SampleKbps, unsigned Pct) noexcept
            {
                if (SampleKbps < FloorKbps)
                {
                    return;
                }
                const unsigned SafeSample = std::max(FloorKbps, (SampleKbps * Pct) / 100u);
                if (BottleneckKbps == 0)
                {
                    BottleneckKbps = SafeSample;
                }
                else
                {
                    BottleneckKbps = std::min(BottleneckKbps, (BottleneckKbps + SafeSample) / 2u);
                }
            };

            const double InflateLimit = std::max(MinRttMs + 8.0, MinRttMs * 3.0);
            const double CleanLimit = std::max(MinRttMs + 3.5, MinRttMs * 2.0);
            if (Feedback.DeltaDropped > 0)
            {
                CleanWindows = 0;
                ProbeWindows = 0;
                InflateWindows = 0;
                UpdateBottleneck(Feedback.RxKbps, 92u);
                unsigned Anchor = BbrKbps;
                if (BottleneckKbps >= FloorKbps)
                {
                    Anchor = std::min(Anchor, BottleneckKbps);
                }
                else if (Feedback.RxKbps >= FloorKbps)
                {
                    Anchor = std::min(Anchor, Feedback.RxKbps);
                }
                BbrKbps = std::max(FloorKbps, (Anchor * 84u) / 100u);
                return TryApply(BbrKbps, true);
            }
            if (RttMs > InflateLimit && MinRttMs < 100.0)
            {
                CleanWindows = 0;
                ProbeWindows = 0;
                if (++InflateWindows >= 2)
                {
                    InflateWindows = 0;
                    UpdateBottleneck(Feedback.RxKbps, 94u);
                    unsigned Anchor = BbrKbps;
                    if (BottleneckKbps >= FloorKbps)
                    {
                        Anchor = std::min(Anchor, BottleneckKbps);
                    }
                    BbrKbps = std::max(FloorKbps, (Anchor * 88u) / 100u);
                    return TryApply(BbrKbps, true);
                }
                return std::nullopt;
            }
            if (RttMs <= CleanLimit || MinRttMs >= 100.0)
            {
                InflateWindows = 0;
                // 静止/低负载（App-Limited）期间严禁盲目拉高码率：防止停手 2 秒就反弹回 200Mbps 导致下次拖拽再爆缓冲！
                const bool Saturated = Feedback.RxKbps >= std::max(FloorKbps, (BbrKbps * 55u) / 100u);
                if (!Saturated || BbrKbps >= MaxTarget)
                {
                    CleanWindows = 0;
                    ProbeWindows = 0;
                    return std::nullopt;
                }
                ++CleanWindows;
                const unsigned SoftCap =
                    BottleneckKbps >= FloorKbps ? std::min(MaxTarget, BottleneckKbps) : MaxTarget;
                if (BbrKbps < SoftCap && CleanWindows >= 3)
                {
                    CleanWindows = 0;
                    BbrKbps = std::min(SoftCap, (BbrKbps * 108u) / 100u + 3000u);
                    return TryApply(BbrKbps, false);
                }
                if (BottleneckKbps >= FloorKbps && SoftCap < MaxTarget)
                {
                    // 已锁定链路瓶颈时仅在持续 3 秒满载零丢包后温和试探 +5%，杜绝高频撞墙振荡。
                    if (++ProbeWindows >= 15)
                    {
                        ProbeWindows = 0;
                        BottleneckKbps = std::min(MaxTarget, (BottleneckKbps * 105u) / 100u + 2000u);
                        BbrKbps = std::min(MaxTarget, BottleneckKbps);
                        return TryApply(BbrKbps, false);
                    }
                }
                return std::nullopt;
            }
            InflateWindows = 0;
            return std::nullopt;
        }
    };
} // namespace lr::media::detail
