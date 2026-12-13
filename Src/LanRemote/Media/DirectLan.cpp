#include <LanRemote/Media/DirectLan.hpp>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>
#endif

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <utility>

namespace lr::media
{
    namespace
    {
        constexpr std::size_t NonceSize = 12;
        constexpr std::size_t TagSize = 16;
        constexpr std::size_t OverheadSize = 8 + TagSize; // 8 字节显式包序号 + 16 字节 GCM 标签
        constexpr std::size_t SipMacSize = 8;
        constexpr std::uint8_t WireFrameShardTag = 0xF1u;
        constexpr std::uint8_t WireSingleAeadTag = 0xF0u;
        constexpr std::size_t MaxDatagramSize = 2048;
        // 单次 USO 批处理控制在 12 包 (~17 KiB)，既保留 90%+ 系统调用合并收益，又杜绝百兆口/Wi-Fi 6 瞬时微突发膨胀。
        constexpr std::size_t MaxUsoSegments = 12;
        constexpr std::size_t MaxUroBufferBytes = 64 * 1024;

        auto BuildNonce(std::uint32_t DirectionPrefix, std::uint64_t Counter) noexcept
            -> std::array<std::uint8_t, NonceSize>
        {
            std::array<std::uint8_t, NonceSize> Nonce{};
            Nonce[0] = static_cast<std::uint8_t>(DirectionPrefix >> 24);
            Nonce[1] = static_cast<std::uint8_t>((DirectionPrefix >> 16) & 0xFFu);
            Nonce[2] = static_cast<std::uint8_t>((DirectionPrefix >> 8) & 0xFFu);
            Nonce[3] = static_cast<std::uint8_t>(DirectionPrefix & 0xFFu);
            for (std::size_t I = 0; I < 8; ++I)
            {
                Nonce[4 + I] = static_cast<std::uint8_t>((Counter >> (56 - I * 8)) & 0xFFu);
            }
            return Nonce;
        }

        auto WriteU64Be(std::uint8_t* Dst, std::uint64_t Value) noexcept
            -> void
        {
            for (std::size_t I = 0; I < 8; ++I)
            {
                Dst[I] = static_cast<std::uint8_t>((Value >> (56 - I * 8)) & 0xFFu);
            }
        }

        auto ReadU64Be(const std::uint8_t* Src) noexcept
            -> std::uint64_t
        {
            std::uint64_t Value = 0;
            for (std::size_t I = 0; I < 8; ++I)
            {
                Value = (Value << 8) | Src[I];
            }
            return Value;
        }

#ifdef _WIN32
        struct WinsockRuntime
        {
            WinsockRuntime()
            {
                WSADATA Data{};
                if (WSAStartup(MAKEWORD(2, 2), &Data) != 0)
                {
                    throw std::runtime_error("DirectLan Winsock startup failed");
                }
            }

            ~WinsockRuntime()
            {
                WSACleanup();
            }
        };

        auto EnsureWinsock()
            -> void
        {
            static const WinsockRuntime Runtime;
            (void)Runtime;
        }
#endif
    } // namespace

    struct DirectLanTransport::TransportState
    {
        TransportState(IPv4 LocalIp, std::uint16_t Port, const SessionKey& Key, bool SenderDirection)
            : Key_(Key), SendPrefix_(SenderDirection ? 0x4C525331u : 0x4C525631u),
              RecvPrefix_(SenderDirection ? 0x4C525631u : 0x4C525331u),
              EncryptCtx_(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free),
              DecryptCtx_(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free)
        {
            if (!EncryptCtx_ || !DecryptCtx_)
            {
                throw std::runtime_error("cannot allocate AES-256-GCM context");
            }
#ifdef _WIN32
            EnsureWinsock();
            Socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (Socket_ == INVALID_SOCKET)
            {
                throw std::runtime_error("cannot create direct LAN UDP socket");
            }
            u_long NonBlocking = 1;
            ioctlsocket(Socket_, FIONBIO, &NonBlocking);
            // 禁用 Windows ICMP 端口不可达引发的虚假 WSAECONNRESET 阻断。
            BOOL ConnReset = FALSE;
            DWORD Returned = 0;
            WSAIoctl(Socket_, SIO_UDP_CONNRESET, &ConnReset, sizeof(ConnReset), nullptr, 0, &Returned,
                nullptr, nullptr);

            // 8 MiB 内核收发缓冲防止 4K240 / 8K120 突发丢包，同时设置低延迟 DSCP EF 标记。
            const int BufferBytes = 8 * 1024 * 1024;
            setsockopt(Socket_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&BufferBytes),
                sizeof(BufferBytes));
            setsockopt(Socket_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&BufferBytes),
                sizeof(BufferBytes));
            // 视频流标记 DSCP AF41 (0x88 / WMM AC_VI)，将最高优先级 DSCP EF (0xB8 / WMM AC_VO) 专留给 32B 鼠标输入快通道。
            const int DscpVideo = 0x88;
            setsockopt(Socket_, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&DscpVideo), sizeof(DscpVideo));

            // 探测 Windows UDP 分段卸载（USO）与接收合并（URO）扩展函数指针。
            GUID SendMsgGuid = WSAID_WSASENDMSG;
            DWORD BytesReturned = 0;
            if (WSAIoctl(Socket_, SIO_GET_EXTENSION_FUNCTION_POINTER, &SendMsgGuid, sizeof(SendMsgGuid),
                    &SendMsgFn_, sizeof(SendMsgFn_), &BytesReturned, nullptr, nullptr) == 0 &&
                SendMsgFn_ != nullptr)
            {
                DWORD ProbeSeg = 0;
                int ProbeLen = sizeof(ProbeSeg);
                if (getsockopt(Socket_, IPPROTO_UDP, UDP_SEND_MSG_SIZE,
                        reinterpret_cast<char*>(&ProbeSeg), &ProbeLen) == 0)
                {
                    UsoEnabled_ = true;
                }
            }
            GUID RecvMsgGuid = WSAID_WSARECVMSG;
            if (WSAIoctl(Socket_, SIO_GET_EXTENSION_FUNCTION_POINTER, &RecvMsgGuid, sizeof(RecvMsgGuid),
                    &RecvMsgFn_, sizeof(RecvMsgFn_), &BytesReturned, nullptr, nullptr) == 0 &&
                RecvMsgFn_ != nullptr)
            {
                const DWORD MaxCoalesced = static_cast<DWORD>(MaxUroBufferBytes);
                if (setsockopt(Socket_, IPPROTO_UDP, UDP_RECV_MAX_COALESCED_SIZE,
                        reinterpret_cast<const char*>(&MaxCoalesced), sizeof(MaxCoalesced)) == 0)
                {
                    UroEnabled_ = true;
                }
            }

            sockaddr_in Local{};
            Local.sin_family = AF_INET;
            Local.sin_addr.s_addr = htonl(LocalIp.Value);
            Local.sin_port = htons(Port);
            if (bind(Socket_, reinterpret_cast<const sockaddr*>(&Local), sizeof(Local)) != 0)
            {
                closesocket(Socket_);
                Socket_ = INVALID_SOCKET;
                throw std::runtime_error("cannot bind direct LAN UDP socket");
            }
            int NameLen = sizeof(Local);
            if (getsockname(Socket_, reinterpret_cast<sockaddr*>(&Local), &NameLen) == 0)
            {
                BoundPort_ = ntohs(Local.sin_port);
            }
            ReadEvent_ = WSACreateEvent();
            if (ReadEvent_ != WSA_INVALID_EVENT)
            {
                if (WSAEventSelect(Socket_, ReadEvent_, FD_READ) != 0)
                {
                    WSACloseEvent(ReadEvent_);
                    ReadEvent_ = WSA_INVALID_EVENT;
                }
            }
            Stats_.UsoEnabled = UsoEnabled_;
#else
            (void)LocalIp;
            (void)Port;
            throw std::runtime_error("DirectLanTransport currently targets Windows");
#endif
            try
            {
                if (EVP_EncryptInit_ex(EncryptCtx_.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
                    EVP_CIPHER_CTX_ctrl(EncryptCtx_.get(), EVP_CTRL_GCM_SET_IVLEN, NonceSize, nullptr) != 1 ||
                    EVP_DecryptInit_ex(DecryptCtx_.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
                    EVP_CIPHER_CTX_ctrl(DecryptCtx_.get(), EVP_CTRL_GCM_SET_IVLEN, NonceSize, nullptr) != 1)
                {
                    throw std::runtime_error("cannot initialize AES-256-GCM context");
                }
                ApplyKey(Key, SenderDirection);
                BatchTxSlab_.reserve(MaxUsoSegments * 1440);
                BatchRxSlab_.resize(MaxUroBufferBytes);
                FrameCipherSlab_.reserve(64 * 1024);
                FramePlainSlab_.reserve(64 * 1024);
            }
            catch (...)
            {
#ifdef _WIN32
                if (Socket_ != INVALID_SOCKET)
                {
                    closesocket(Socket_);
                    Socket_ = INVALID_SOCKET;
                }
#endif
                throw;
            }
        }

        auto ApplyKey(const SessionKey& Key, bool SenderDirection)
            -> void
        {
            Key_ = Key;
            SendPrefix_ = SenderDirection ? 0x4C525331u : 0x4C525631u;
            RecvPrefix_ = SenderDirection ? 0x4C525631u : 0x4C525331u;
            SendCounter_ = 0;
            // 从 32 字节会话密钥后 16 字节派生独立 SipHash-1-3 分片认证密钥（不复用加密前缀）。
            std::uint64_t K0 = 0;
            std::uint64_t K1 = 0;
            std::memcpy(&K0, Key_.data() + 16, 8);
            std::memcpy(&K1, Key_.data() + 24, 8);
            MacKey0_ = K0 ^ 0xA5A55A5AF0F00F0Full;
            MacKey1_ = K1 ^ 0x5A5AA5A50F0FF0F0ull;
            if (EVP_EncryptInit_ex(EncryptCtx_.get(), nullptr, nullptr, Key_.data(), nullptr) != 1 ||
                EVP_DecryptInit_ex(DecryptCtx_.get(), nullptr, nullptr, Key_.data(), nullptr) != 1)
            {
                throw std::runtime_error("cannot load AES-256-GCM key schedule");
            }
        }

        ~TransportState()
        {
#ifdef _WIN32
            if (ReadEvent_ != WSA_INVALID_EVENT)
            {
                if (Socket_ != INVALID_SOCKET)
                    WSAEventSelect(Socket_, nullptr, 0);
                WSACloseEvent(ReadEvent_);
                ReadEvent_ = WSA_INVALID_EVENT;
            }
            if (Socket_ != INVALID_SOCKET)
            {
                closesocket(Socket_);
                Socket_ = INVALID_SOCKET;
            }
#endif
        }

        /** @brief 整帧/整切片单次 AES-256-GCM 加密，消除每分片 4 次 OpenSSL EVP 调度开销。 */
        auto EncryptWholeFrame(std::span<const std::uint8_t> Plaintext) noexcept
            -> std::span<const std::uint8_t>
        {
            if (Plaintext.empty())
            {
                return {};
            }
            const std::size_t Needed = Plaintext.size() + OverheadSize;
            if (FrameCipherSlab_.size() < Needed)
            {
                FrameCipherSlab_.resize(Needed);
            }
            const auto Counter = ++SendCounter_;
            const auto Nonce = BuildNonce(SendPrefix_, Counter);
            WriteU64Be(FrameCipherSlab_.data(), Counter);

            int OutLen = 0;
            int FinalLen = 0;
            if (EVP_EncryptInit_ex(EncryptCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
                EVP_EncryptUpdate(EncryptCtx_.get(), FrameCipherSlab_.data() + 8, &OutLen, Plaintext.data(),
                    static_cast<int>(Plaintext.size())) != 1 ||
                EVP_EncryptFinal_ex(EncryptCtx_.get(), FrameCipherSlab_.data() + 8 + OutLen, &FinalLen) != 1 ||
                EVP_CIPHER_CTX_ctrl(EncryptCtx_.get(), EVP_CTRL_GCM_GET_TAG, TagSize,
                    FrameCipherSlab_.data() + 8 + OutLen + FinalLen) != 1)
            {
                return {};
            }
            return std::span<const std::uint8_t>(FrameCipherSlab_.data(),
                8u + static_cast<std::size_t>(OutLen + FinalLen) + TagSize);
        }

        /** @brief 整帧/整切片单次 AES-256-GCM 解密并校验 128-bit GCM 认证标签，直接写入目标载荷。 */
        auto DecryptWholeFrameInPlace(std::vector<std::uint8_t>& CipherAndTag) noexcept
            -> bool
        {
            if (CipherAndTag.size() <= OverheadSize)
            {
                ++Stats_.AuthFailures;
                return false;
            }
            const auto Counter = ReadU64Be(CipherAndTag.data());
            const auto Nonce = BuildNonce(RecvPrefix_, Counter);
            const auto CipherLen = CipherAndTag.size() - OverheadSize;
            const auto* TagPtr = CipherAndTag.data() + 8 + CipherLen;
            if (FramePlainSlab_.size() < CipherLen)
            {
                FramePlainSlab_.resize(CipherLen);
            }
            int OutLen = 0;
            int FinalLen = 0;
            if (EVP_DecryptInit_ex(DecryptCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
                EVP_DecryptUpdate(DecryptCtx_.get(), FramePlainSlab_.data(), &OutLen,
                    CipherAndTag.data() + 8, static_cast<int>(CipherLen)) != 1 ||
                EVP_CIPHER_CTX_ctrl(DecryptCtx_.get(), EVP_CTRL_GCM_SET_TAG, TagSize,
                    const_cast<std::uint8_t*>(TagPtr)) != 1 ||
                EVP_DecryptFinal_ex(DecryptCtx_.get(), FramePlainSlab_.data() + OutLen, &FinalLen) != 1)
            {
                ++Stats_.AuthFailures;
                return false;
            }
            const auto PlainBytes = static_cast<std::size_t>(OutLen + FinalLen);
            CipherAndTag.resize(PlainBytes);
            std::memcpy(CipherAndTag.data(), FramePlainSlab_.data(), PlainBytes);
            return true;
        }

        auto StampFastShard(std::span<const std::uint8_t> Shard, std::uint8_t* OutBuf) const noexcept
            -> std::size_t
        {
            OutBuf[0] = WireFrameShardTag;
            std::memcpy(OutBuf + 1, Shard.data(), Shard.size());
            const auto Mac = SipHash13(MacKey0_, MacKey1_, std::span<const std::uint8_t>(OutBuf, 1 + Shard.size()));
            WriteU64Be(OutBuf + 1 + Shard.size(), Mac);
            return 1u + Shard.size() + SipMacSize;
        }

        auto VerifyFastShard(std::span<const std::uint8_t> Wire) noexcept
            -> std::span<const std::uint8_t>
        {
            if (Wire.size() <= 1u + DirectShardHeaderSize + SipMacSize || Wire[0] != WireFrameShardTag)
            {
                ++Stats_.AuthFailures;
                return {};
            }
            const auto BodyLen = Wire.size() - SipMacSize;
            const auto Expected = SipHash13(MacKey0_, MacKey1_, Wire.first(BodyLen));
            const auto Actual = ReadU64Be(Wire.data() + BodyLen);
            if (Expected != Actual)
            {
                ++Stats_.AuthFailures;
                return {};
            }
            ++Stats_.PacketsReceived;
            return Wire.subspan(1u, BodyLen - 1u);
        }

        auto EncryptInto(std::span<const std::uint8_t> Plaintext, std::uint8_t* OutBuf) noexcept
            -> std::size_t
        {
            if (Plaintext.empty() || Plaintext.size() + 1u + OverheadSize > MaxDatagramSize)
            {
                return 0;
            }
            OutBuf[0] = WireSingleAeadTag;
            const auto Counter = ++SendCounter_;
            const auto Nonce = BuildNonce(SendPrefix_, Counter);
            WriteU64Be(OutBuf + 1, Counter);

            int OutLen = 0;
            int FinalLen = 0;
            if (EVP_EncryptInit_ex(EncryptCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
                EVP_EncryptUpdate(EncryptCtx_.get(), OutBuf + 9, &OutLen, Plaintext.data(),
                    static_cast<int>(Plaintext.size())) != 1 ||
                EVP_EncryptFinal_ex(EncryptCtx_.get(), OutBuf + 9 + OutLen, &FinalLen) != 1 ||
                EVP_CIPHER_CTX_ctrl(EncryptCtx_.get(), EVP_CTRL_GCM_GET_TAG, TagSize,
                    OutBuf + 9 + OutLen + FinalLen) != 1)
            {
                return 0;
            }
            return 9u + static_cast<std::size_t>(OutLen + FinalLen) + TagSize;
        }

        auto SendEncrypted(std::span<const std::uint8_t> Plaintext)
            -> bool
        {
#ifdef _WIN32
            if (!HasPeer_)
            {
                return false;
            }
            const auto WireBytes = EncryptInto(Plaintext, SendScratch_.data());
            if (WireBytes == 0)
            {
                return false;
            }
            const int Sent = sendto(Socket_, reinterpret_cast<const char*>(SendScratch_.data()),
                static_cast<int>(WireBytes), 0, reinterpret_cast<const sockaddr*>(&PeerAddr_),
                sizeof(PeerAddr_));
            if (Sent == static_cast<int>(WireBytes))
            {
                ++Stats_.PacketsSent;
                BytesSent_ += WireBytes;
                return true;
            }
#else
            (void)Plaintext;
#endif
            return false;
        }

        auto SendEncryptedBatch(std::size_t SegmentCount, std::size_t SegmentBytes)
            -> std::size_t
        {
#ifdef _WIN32
            if (!HasPeer_ || SegmentCount == 0 || SegmentBytes == 0)
            {
                return 0;
            }
            std::size_t SentCount = 0;
            std::size_t OffsetSeg = 0;
            while (OffsetSeg < SegmentCount)
            {
                // Windows USO 单次 WSASendMsg 总负载硬上限 65535 字节（IPv4 UDP 上限），超出 65500 会导致 USO 被永久禁用！
                const std::size_t MaxSegsFor64K = std::max<std::size_t>(1, 65500u / SegmentBytes);
                const std::size_t ChunkSegs =
                    std::min({MaxUsoSegments, MaxSegsFor64K, SegmentCount - OffsetSeg});
                auto* BasePtr = BatchTxSlab_.data() + OffsetSeg * SegmentBytes;
                bool BatchDelivered = false;
                if (UsoEnabled_ && SendMsgFn_ && ChunkSegs > 1)
                {
                    WSABUF DataBuf{};
                    DataBuf.buf = reinterpret_cast<CHAR*>(BasePtr);
                    DataBuf.len = static_cast<ULONG>(ChunkSegs * SegmentBytes);

                    alignas(WSACMSGHDR) std::array<char, WSA_CMSG_SPACE(sizeof(DWORD))> ControlBuf{};
                    WSAMSG Msg{};
                    Msg.name = reinterpret_cast<LPSOCKADDR>(&PeerAddr_);
                    Msg.namelen = sizeof(PeerAddr_);
                    Msg.lpBuffers = &DataBuf;
                    Msg.dwBufferCount = 1;
                    Msg.Control.buf = ControlBuf.data();
                    Msg.Control.len = static_cast<ULONG>(ControlBuf.size());

                    auto* Cmsg = WSA_CMSG_FIRSTHDR(&Msg);
                    Cmsg->cmsg_level = IPPROTO_UDP;
                    Cmsg->cmsg_type = UDP_SEND_MSG_SIZE;
                    Cmsg->cmsg_len = WSA_CMSG_LEN(sizeof(DWORD));
                    const DWORD SegSize = static_cast<DWORD>(SegmentBytes);
                    std::memcpy(WSA_CMSG_DATA(Cmsg), &SegSize, sizeof(SegSize));

                    DWORD SentBytes = 0;
                    const int SendRc = SendMsgFn_(Socket_, &Msg, 0, &SentBytes, nullptr, nullptr);
                    if (SendRc == 0 && SentBytes == DataBuf.len)
                    {
                        SentCount += ChunkSegs;
                        Stats_.PacketsSent += ChunkSegs;
                        BytesSent_ += SentBytes;
                        ++Stats_.UsoBatchesSent;
                        BatchDelivered = true;
                    }
                    else if (SendRc == 0 && SentBytes > 0)
                    {
                        // 部分字节已发送，不可误禁 USO 也不可重复发送已发出分片
                        const std::size_t DoneSegs = std::min(ChunkSegs, static_cast<std::size_t>(SentBytes) / SegmentBytes);
                        SentCount += DoneSegs;
                        Stats_.PacketsSent += DoneSegs;
                        BytesSent_ += SentBytes;
                        BatchDelivered = true;
                    }
                    else
                    {
                        const int WsaErr = WSAGetLastError();
                        if (WsaErr == WSAEWOULDBLOCK || WsaErr == WSAENOBUFS)
                        {
                            // 发送缓冲区瞬时满载时短暂等 1ms 可写并重试一次 USO，避免直接连丢整批 12 片击穿 FEC
                            WSAPOLLFD WriteFd{};
                            WriteFd.fd = Socket_;
                            WriteFd.events = POLLWRNORM;
                            if (WSAPoll(&WriteFd, 1, 1) > 0 &&
                                SendMsgFn_(Socket_, &Msg, 0, &SentBytes, nullptr, nullptr) == 0 &&
                                SentBytes == DataBuf.len)
                            {
                                SentCount += ChunkSegs;
                                Stats_.PacketsSent += ChunkSegs;
                                BytesSent_ += SentBytes;
                                ++Stats_.UsoBatchesSent;
                                BatchDelivered = true;
                            }
                        }
                        else
                        {
                            UsoEnabled_ = false;
                            Stats_.UsoEnabled = false;
                        }
                    }
                }
                if (!BatchDelivered)
                {
                    for (std::size_t I = 0; I < ChunkSegs; ++I)
                    {
                        const auto* Ptr = BasePtr + I * SegmentBytes;
                        const int Sent = sendto(Socket_, reinterpret_cast<const char*>(Ptr),
                            static_cast<int>(SegmentBytes), 0,
                            reinterpret_cast<const sockaddr*>(&PeerAddr_), sizeof(PeerAddr_));
                        if (Sent == static_cast<int>(SegmentBytes))
                        {
                            ++SentCount;
                            ++Stats_.PacketsSent;
                            BytesSent_ += SegmentBytes;
                        }
                    }
                }
                OffsetSeg += ChunkSegs;
            }
            return SentCount;
#else
            (void)SegmentCount;
            (void)SegmentBytes;
            return 0;
#endif
        }

        auto DecryptPacket(std::span<const std::uint8_t> Wire, std::size_t& PlainLen) noexcept
            -> bool
        {
            if (Wire.size() <= 1u + OverheadSize || Wire.size() > MaxDatagramSize ||
                Wire[0] != WireSingleAeadTag)
            {
                ++Stats_.AuthFailures;
                return false;
            }
            const auto Counter = ReadU64Be(Wire.data() + 1);
            const auto Nonce = BuildNonce(RecvPrefix_, Counter);
            const auto CipherLen = Wire.size() - 1u - OverheadSize;
            const auto* TagPtr = Wire.data() + 9 + CipherLen;

            int OutLen = 0;
            int FinalLen = 0;
            if (EVP_DecryptInit_ex(DecryptCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
                EVP_DecryptUpdate(DecryptCtx_.get(), PlainScratch_.data(), &OutLen, Wire.data() + 9,
                    static_cast<int>(CipherLen)) != 1 ||
                EVP_CIPHER_CTX_ctrl(DecryptCtx_.get(), EVP_CTRL_GCM_SET_TAG, TagSize,
                    const_cast<std::uint8_t*>(TagPtr)) != 1 ||
                EVP_DecryptFinal_ex(DecryptCtx_.get(), PlainScratch_.data() + OutLen, &FinalLen) != 1)
            {
                ++Stats_.AuthFailures;
                return false;
            }
            PlainLen = static_cast<std::size_t>(OutLen + FinalLen);
            ++Stats_.PacketsReceived;
            return true;
        }

        template <class PacketHandler>
        auto ProcessWireDatagram(std::span<const std::uint8_t> Wire, std::size_t& Processed,
            PacketHandler&& OnPlaintext)
            -> bool
        {
            if (Wire.empty())
            {
                return false;
            }
            if (Wire[0] == WireFrameShardTag)
            {
                const auto Shard = VerifyFastShard(Wire);
                if (Shard.size() >= 3 && Shard[0] == 'L' && Shard[1] == 'R')
                {
                    BytesReceived_ += Wire.size();
                    ++Processed;
                    return OnPlaintext(Shard, true);
                }
                return false;
            }
            std::size_t PlainLen = 0;
            if (DecryptPacket(Wire, PlainLen) && PlainLen >= 3 && PlainScratch_[0] == 'L' &&
                PlainScratch_[1] == 'R')
            {
                BytesReceived_ += Wire.size();
                ++Processed;
                const auto Plain = std::span<const std::uint8_t>(PlainScratch_.data(), PlainLen);
                const auto Kind = static_cast<DirectPacketKind>(Plain[2]);
                if (Kind == DirectPacketKind::KeyframeRequest)
                {
                    PendingKeyframeRequest_ = true;
                    return false;
                }
                if (Kind == DirectPacketKind::Ping && Plain.size() >= 12)
                {
                    std::array<std::uint8_t, 12> Pong{};
                    Pong[0] = 'L';
                    Pong[1] = 'R';
                    Pong[2] = static_cast<std::uint8_t>(DirectPacketKind::Pong);
                    Pong[3] = 0;
                    std::memcpy(Pong.data() + 4, Plain.data() + 4, 8);
                    (void)SendEncrypted(Pong);
                    return false;
                }
                if (Kind == DirectPacketKind::Pong && Plain.size() >= 12)
                {
                    const auto SentUs = ReadU64Be(Plain.data() + 4);
                    const auto NowUs = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            Clock::now().time_since_epoch())
                            .count());
                    if (NowUs >= SentUs && (NowUs - SentUs) < 5'000'000ull)
                    {
                        LastRttMs_ = static_cast<double>(NowUs - SentUs) / 1000.0;
                    }
                    return false;
                }
                if (Kind == DirectPacketKind::Feedback && Plain.size() >= 16)
                {
                    auto ReadU32 = [](const std::uint8_t* P) -> std::uint32_t
                    {
                        return (std::uint32_t{P[0]} << 24) | (std::uint32_t{P[1]} << 16) |
                            (std::uint32_t{P[2]} << 8) | std::uint32_t{P[3]};
                    };
                    const FeedbackReport Incoming{
                        ReadU32(Plain.data() + 4),
                        ReadU32(Plain.data() + 8),
                        ReadU32(Plain.data() + 12),
                    };
                    if (PendingFeedback_)
                    {
                        PendingFeedback_->RttUs = Incoming.RttUs;
                        PendingFeedback_->DeltaDropped += Incoming.DeltaDropped;
                        PendingFeedback_->RxKbps = Incoming.RxKbps;
                    }
                    else
                    {
                        PendingFeedback_ = Incoming;
                    }
                    return false;
                }
                return OnPlaintext(Plain, false);
            }
            return false;
        }

        template <class PacketHandler>
        auto DrainDatagrams(std::size_t MaxPackets, PacketHandler&& OnPlaintext)
            -> std::size_t
        {
            std::size_t Processed = 0;
            std::size_t TotalReads = 0;
            const std::size_t MaxReads = std::max<std::size_t>(MaxPackets * 2u, 32u);
#ifdef _WIN32
            while (Processed < MaxPackets && TotalReads < MaxReads)
            {
                ++TotalReads;
                if (UroEnabled_ && RecvMsgFn_)
                {
                    // 先消费上一轮 URO 64KiB 合并缓冲中尚未取出的后续分片，绝不丢弃下一帧/下一分块的分片！
                    if (BatchRxOffset_ < BatchRxLen_)
                    {
                        bool StopEarly = false;
                        while (BatchRxOffset_ < BatchRxLen_ && Processed < MaxPackets)
                        {
                            const std::size_t Chunk = std::min<std::size_t>(
                                BatchRxSegSize_, BatchRxLen_ - BatchRxOffset_);
                            const auto Span = std::span<const std::uint8_t>(
                                BatchRxSlab_.data() + BatchRxOffset_, Chunk);
                            BatchRxOffset_ += Chunk;
                            if (ProcessWireDatagram(Span, Processed, OnPlaintext))
                            {
                                StopEarly = true;
                                break;
                            }
                        }
                        if (BatchRxOffset_ >= BatchRxLen_)
                        {
                            BatchRxOffset_ = 0;
                            BatchRxLen_ = 0;
                        }
                        if (StopEarly)
                        {
                            break;
                        }
                        if (Processed >= MaxPackets)
                        {
                            break;
                        }
                    }

                    sockaddr_in From{};
                    WSABUF DataBuf{};
                    DataBuf.buf = reinterpret_cast<CHAR*>(BatchRxSlab_.data());
                    DataBuf.len = static_cast<ULONG>(BatchRxSlab_.size());
                    alignas(WSACMSGHDR) std::array<char, 256> ControlBuf{};
                    WSAMSG Msg{};
                    Msg.name = reinterpret_cast<LPSOCKADDR>(&From);
                    Msg.namelen = sizeof(From);
                    Msg.lpBuffers = &DataBuf;
                    Msg.dwBufferCount = 1;
                    Msg.Control.buf = ControlBuf.data();
                    Msg.Control.len = static_cast<ULONG>(ControlBuf.size());

                    DWORD ReceivedBytes = 0;
                    if (RecvMsgFn_(Socket_, &Msg, &ReceivedBytes, nullptr, nullptr) != 0 ||
                        ReceivedBytes == 0)
                    {
                        break;
                    }
                    if (HasPeer_ && (From.sin_addr.s_addr != PeerAddr_.sin_addr.s_addr ||
                                        From.sin_port != PeerAddr_.sin_port))
                    {
                        ++Stats_.AuthFailures;
                        continue;
                    }
                    const auto BeforeAuthRx = Stats_.PacketsReceived;
                    const bool WasMissingPeer = !HasPeer_;
                    if (WasMissingPeer)
                    {
                        // 临时记录来源地址以便首包 Ping 认证通过后能立即回复 Pong（若认证失败则回滚）
                        PeerAddr_ = From;
                        HasPeer_ = true;
                    }
                    DWORD SegSize = ReceivedBytes;
                    for (auto* Cmsg = WSA_CMSG_FIRSTHDR(&Msg); Cmsg != nullptr;
                         Cmsg = WSA_CMSG_NXTHDR(&Msg, Cmsg))
                    {
                        if (Cmsg->cmsg_level == IPPROTO_UDP && Cmsg->cmsg_type == UDP_COALESCED_INFO &&
                            Cmsg->cmsg_len >= WSA_CMSG_LEN(sizeof(DWORD)))
                        {
                            std::memcpy(&SegSize, WSA_CMSG_DATA(Cmsg), sizeof(SegSize));
                            ++Stats_.UroBatchesReceived;
                            break;
                        }
                    }
                    if (SegSize == 0)
                    {
                        SegSize = ReceivedBytes;
                    }
                    BatchRxOffset_ = 0;
                    BatchRxLen_ = static_cast<std::size_t>(ReceivedBytes);
                    BatchRxSegSize_ = static_cast<std::size_t>(SegSize);
                    bool StopEarly = false;
                    while (BatchRxOffset_ < BatchRxLen_ && Processed < MaxPackets)
                    {
                        const std::size_t Chunk = std::min<std::size_t>(
                            BatchRxSegSize_, BatchRxLen_ - BatchRxOffset_);
                        const auto Span = std::span<const std::uint8_t>(
                            BatchRxSlab_.data() + BatchRxOffset_, Chunk);
                        BatchRxOffset_ += Chunk;
                        if (ProcessWireDatagram(Span, Processed, OnPlaintext))
                        {
                            StopEarly = true;
                            break;
                        }
                    }
                    if (BatchRxOffset_ >= BatchRxLen_)
                    {
                        BatchRxOffset_ = 0;
                        BatchRxLen_ = 0;
                    }
                    if (WasMissingPeer && Stats_.PacketsReceived == BeforeAuthRx)
                    {
                        HasPeer_ = false;
                    }
                    if (StopEarly)
                    {
                        break;
                    }
                    continue;
                }
                sockaddr_in From{};
                int FromLen = sizeof(From);
                const int Read = recvfrom(Socket_, reinterpret_cast<char*>(RecvScratch_.data()),
                    static_cast<int>(RecvScratch_.size()), 0, reinterpret_cast<sockaddr*>(&From), &FromLen);
                if (Read <= 0)
                {
                    break;
                }
                if (HasPeer_ && (From.sin_addr.s_addr != PeerAddr_.sin_addr.s_addr ||
                                    From.sin_port != PeerAddr_.sin_port))
                {
                    ++Stats_.AuthFailures;
                    continue;
                }
                const auto BeforeRx = Stats_.PacketsReceived;
                const bool WasMissingPeer = !HasPeer_;
                if (WasMissingPeer)
                {
                    PeerAddr_ = From;
                    HasPeer_ = true;
                }
                const bool Stop = ProcessWireDatagram(
                    std::span<const std::uint8_t>(RecvScratch_.data(), static_cast<std::size_t>(Read)),
                    Processed, OnPlaintext);
                if (WasMissingPeer && Stats_.PacketsReceived == BeforeRx)
                {
                    HasPeer_ = false;
                }
                if (Stop)
                {
                    break;
                }
            }
#else
            (void)MaxPackets;
            (void)OnPlaintext;
#endif
            return Processed;
        }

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
        std::array<std::uint8_t, MaxDatagramSize> SendScratch_{};
        std::array<std::uint8_t, MaxDatagramSize> RecvScratch_{};
        std::array<std::uint8_t, MaxDatagramSize> PlainScratch_{};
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

    DirectLanTransport::DirectLanTransport(IPv4 LocalIp, std::uint16_t LocalPort, const SessionKey& Key,
        bool SenderDirection)
        : State_(std::make_unique<TransportState>(LocalIp, LocalPort, Key, SenderDirection))
    {
    }

    DirectLanTransport::~DirectLanTransport() = default;

    auto DirectLanTransport::LocalPort() const noexcept
        -> std::uint16_t
    {
        return State_->BoundPort_;
    }

    auto DirectLanTransport::SetPeer(Address Peer) noexcept
        -> void
    {
#ifdef _WIN32
        State_->PeerAddr_ = {};
        State_->PeerAddr_.sin_family = AF_INET;
        State_->PeerAddr_.sin_addr.s_addr = htonl(Peer.Ip.Value);
        State_->PeerAddr_.sin_port = htons(Peer.Port);
        State_->HasPeer_ = true;
#else
        (void)Peer;
#endif
    }

    auto DirectLanTransport::ActivateSession(Address Peer, const SessionKey& Key, bool SenderDirection)
        -> void
    {
#ifdef _WIN32
        // 复用预热 Socket 切换新会话前，使用 64 KiB BatchRxSlab_ 抽干旧会话残留分片（兼容 URO 合并大包）。
        State_->BatchRxOffset_ = 0;
        State_->BatchRxLen_ = 0;
        sockaddr_in Discard{};
        int DiscardLen = sizeof(Discard);
        while (recvfrom(State_->Socket_, reinterpret_cast<char*>(State_->BatchRxSlab_.data()),
                   static_cast<int>(State_->BatchRxSlab_.size()), 0, reinterpret_cast<sockaddr*>(&Discard),
                   &DiscardLen) > 0)
        {
        }
#endif
        SetPeer(Peer);
        State_->ApplyKey(Key, SenderDirection);
        State_->Reassembler_.Reset();
        State_->PointerTracker_.Reset();
    }

    auto DirectLanTransport::SendVideoFrame(std::uint32_t FrameId, std::span<const std::uint8_t> Payload,
        bool Keyframe, std::uint32_t TimestampUs, unsigned FecPercent)
        -> std::size_t
    {
        return SendVideoSlice(FrameId, 0, 1, Payload, Keyframe, TimestampUs, FecPercent);
    }

    auto DirectLanTransport::SendVideoSlice(std::uint32_t FrameId, std::uint8_t SliceIndex,
        std::uint8_t SliceCount, std::span<const std::uint8_t> Payload, bool Keyframe,
        std::uint32_t TimestampUs, unsigned FecPercent)
        -> std::size_t
    {
        // 整帧/整切片单次 AES-256-GCM（VAES+VPCLMULQDQ ~16 GB/s），再做 AVX2 RS-FEC + SipHash-1-3 分片认证！
        const auto EncryptedFrame = State_->EncryptWholeFrame(Payload);
        if (EncryptedFrame.empty())
        {
            return 0;
        }
        const std::size_t MaxShard =
            State_->CurrentRoute_ == MediaRoute::Lan ? DirectLanShardPayload : DirectMaxShardPayload;
        const std::uint32_t WireFrameId =
            SliceCount > 1 ? ((FrameId << 2) | (SliceIndex & 0x03u)) : FrameId;
        const std::uint8_t SliceFlags = PackSliceFlags(Keyframe, SliceIndex, SliceCount);
        const auto Count = State_->Fragmenter_.Fragment(WireFrameId, EncryptedFrame, Keyframe, TimestampUs,
            FecPercent, MaxShard, SliceFlags);
        if (Count == 0)
        {
            return 0;
        }
        const std::size_t PlainBytes = State_->Fragmenter_.PacketSize();
        const std::size_t WireBytes = 1u + PlainBytes + SipMacSize;
        if (WireBytes > MaxDatagramSize)
        {
            return 0;
        }
        const std::size_t TotalBatchBytes = Count * WireBytes;
        if (State_->BatchTxSlab_.size() < TotalBatchBytes)
        {
            State_->BatchTxSlab_.resize(TotalBatchBytes);
        }
        for (std::size_t I = 0; I < Count; ++I)
        {
            State_->StampFastShard(State_->Fragmenter_.PacketAt(I),
                State_->BatchTxSlab_.data() + I * WireBytes);
        }
        return State_->SendEncryptedBatch(Count, WireBytes);
    }

    auto DirectLanTransport::SendFastInput(const FastInputDatagram& Datagram)
        -> bool
    {
        const auto Encoded = EncodeFastInput(Datagram);
        if (State_->SendEncrypted(Encoded))
        {
            ++State_->Stats_.FastInputsSent;
            return true;
        }
        return false;
    }

    auto DirectLanTransport::SendCursorShape(const CursorShapeMessage& Shape)
        -> bool
    {
        const auto Encoded = EncodeCursorShape(Shape);
        if (Encoded.empty())
        {
            return false;
        }
        return State_->SendEncrypted(Encoded);
    }

    auto DirectLanTransport::PollVideoFrameInto(AssembledVideoFrame& Output, std::size_t MaxPackets)
        -> bool
    {
        bool Delivered = false;
        State_->DrainDatagrams(MaxPackets,
            [&](std::span<const std::uint8_t> Plain, bool FrameLevelEncrypted) -> bool
            {
                if (!Delivered && static_cast<DirectPacketKind>(Plain[2]) == DirectPacketKind::VideoShard &&
                    State_->Reassembler_.PushShardInto(Plain, Output))
                {
                    if (FrameLevelEncrypted && !State_->DecryptWholeFrameInPlace(Output.Payload))
                    {
                        return false;
                    }
                    if (Output.SliceCount > 1)
                    {
                        Output.FrameId >>= 2;
                    }
                    ++State_->Stats_.VideoFramesDelivered;
                    Delivered = true;
                    return true;
                }
                return false;
            });
        State_->Stats_.VideoFramesRecovered = State_->Reassembler_.RecoveredFrames();
        State_->Stats_.VideoFramesDropped = State_->Reassembler_.DroppedFrames();
        return Delivered;
    }

    auto DirectLanTransport::PollReceive(std::size_t MaxPackets)
        -> PollResult
    {
        PollResult Result;
        State_->DrainDatagrams(MaxPackets,
            [&](std::span<const std::uint8_t> Plain, bool FrameLevelEncrypted) -> bool
            {
                const auto Kind = static_cast<DirectPacketKind>(Plain[2]);
                if (Kind == DirectPacketKind::VideoShard)
                {
                    if (auto Frame = State_->Reassembler_.PushShard(Plain))
                    {
                        if (!FrameLevelEncrypted || State_->DecryptWholeFrameInPlace(Frame->Payload))
                        {
                            if (Frame->SliceCount > 1)
                            {
                                Frame->FrameId >>= 2;
                            }
                            ++State_->Stats_.VideoFramesDelivered;
                            Result.VideoFrames.push_back(std::move(*Frame));
                        }
                    }
                }
                else if (Kind == DirectPacketKind::InputFast)
                {
                    if (const auto Parsed = DecodeFastInput(Plain))
                    {
                        ++State_->Stats_.FastInputsReceived;
                        if (const auto Delta = State_->PointerTracker_.Apply(*Parsed))
                        {
                            Result.PointerDeltas.push_back(*Delta);
                        }
                    }
                }
                else if (Kind == DirectPacketKind::CursorShape)
                {
                    if (auto Cursor = DecodeCursorShape(Plain))
                    {
                        Result.CursorShapes.push_back(std::move(*Cursor));
                    }
                }
                return false;
            });
        State_->Stats_.VideoFramesRecovered = State_->Reassembler_.RecoveredFrames();
        State_->Stats_.VideoFramesDropped = State_->Reassembler_.DroppedFrames();
        return Result;
    }

    auto DirectLanTransport::ReadStats() const noexcept
        -> DirectLanStats
    {
        auto Out = State_->Stats_;
        Out.MemoryBytes = State_->Fragmenter_.MemoryBytes() + State_->Reassembler_.MemoryBytes() +
            State_->BatchTxSlab_.capacity() + State_->BatchRxSlab_.capacity() +
            State_->FrameCipherSlab_.capacity() + State_->FramePlainSlab_.capacity();
        Out.ActiveFecPercent = State_->CurrentTuning_.FecPercent;
        return Out;
    }

    auto DirectLanTransport::ConfigureAdaptation(StreamProfile Profile, unsigned MinKbps, unsigned MaxKbps,
        unsigned InitialKbps)
        -> void
    {
        State_->CurrentProfile_ = Profile;
        State_->Adaptation_ = NetworkAdaptationController(MinKbps, MaxKbps, InitialKbps, Profile);
    }

    auto DirectLanTransport::UpdateNetworkTelemetry(const NetworkTelemetry& Telemetry, Clock::time_point Now)
        -> ProfileTuning
    {
        State_->CurrentRoute_ = Telemetry.Route;
        State_->CurrentTuning_ = State_->Adaptation_.Update(Telemetry, Now);
        return State_->CurrentTuning_;
    }

    auto DirectLanTransport::SendVideoFrameAdaptive(std::uint32_t FrameId,
        std::span<const std::uint8_t> Payload, bool Keyframe, std::uint32_t TimestampUs, unsigned Fps)
        -> std::size_t
    {
        const unsigned FecPercent = Keyframe
            ? std::clamp(State_->CurrentTuning_.FecPercent + 10u, 20u, 50u)
            : State_->CurrentTuning_.FecPercent;
        if (!State_->CurrentTuning_.EnablePacing)
        {
            return SendVideoFrame(FrameId, Payload, Keyframe, TimestampUs, FecPercent);
        }
        // 公网/弱网启用微突发 Pacing：按单帧预算将大关键帧分片均匀发送，防止家用路由器小缓冲溢出丢包。
        const auto EncryptedFrame = State_->EncryptWholeFrame(Payload);
        if (EncryptedFrame.empty())
        {
            return 0;
        }
        const auto Count = State_->Fragmenter_.Fragment(FrameId, EncryptedFrame, Keyframe, TimestampUs,
            FecPercent, DirectMaxShardPayload);
        if (Count == 0)
        {
            return 0;
        }
        const std::size_t PlainBytes = State_->Fragmenter_.PacketSize();
        const std::size_t WireBytes = 1u + PlainBytes + SipMacSize;
        if (WireBytes > MaxDatagramSize)
        {
            return 0;
        }
        const auto IntervalUs = PacketPacer::ShardIntervalUs(Count * WireBytes, Count,
            State_->CurrentTuning_.TargetKbps, std::max(15u, Fps), true);
        if (IntervalUs < 40)
        {
            const std::size_t TotalBatchBytes = Count * WireBytes;
            if (State_->BatchTxSlab_.size() < TotalBatchBytes)
            {
                State_->BatchTxSlab_.resize(TotalBatchBytes);
            }
            for (std::size_t I = 0; I < Count; ++I)
            {
                State_->StampFastShard(State_->Fragmenter_.PacketAt(I),
                    State_->BatchTxSlab_.data() + I * WireBytes);
            }
            return State_->SendEncryptedBatch(Count, WireBytes);
        }
        std::size_t Sent = 0;
        auto NextSend = Clock::now();
        for (std::size_t I = 0; I < Count; ++I)
        {
            if (I > 0 && IntervalUs >= 40)
            {
                NextSend += std::chrono::microseconds(IntervalUs);
                while (Clock::now() < NextSend)
                {
                    std::this_thread::yield();
                }
            }
            const auto StampLen =
                State_->StampFastShard(State_->Fragmenter_.PacketAt(I), State_->SendScratch_.data());
#ifdef _WIN32
            if (State_->HasPeer_ &&
                sendto(State_->Socket_, reinterpret_cast<const char*>(State_->SendScratch_.data()),
                    static_cast<int>(StampLen), 0, reinterpret_cast<const sockaddr*>(&State_->PeerAddr_),
                    sizeof(State_->PeerAddr_)) == static_cast<int>(StampLen))
            {
                ++Sent;
                ++State_->Stats_.PacketsSent;
                State_->BytesSent_ += StampLen;
            }
#endif
        }
        return Sent;
    }

    auto DirectLanTransport::TrimMemory()
        -> void
    {
        State_->Fragmenter_.ShrinkIfOversized(128 * 1024);
        State_->Reassembler_.ShrinkIfOversized(64 * 1024);
        for (auto* Slab : {&State_->BatchTxSlab_, &State_->FrameCipherSlab_, &State_->FramePlainSlab_})
        {
            if (Slab->capacity() > 128 * 1024)
            {
                Slab->clear();
                Slab->shrink_to_fit();
            }
        }
    }

    auto DirectLanTransport::WaitReadable(unsigned TimeoutMs) const noexcept
        -> bool
    {
#ifdef _WIN32
        if (State_->BatchRxOffset_ < State_->BatchRxLen_)
        {
            return true;
        }
        if (State_->Socket_ == INVALID_SOCKET)
        {
            return false;
        }
        WSAPOLLFD Fd{};
        Fd.fd = State_->Socket_;
        Fd.events = POLLRDNORM;
        return WSAPoll(&Fd, 1, static_cast<INT>(TimeoutMs)) > 0 && (Fd.revents & POLLRDNORM) != 0;
#else
        (void)TimeoutMs;
        return false;
#endif
    }

    auto DirectLanTransport::WaitReadableOrEvent(void* WakeEvent, unsigned TimeoutMs) const noexcept
        -> bool
    {
#ifdef _WIN32
        if (State_->BatchRxOffset_ < State_->BatchRxLen_)
        {
            return true;
        }
        if (State_->Socket_ == INVALID_SOCKET)
        {
            return false;
        }
        if (State_->ReadEvent_ != WSA_INVALID_EVENT)
        {
            WSAEVENT Handles[2]{State_->ReadEvent_, static_cast<WSAEVENT>(WakeEvent)};
            const DWORD Count = WakeEvent ? 2u : 1u;
            const DWORD Wait = WSAWaitForMultipleEvents(Count, Handles, FALSE, TimeoutMs, FALSE);
            if (Wait == WSA_WAIT_EVENT_0)
            {
                WSANETWORKEVENTS NetEvents{};
                WSAEnumNetworkEvents(State_->Socket_, State_->ReadEvent_, &NetEvents);
                return (NetEvents.lNetworkEvents & FD_READ) != 0;
            }
            return Wait == WSA_WAIT_EVENT_0 + 1;
        }
        if (WakeEvent && WaitForSingleObject(static_cast<HANDLE>(WakeEvent), 0) == WAIT_OBJECT_0)
            return true;
        return WaitReadable(std::min(TimeoutMs, 2u));
#else
        (void)WakeEvent;
        (void)TimeoutMs;
        return false;
#endif
    }

    auto DirectLanTransport::SendKeyframeRequest()
        -> bool
    {
        const std::array<std::uint8_t, 4> Packet{'L', 'R',
            static_cast<std::uint8_t>(DirectPacketKind::KeyframeRequest), 0};
        return State_->SendEncrypted(Packet);
    }

    auto DirectLanTransport::SendPing(std::uint64_t TimestampUs)
        -> bool
    {
        std::array<std::uint8_t, 12> Packet{};
        Packet[0] = 'L';
        Packet[1] = 'R';
        Packet[2] = static_cast<std::uint8_t>(DirectPacketKind::Ping);
        Packet[3] = 0;
        WriteU64Be(Packet.data() + 4, TimestampUs);
        return State_->SendEncrypted(Packet);
    }

    auto DirectLanTransport::SendFeedback(const FeedbackReport& Report)
        -> bool
    {
        auto WriteU32 = [](std::uint8_t* Dst, std::uint32_t V)
        {
            Dst[0] = static_cast<std::uint8_t>((V >> 24) & 0xFFu);
            Dst[1] = static_cast<std::uint8_t>((V >> 16) & 0xFFu);
            Dst[2] = static_cast<std::uint8_t>((V >> 8) & 0xFFu);
            Dst[3] = static_cast<std::uint8_t>(V & 0xFFu);
        };
        std::array<std::uint8_t, 16> Packet{};
        Packet[0] = 'L';
        Packet[1] = 'R';
        Packet[2] = static_cast<std::uint8_t>(DirectPacketKind::Feedback);
        Packet[3] = 0;
        WriteU32(Packet.data() + 4, Report.RttUs);
        WriteU32(Packet.data() + 8, Report.DeltaDropped);
        WriteU32(Packet.data() + 12, Report.RxKbps);
        return State_->SendEncrypted(Packet);
    }

    auto DirectLanTransport::ConsumeFeedback() noexcept
        -> std::optional<FeedbackReport>
    {
        return std::exchange(State_->PendingFeedback_, std::nullopt);
    }

    auto DirectLanTransport::PollControl(std::size_t MaxPackets)
        -> void
    {
        (void)State_->DrainDatagrams(MaxPackets,
            [](std::span<const std::uint8_t>, bool) -> bool { return false; });
    }

    auto DirectLanTransport::ConsumeKeyframeRequest() noexcept
        -> bool
    {
        return std::exchange(State_->PendingKeyframeRequest_, false);
    }

    auto DirectLanTransport::LastRttMs() const noexcept
        -> double
    {
        return State_->LastRttMs_;
    }

    auto DirectLanTransport::BytesSent() const noexcept
        -> std::uint64_t
    {
        return State_->BytesSent_;
    }

    auto DirectLanTransport::BytesReceived() const noexcept
        -> std::uint64_t
    {
        return State_->BytesReceived_;
    }

#ifdef _WIN32
    struct DirectDxgiCursorCapture::CaptureState
    {
        explicit CaptureState(unsigned OutputIndex)
        {
            using Microsoft::WRL::ComPtr;
            D3D_FEATURE_LEVEL Level{};
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, Device_.GetAddressOf(),
                    &Level, Context_.GetAddressOf())))
            {
                return;
            }
            ComPtr<IDXGIDevice> DxgiDevice;
            if (FAILED(Device_.As(&DxgiDevice)))
            {
                return;
            }
            // 游戏重载抢占优先级，避免 DXGI 桌面复制被 3A 渲染队列饥饿。
            DxgiDevice->SetGPUThreadPriority(7);
            ComPtr<IDXGIAdapter> Adapter;
            ComPtr<IDXGIOutput> Output;
            ComPtr<IDXGIOutput1> Output1;
            if (FAILED(DxgiDevice->GetAdapter(Adapter.GetAddressOf())) ||
                FAILED(Adapter->EnumOutputs(OutputIndex, Output.GetAddressOf())) ||
                FAILED(Output.As(&Output1)))
            {
                return;
            }
            Output1->DuplicateOutput(Device_.Get(), Duplication_.GetAddressOf());
        }

        Microsoft::WRL::ComPtr<ID3D11Device> Device_;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> Context_;
        Microsoft::WRL::ComPtr<IDXGIOutputDuplication> Duplication_;
        std::vector<std::uint8_t> RawShape_;
        std::uint64_t LastHash_ = 0;
        bool LastVisible_ = false;
        bool HasLast_ = false;
    };

    DirectDxgiCursorCapture::DirectDxgiCursorCapture(unsigned OutputIndex)
        : State_(std::make_unique<CaptureState>(OutputIndex))
    {
    }

    DirectDxgiCursorCapture::~DirectDxgiCursorCapture() = default;

    auto DirectDxgiCursorCapture::Ready() const noexcept
        -> bool
    {
        return State_->Duplication_ != nullptr;
    }

    auto DirectDxgiCursorCapture::PollCursorShape(unsigned TimeoutMs)
        -> std::optional<CursorShapeMessage>
    {
        if (!State_->Duplication_)
        {
            return {};
        }
        DXGI_OUTDUPL_FRAME_INFO Info{};
        Microsoft::WRL::ComPtr<IDXGIResource> Resource;
        const HRESULT Hr = State_->Duplication_->AcquireNextFrame(TimeoutMs, &Info, Resource.GetAddressOf());
        if (FAILED(Hr))
        {
            if (Hr == DXGI_ERROR_ACCESS_LOST || Hr == DXGI_ERROR_INVALID_CALL)
            {
                State_->Duplication_.Reset();
            }
            return {};
        }
        struct FrameGuard
        {
            IDXGIOutputDuplication* Dup;
            ~FrameGuard()
            {
                Dup->ReleaseFrame();
            }
        } Guard{State_->Duplication_.Get()};

        const bool Visible = Info.PointerPosition.Visible != FALSE;
        if (Info.PointerShapeBufferSize > 0)
        {
            if (State_->RawShape_.size() < Info.PointerShapeBufferSize)
            {
                State_->RawShape_.resize(Info.PointerShapeBufferSize);
            }
            UINT Required = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO ShapeInfo{};
            if (SUCCEEDED(State_->Duplication_->GetFramePointerShape(Info.PointerShapeBufferSize,
                    State_->RawShape_.data(), &Required, &ShapeInfo)) &&
                ShapeInfo.Width > 0 && ShapeInfo.Width <= 256 && ShapeInfo.Height > 0)
            {
                CursorShapeMessage Message;
                Message.Visible = Visible;
                Message.Width = static_cast<std::uint16_t>(ShapeInfo.Width);
                Message.HotX = static_cast<std::uint16_t>(ShapeInfo.HotSpot.x);
                Message.HotY = static_cast<std::uint16_t>(ShapeInfo.HotSpot.y);
                if (ShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR ||
                    ShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR)
                {
                    const std::size_t RowBytes = std::size_t{Message.Width} * 4u;
                    if (ShapeInfo.Height > 256 || ShapeInfo.Pitch < RowBytes ||
                        std::size_t{ShapeInfo.Height} * ShapeInfo.Pitch > Required)
                    {
                        return {};
                    }
                    Message.Height = static_cast<std::uint16_t>(ShapeInfo.Height);
                    Message.BgraPixels.resize(std::size_t{Message.Width} * Message.Height * 4);
                    for (unsigned Y = 0; Y < Message.Height; ++Y)
                    {
                        const auto* SrcRow = State_->RawShape_.data() + std::size_t{Y} * ShapeInfo.Pitch;
                        auto* DstRow = Message.BgraPixels.data() + std::size_t{Y} * Message.Width * 4;
                        std::memcpy(DstRow, SrcRow, RowBytes);
                    }
                }
                else if (ShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
                {
                    const unsigned Height = ShapeInfo.Height / 2;
                    const std::size_t MaskRowBytes = (std::size_t{Message.Width} + 7u) / 8u;
                    if (Height == 0 || Height > 256 || ShapeInfo.Pitch < MaskRowBytes ||
                        std::size_t{Height} * 2u * ShapeInfo.Pitch > Required)
                    {
                        return {};
                    }
                    Message.Height = static_cast<std::uint16_t>(Height);
                    Message.BgraPixels.resize(std::size_t{Message.Width} * Message.Height * 4, 0);
                    for (unsigned Y = 0; Y < Height; ++Y)
                    {
                        const auto* AndRow = State_->RawShape_.data() + std::size_t{Y} * ShapeInfo.Pitch;
                        const auto* XorRow =
                            State_->RawShape_.data() + std::size_t{Y + Height} * ShapeInfo.Pitch;
                        for (unsigned X = 0; X < Message.Width; ++X)
                        {
                            const auto Bit = static_cast<std::uint8_t>(0x80u >> (X & 7u));
                            const bool AndBit = (AndRow[X >> 3] & Bit) != 0;
                            const bool XorBit = (XorRow[X >> 3] & Bit) != 0;
                            auto* Px = Message.BgraPixels.data() + (std::size_t{Y} * Message.Width + X) * 4;
                            if (!AndBit)
                            {
                                const std::uint8_t Color = XorBit ? 255u : 0u;
                                Px[0] = Color;
                                Px[1] = Color;
                                Px[2] = Color;
                                Px[3] = 255u;
                            }
                            else if (XorBit)
                            {
                                Px[0] = 255u;
                                Px[1] = 255u;
                                Px[2] = 255u;
                                Px[3] = 255u;
                            }
                        }
                    }
                }
                Message.ShapeHash = HashBytes64(Message.BgraPixels);
                if (!State_->HasLast_ || State_->LastHash_ != Message.ShapeHash ||
                    State_->LastVisible_ != Message.Visible)
                {
                    State_->HasLast_ = true;
                    State_->LastHash_ = Message.ShapeHash;
                    State_->LastVisible_ = Message.Visible;
                    return Message;
                }
            }
        }
        else if (State_->HasLast_ && State_->LastVisible_ != Visible)
        {
            State_->LastVisible_ = Visible;
            CursorShapeMessage Toggle;
            Toggle.Visible = Visible;
            Toggle.ShapeHash = State_->LastHash_;
            return Toggle;
        }
        return {};
    }

    struct DirectLowLatencyPresenter::PresenterState
    {
        PresenterState(HWND Window, unsigned Width, unsigned Height)
        {
            using Microsoft::WRL::ComPtr;
            D3D_FEATURE_LEVEL Level{};
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, Device_.GetAddressOf(),
                    &Level, Context_.GetAddressOf())))
            {
                return;
            }
            ComPtr<IDXGIDevice> DxgiDevice;
            ComPtr<IDXGIAdapter> Adapter;
            ComPtr<IDXGIFactory2> Factory2;
            if (FAILED(Device_.As(&DxgiDevice)) || FAILED(DxgiDevice->GetAdapter(Adapter.GetAddressOf())) ||
                FAILED(Adapter->GetParent(IID_PPV_ARGS(Factory2.GetAddressOf()))))
            {
                return;
            }
            DxgiDevice->SetGPUThreadPriority(7);
            ComPtr<IDXGIFactory5> Factory5;
            if (SUCCEEDED(Factory2.As(&Factory5)))
            {
                BOOL Allow = FALSE;
                if (SUCCEEDED(Factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &Allow,
                        sizeof(Allow))))
                {
                    AllowTearing_ = Allow != FALSE;
                }
            }
            DXGI_SWAP_CHAIN_DESC1 Desc{};
            Desc.Width = std::max(1u, Width);
            Desc.Height = std::max(1u, Height);
            Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            Desc.SampleDesc.Count = 1;
            Desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            Desc.BufferCount = 2;
            Desc.Scaling = DXGI_SCALING_STRETCH;
            Desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            Desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            Desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                (AllowTearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);

            ComPtr<IDXGISwapChain1> Chain1;
            if (FAILED(Factory2->CreateSwapChainForHwnd(Device_.Get(), Window, &Desc, nullptr, nullptr,
                    Chain1.GetAddressOf())))
            {
                return;
            }
            Factory2->MakeWindowAssociation(Window, DXGI_MWA_NO_ALT_ENTER);
            if (SUCCEEDED(Chain1.As(&SwapChain_)))
            {
                SwapChain_->SetMaximumFrameLatency(1);
                WaitableObject_ = SwapChain_->GetFrameLatencyWaitableObject();
            }
        }

        ~PresenterState()
        {
            if (WaitableObject_)
            {
                CloseHandle(WaitableObject_);
                WaitableObject_ = nullptr;
            }
        }

        Microsoft::WRL::ComPtr<ID3D11Device> Device_;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> Context_;
        Microsoft::WRL::ComPtr<IDXGISwapChain3> SwapChain_;
        HANDLE WaitableObject_ = nullptr;
        bool AllowTearing_ = false;
    };

    DirectLowLatencyPresenter::DirectLowLatencyPresenter(void* Hwnd, unsigned Width, unsigned Height)
        : State_(std::make_unique<PresenterState>(static_cast<HWND>(Hwnd), Width, Height))
    {
    }

    DirectLowLatencyPresenter::~DirectLowLatencyPresenter() = default;

    auto DirectLowLatencyPresenter::TearingEnabled() const noexcept
        -> bool
    {
        return State_->SwapChain_ != nullptr && State_->AllowTearing_;
    }

    auto DirectLowLatencyPresenter::PresentImmediate() noexcept
        -> bool
    {
        if (!State_->SwapChain_)
        {
            return false;
        }
        if (State_->WaitableObject_)
        {
            WaitForSingleObjectEx(State_->WaitableObject_, 4, TRUE);
        }
        const UINT Flags = State_->AllowTearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0u;
        return SUCCEEDED(State_->SwapChain_->Present(0, Flags));
    }

    auto SupportsLowLatencyDirectFlip() noexcept
        -> bool
    {
        Microsoft::WRL::ComPtr<IDXGIFactory5> Factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(Factory.GetAddressOf()))))
        {
            return false;
        }
        BOOL AllowTearing = FALSE;
        return SUCCEEDED(Factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &AllowTearing,
                   sizeof(AllowTearing))) &&
            AllowTearing != FALSE;
    }

    auto BoostGamingThreadPriority() noexcept
        -> bool
    {
        struct ThreadMmcssGuard
        {
            HANDLE Handle = nullptr;
            ~ThreadMmcssGuard() noexcept
            {
                if (!Handle)
                    return;
                using RevertFn = BOOL(WINAPI*)(HANDLE);
                static const auto Revert = []() -> RevertFn
                {
                    if (const auto Module = LoadLibraryW(L"avrt.dll"))
                        return reinterpret_cast<RevertFn>(
                            GetProcAddress(Module, "AvRevertMmThreadCharacteristics"));
                    return nullptr;
                }();
                if (Revert)
                    Revert(Handle);
            }
        };
        thread_local ThreadMmcssGuard Guard{};
        using SetMmThreadFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
        static const auto SetMmThread = []() -> SetMmThreadFn
        {
            if (const auto Module = LoadLibraryW(L"avrt.dll"))
            {
                return reinterpret_cast<SetMmThreadFn>(
                    GetProcAddress(Module, "AvSetMmThreadCharacteristicsW"));
            }
            return nullptr;
        }();
        bool Ok = Guard.Handle != nullptr;
        if (!Guard.Handle && SetMmThread)
        {
            DWORD TaskIndex = 0;
            Guard.Handle = SetMmThread(L"Games", &TaskIndex);
            Ok = Guard.Handle != nullptr;
        }
        return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) != FALSE || Ok;
    }

    ScopedHighResTimer::ScopedHighResTimer() noexcept
    {
        using TimePeriodFn = UINT(WINAPI*)(UINT);
        static const auto BeginPeriod = []() -> TimePeriodFn
        {
            if (const auto Module = LoadLibraryW(L"winmm.dll"))
            {
                return reinterpret_cast<TimePeriodFn>(GetProcAddress(Module, "timeBeginPeriod"));
            }
            return nullptr;
        }();
        if (BeginPeriod && BeginPeriod(1) == 0)
        {
            Active_ = true;
        }
    }

    ScopedHighResTimer::~ScopedHighResTimer() noexcept
    {
        if (!Active_)
        {
            return;
        }
        using TimePeriodFn = UINT(WINAPI*)(UINT);
        static const auto EndPeriod = []() -> TimePeriodFn
        {
            if (const auto Module = LoadLibraryW(L"winmm.dll"))
            {
                return reinterpret_cast<TimePeriodFn>(GetProcAddress(Module, "timeEndPeriod"));
            }
            return nullptr;
        }();
        if (EndPeriod)
        {
            EndPeriod(1);
        }
    }
#endif
} // namespace lr::media
