#pragma once

/** @file
 * @brief DirectLanTransport 内部状态与协议常量（供 DirectLan 发送端与接收端编译单元共享）。
 */

#include <LanRemote/Media/DirectLan.hpp>
#include <LanRemote/Core/Detail/WireCodec.hpp>
#include "AeadFrame.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#endif

#include <openssl/evp.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace lr::media
{
    namespace detail
    {
        /** @brief 8 字节显式包序号 + 16 字节 AES-256-GCM 认证标签。 */
        inline constexpr std::size_t DirectLanOverheadSize = 8 + AeadTagSize;
        /** @brief 单片 SipHash-1-3 认证标签长度（字节）。 */
        inline constexpr std::size_t DirectLanSipMacSize = 8;
        /** @brief 帧级加密后分片的线缆首字节标记。 */
        inline constexpr std::uint8_t WireFrameShardTag = 0xF1u;
        /** @brief 单包独立 AES-256-GCM 加密的线缆首字节标记。 */
        inline constexpr std::uint8_t WireSingleAeadTag = 0xF0u;
        /** @brief 单条 UDP 数据报缓冲上限（字节）。 */
        inline constexpr std::size_t DirectLanMaxDatagramSize = 2048;
        /** @brief 单次 USO 批处理控制在 12 包 (~17 KiB)，保留 90%+ 系统调用合并收益同时避免瞬时微突发膨胀。 */
        inline constexpr std::size_t MaxUsoSegments = 12;
        /** @brief Windows URO 单次合并接收缓冲大小（字节）。 */
        inline constexpr std::size_t MaxUroBufferBytes = 64 * 1024;
    } // namespace detail

    struct DirectLanTransport::TransportState
    {
        TransportState(IPv4 LocalIp, std::uint16_t Port, const SessionKey& Key, bool SenderDirection);
        ~TransportState();

        TransportState(const TransportState&) = delete;
        TransportState& operator=(const TransportState&) = delete;

        /** @brief 重新装载 32 字节会话密钥与派生 SipHash-1-3 分片认证密钥。 */
        auto ApplyKey(const SessionKey& Key, bool SenderDirection)
            -> void;

        /** @brief 整帧/整切片单次 AES-256-GCM 加密，消除每分片 4 次 OpenSSL EVP 调度开销。 */
        auto EncryptWholeFrame(std::span<const std::uint8_t> Plaintext) noexcept
            -> std::span<const std::uint8_t>;

        /** @brief 整帧/整切片单次 AES-256-GCM 解密并校验 128-bit GCM 认证标签，直接写入目标载荷。 */
        auto DecryptWholeFrameInPlace(std::vector<std::uint8_t>& CipherAndTag) noexcept
            -> bool;

        /** @brief 为 RS-FEC 分片追加线缆标记与 64 位 SipHash-1-3 认证标签。 */
        auto StampFastShard(std::span<const std::uint8_t> Shard, std::uint8_t* OutBuf) const noexcept
            -> std::size_t;

        /** @brief 校验分片 SipHash-1-3 标签并返回去除外层封装后的分片视图。 */
        auto VerifyFastShard(std::span<const std::uint8_t> Wire) noexcept
            -> std::span<const std::uint8_t>;

        /** @brief 将控制或输入明文加密为单包 AEAD 数据报并写入 OutBuf。 */
        auto EncryptInto(std::span<const std::uint8_t> Plaintext, std::uint8_t* OutBuf) noexcept
            -> std::size_t;

        /** @brief 加密并通过 UDP 立即发送单条控制或输入载荷。 */
        auto SendEncrypted(std::span<const std::uint8_t> Plaintext)
            -> bool;

        /** @brief 使用 Windows USO（或逐包回退）批量发送 BatchTxSlab_ 中的等长分片。 */
        auto SendEncryptedBatch(std::size_t SegmentCount, std::size_t SegmentBytes)
            -> std::size_t;

        /** @brief 根据对端 NACK 位图从预封装环形缓存直接零拷贝重传缺失分片。 */
        auto RetransmitNack(std::uint32_t FrameId, std::uint64_t MissingMask)
            -> void;

        /** @brief 解密并校验单包 AEAD 数据报，明文写入 PlainScratch_。 */
        auto DecryptPacket(std::span<const std::uint8_t> Wire, std::size_t& PlainLen) noexcept
            -> bool;

        /** @brief 校验并分发单条线缆数据报（含控制包就地响应）。 */
        template <class PacketHandler>
        auto ProcessWireDatagram(std::span<const std::uint8_t> Wire, std::size_t& Processed,
            PacketHandler&& OnPlaintext)
            -> bool;

        /** @brief 非阻塞批量排空内核 UDP 接收缓冲（兼容 URO 64KiB 合并包续读）。 */
        template <class PacketHandler>
        auto DrainDatagrams(std::size_t MaxPackets, PacketHandler&& OnPlaintext)
            -> std::size_t;

        SessionKey Key_{};
        std::uint64_t MacKey0_ = 0;
        std::uint64_t MacKey1_ = 0;
        std::uint32_t SendPrefix_ = 0;
        std::uint32_t RecvPrefix_ = 0;
        std::uint64_t SendCounter_ = 0;
        std::uint16_t BoundPort_ = 0;
        bool HasPeer_ = false;
        bool UsoEnabled_ = false;
        bool UroEnabled_ = false;
#ifdef _WIN32
        SOCKET Socket_ = INVALID_SOCKET;
        WSAEVENT ReadEvent_ = WSA_INVALID_EVENT;
        sockaddr_in PeerAddr_{};
        LPFN_WSASENDMSG SendMsgFn_ = nullptr;
        LPFN_WSARECVMSG RecvMsgFn_ = nullptr;
#endif
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> EncryptCtx_;
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> DecryptCtx_;
        DirectFragmenter Fragmenter_;
        std::vector<std::uint8_t> FrameCipherSlab_;
        std::vector<std::uint8_t> FramePlainSlab_;
        std::vector<std::uint8_t> BatchTxSlab_;
        std::vector<std::uint8_t> BatchRxSlab_;
        std::size_t BatchRxOffset_ = 0;
        std::size_t BatchRxLen_ = 0;
        std::size_t BatchRxSegSize_ = 0;
        std::array<std::uint8_t, detail::DirectLanMaxDatagramSize> SendScratch_{};
        std::array<std::uint8_t, detail::DirectLanMaxDatagramSize> RecvScratch_{};
        std::array<std::uint8_t, detail::DirectLanMaxDatagramSize> PlainScratch_{};
        struct NackCacheSlot
        {
            std::uint32_t FrameId = 0;
            std::size_t Count = 0;
            std::size_t WireBytes = 0;
            bool Valid = false;
            std::vector<std::uint8_t> WireSlab;
        };

        std::array<NackCacheSlot, 8> SendNackRing_{};
        std::size_t SendNackCursor_ = 0;
        std::vector<DirectNackRequest> NackScratch_;
        DirectVideoReassembler Reassembler_;
        CumulativePointerTracker PointerTracker_;
        NetworkAdaptationController Adaptation_{500, 50000, 20000, StreamProfile::Auto};
        ProfileTuning CurrentTuning_{};
        MediaRoute CurrentRoute_ = MediaRoute::Lan;
        StreamProfile CurrentProfile_ = StreamProfile::Auto;
        DirectLanStats Stats_{};
        bool PendingKeyframeRequest_ = false;
        std::optional<FeedbackReport> PendingFeedback_;
        double LastRttMs_ = -1.0;
        std::uint64_t BytesSent_ = 0;
        std::uint64_t BytesReceived_ = 0;
    };
} // namespace lr::media
