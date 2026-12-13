#include <LanRemote/Core/NetworkProfile.hpp>

#include <algorithm>
#include <cmath>

namespace lr
{
    namespace
    {
        constexpr auto BackoffCooldown = std::chrono::milliseconds{350};
        constexpr auto MinRttWindow = std::chrono::seconds{15};
    } // namespace

    auto ComputeAdaptiveFecPercent(double LossRate, unsigned MaxBurstLoss, StreamProfile Profile,
        MediaRoute Route, bool Keyframe) noexcept
        -> unsigned
    {
        const double ClampedLoss = std::clamp(LossRate, 0.0, 0.5);
        // 基础冗余：覆盖实测随机丢包（2x 裕量）+ 突发丢包额外余量。
        double Base = ClampedLoss * 180.0 + static_cast<double>(std::min(MaxBurstLoss, 10u)) * 2.5;
        unsigned Floor = 8;
        if (Profile == StreamProfile::LanUltraLowLatency ||
            (Profile == StreamProfile::Auto && Route == MediaRoute::Lan))
        {
            Floor = 8;
        }
        else if (Profile == StreamProfile::GamingHighLoad)
        {
            Floor = 15;
        }
        else if (Profile == StreamProfile::WanBalanced || Route == MediaRoute::Internet ||
            Route == MediaRoute::TurnUdp)
        {
            Floor = 15;
            Base += 5.0;
        }
        else if (Profile == StreamProfile::WeakNetwork || Route == MediaRoute::TurnTls)
        {
            Floor = 25;
            Base += 10.0;
        }
        if (Keyframe)
        {
            Base += 10.0;
            Floor = std::max(Floor, 20u);
        }
        const auto Percent = static_cast<unsigned>(std::lround(Base));
        return std::clamp(std::max(Percent, Floor), 5u, 50u);
    }

    NetworkAdaptationController::NetworkAdaptationController(unsigned MinKbps, unsigned MaxKbps,
        unsigned InitialKbps, StreamProfile Profile)
        : MinKbps_(std::max(300u, MinKbps)), MaxKbps_(std::max(MinKbps_, MaxKbps)),
          CurrentKbps_(std::clamp(InitialKbps, MinKbps_, MaxKbps_)), Profile_(Profile)
    {
    }

    auto NetworkAdaptationController::Update(const NetworkTelemetry& Sample, Clock::time_point Now)
        -> ProfileTuning
    {
        const double Rtt = std::max(0.0, Sample.RttMs);
        const double Jitter = std::max(0.0, Sample.JitterMs);
        const double Loss = std::clamp(Sample.LossRate, 0.0, 1.0);

        if (Rtt > 0.0)
        {
            if (MinRttMs_ <= 0.0 || Rtt < MinRttMs_ ||
                (MinRttStamp_ && Now - *MinRttStamp_ > MinRttWindow))
            {
                MinRttMs_ = Rtt;
                MinRttStamp_ = Now;
            }
            SmoothedRttMs_ = SmoothedRttMs_ <= 0.0 ? Rtt : (SmoothedRttMs_ * 0.75 + Rtt * 0.25);
        }

        // 延迟梯度检测（Bufferbloat）：RTT 相对基线膨胀超过阈值，在丢包爆炸前提前降载！
        const double InflationMs = (MinRttMs_ > 0.0) ? std::max(0.0, SmoothedRttMs_ - MinRttMs_) : 0.0;
        const bool IsLan = Sample.Route == MediaRoute::Lan;
        const double BloatThreshold = IsLan ? 8.0 : 25.0;
        const bool Bufferbloat = InflationMs >= BloatThreshold;
        const bool SevereLoss = Loss >= 0.06 || Sample.MaxBurstLoss >= 4;
        const bool ModerateLoss = Loss >= 0.015 || Sample.MaxBurstLoss >= 2;
        const bool ExtremeWeak = Loss >= 0.10 || InflationMs >= 80.0 || Jitter >= 35.0 ||
            Profile_ == StreamProfile::WeakNetwork;

        const bool CanBackoff = !LastBackoff_ || (Now - *LastBackoff_) >= BackoffCooldown;
        if (SevereLoss || (Bufferbloat && ModerateLoss))
        {
            CleanTicks_ = 0;
            if (CanBackoff)
            {
                // 严重拥塞/高丢包时快速乘性退避（保延迟不雪崩）。
                const double Factor = ExtremeWeak ? 0.65 : 0.75;
                CurrentKbps_ = std::clamp(static_cast<unsigned>(CurrentKbps_ * Factor), MinKbps_, MaxKbps_);
                LastBackoff_ = Now;
            }
        }
        else if (Bufferbloat || ModerateLoss)
        {
            CleanTicks_ = 0;
            if (CanBackoff)
            {
                // 轻度队列膨胀时温和下调 12%，提前排空路由器缓冲区。
                CurrentKbps_ = std::clamp(static_cast<unsigned>(CurrentKbps_ * 0.88), MinKbps_, MaxKbps_);
                LastBackoff_ = Now;
            }
        }
        else
        {
            ++CleanTicks_;
            // 连续无丢包无膨胀时平滑探测恢复，避免锯齿震荡。
            if (CleanTicks_ >= 2)
            {
                const unsigned Step = std::max(250u, CurrentKbps_ / 12u);
                CurrentKbps_ = std::min(MaxKbps_, CurrentKbps_ + Step);
            }
        }

        if (Sample.EstimatedKbps > 0)
        {
            // 留出 15%~25% 头部与 FEC 余量，防止编码码率顶死链路引起延迟飙升。
            const unsigned FecPreview =
                ComputeAdaptiveFecPercent(Loss, Sample.MaxBurstLoss, Profile_, Sample.Route, false);
            const double NetRatio = 100.0 / (105.0 + static_cast<double>(FecPreview));
            const unsigned SafeCap =
                std::clamp(static_cast<unsigned>(Sample.EstimatedKbps * NetRatio), MinKbps_, MaxKbps_);
            CurrentKbps_ = std::min(CurrentKbps_, SafeCap);
        }

        ProfileTuning Tuning;
        Tuning.TargetKbps = CurrentKbps_;
        Tuning.MaxKbps = MaxKbps_;
        Tuning.BufferbloatDetected = Bufferbloat;
        Tuning.ExtremeWeakNetwork = ExtremeWeak;
        Tuning.FecPercent =
            ComputeAdaptiveFecPercent(Loss, Sample.MaxBurstLoss, Profile_, Sample.Route, false);

        // 根据环境与实时抖动解算最小安全抖动缓冲。
        if (Profile_ == StreamProfile::LanUltraLowLatency || (Profile_ == StreamProfile::Auto && IsLan))
        {
            Tuning.JitterMs = ExtremeWeak ? 16u : static_cast<unsigned>(std::clamp(Jitter * 1.5 + 2.0, 2.0, 12.0));
            Tuning.EnablePacing = Bufferbloat || Loss >= 0.02;
            Tuning.SpatialAq = true;
            Tuning.AqStrength = 8;
        }
        else if (Profile_ == StreamProfile::GamingHighLoad)
        {
            Tuning.JitterMs = static_cast<unsigned>(std::clamp(Jitter * 1.5 + 4.0, 4.0, 20.0));
            Tuning.EnablePacing = !IsLan || Loss >= 0.01;
            Tuning.SpatialAq = true;
            Tuning.AqStrength = 10;
        }
        else if (Profile_ == StreamProfile::TrueColorText)
        {
            Tuning.JitterMs = static_cast<unsigned>(
                std::clamp(Jitter * 2.0 + (IsLan && !ExtremeWeak ? 4.0 : 25.0), 4.0, 90.0));
            Tuning.EnablePacing = !IsLan || ExtremeWeak || Bufferbloat || Loss >= 0.02;
            Tuning.SpatialAq = true;
            Tuning.AqStrength = 12;
            Tuning.PreferSharpnessOverFps = true;
        }
        else if (ExtremeWeak)
        {
            // 弱网下用适度缓冲 + 高 RS-FEC + Pacing 稳住不黑屏、不花屏，同时拒绝无限制缓冲膨胀。
            const double JitterTarget = std::clamp(Jitter * 2.2 + 28.0, 35.0, 120.0);
            Tuning.JitterMs = static_cast<unsigned>(JitterTarget);
            Tuning.EnablePacing = true;
            Tuning.SpatialAq = true;
            Tuning.AqStrength = 6;
        }
        else
        {
            // 公网均衡档（WAN / TURN UDP / TURN TLS）
            const double BaseWan = Sample.Route == MediaRoute::TurnTls ? 45.0 : 20.0;
            Tuning.JitterMs = static_cast<unsigned>(std::clamp(Jitter * 2.0 + BaseWan, 15.0, 95.0));
            Tuning.EnablePacing = true;
            Tuning.SpatialAq = true;
            Tuning.AqStrength = 8;
        }
        return Tuning;
    }

    auto KeyframeLimiter::AllowRequest(Clock::time_point Now, double RttMs) noexcept
        -> bool
    {
        const auto MinMs = static_cast<std::int64_t>(std::clamp(RttMs * 2.0, 250.0, 1500.0));
        const auto Cooldown = std::chrono::milliseconds(MinMs);
        if (LastRequest_ && (Now - *LastRequest_) < Cooldown)
        {
            return false;
        }
        LastRequest_ = Now;
        return true;
    }

    auto PacketPacer::ShardIntervalUs(std::size_t TotalBytes, std::size_t ShardCount, unsigned TargetKbps,
        unsigned Fps, bool EnablePacing) noexcept
        -> std::uint32_t
    {
        if (!EnablePacing || ShardCount <= 1 || TargetKbps == 0 || Fps == 0)
        {
            return 0;
        }
        // 预算时长：把分片均匀散布在最多 45% 的帧周期内（如 60fps 下最多 7.5ms，120fps 下 3.75ms），
        // 既避免大帧微秒突发撑爆公网路由小缓冲，又绝不跨帧引入额外延迟。
        const double FrameUs = 1'000'000.0 / static_cast<double>(Fps);
        const double MaxSpreadUs = FrameUs * 0.45;
        // 估算链路 1.5x 突发速率下的自然排空时间
        const double WireRateUs =
            (static_cast<double>(TotalBytes) * 8.0 * 1000.0) / (static_cast<double>(TargetKbps) * 1.5);
        const double SpreadUs = std::min(MaxSpreadUs, WireRateUs);
        const double PerShard = SpreadUs / static_cast<double>(ShardCount - 1);
        return static_cast<std::uint32_t>(std::clamp(PerShard, 0.0, 2000.0));
    }
} // namespace lr
