#include "DirectLanState.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace lr::media
{
    namespace
    {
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

    DirectLanTransport::TransportState::TransportState(IPv4 LocalIp, std::uint16_t Port,
        const SessionKey& Key, bool SenderDirection)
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

        // 8 MiB 内核收发缓冲防止 4K240 / 8K120 突发丢包，同时设置低延迟 DSCP AF41 标记。
        const int BufferBytes = 8 * 1024 * 1024;
        setsockopt(Socket_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&BufferBytes),
            sizeof(BufferBytes));
        setsockopt(Socket_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&BufferBytes),
            sizeof(BufferBytes));
        // 视频流标记 DSCP AF41 (0x88 / WMM AC_VI)，将最高优先级 DSCP EF (0xB8 / WMM AC_VO) 专留给 32B 鼠标输入快通道。
        const int DscpVideo = 0x88;
        setsockopt(Socket_, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&DscpVideo),
            sizeof(DscpVideo));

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
            const DWORD MaxCoalesced = static_cast<DWORD>(detail::MaxUroBufferBytes);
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
                EVP_CIPHER_CTX_ctrl(EncryptCtx_.get(), EVP_CTRL_GCM_SET_IVLEN,
                    static_cast<int>(detail::AeadNonceSize), nullptr) != 1 ||
                EVP_DecryptInit_ex(DecryptCtx_.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
                EVP_CIPHER_CTX_ctrl(DecryptCtx_.get(), EVP_CTRL_GCM_SET_IVLEN,
                    static_cast<int>(detail::AeadNonceSize), nullptr) != 1)
            {
                throw std::runtime_error("cannot initialize AES-256-GCM context");
            }
            ApplyKey(Key, SenderDirection);
            BatchTxSlab_.reserve(detail::MaxUsoSegments * 1440);
            BatchRxSlab_.resize(detail::MaxUroBufferBytes);
            FrameCipherSlab_.reserve(64 * 1024);
            FramePlainSlab_.reserve(64 * 1024);
        }
        catch (...)
        {
#ifdef _WIN32
            if (ReadEvent_ != WSA_INVALID_EVENT)
            {
                WSACloseEvent(ReadEvent_);
                ReadEvent_ = WSA_INVALID_EVENT;
            }
            if (Socket_ != INVALID_SOCKET)
            {
                closesocket(Socket_);
                Socket_ = INVALID_SOCKET;
            }
#endif
            throw;
        }
    }

    auto DirectLanTransport::TransportState::ApplyKey(const SessionKey& Key, bool SenderDirection)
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

    DirectLanTransport::TransportState::~TransportState()
    {
#ifdef _WIN32
        if (ReadEvent_ != WSA_INVALID_EVENT)
        {
            if (Socket_ != INVALID_SOCKET)
            {
                WSAEventSelect(Socket_, nullptr, 0);
            }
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

    auto DirectLanTransport::TransportState::EncryptWholeFrame(
        std::span<const std::uint8_t> Plaintext) noexcept
        -> std::span<const std::uint8_t>
    {
        if (Plaintext.empty())
        {
            return {};
        }
        const std::size_t Needed = Plaintext.size() + detail::DirectLanOverheadSize;
        if (FrameCipherSlab_.size() < Needed)
        {
            FrameCipherSlab_.resize(Needed);
        }
        const auto Counter = ++SendCounter_;
        const auto Nonce = detail::BuildAeadNonce(SendPrefix_, Counter);
        lr::detail::WriteBe64(FrameCipherSlab_.data(), Counter);

        int OutLen = 0;
        int FinalLen = 0;
        if (EVP_EncryptInit_ex(EncryptCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
            EVP_EncryptUpdate(EncryptCtx_.get(), FrameCipherSlab_.data() + 8, &OutLen, Plaintext.data(),
                static_cast<int>(Plaintext.size())) != 1 ||
            EVP_EncryptFinal_ex(EncryptCtx_.get(), FrameCipherSlab_.data() + 8 + OutLen, &FinalLen) != 1 ||
            EVP_CIPHER_CTX_ctrl(EncryptCtx_.get(), EVP_CTRL_GCM_GET_TAG,
                static_cast<int>(detail::AeadTagSize),
                FrameCipherSlab_.data() + 8 + OutLen + FinalLen) != 1)
        {
            return {};
        }
        return std::span<const std::uint8_t>(FrameCipherSlab_.data(),
            8u + static_cast<std::size_t>(OutLen + FinalLen) + detail::AeadTagSize);
    }

    auto DirectLanTransport::TransportState::StampFastShard(std::span<const std::uint8_t> Shard,
        std::uint8_t* OutBuf) const noexcept
        -> std::size_t
    {
        OutBuf[0] = detail::WireFrameShardTag;
        std::memcpy(OutBuf + 1, Shard.data(), Shard.size());
        const auto Mac = SipHash13(MacKey0_, MacKey1_,
            std::span<const std::uint8_t>(OutBuf, 1 + Shard.size()));
        lr::detail::WriteBe64(OutBuf + 1 + Shard.size(), Mac);
        return 1u + Shard.size() + detail::DirectLanSipMacSize;
    }

    auto DirectLanTransport::TransportState::EncryptInto(std::span<const std::uint8_t> Plaintext,
        std::uint8_t* OutBuf) noexcept
        -> std::size_t
    {
        if (Plaintext.empty() ||
            Plaintext.size() + 1u + detail::DirectLanOverheadSize > detail::DirectLanMaxDatagramSize)
        {
            return 0;
        }
        OutBuf[0] = detail::WireSingleAeadTag;
        const auto Counter = ++SendCounter_;
        const auto Nonce = detail::BuildAeadNonce(SendPrefix_, Counter);
        lr::detail::WriteBe64(OutBuf + 1, Counter);

        int OutLen = 0;
        int FinalLen = 0;
        if (EVP_EncryptInit_ex(EncryptCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
            EVP_EncryptUpdate(EncryptCtx_.get(), OutBuf + 9, &OutLen, Plaintext.data(),
                static_cast<int>(Plaintext.size())) != 1 ||
            EVP_EncryptFinal_ex(EncryptCtx_.get(), OutBuf + 9 + OutLen, &FinalLen) != 1 ||
            EVP_CIPHER_CTX_ctrl(EncryptCtx_.get(), EVP_CTRL_GCM_GET_TAG,
                static_cast<int>(detail::AeadTagSize), OutBuf + 9 + OutLen + FinalLen) != 1)
        {
            return 0;
        }
        return 9u + static_cast<std::size_t>(OutLen + FinalLen) + detail::AeadTagSize;
    }

    auto DirectLanTransport::TransportState::SendEncrypted(std::span<const std::uint8_t> Plaintext)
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

    auto DirectLanTransport::TransportState::SendEncryptedBatch(std::size_t SegmentCount,
        std::size_t SegmentBytes)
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
                std::min({detail::MaxUsoSegments, MaxSegsFor64K, SegmentCount - OffsetSeg});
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
                    const std::size_t DoneSegs =
                        std::min(ChunkSegs, static_cast<std::size_t>(SentBytes) / SegmentBytes);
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
                   static_cast<int>(State_->BatchRxSlab_.size()), 0,
                   reinterpret_cast<sockaddr*>(&Discard), &DiscardLen) > 0)
        {
        }
#endif
        SetPeer(Peer);
        State_->ApplyKey(Key, SenderDirection);
        State_->Reassembler_.Reset();
        State_->PointerTracker_.Reset();
        for (auto& Slot : State_->SendNackRing_)
        {
            Slot.Valid = false;
        }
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
        const auto Count = State_->Fragmenter_.Fragment(WireFrameId, EncryptedFrame, Keyframe,
            TimestampUs, FecPercent, MaxShard, SliceFlags);
        if (Count == 0)
        {
            return 0;
        }
        const std::size_t PlainBytes = State_->Fragmenter_.PacketSize();
        const std::size_t WireBytes = 1u + PlainBytes + detail::DirectLanSipMacSize;
        if (WireBytes > detail::DirectLanMaxDatagramSize)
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
        // 缓存预封装分片至 8 帧定长环，供突发丢包超出 RS-FEC 时 <20µs 选择性 NACK 补发（稳态 0 次堆分配）。
        if (TotalBatchBytes <= 96u * 1024u)
        {
            auto& Cache = State_->SendNackRing_[State_->SendNackCursor_];
            State_->SendNackCursor_ = (State_->SendNackCursor_ + 1u) % State_->SendNackRing_.size();
            if (Cache.WireSlab.size() < TotalBatchBytes)
            {
                Cache.WireSlab.resize(TotalBatchBytes);
            }
            std::memcpy(Cache.WireSlab.data(), State_->BatchTxSlab_.data(), TotalBatchBytes);
            Cache.FrameId = WireFrameId;
            Cache.Count = Count;
            Cache.WireBytes = WireBytes;
            Cache.Valid = true;
        }
        return State_->SendEncryptedBatch(Count, WireBytes);
    }

    auto DirectLanTransport::TransportState::RetransmitNack(
        std::uint32_t FrameId, std::uint64_t MissingMask)
        -> void
    {
#ifdef _WIN32
        if (!HasPeer_ || MissingMask == 0 || Socket_ == INVALID_SOCKET)
        {
            return;
        }
        for (const auto& Slot : SendNackRing_)
        {
            if (!Slot.Valid || Slot.FrameId != FrameId || Slot.WireBytes == 0)
            {
                continue;
            }
            const std::size_t Limit = std::min<std::size_t>(Slot.Count, 64u);
            std::size_t SentBurst = 0;
            for (std::size_t I = 0; I < Limit && SentBurst < 16u; ++I)
            {
                if ((MissingMask & (std::uint64_t{1} << I)) == 0)
                {
                    continue;
                }
                const auto* Ptr = Slot.WireSlab.data() + I * Slot.WireBytes;
                const int Sent = sendto(Socket_, reinterpret_cast<const char*>(Ptr),
                    static_cast<int>(Slot.WireBytes), 0,
                    reinterpret_cast<const sockaddr*>(&PeerAddr_), sizeof(PeerAddr_));
                if (Sent == static_cast<int>(Slot.WireBytes))
                {
                    ++SentBurst;
                    ++Stats_.PacketsSent;
                    BytesSent_ += Slot.WireBytes;
                }
            }
            return;
        }
#else
        (void)FrameId;
        (void)MissingMask;
#endif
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

    auto DirectLanTransport::ConfigureAdaptation(StreamProfile Profile, unsigned MinKbps,
        unsigned MaxKbps, unsigned InitialKbps)
        -> void
    {
        State_->CurrentProfile_ = Profile;
        State_->Adaptation_ = NetworkAdaptationController(MinKbps, MaxKbps, InitialKbps, Profile);
    }

    auto DirectLanTransport::UpdateNetworkTelemetry(const NetworkTelemetry& Telemetry,
        Clock::time_point Now)
        -> ProfileTuning
    {
        State_->CurrentRoute_ = Telemetry.Route;
        State_->CurrentTuning_ = State_->Adaptation_.Update(Telemetry, Now);
        return State_->CurrentTuning_;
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
        for (auto& Slot : State_->SendNackRing_)
        {
            Slot.Valid = false;
            Slot.WireSlab.clear();
            Slot.WireSlab.shrink_to_fit();
        }
    }

    auto DirectLanTransport::SendPendingNacks(std::uint64_t MinAgeUs)
        -> std::size_t
    {
        const auto NowUs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch())
                .count());
        const auto ThresholdUs = MinAgeUs != 0
            ? MinAgeUs
            : std::clamp<std::uint64_t>(State_->LastRttMs_ > 0.0
                      ? static_cast<std::uint64_t>(State_->LastRttMs_ * 1500.0 + 2500.0)
                      : 4500ull,
                  3500ull, 18000ull);
        State_->Reassembler_.CollectNackRequests(NowUs, ThresholdUs, State_->NackScratch_);
        std::size_t SentCount = 0;
        for (const auto& Req : State_->NackScratch_)
        {
            std::array<std::uint8_t, 16> Packet{};
            Packet[0] = 'L';
            Packet[1] = 'R';
            Packet[2] = static_cast<std::uint8_t>(DirectPacketKind::Nack);
            Packet[3] = 0;
            lr::detail::WriteBe32(Packet.data() + 4, Req.FrameId);
            lr::detail::WriteBe64(Packet.data() + 8, Req.MissingMask);
            if (State_->SendEncrypted(Packet))
            {
                ++SentCount;
            }
        }
        return SentCount;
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
        lr::detail::WriteBe64(Packet.data() + 4, TimestampUs);
        return State_->SendEncrypted(Packet);
    }

    auto DirectLanTransport::SendFeedback(const FeedbackReport& Report)
        -> bool
    {
        std::array<std::uint8_t, 16> Packet{};
        Packet[0] = 'L';
        Packet[1] = 'R';
        Packet[2] = static_cast<std::uint8_t>(DirectPacketKind::Feedback);
        Packet[3] = 0;
        lr::detail::WriteBe32(Packet.data() + 4, Report.RttUs);
        lr::detail::WriteBe32(Packet.data() + 8, Report.DeltaDropped);
        lr::detail::WriteBe32(Packet.data() + 12, Report.RxKbps);
        return State_->SendEncrypted(Packet);
    }

    auto DirectLanTransport::ConsumeFeedback() noexcept
        -> std::optional<FeedbackReport>
    {
        return std::exchange(State_->PendingFeedback_, std::nullopt);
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
} // namespace lr::media
