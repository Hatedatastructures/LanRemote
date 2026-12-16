#pragma once

/** @file
 * @brief MobileDirectHost 内部状态、线缆协议常量与子组件方法声明（供 MobileDirectHost/Tcp/Udp/Wasapi 共用）。
 */

#include <LanRemote/Media/MobileDirectHost.hpp>
#include <LanRemote/Core/Fec.hpp>
#include <LanRemote/Core/Detail/WireCodec.hpp>
#include "AeadFrame.hpp"
#include "Sequence.hpp"
#include "WinThreadPolicy.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>

#ifdef _WIN32
#include "HdrCapture.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

#include <gst/gst.h>
#include <openssl/evp.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace lr::media
{
    namespace detail
    {
        inline constexpr std::uint32_t MobileMaxFrameBytes = 8u * 1024u * 1024u;
        inline constexpr std::uint32_t MobileHostToClientDir = 0x4C524843u; // "LRHC"
        inline constexpr std::uint32_t MobileClientToHostDir = 0x4C524348u; // "LRCH"

        inline constexpr std::uint8_t MsgVideoAu = 0x01u;
        inline constexpr std::uint8_t MsgInput = 0x02u;
        inline constexpr std::uint8_t MsgRequestKeyframe = 0x03u;
        inline constexpr std::uint8_t MsgAudioPcm = 0x04u;
        inline constexpr std::uint8_t MsgPing = 0x05u;
        inline constexpr std::uint8_t MsgAudioToggle = 0x06u;
        inline constexpr std::uint8_t MsgSetBitrate = 0x07u;
        inline constexpr std::uint8_t MsgDisplayChanged = 0x08u;
        inline constexpr std::uint8_t MsgAudioAdpcm = 0x09u;
        inline constexpr std::uint8_t MsgVoiceUplink = 0x0Au;
        inline constexpr std::uint8_t MsgUdpNack = 0x0Bu;
        inline constexpr std::uint8_t MsgUdpFeedback = 0x0Cu;
        inline constexpr std::uint8_t MsgUdpHello = 0x0Du;
        inline constexpr std::uint8_t MsgStreamPerf = 0x0Eu;

        // UDP + AVX2 RS-FEC 分片包头（28 字节）：
        // [0..1] "LU" | [2] Kind | [3] Flags(bit0=Key,bit1=Parity)
        // [4..7] FrameId | [8] ShardIdx | [9] DataShards | [10] ParityShards | [11] SliceInfo(0=单切片, 否则高4位SliceCount|低4位SliceIdx)
        // [12..15] SliceBytes | [16..19] TimestampUs | [20..27] SipHash-1-3(20B header + payload)
        inline constexpr std::size_t UdpShardHeaderSize = 28u;
        inline constexpr std::size_t UdpMaxShardPayload = 1320u;
        inline constexpr std::size_t MaxUdpFrameSlices = 15u;
        inline constexpr std::size_t UdpMaxSliceBytes =
            lr::ReedSolomonFec::MaxDataShards * UdpMaxShardPayload;
        inline constexpr std::uint8_t UdpKindVideoShard = 1u;
        inline constexpr std::uint8_t UdpKindAudioAdpcm = 2u;
        inline constexpr std::uint8_t UdpKindPong = 3u;
        inline constexpr std::uint8_t UdpKindDisplayChanged = 4u;
        inline constexpr std::uint8_t UdpKindInputAck = 5u;
        inline constexpr std::uint8_t UdpKindClientHello = 0x10u;
        inline constexpr std::uint8_t UdpKindClientInput = 0x11u;
        inline constexpr std::uint8_t UdpKindClientNack = 0x12u;
        inline constexpr std::uint8_t UdpKindClientFeedback = 0x13u;
        inline constexpr std::uint8_t UdpKindClientPing = 0x14u;
        inline constexpr std::uint8_t UdpKindClientVoice = 0x15u;
        inline constexpr std::uint8_t UdpKindClientKeyframe = 0x16u;
        inline constexpr std::uint8_t UdpKindClientReliableInput = 0x17u;
        inline constexpr std::size_t UdpNackHistoryFrames = 32u;

        inline constexpr unsigned AudioTargetRate = 48000u;
        inline constexpr std::size_t AudioChunkFrames = 480u; // 10ms @ 48kHz stereo: PCM 1920B -> IMA-ADPCM 485B

        /** @brief 根据目标码率动态计算 TCP 发送缓冲字节数，兼顾低延迟与 500Mbps 高带宽。 */
        [[nodiscard]] constexpr auto ComputeDirectSendBufferBytes(unsigned Kbps) noexcept
            -> int
        {
            if (Kbps > 250000u)
            {
                return 1024 * 1024;
            }
            if (Kbps > 100000u)
            {
                return 512 * 1024;
            }
            return 128 * 1024;
        }
    } // namespace detail

    struct MobileDirectHost::Impl : std::enable_shared_from_this<Impl>
    {
        struct MonitorSwitchRequest
        {
            std::uintptr_t Monitor = 0;
            unsigned Width = 0;
            unsigned Height = 0;
            unsigned DisplayId = 0;
        };

        struct UdpFrameCacheEntry
        {
            std::uint32_t FrameId = 0;
            std::uint8_t SliceIdx = 0;
            std::size_t PacketSize = 0;
            std::size_t Stride = 0;
            std::size_t Count = 0;
            std::shared_ptr<const std::uint8_t[]> Packets;

            /**
             * @brief 获取发送期间借用的单包视图。
             * @param Index 已填满批次中的有效包序号。
             * @return 借用至最后一份 Packets 引用释放的只读视图。
             */
            [[nodiscard]] auto Packet(std::size_t Index) const noexcept
                -> boost::asio::const_buffer
            {
                return {Packets.get() + Index * Stride, PacketSize};
            }
        };

        struct TcpAimdState
        {
            std::chrono::steady_clock::time_point LastCongestionCut{};
            std::chrono::steady_clock::time_point CleanSince{};
        };

        explicit Impl(MobileDirectOptions Config);
        ~Impl();

        Impl(const Impl&) = delete;
        Impl& operator=(const Impl&) = delete;

        /** @brief 启动 UDP RS-FEC 引擎与 TCP/视频主工作线程。 */
        auto Start() -> void;

        /** @brief 卸载并释放当前 GStreamer 管线及原生采集器。 */
        auto TeardownPipeline() -> void;

        /** @brief 构建硬件零拷贝（或软件回退）直连编码管线并切入 PLAYING。 */
        auto BuildPipeline(bool UseWgc, bool AllowHevc) -> void;

        /** @brief 在运行中动态调节编码器目标码率与 TCP 发送缓冲大小。 */
        auto ApplyEncoderBitrate(unsigned Kbps, bool RequestKey) -> void;

        /** @brief 更新目标码率并立即请求刷新关键帧。 */
        auto SetBitrateKbps(unsigned Kbps) -> void;

        /** @brief 实时切换性能模式（默认按需普通模式 / 帧率实时打满 / 码率实时打满）。 */
        auto SetStreamPerformance(bool FullFps, bool FullBitrate) -> void;

        /** @brief 强制编码器在下一帧输出单个 IDR 关键帧。 */
        auto ForceKeyframe() -> void;

        /** @brief 投递显示器切换请求，由工作线程安全重建管线。 */
        auto SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height, unsigned DisplayId)
            -> void;

        /** @brief 停止所有传输与采集线程并释放网络/管线资源。 */
        auto Close() -> void;

        /** @brief 标记链路失败并一次性触发外部失败回调。 */
        auto MarkFailed() -> void;

        /** @brief 生成 32 字节会话密钥、Base64 凭据及 SipHash-1-3 子密钥。 */
        auto GenerateSessionKey() -> void;

        /** @brief 初始化 OpenSSL AES-256-GCM 加解密上下文并预扩展会话密钥。 */
        [[nodiscard]] auto InitAesGcmKey(EVP_CIPHER_CTX* Ctx, bool Encrypt) const -> bool;

        /** @brief 初始化局域网 UDP RS-FEC 收发引擎与异步计算/网络 strand。 */
        auto InitUdpEngine() -> void;

        /** @brief 异步关闭 UDP 套接字并禁用 UDP 发送路径。 */
        auto CloseUdpEngine() -> void;

        /** @brief 校验客户端发来的 UDP 数据包 SipHash-1-3 认证标签。 */
        [[nodiscard]] auto AuthenticateUdpPacket(std::span<const std::uint8_t> Data) const noexcept
            -> bool;

        /** @brief Boost.Asio 协程循环：接收客户端 UDP 握手、输入、语音、NACK 与拥塞反馈。 */
        auto RunUdpRecvLoop(std::shared_ptr<boost::asio::ip::udp::socket> Sock,
            std::shared_ptr<std::atomic_bool> Alive) -> boost::asio::awaitable<void>;

        /** @brief 依据客户端 64-bit 缺片位图从环形缓存选择性补发 RS-FEC 分片。 */
        auto RetransmitNackShards(std::uint32_t FrameId, std::uint8_t SliceIdx,
            std::uint64_t MissingMask) -> void;

        /** @brief 发送经 SipHash-1-3 认证的 UDP 控制包或 10ms IMA-ADPCM 音频包。 */
        auto SendUdpControlOrAudio(std::uint8_t Kind, std::span<const std::uint8_t> Payload) -> void;

        /** @brief 整帧 AES-256-GCM 加密后投递计算池做 AVX2 RS-FEC 分片，再由网络 strand 发往对端。 */
        [[nodiscard]] auto DispatchUdpVideoFrame(std::uint32_t FrameId,
            std::span<const std::uint8_t> Header, std::span<const std::uint8_t> Payload, bool IsKey,
            std::uint32_t TsUs32) -> bool;

#ifdef _WIN32
        /** @brief 创建并绑定局域网直连 TCP 监听套接字（优先 45900-45931 端口段）。 */
        auto OpenListenSocket() -> void;

        /** @brief 等待移动端接入、调优低延迟套接字参数并校验首包空明文 AEAD 握手，通过后启动输入与音频线程。 */
        [[nodiscard]] auto AcceptAndAuthenticateClient() -> SOCKET;

        /** @brief 两段式零拷贝流式 AES-256-GCM 加密并发送长度前缀 TCP 帧。 */
        [[nodiscard]] auto SendPacket(SOCKET Sock, std::span<const std::uint8_t> Part1,
            std::span<const std::uint8_t> Part2 = {}, std::int64_t* OutSocketUs = nullptr) -> bool;

        /** @brief 接收并解密单条 TCP AEAD 帧到 PlainBuf。 */
        [[nodiscard]] auto RecvAndDecrypt(SOCKET Sock, EVP_CIPHER_CTX* Ctx, std::uint64_t& Counter,
            std::vector<std::uint8_t>& CipherBuf, std::vector<std::uint8_t>& PlainBuf) -> bool;

        /** @brief 通过 TCP 向移动端下发显示器分辨率/编号变更通知。 */
        [[nodiscard]] auto SendDisplayChangedNotice(SOCKET Sock, unsigned Width, unsigned Height,
            unsigned DisplayId) -> bool;

        /** @brief 封装 10 字节视频帧头并优先经 UDP RS-FEC 或回退 TCP 发送编码载荷。 */
        [[nodiscard]] auto SendVideoFramePayload(SOCKET Sock, std::span<const std::uint8_t> Payload,
            bool IsKey, std::uint64_t NowUs, std::int64_t& OutSendUs, bool& OutUsedTcp) -> bool;

        /** @brief 在纯 TCP 视频路径上执行 3ms 级零缓冲膨胀 AIMD 码率调节。 */
        auto UpdateTcpAimd(bool UsedTcp, bool IsKey, std::int64_t SendUs,
            std::chrono::steady_clock::time_point SendEnd, TcpAimdState& Aimd) -> void;

        /** @brief 根据最新目标码率动态调整已连接客户端 TCP 发送缓冲大小。 */
        auto UpdateTcpSendBuffer(unsigned Kbps) -> void;

        /** @brief 半关闭客户端 TCP 套接字以唤醒阻塞中的读写线程。 */
        auto ShutdownClientSocket() -> void;

        /** @brief 关闭并清空 TCP 监听及客户端套接字。 */
        auto CloseTcpSockets() -> void;

        /** @brief 客户端 TCP 上行消息读取与分发线程（输入/关键帧请求/Ping/音频开关/码率/语音）。 */
        auto RunInputReader(SOCKET Sock, std::uint64_t NextRecvSeq) -> void;

        /** @brief 以 25ms 分片可中断休眠，确保音频重连等待期间停止请求及时响应。 */
        auto SleepInterruptible(int TotalMs) const -> void;

        /** @brief 原生 WASAPI Loopback 10ms 音频采集、重采样、IMA-ADPCM 编码与推流线程。 */
        auto RunAudioLoop(SOCKET Sock) -> void;

        /** @brief 主推流工作线程：握手、拉取编码样本、双路分发与 TCP AIMD 拥塞控制。 */
        auto RunWorker() -> void;
#endif

        MobileDirectOptions Options_;
        std::mutex SwitchMutex_;
        std::optional<MonitorSwitchRequest> PendingSwitch_;
        std::array<std::uint8_t, detail::AeadKeySize> Key_{};
        std::string KeyB64_;
        std::string Backend_;
        std::string Codec_ = "h264";
        bool UsesNvenc_ = false;
        bool ActiveHdr10_ = false;
        std::uint16_t Port_ = 0;
        std::uint16_t UdpPort_ = 0;
        std::uint64_t SipKey0_ = 0;
        std::uint64_t SipKey1_ = 0;
        std::optional<boost::asio::strand<boost::asio::io_context::executor_type>> UdpStrand_;
        std::optional<boost::asio::strand<boost::asio::thread_pool::executor_type>> UdpComputeStrand_;
        std::shared_ptr<boost::asio::ip::udp::socket> UdpSocket_;
        std::shared_ptr<std::atomic_bool> UdpAliveToken_;
        std::mutex UdpPeerMutex_;
        boost::asio::ip::udp::endpoint UdpPeerEndpoint_;
        std::atomic_bool UdpClientActive_{false};
        std::atomic_bool UdpNeedFirstKey_{false};
        std::atomic_bool UdpForceKeyPending_{false};
        std::atomic<unsigned> UdpPendingBitrateKbps_{0u};
        std::atomic<unsigned> AdaptiveFecPercent_{10u};
        std::atomic_bool FullFps_{false};
        std::atomic_bool FullBitrate_{false};
        std::uint32_t UdpFrameSeq_ = 0;
        std::uint64_t UdpCryptoCounter_ = 0x100000000ull;
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> UdpEncCtx_{
            nullptr, EVP_CIPHER_CTX_free};
        std::mutex UdpNackMutex_;
        std::array<UdpFrameCacheEntry, detail::UdpNackHistoryFrames> UdpNackRing_{};
        std::size_t NextNackSlot_ = 0;
        detail::SequenceWindow UdpReliable_;
#ifdef _WIN32
        std::optional<ScopedHighResTimer> HighResTimer_;
        std::mutex SockMutex_;
        std::mutex SendMutex_;
        SOCKET ListenSock_ = INVALID_SOCKET;
        SOCKET ClientSock_ = INVALID_SOCKET;
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> SharedEncCtx_{
            nullptr, EVP_CIPHER_CTX_free};
        std::vector<std::uint8_t> SharedWireBuf_;
        std::uint64_t SharedSendCounter_ = 0;
        std::unique_ptr<WgcCapture> NativeCapture_;
#endif
        GstElement* Pipeline_ = nullptr;
        GstElement* Encoder_ = nullptr;
        GstElement* Sink_ = nullptr;
        std::mutex ForceKeyMutex_;
        std::atomic<unsigned> TargetBitrateKbps_{24000u};
        std::atomic<unsigned> CurrentBitrateKbps_{24000u};
        std::atomic_bool AudioEnabled_{true};
        std::atomic_bool Stopping_{false};
        std::atomic_bool Connected_{false};
        std::atomic_bool Failed_{false};
        std::atomic<std::uint64_t> Frames_{0};
        std::atomic<std::uint64_t> BytesSent_{0};
        std::thread Worker_;
        std::thread InputThread_;
        std::thread AudioThread_;
    };
} // namespace lr::media
