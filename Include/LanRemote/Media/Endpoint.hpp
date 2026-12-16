#pragma once

#include <LanRemote/Core/Input.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <stop_token>

namespace lr::media
{

    struct IceConfig
    {
        MediaRoute Route = MediaRoute::Lan;
        IPv4 Relay;
        std::string StunUri;
        std::string TurnUri;
        bool LoopbackTest = false;
    };

    /** @brief 应用端口范围和移动系统分配端口的远端 LAN 候选策略。 */
    enum class LanPorts { Application, SystemAssigned };

#ifdef _WIN32
    struct ReceiverDevice;

    /** @brief 在等待远端应答时尝试准备一个接收设备。只供此次请求使用，丢弃返回值即可取消交接。 */
    [[nodiscard]] auto PrepareReceiverDevice(const VideoConfig& Video) noexcept
        -> std::shared_ptr<ReceiverDevice>;
#endif

    struct Options
    {
        bool Sending = false;
        VideoConfig Video;
        IPv4 Local;
        IPv4 Peer;
        // Windows uses an HWND. On Linux, GTK retains an unparented GstElement* through disconnect
        // and the pipeline acquires its own reference. A null handle selects fakesink on either receiver.
        void* VideoWindow = nullptr;
        std::uintptr_t Monitor = 0;
        // Linux sending requires the test pattern.
        bool TestPattern = false;
        std::function<void(Input)> Input;
        std::function<void()> Release;
        IceConfig Ice;
        unsigned EncoderLimitKbps = 0;
        bool ExactVideo = false;
        bool HdrOutput = false;
        bool CaptureHdr = false;
        float SdrWhiteNits = 80.f;
        bool Audio = false;
        bool AudioMuted = false;
        bool NvencH264 = false;
        unsigned TestPatternFps = 0;
        bool UseWgc = false;
        bool NativeWgc = false;
        LanPorts PeerPorts = LanPorts::Application;
        /** @brief 可选的采集发布授权检查，在采集线程调用。 */
        std::function<bool()> CaptureAllowed;
        /** @brief 可选的局域网极速直连视频密钥（启用后绕过 webrtcbin/libnice 视频通道，直走 USO+URO+AES-256-GCM+AVX2 RS-FEC）。 */
        std::optional<std::array<std::uint8_t, 32>> DirectLanKey;
        /** @brief 接收端直连视频对端 UDP 地址（由 Offer 协商得到）。 */
        std::optional<Address> DirectLanPeer;
        /** @brief 相邻两帧相距至多 150 ms 时开始通知。连续活动期间通知间隔至少 33 ms。 */
        std::function<void()> OnFrameActivity;
#ifdef _WIN32
        /** @brief 仅在解码器和设备使用同一适配器时接管，未完成时沿用正常启动路径。 */
        std::shared_ptr<ReceiverDevice> PreparedDevice;
#endif
    };

    class Av1EncoderOpenError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    class VideoPresentationError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    enum class InputSendResult
    {
        Sent,
        Backpressured,
        Unavailable
    };

    /** @brief 同一个视频帧的发布计数和像素尺寸。尚未出帧时三个数均为零。 */
    struct FrameSample
    {
        std::uint64_t Frames = 0;
        unsigned Width = 0, Height = 0;
    };

    struct Stats
    {
        std::uint64_t Frames = 0;
        std::uint64_t Dropped = 0;
        std::uint64_t RtpBytes = 0;
        std::optional<Clock::time_point> FirstFrame;
        unsigned Width = 0;
        unsigned Height = 0;
        std::string Backend;
        std::string Caps;
        std::string Device;
        unsigned TargetKbps = 0;
        unsigned AvailableKbps = 0;
        double MediaRttMs = -1;
        double JitterMs = -1;
        std::int64_t PacketsLost = -1;
        std::uint64_t PacketsReceived = 0;
        std::uint64_t AudioBuffers = 0;
        std::optional<Clock::time_point> FirstCapture, FirstKeyframe, FirstRtp, FirstDecode;
        std::uint64_t CaptureFrames = 0;
        std::uint64_t CodecFrames = 0;
        unsigned CaptureWidth = 0, CaptureHeight = 0;
        std::optional<bool> CaptureCursor;
        bool FastPointer = false;
        /** @brief 最近 32 帧中连续活动段的帧率。样本不足时返回其中一秒内的帧数。 */
        double ActiveFps = 0.0;
    };

#ifdef _WIN32
    struct VideoStill
    {
        unsigned Width = 0, Height = 0;
        Bytes Pixels;
    };
#endif

    class Endpoint
    {
    public:
        explicit Endpoint(Options Options);
        ~Endpoint();
        Endpoint(const Endpoint&) = delete;
        Endpoint& operator=(const Endpoint&) = delete;

        void Start();
        void Offer();
        void SetRemote(std::string_view Sdp);
        std::optional<std::uint16_t> LocalUdpPort() const;
        /** @brief 返回局域网极速直连视频通道绑定的本地 UDP 端口（未启用时返回空）。 */
        std::optional<std::uint16_t> DirectLanLocalPort() const;
        /** @brief 为发送端设定局域网极速直连视频对端地址并立即触发首帧 IDR。 */
        void SetDirectLanPeer(Address Peer);
        std::optional<std::string> LocalDescription(std::optional<Address> Mapped = {});
        void Poll();
        void BeginClose();
        [[nodiscard]] bool CloseComplete() const;
        InputSendResult Send(Input Event);
        void MuteAudio(bool Muted);
        [[nodiscard]] bool CanChangeVideoFormat() const;
        bool ChangeVideoFormat(const VideoFormat& Format);
        void AllowVideoFormat(const VideoFormat& Format);
        [[nodiscard]] bool DataReady() const;
        [[nodiscard]] bool Connected() const;
        [[nodiscard]] bool HasVideoFrame() const;
#ifdef _WIN32
        /** @brief Windows 接收端送入呈现入口的最后一帧。无需查询编解码器、网络或统计属性。 */
        [[nodiscard]] auto ReceivedFrame() const noexcept -> FrameSample;
        [[nodiscard]] bool UsesDesktopDuplication() const;
        bool SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height);
        void SetThrottleFps(unsigned Fps);
        void SetStreamPerformance(bool FullFps, bool FullBitrate);
        void Expose();
        [[nodiscard]] std::shared_ptr<const VideoStill> CopyVideoStill(bool FullResolution = false) const;
        bool StartRecording(const std::filesystem::path& OutputPath);
        void StopRecording();
        [[nodiscard]] bool IsRecording() const;
#endif
        [[nodiscard]] Stats ReadStats() const;

    private:
        struct EndpointState;
        std::unique_ptr<EndpointState> State;
    };

    void Initialize(const std::filesystem::path& Runtime);
    /** @brief 后台预热。加载可选硬件编解码插件前允许调用方等待前台协商结束。 */
    void PreloadVideoPlugins(bool Sending, std::stop_token Stop,
        const std::function<void()>& BeforeHardware = {});
    bool SupportsAv1Video(bool Sending, unsigned Width = 7680, unsigned Height = 4320);
    bool SupportsHevcVideo(bool Sending, unsigned Width = 3840, unsigned Height = 2160,
        bool TrueColor444 = false);
#ifdef _WIN32
    bool SupportsVideoFormat(bool Sending, const VideoConfig& Video, bool PreferUnifiedNvenc = false);
    bool UseNvencH264(bool PreferUnifiedNvenc);
#endif
    bool SupportsSystemAudio(bool Sending);
    bool ValidHostCandidate(std::string_view Candidate, IPv4 Peer);
    bool ValidIceCandidate(std::string_view Candidate, IPv4 Address, const IceConfig& Ice,
        LanPorts Ports = LanPorts::Application);

} // namespace lr::media
