#pragma once

/** @file
 * @brief 声明多环境自适应拥塞控制、延迟梯度防 Bufferbloat、动态 RS-FEC、发包平滑 Pacer 与关键帧防风暴限流器。
 */

#include <LanRemote/Core/WireVideo.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace lr
{
    /** @brief 实时链路遥测样本，驱动公网、弱网与局域网全环境自适应决策。 */
    struct NetworkTelemetry
    {
        /** @brief 当前往返延迟（毫秒）。 */
        double RttMs = 0.0;
        /** @brief 当前到达抖动（毫秒）。 */
        double JitterMs = 0.0;
        /** @brief 近期丢包率，范围 [0.0, 1.0]。 */
        double LossRate = 0.0;
        /** @brief 近期观测到的最大连续突发丢包长度（分片数）。 */
        unsigned MaxBurstLoss = 0;
        /** @brief 可用带宽估计（Kbps），0 表示暂无外部估计。 */
        unsigned EstimatedKbps = 0;
        /** @brief 当前链路路由类型。 */
        MediaRoute Route = MediaRoute::Lan;
    };

    /** @brief 针对当前环境与实时遥测解算出的综合传输与编码调优参数。 */
    struct ProfileTuning
    {
        /** @brief 建议接收抖动缓冲（毫秒）。 */
        unsigned JitterMs = 4;
        /** @brief 建议 RS-FEC 冗余百分比（P 帧基准，关键帧会自动进一步加固）。 */
        unsigned FecPercent = 12;
        /** @brief 建议目标编码码率（Kbps）。 */
        unsigned TargetKbps = 20000;
        /** @brief 建议允许的编码器码率上限（Kbps）。 */
        unsigned MaxKbps = 50000;
        /** @brief 是否开启微突发发包平滑 Pacing（公网/弱网防家用路由小缓冲丢包）。 */
        bool EnablePacing = false;
        /** @brief 是否开启编码器 Spatial-AQ（保护游戏暗部与文字锐度）。 */
        bool SpatialAq = true;
        /** @brief Spatial-AQ 强度（1..15）。 */
        unsigned AqStrength = 8;
        /** @brief 拥塞时是否优先降帧率而非降分辨率（真彩文字/办公清晰模式）。 */
        bool PreferSharpnessOverFps = false;
        /** @brief 当前是否检测到公网/弱网队列膨胀（Bufferbloat）。 */
        bool BufferbloatDetected = false;
        /** @brief 当前是否处于极端弱网保护状态。 */
        bool ExtremeWeakNetwork = false;
    };

    /**
     * @brief 计算给定丢包率、突发丢包长度与环境档位下的最优 RS-FEC 冗余百分比。
     * @param LossRate 近期丢包率 [0.0, 1.0]。
     * @param MaxBurstLoss 观测到的最大连续丢包数。
     * @param Profile 环境档位。
     * @param Route 链路路由。
     * @param Keyframe 是否为关键帧。
     * @return 推荐冗余百分比，范围 [5, 50]。
     */
    [[nodiscard]] auto ComputeAdaptiveFecPercent(double LossRate, unsigned MaxBurstLoss,
        StreamProfile Profile, MediaRoute Route, bool Keyframe = false) noexcept
        -> unsigned;

    /**
     * @brief 基于延迟梯度（Bufferbloat 检测）与丢包率的公网/弱网/局域网全环境自适应控制器。
     */
    class NetworkAdaptationController
    {
    public:
        /**
         * @brief 构造控制器并设定码率上下限与场景档位。
         * @param MinKbps 最低保活码率（Kbps）。
         * @param MaxKbps 最高允许码率（Kbps）。
         * @param InitialKbps 初始目标码率（Kbps）。
         * @param Profile 环境档位。
         */
        NetworkAdaptationController(unsigned MinKbps, unsigned MaxKbps, unsigned InitialKbps,
            StreamProfile Profile = StreamProfile::Auto);

        /**
         * @brief 注入一次链路遥测样本并输出最新调优决策。
         * @param Sample 当前 RTT、抖动、丢包与带宽样本。
         * @param Now 单调时间戳。
         * @return 最新的综合传输与编码调优参数。
         */
        [[nodiscard]] auto Update(const NetworkTelemetry& Sample, Clock::time_point Now)
            -> ProfileTuning;

        /** @brief 返回控制器跟踪到的基线最小 RTT（毫秒）。 */
        [[nodiscard]] auto MinRttMs() const noexcept
            -> double
        {
            return MinRttMs_;
        }

        /** @brief 返回当前目标码率（Kbps）。 */
        [[nodiscard]] auto CurrentKbps() const noexcept
            -> unsigned
        {
            return CurrentKbps_;
        }

        /** @brief 切换运行环境档位。 */
        auto SetProfile(StreamProfile Profile) noexcept
            -> void
        {
            Profile_ = Profile;
        }

    private:
        unsigned MinKbps_ = 500;
        unsigned MaxKbps_ = 50000;
        unsigned CurrentKbps_ = 12000;
        StreamProfile Profile_ = StreamProfile::Auto;
        double MinRttMs_ = 0.0;
        double SmoothedRttMs_ = 0.0;
        std::optional<Clock::time_point> LastBackoff_;
        std::optional<Clock::time_point> MinRttStamp_;
        unsigned CleanTicks_ = 0;
    };

    /**
     * @brief 关键帧防风暴限流器：在极端弱网丢包下防止连续 IDR 雪崩打爆链路。
     */
    class KeyframeLimiter
    {
    public:
        /**
         * @brief 判定当前时刻是否允许向上游请求新的强制关键帧。
         * @param Now 当前单调时间。
         * @param RttMs 当前链路 RTT（毫秒），冷却窗口至少为 max(250ms, 2 * RttMs)。
         * @return 允许发送关键帧请求时返回真并记录本次时间。
         */
        [[nodiscard]] auto AllowRequest(Clock::time_point Now, double RttMs) noexcept
            -> bool;

        /** @brief 重置限流状态（重连或切换分辨率时调用）。 */
        auto Reset() noexcept
            -> void
        {
            LastRequest_.reset();
        }

    private:
        std::optional<Clock::time_point> LastRequest_;
    };

    /**
     * @brief 公网/弱网微突发发包平滑器（Pacer）：将大关键帧分片在预算窗口内平滑分散，防路由器小缓冲溢出。
     */
    class PacketPacer
    {
    public:
        /**
         * @brief 计算某帧每个分片之间的建议发送间隔（微秒）。
         * @param TotalBytes 整帧待发总字节数（含 RS-FEC 与加密头）。
         * @param ShardCount 分片总数。
         * @param TargetKbps 当前目标码率（Kbps）。
         * @param Fps 当前帧率。
         * @param EnablePacing 是否启用平滑（局域网直连关闭时返回 0）。
         * @return 相邻分片间隔微秒数，保证总平滑时间绝不超过半个帧周期，避免引入额外帧延迟。
         */
        [[nodiscard]] static auto ShardIntervalUs(std::size_t TotalBytes, std::size_t ShardCount,
            unsigned TargetKbps, unsigned Fps, bool EnablePacing) noexcept
            -> std::uint32_t;
    };
} // namespace lr
