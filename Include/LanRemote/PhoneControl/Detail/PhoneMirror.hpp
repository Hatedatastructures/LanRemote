#pragma once

/** @file
 * @brief 手机主屏镜像的编码尺寸选择与接收积压观测。
 */

#include <algorithm>
#include <cstdint>

namespace lr::phone::detail
{
    /** @brief 仅影响视频编码，保持手机桌面和触摸坐标系不变。 */
    enum class MirrorQuality
    {
        Automatic,
        Native,
        HighFps
    };

    /**
     * @brief 按显示区域的物理像素选取长边上限，窗口尺寸在边界附近波动时保留上次选择。
     * @param Quality 用户选定的档位。
     * @param StageEdge Windows 画面区域长边像素数。
     * @param SourceEdge 首次收到的主屏视频长边像素数。
     * @param Previous 上次请求的编码上限。
     * @return 协议中的长边上限。0 表示原画。
     */
    [[nodiscard]] constexpr auto MirrorLimit(MirrorQuality Quality, unsigned StageEdge,
        unsigned SourceEdge, std::uint16_t Previous)
        -> std::uint16_t
    {
        if (Quality == MirrorQuality::Native)
        {
            return 0;
        }
        if (Quality == MirrorQuality::HighFps)
        {
            return 2160;
        }
        const unsigned Threshold = Previous == 2160 ? 1408 : 1536;
        const std::uint16_t Limit = StageEdge >= Threshold ? 2160 : 1920;
        return SourceEdge > Limit ? Limit : 0;
    }

    /** @brief 解码输入积压时由接收线程丢弃依赖帧并请求同步，配置与恢复帧仍保留。 */
    [[nodiscard]] constexpr auto NeedPhoneResync(bool Independent, std::uint64_t Frames, std::uint64_t Bytes)
        -> bool
    {
        return !Independent && (Frames >= 8 || Bytes >= 2u * 1024u * 1024u);
    }

    /** @brief 只跳过已有更新画面在途的过期帧，静止画面的最后一帧仍要提交。 */
    [[nodiscard]] constexpr auto StalePhoneSample(std::uint64_t Arrival, std::uint64_t Latest,
        std::uint64_t Now, std::uint64_t LastDisplayed) -> bool
    {
        return Latest > Arrival && Latest - Arrival > 24000 && Now >= LastDisplayed && Now - LastDisplayed < 40000;
    }

    /** @brief 根据手机时间戳分散突发到达的帧。落后时跳过等待，空闲之后立即呈现首帧。 */
    class PhonePacer
    {
    public:
        [[nodiscard]] auto Deadline(std::uint64_t PtsUs, std::uint64_t NowUs, unsigned BudgetUs)
            -> std::uint64_t
        {
            const auto Delta = PtsUs - PreviousPts_;
            const bool Reset = !PreviousPts_ || PtsUs <= PreviousPts_ || Delta > 45000 ||
                NowUs - PreviousArrival_ > 50000;
            PreviousArrival_ = NowUs;
            PreviousPts_ = PtsUs;
            if (Reset || !BudgetUs)
            {
                Scheduled_ = NowUs;
                return NowUs;
            }
            // 保留源节奏。单帧额外等待严格受限，延误时不补播已经过时的时间片。
            Scheduled_ = std::clamp(Scheduled_ + Delta, NowUs, NowUs + BudgetUs);
            return Scheduled_;
        }
    private:
        std::uint64_t PreviousPts_ = 0;
        std::uint64_t PreviousArrival_ = 0;
        std::uint64_t Scheduled_ = 0;
    };

    /** @brief 利用两端时间增量估计相对最低延迟的积压，不要求手机和电脑时钟同步。 */
    class PhoneFrameLag
    {
    public:
        /**
         * @brief 编码器重启、长时间无画面或时间戳回退时重建基准。
         * @param SourceUs 手机帧时间戳，单位微秒。
         * @param ArrivalUs 电脑单调时钟接收时间，单位微秒。
         * @return 相对积压微秒数，不含显示阶段。
         */
        [[nodiscard]] auto Observe(std::uint64_t SourceUs, std::int64_t ArrivalUs)
            -> std::int64_t
        {
            if (PreviousUs_ == 0 || SourceUs <= PreviousUs_ || SourceUs - PreviousUs_ > 1000000 ||
                ArrivalUs - LastArrivalUs_ > 1000000)
            {
                LagUs_ = 0;
            }
            else
            {
                const auto SourceDelta = static_cast<std::int64_t>(SourceUs - PreviousUs_);
                LagUs_ = std::max<std::int64_t>(0, LagUs_ + ArrivalUs - LastArrivalUs_ - SourceDelta);
            }
            PreviousUs_ = SourceUs;
            LastArrivalUs_ = ArrivalUs;
            return LagUs_;
        }

    private:
        std::uint64_t PreviousUs_ = 0;
        std::int64_t LastArrivalUs_ = 0;
        std::int64_t LagUs_ = 0;
    };
}
