#pragma once

#include <LanRemote/Media/DirectLan.hpp>

#include <algorithm>
#include <chrono>
#include <optional>

namespace lr::media::detail
{
    /** @brief 发送端 DirectLan BBR 反馈调码状态（含高负载瓶颈学习、随机丢包防误杀与满码模式锁定）。 */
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
            unsigned DesiredKbps, unsigned CurrentTargetKbps, Clock::time_point NowCtrl,
            bool ConstantBitrate = false) noexcept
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
            // 「码率实时打满」模式：跳过拥塞回退，始终将编码器锁定在用户设定码率上限。
            if (ConstantBitrate)
            {
                BottleneckKbps = 0;
                BbrKbps = MaxTarget;
                if (CurrentTargetKbps != MaxTarget)
                {
                    LastBbrChange = NowCtrl;
                    return MaxTarget;
                }
                return std::nullopt;
            }

            const unsigned FloorKbps = std::min(12000u, MaxTarget);
            const unsigned CleanDropFloor = std::min(MaxTarget, 35000u);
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
                // 正常升码保持 >=5% 滞回与 600ms 冷却避免频繁重配 NVENC；真实拥塞立即降码止血。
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
                // 仅在真正高吞吐拥塞（>=35 Mbps）时学习链路瓶颈，严禁把低负载无线随机丢包（如 14 Mbps）
                // 误当成链路物理上限导致整个会话被永久锁死在 11 Mbps 糊画！
                if (SampleKbps < 35000u)
                {
                    return;
                }
                const unsigned SafeSample = std::max(CleanDropFloor, (SampleKbps * Pct) / 100u);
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
                const bool RealCongestion =
                    (RttMs > InflateLimit && MinRttMs < 100.0) || Feedback.RxKbps >= 35000u;
                if (RealCongestion)
                {
                    UpdateBottleneck(Feedback.RxKbps, 92u);
                    unsigned Anchor = BbrKbps;
                    if (BottleneckKbps >= FloorKbps)
                    {
                        Anchor = std::min(Anchor, BottleneckKbps);
                    }
                    else if (Feedback.RxKbps >= CleanDropFloor)
                    {
                        Anchor = std::min(Anchor, Feedback.RxKbps);
                    }
                    BbrKbps = std::max(FloorKbps, (Anchor * 85u) / 100u);
                    return TryApply(BbrKbps, true);
                }
                // 低流量且 RTT 干净（<=CleanLimit）的偶发无线丢包：仅温和回撤 5% 且保底 >=35 Mbps，绝不误杀画质。
                BbrKbps = std::max(CleanDropFloor, (BbrKbps * 95u) / 100u);
                return TryApply(BbrKbps, false);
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
                const unsigned SoftCap =
                    BottleneckKbps >= FloorKbps ? std::min(MaxTarget, BottleneckKbps) : MaxTarget;
                // 若此前因轻度抖动降过码，只要存在实际活动流量（>=6 Mbps）且零丢包即可平稳恢复至 SoftCap；
                // 静止桌面（RxKbps == 0）绝不反弹突破瓶颈上限。
                const bool ActiveTraffic = Feedback.RxKbps >= 6000u;
                const bool Saturated = Feedback.RxKbps >= std::max(FloorKbps, (BbrKbps * 55u) / 100u);
                if (!ActiveTraffic || BbrKbps >= MaxTarget)
                {
                    CleanWindows = 0;
                    ProbeWindows = 0;
                    return std::nullopt;
                }
                ++CleanWindows;
                if (BbrKbps < SoftCap && CleanWindows >= 3)
                {
                    CleanWindows = 0;
                    BbrKbps = std::min(SoftCap, (BbrKbps * 110u) / 100u + 4000u);
                    return TryApply(BbrKbps, false);
                }
                if (Saturated && BottleneckKbps >= FloorKbps && SoftCap < MaxTarget)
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
