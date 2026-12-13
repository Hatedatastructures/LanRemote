#pragma once

/** @file
 * @brief 声明双向语音（主控/移动端麦克风 -> 被控端虚拟麦克风或播放设备）采集与注入模块。
 */

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace lr::windows
{
    /** @brief 被控端检测到的虚拟麦克风/播放输出端点信息。 */
    struct VoiceOutputInfo
    {
        std::string DeviceName;
        bool IsVirtualCable = false;
    };

    /**
     * @brief 主控端麦克风采集器：通过 WASAPI 采集默认麦克风（10ms 帧），重采样为 48kHz 单声道并编码为
     *        IMA-ADPCM（243 字节 / 10ms）回调发送至被控端。
     */
    class VoiceMicSender
    {
    public:
        using FrameCallback = std::function<void(std::vector<std::uint8_t>)>;

        explicit VoiceMicSender(FrameCallback OnEncodedFrame);
        ~VoiceMicSender();

        VoiceMicSender(const VoiceMicSender&) = delete;
        VoiceMicSender& operator=(const VoiceMicSender&) = delete;

        void SetMuted(bool Muted) noexcept;
        [[nodiscard]] auto IsMuted() const noexcept -> bool;
        void Close();

    private:
        struct Impl;
        std::unique_ptr<Impl> State_;
    };

    /**
     * @brief 被控端双向语音接收路由器：
     *        解码主控/移动端上行的 48kHz 单声道 IMA-ADPCM 语音帧，自动优先路由至本机已安装的虚拟麦克风桥接端点
     *        （如 CABLE Input / VB-Audio / GameViewer / nevaudio / Steam Streaming / Virtual Audio），
     *        未检测到虚拟麦驱动时自动回退至默认音频输出设备播放。
     */
    class VoiceOutputRouter
    {
    public:
        VoiceOutputRouter();
        ~VoiceOutputRouter();

        VoiceOutputRouter(const VoiceOutputRouter&) = delete;
        VoiceOutputRouter& operator=(const VoiceOutputRouter&) = delete;

        void PushEncodedFrame(std::span<const std::uint8_t> AdpcmFrame);
        [[nodiscard]] auto ActiveOutput() const -> VoiceOutputInfo;
        void Close();

    private:
        struct Impl;
        std::unique_ptr<Impl> State_;
    };

} // namespace lr::windows
