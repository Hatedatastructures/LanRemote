#pragma once

#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Core/Protocol.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace lr::media
{

    struct MobileDirectOptions
    {
        IPv4 Local{};
        std::uintptr_t Monitor = 0;
        VideoConfig Video{};
        bool CaptureHdr = false;
        float SdrWhiteNits = 80.f;
        std::function<void(Input)> OnInput;
        bool PreferHevc = true;
        bool ShareAudio = true;
        std::function<void()> OnFailed;
        /** @brief 可选：接收移动端上行 48kHz IMA-ADPCM 双向语音帧并路由至本机虚拟麦克风。 */
        std::function<void(std::span<const std::uint8_t>)> OnVoiceFrame;
    };

    /**
     * @brief 面向移动端原生硬件解码器的超低延迟局域网直连主机流：
     *        零拷贝 WGC -> NVENC H.265/H.264（无 parser 缓冲）+ 原生 WASAPI Loopback 10ms 音频
     *        + 流式零拷贝 AES-256-GCM + TCP_NODELAY/WMM QoS + 实时 RTT 与零重连动态码率调节。
     */
    class MobileDirectHost
    {
    public:
        explicit MobileDirectHost(MobileDirectOptions Config);
        ~MobileDirectHost();

        MobileDirectHost(const MobileDirectHost&) = delete;
        MobileDirectHost& operator=(const MobileDirectHost&) = delete;

        [[nodiscard]] auto Port() const noexcept -> std::uint16_t;
        [[nodiscard]] auto UdpPort() const noexcept -> std::uint16_t;
        [[nodiscard]] auto KeyBase64() const -> std::string;
        [[nodiscard]] auto Connected() const noexcept -> bool;
        [[nodiscard]] auto Failed() const noexcept -> bool;
        [[nodiscard]] auto Frames() const noexcept -> std::uint64_t;
        [[nodiscard]] auto BytesSent() const noexcept -> std::uint64_t;
        [[nodiscard]] auto BackendName() const -> std::string;
        [[nodiscard]] auto CodecName() const -> std::string;
        [[nodiscard]] auto IsHdr10() const noexcept -> bool;

        void SetBitrateKbps(unsigned Kbps);
        void SetStreamPerformance(bool FullFps, bool FullBitrate);
        void ForceKeyframe();
        void SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height, unsigned DisplayId);
        void Close();

    private:
        struct Impl;
        std::shared_ptr<Impl> State_;
    };

} // namespace lr::media
