#pragma once

/** @file
 * @brief 声明视频分辨率、码率和质量档位的选择逻辑。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace lr
{

    /** @brief 指定视频尺寸的来源。 */
    enum class VideoSizeMode
    {
        /** @brief 使用指定尺寸。 */
        Fixed,
        /** @brief 根据会话视口选择尺寸。 */
        Viewport,
        /** @brief 根据采集源选择尺寸。 */
        Source
    };
    /** @brief 标识视频质量策略。 */
    enum class QualityMode
    {
        /** @brief 使用用户指定的设置。 */
        Custom,
        /** @brief 使用性能预设。 */
        Performance,
        /** @brief 使用兼容性预设。 */
        Compatibility
    };

    /** @brief 保存会话启用的质量调整设置。 */
    struct QualityPolicy
    {
        /** @brief 选择确定视频尺寸的依据。 */
        VideoSizeMode SizeMode = VideoSizeMode::Fixed;
        /** @brief 是否构造较低帧率的质量档位。 */
        bool AdaptFps = false;
        /** @brief 是否构造较低分辨率的质量档位。 */
        bool AdaptSize = false;
        /** @brief 是否按像素率缩放降档码率。 */
        bool AdaptBitrate = true;
        /** @brief 当前使用的策略类别。 */
        QualityMode Mode = QualityMode::Custom;
        /** @brief 是否跟随显示刷新率。 */
        bool FollowRefresh = false;
        /**
         * @brief 比较两份质量策略。
         * @param Other 另一份策略。
         * @return 全部设置都相同时返回真。
         */
        bool operator==(const QualityPolicy& Other) const = default;
    };

    inline constexpr QualityPolicy AutomaticQuality{
        VideoSizeMode::Source, true, false, true, QualityMode::Performance, true};
    inline constexpr QualityPolicy CompatibilityQuality{
        VideoSizeMode::Source, true, false, true, QualityMode::Compatibility};

    /**
     * @brief 按请求尺寸缩小视频上限并保持宽高比。
     * @param Video 原有配置。
     * @param Width 可用宽度，单位为像素。
     * @param Height 可用高度，单位为像素。
     * @return 使用偶数尺寸的配置。拟合后不足最小尺寸时返回原配置。
     */
    [[nodiscard]] auto FitQuality(VideoConfig Video, unsigned Width, unsigned Height)
        -> VideoConfig;

    /**
     * @brief 在请求尺寸内按采集源的宽高比拟合视频流。
     * @param Format 请求的视频格式。
     * @param SourceWidth 采集源宽度，单位为像素。
     * @param SourceHeight 采集源高度，单位为像素。
     * @return 使用偶数尺寸的视频格式，保留帧率和码率。
     */
    [[nodiscard]] auto FitStreamToSource(VideoFormat Format, unsigned SourceWidth, unsigned SourceHeight)
        -> VideoFormat;

    /**
     * @brief 按采集源、编码器和链路选择启动质量。
     * @param Video 作为起点的用户配置。
     * @param Source 对端采集源能力。
     * @param Codec 已选定的编码器。
     * @param LocalPath 为真时按本地链路估算默认码率。
     * @param NativeH264 为真时允许原生会话使用较大的 H.264 尺寸。
     * @return 拟合并限制帧率、自动码率后的配置。
     */
    [[nodiscard]] auto InitialSourceQuality(VideoConfig Video, const SourceCapabilities& Source,
        VideoCodec Codec, bool LocalPath, bool NativeH264 = false)
        -> VideoConfig;

    /** @brief 保存一次网络和呈现质量观测。 */
    struct QualitySample
    {
        /** @brief 可用码率估计，零表示未知。 */
        unsigned AvailableKbps = 0;
        /** @brief 本次窗口收到的帧数。 */
        std::uint64_t Received = 0;
        /** @brief 本次窗口丢弃的帧数。 */
        std::uint64_t Dropped = 0;
        /** @brief 发送端是否正在输出视频。 */
        bool SenderActive = false;
        /** @brief 链路是否有额外的网络压力。 */
        bool NetworkPressure = false;
    };

    /** @brief 携带新档位和本次调整的原因。 */
    struct QualityChange
    {
        /** @brief 调整后的视频配置。 */
        VideoConfig Video;

        /** @brief 标识触发质量调整的观测。 */
        enum Reason
        {
            /** @brief 链路带宽不足或有压力。 */
            Bandwidth,
            /** @brief 呈现丢帧超过阈值。 */
            Presentation,
            /** @brief 观测稳定，向初始档位恢复。 */
            Restored
        };
        /** @brief 本次调整的触发原因。 */
        enum Reason Reason;
    };

    /** @brief 根据连续采样在预设质量档位之间调整。 */
    class AdaptiveQuality
    {
    public:
        /**
         * @brief 依据初始配置和策略构造质量档位。
         * @param Initial 最高档位的视频配置。
         * @param Policy 确定可调整的维度。
         */
        AdaptiveQuality(VideoConfig Initial, QualityPolicy Policy);

        /**
         * @brief 提交一次采样并更新降级或恢复计时。
         * @param Observation 本次网络和呈现观测。
         * @param Now 按顺序提供的单调时钟时间。
         * @return 新档位，无变化时返回空值。
         */
        auto Sample(QualitySample Observation, Clock::time_point Now)
            -> std::optional<QualityChange>;

    private:
        /**
         * @brief 过滤相邻重复档位并按策略缩放码率。
         * @param Next 候选档位。
         * @param Initial 用于计算比例的最高档位。
         * @param AdaptBitrate 是否按像素率缩放码率。
         */
        auto AppendLevel(VideoConfig Next, const VideoConfig& Initial, bool AdaptBitrate)
            -> void;

        /** @brief 按质量由高至低排列的档位。 */
        std::vector<VideoConfig> Levels_;
        /** @brief 降档时是否单独考虑带宽估计。 */
        bool AdaptToBandwidth_ = true;
        /** @brief 当前档位的下标。 */
        std::size_t Current_ = 0;
        /** @brief 连续观测到压力的次数。 */
        unsigned ConsecutiveBad_ = 0;
        /** @brief 本轮连续良好观测的起点。 */
        std::optional<Clock::time_point> GoodSince_;
        /** @brief 最近一次计入决策的采样。 */
        std::optional<Clock::time_point> LastSample_;
        /** @brief 最近一次质量调整的时间。 */
        std::optional<Clock::time_point> LastChange_;
    };

} // namespace lr
