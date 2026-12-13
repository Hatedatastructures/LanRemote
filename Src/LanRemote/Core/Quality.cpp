#include <LanRemote/Core/Quality.hpp>
#include <LanRemote/Core/Input.hpp>

#include <algorithm>
#include <chrono>
#include <utility>

namespace lr
{
    namespace
    {
        constexpr auto SampleInterval = std::chrono::seconds{1};
        constexpr auto ContinuityWindow = std::chrono::seconds{3};
        constexpr auto DropCooldown = std::chrono::seconds{4};
        constexpr auto RestoreDelay = std::chrono::seconds{20};

        /** @brief 计算每秒编码的像素数。 */
        auto PixelRate(const VideoConfig& Video)
            -> std::uint64_t
        {
            return std::uint64_t{Video.MaxWidth} * Video.MaxHeight * Video.Fps;
        }

        /** @brief 检查两个档位的编码尺寸是否相同。 */
        auto HasSameSize(const VideoConfig& Left, const VideoConfig& Right)
            -> bool
        {
            return Left.MaxWidth == Right.MaxWidth && Left.MaxHeight == Right.MaxHeight;
        }
    } // namespace

    auto FitQuality(VideoConfig Video, unsigned Width, unsigned Height)
        -> VideoConfig
    {
        if (Width < 64 || Height < 64)
        {
            return Video;
        }
        Width = std::min(Width, Video.MaxWidth);
        Height = std::min(Height, Video.MaxHeight);
        const auto Fitted = FitVideo(
            {0, 0, static_cast<int>(Width), static_cast<int>(Height)}, Video.MaxWidth, Video.MaxHeight);
        if (Fitted.Width < 64 || Fitted.Height < 64)
        {
            return Video;
        }
        Video.MaxWidth = static_cast<unsigned>(Fitted.Width) & ~1u;
        Video.MaxHeight = static_cast<unsigned>(Fitted.Height) & ~1u;
        return Video;
    }

    auto FitStreamToSource(VideoFormat Format, unsigned SourceWidth, unsigned SourceHeight)
        -> VideoFormat
    {
        const auto Fitted = FitVideo({0, 0, static_cast<int>(std::min(Format.Width, SourceWidth)),
                                         static_cast<int>(std::min(Format.Height, SourceHeight))},
            SourceWidth, SourceHeight);
        Format.Width = static_cast<unsigned>(Fitted.Width) & ~1u;
        Format.Height = static_cast<unsigned>(Fitted.Height) & ~1u;
        return Format;
    }

    auto InitialSourceQuality(VideoConfig Video, const SourceCapabilities& Source, VideoCodec Codec,
        bool LocalPath, bool NativeH264)
        -> VideoConfig
    {
        const bool UsesH264 = Codec == VideoCodec::H264;
        unsigned LongEdge = 3840;
        unsigned ShortEdge = 2160;
        if (UsesH264 && !NativeH264)
        {
            LongEdge = 1920;
            ShortEdge = 1080;
        }
        const bool FitsH264PixelBudget =
            UsesH264 && std::max(Source.Width, Source.Height) <= LongEdge &&
            std::uint64_t{Source.Width} * Source.Height <= std::uint64_t{LongEdge} * ShortEdge;
        if (FitsH264PixelBudget)
        {
            // 像素预算允许时，保留比 16:9 更高的源分辨率。
            ShortEdge = LongEdge;
        }
        VideoFormat Bounds{LongEdge, ShortEdge, Video.Fps, Video.Kbps};
        if (Source.Width < Source.Height)
        {
            std::swap(Bounds.Width, Bounds.Height);
        }
        const auto Fitted = FitStreamToSource(Bounds, Source.Width, Source.Height);
        Video.Codec = Codec;
        Video.MaxWidth = Fitted.Width;
        Video.MaxHeight = Fitted.Height;
        if (Source.Refresh >= 15)
        {
            Video.Fps = std::min(Video.Fps, Source.Refresh);
        }
        if (Video.Kbps == AutomaticVideo.Kbps)
        {
            auto ReferenceKbps = 12'000u;
            if (LocalPath)
            {
                ReferenceKbps = 20'000u;
            }
            constexpr auto ReferencePixelRate = 1920ull * 1080 * 60;
            const auto Scaled = (std::uint64_t{ReferenceKbps} * PixelRate(Video) + ReferencePixelRate / 2) /
                                ReferencePixelRate;
            Video.Kbps =
                static_cast<unsigned>(std::clamp<std::uint64_t>(Scaled, 500, VideoBitrateLimit(Video)));
        }
        return Video;
    }

    AdaptiveQuality::AdaptiveQuality(VideoConfig Initial, QualityPolicy Policy)
        : Levels_{Initial}, AdaptToBandwidth_(Policy.Mode == QualityMode::Custom)
    {
        if (Policy.AdaptFps)
        {
            constexpr unsigned Rates[]{165, 144, 120, 90, 60, 45, 30};
            for (auto Rate : Rates)
            {
                if (Rate >= Levels_.back().Fps)
                {
                    continue;
                }
                auto Next = Levels_.back();
                Next.Fps = Rate;
                AppendLevel(Next, Initial, Policy.AdaptBitrate);
            }
        }
        if (Policy.AdaptSize)
        {
            constexpr std::pair<unsigned, unsigned> Sizes[]{
                {3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}, {960, 540}, {640, 360}};
            const auto Base = Levels_.back();
            const bool Portrait = Base.MaxHeight > Base.MaxWidth;
            for (auto [Width, Height] : Sizes)
            {
                if (Portrait)
                {
                    std::swap(Width, Height);
                }
                AppendLevel(FitQuality(Base, Width, Height), Initial, Policy.AdaptBitrate);
            }
        }
        if (Policy.AdaptFps && Levels_.back().Fps > 15)
        {
            auto Next = Levels_.back();
            Next.Fps = 15;
            AppendLevel(Next, Initial, Policy.AdaptBitrate);
        }
    }

    auto AdaptiveQuality::AppendLevel(VideoConfig Next, const VideoConfig& Initial, bool AdaptBitrate)
        -> void
    {
        const auto& Previous = Levels_.back();
        const bool IsDuplicate = HasSameSize(Next, Previous) && Next.Fps == Previous.Fps;
        if (IsDuplicate)
        {
            return;
        }
        const auto InitialPixelRate = PixelRate(Initial);
        if (AdaptBitrate && InitialPixelRate)
        {
            const auto Proportional = std::uint64_t{Initial.Kbps} * PixelRate(Next) / InitialPixelRate;
            Next.Kbps = static_cast<unsigned>(std::max<std::uint64_t>(500u, Proportional));
        }
        Levels_.push_back(Next);
    }

    auto AdaptiveQuality::Sample(QualitySample Observation, Clock::time_point Now)
        -> std::optional<QualityChange>
    {
        if (Levels_.size() < 2 || (LastSample_ && Now - *LastSample_ < SampleInterval))
        {
            return {};
        }
        const bool Continuous = LastSample_ && Now - *LastSample_ <= ContinuityWindow;
        LastSample_ = Now;
        if (!Continuous || !Observation.SenderActive)
        {
            ConsecutiveBad_ = 0;
            GoodSince_.reset();
        }
        if (!Observation.SenderActive)
        {
            return {};
        }
        const auto Available = std::uint64_t{Observation.AvailableKbps};
        const auto CurrentKbps = Levels_[Current_].Kbps;
        // 源分辨率预设已按链路调节编码码率，单独的估计下降不代表丢帧或迟到。
        // 避免先除后乘引入整数截断偏差：可用带宽低于当前档位码率即视为带宽受限。
        const bool LowBandwidth = AdaptToBandwidth_ && Available && Available < CurrentKbps;
        const bool Overload =
            Observation.Dropped >= 3 &&
            static_cast<double>(Observation.Dropped) > static_cast<double>(Observation.Received) * 0.05;
        if (LowBandwidth || Observation.NetworkPressure || Overload)
        {
            GoodSince_.reset();
            ConsecutiveBad_ = std::min(3u, ConsecutiveBad_ + 1);
            if (ConsecutiveBad_ >= 3 && Current_ + 1 < Levels_.size() &&
                (!LastChange_ || Now - *LastChange_ >= DropCooldown))
            {
                ConsecutiveBad_ = 0;
                LastChange_ = Now;
                auto Cause = QualityChange::Bandwidth;
                if (Overload)
                {
                    Cause = QualityChange::Presentation;
                }
                ++Current_;
                return QualityChange{Levels_[Current_], Cause};
            }
            return {};
        }
        ConsecutiveBad_ = 0;
        // 仅在存在有效带宽估计时校验 1.5x 恢复裕量；无带宽样本（如因呈现负载降档）不应永久阻止恢复。
        if (!Current_ ||
            (AdaptToBandwidth_ && Available &&
                Available * 2 < std::uint64_t{Levels_[Current_ - 1].Kbps} * 3))
        {
            GoodSince_.reset();
            return {};
        }
        if (!GoodSince_)
        {
            GoodSince_ = Now;
        }
        if (Now - *GoodSince_ < RestoreDelay)
        {
            return {};
        }
        GoodSince_.reset();
        LastChange_ = Now;
        --Current_;
        return QualityChange{Levels_[Current_], QualityChange::Restored};
    }
} // namespace lr
