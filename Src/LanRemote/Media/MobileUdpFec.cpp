#include "MobileDirectState.hpp"
#include <LanRemote/Core/AsyncRuntime.hpp>
#include <LanRemote/Core/DirectTransport.hpp>
#include <LanRemote/Core/Fec.hpp>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/use_awaitable.hpp>

#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <array>
#include <cstring>

namespace lr::media
{
    auto MobileDirectHost::Impl::InitUdpEngine()
        -> void
    {
        namespace asio = boost::asio;
        using asio::ip::udp;
        auto& Io = lr::AsyncRuntime::Shared().IoContext();
        UdpStrand_.emplace(asio::make_strand(Io));
        UdpComputeStrand_.emplace(asio::make_strand(lr::AsyncRuntime::Shared().ComputePool()));
        UdpSocket_ = std::make_shared<udp::socket>(Io);
        boost::system::error_code Ec;
        UdpSocket_->open(udp::v4(), Ec);
        if (Ec)
        {
            return;
        }
        const auto BindIp = Options_.Local.Value == 0
            ? asio::ip::address_v4::any()
            : asio::ip::address_v4(Options_.Local.Value);
        UdpSocket_->bind(udp::endpoint(BindIp, Port_), Ec);
        if (Ec)
        {
            UdpSocket_->bind(udp::endpoint(BindIp, 0), Ec);
        }
        if (Ec)
        {
            UdpSocket_->bind(udp::endpoint(asio::ip::address_v4::any(), 0), Ec);
        }
        if (Ec)
        {
            UdpSocket_.reset();
            return;
        }
        UdpSocket_->set_option(asio::socket_base::send_buffer_size(2 * 1024 * 1024), Ec);
        UdpSocket_->set_option(asio::socket_base::receive_buffer_size(512 * 1024), Ec);
        const int Tos = 0xB8;
        (void)::setsockopt(UdpSocket_->native_handle(), IPPROTO_IP, IP_TOS,
            reinterpret_cast<const char*>(&Tos), sizeof(Tos));
        UdpPort_ = UdpSocket_->local_endpoint().port();

        UdpEncCtx_.reset(EVP_CIPHER_CTX_new());
        if (UdpEncCtx_)
        {
            (void)InitAesGcmKey(UdpEncCtx_.get(), true);
        }

        UdpAliveToken_ = std::make_shared<std::atomic_bool>(true);
        auto Self = shared_from_this();
        auto Sock = UdpSocket_;
        auto Alive = UdpAliveToken_;
        asio::co_spawn(*UdpStrand_,
            [Self, Sock, Alive]() -> asio::awaitable<void>
            {
                co_await Self->RunUdpRecvLoop(Sock, Alive);
            },
            asio::detached);
    }

    auto MobileDirectHost::Impl::CloseUdpEngine()
        -> void
    {
        if (UdpAliveToken_)
        {
            UdpAliveToken_->store(false, std::memory_order_release);
        }
        UdpClientActive_.store(false, std::memory_order_release);
        if (UdpSocket_ && UdpStrand_)
        {
            auto Sock = UdpSocket_;
            boost::asio::post(*UdpStrand_,
                [Sock]()
                {
                    boost::system::error_code Ec;
                    Sock->close(Ec);
                });
        }
    }

    auto MobileDirectHost::Impl::AuthenticateUdpPacket(
        std::span<const std::uint8_t> Data) const noexcept
        -> bool
    {
        if (Data.size() < 12 || Data[0] != 'L' || Data[1] != 'U')
        {
            return false;
        }
        const std::size_t BodyLen = Data.size() - 8;
        const std::uint64_t Expected = lr::SipHash13(SipKey0_, SipKey1_, Data.subspan(0, BodyLen));
        const std::uint64_t Actual = lr::detail::ReadBe64(Data.data() + BodyLen);
        return Expected == Actual;
    }

    auto MobileDirectHost::Impl::RunUdpRecvLoop(std::shared_ptr<boost::asio::ip::udp::socket> Sock,
        std::shared_ptr<std::atomic_bool> Alive)
        -> boost::asio::awaitable<void>
    {
        namespace asio = boost::asio;
        using asio::ip::udp;
        std::array<std::uint8_t, 2048> Buf{};
        udp::endpoint Sender;
        while (Alive->load(std::memory_order_acquire) && !Stopping_.load(std::memory_order_acquire))
        {
            auto [Ec, Bytes] = co_await Sock->async_receive_from(asio::buffer(Buf), Sender,
                asio::as_tuple(asio::use_awaitable));
            if (Ec)
            {
                if (!Alive->load(std::memory_order_acquire) || Ec == asio::error::operation_aborted)
                {
                    break;
                }
                continue;
            }
            const auto Span = std::span<const std::uint8_t>(Buf.data(), Bytes);
            if (!AuthenticateUdpPacket(Span))
            {
                continue;
            }
            const std::uint8_t Kind = Span[2];
            const auto Payload = Span.subspan(4, Span.size() - 12);

            if (Kind == detail::UdpKindClientHello)
            {
                {
                    std::scoped_lock Guard(UdpPeerMutex_);
                    UdpPeerEndpoint_ = Sender;
                }
                // 首次从 TCP 切入 UDP 时先置位 UdpNeedFirstKey_ 再激活 UDP，确保 UDP 首帧必为完整 IDR，
                // 彻底杜绝首帧前的孤立 P 帧抢跑导致解码器花屏。
                if (!UdpClientActive_.load(std::memory_order_acquire))
                {
                    UdpNeedFirstKey_.store(true, std::memory_order_release);
                    UdpClientActive_.store(true, std::memory_order_release);
                }
                UdpForceKeyPending_.store(true, std::memory_order_release);
                // 回发 Pong 确认 UDP+FEC 通道握手成功
                SendUdpControlOrAudio(detail::UdpKindPong, Payload);
            }
            else if (Kind == detail::UdpKindClientInput && Payload.size() == InputPacket{}.size())
            {
                if (const auto Event = DecodeInput(Payload))
                {
                    if (Options_.OnInput)
                    {
                        Options_.OnInput(*Event);
                    }
                }
            }
            else if (Kind == detail::UdpKindClientReliableInput &&
                Payload.size() == 4u + InputPacket{}.size())
            {
                const std::uint32_t Seq = lr::detail::ReadBe32(Payload.data());
                // 立即回送 4B Seq ACK，即便重复到达也要确认以终止客户端重传。
                SendUdpControlOrAudio(detail::UdpKindInputAck, Payload.first(4));
                bool IsFresh = false;
                if (!UdpReliableInit_)
                {
                    UdpReliableInit_ = true;
                    UdpReliableHighestSeq_ = Seq;
                    UdpReliableMask_ = 1ull;
                    IsFresh = true;
                }
                else
                {
                    const std::uint32_t Forward = Seq - UdpReliableHighestSeq_;
                    if (Forward != 0 && Forward < 0x80000000u)
                    {
                        UdpReliableMask_ =
                            Forward >= 64u ? 1ull : ((UdpReliableMask_ << Forward) | 1ull);
                        UdpReliableHighestSeq_ = Seq;
                        IsFresh = true;
                    }
                    else if (Forward != 0)
                    {
                        const std::uint32_t Back = UdpReliableHighestSeq_ - Seq;
                        if (Back < 64u && (UdpReliableMask_ & (1ull << Back)) == 0)
                        {
                            UdpReliableMask_ |= (1ull << Back);
                            IsFresh = true;
                        }
                    }
                }
                if (IsFresh)
                {
                    if (const auto Event = DecodeInput(Payload.subspan(4, InputPacket{}.size())))
                    {
                        if (Options_.OnInput)
                        {
                            Options_.OnInput(*Event);
                        }
                    }
                }
            }
            else if (Kind == detail::UdpKindClientPing && Payload.size() == 8)
            {
                SendUdpControlOrAudio(detail::UdpKindPong, Payload);
            }
            else if (Kind == detail::UdpKindClientKeyframe)
            {
                UdpForceKeyPending_.store(true, std::memory_order_release);
            }
            else if (Kind == detail::UdpKindClientVoice && !Payload.empty())
            {
                if (Options_.OnVoiceFrame)
                {
                    Options_.OnVoiceFrame(Payload);
                }
            }
            else if (Kind == detail::UdpKindClientNack && Payload.size() >= 12)
            {
                const std::uint32_t FrameId = lr::detail::ReadBe32(Payload.data());
                const std::uint64_t MissingMask = lr::detail::ReadBe64(Payload.data() + 4);
                const std::uint8_t SliceIdx = Payload.size() >= 13 ? Payload[12] : 0u;
                RetransmitNackShards(FrameId, SliceIdx, MissingMask);
            }
            else if (Kind == detail::UdpKindClientFeedback && Payload.size() >= 10)
            {
                // [RttUs(4) + LossPermille(2) + RxKbps(4)] -> 自适应 RS-FEC 冗余度与防抖动态码率控制
                const std::uint32_t RttUs = lr::detail::ReadBe32(Payload.data());
                const std::uint16_t LossPermille = lr::detail::ReadBe16(Payload.data() + 4);
                const std::uint32_t RxKbps = lr::detail::ReadBe32(Payload.data() + 6);
                const unsigned TargetFec = LossPermille == 0
                    ? 8u
                    : std::clamp<unsigned>(12u + (LossPermille / 6u), 14u, 45u);
                AdaptiveFecPercent_.store(TargetFec, std::memory_order_relaxed);
                const unsigned Cur = CurrentBitrateKbps_.load(std::memory_order_relaxed);
                const unsigned Target = TargetBitrateKbps_.load(std::memory_order_relaxed);
                if (FullBitrate_.load(std::memory_order_acquire))
                {
                    if (Cur < Target)
                    {
                        UdpPendingBitrateKbps_.store(Target, std::memory_order_release);
                    }
                    continue;
                }
                // 避免低流量偶发无线丢包将码率误杀至 6Mbps 导致拖拽瞬间糊屏：
                // 仅在 RTT 真实膨胀（>25ms）或高吞吐持续丢包（>=3% 且 >=25Mbps）时温和降码率，并保留 20Mbps 局域网软底线。
                if (RttUs > 25000u || (LossPermille >= 30u && RxKbps >= 25000u))
                {
                    const unsigned Floor =
                        RttUs > 25000u ? std::min(8000u, Target) : std::min(20000u, Target);
                    const unsigned Next = std::max(Floor, (Cur * 85u) / 100u);
                    if (Next < Cur)
                    {
                        UdpPendingBitrateKbps_.store(Next, std::memory_order_release);
                    }
                }
                else if (LossPermille == 0 && RttUs < 10000u && Cur < Target)
                {
                    const unsigned Next = std::min(Target, Cur + std::max(3000u, Cur / 8u));
                    UdpPendingBitrateKbps_.store(Next, std::memory_order_release);
                }
            }
        }
    }

    auto MobileDirectHost::Impl::RetransmitNackShards(std::uint32_t FrameId,
        std::uint8_t SliceIdx, std::uint64_t MissingMask)
        -> void
    {
        if (!UdpSocket_ || !UdpStrand_ || !UdpClientActive_.load(std::memory_order_acquire))
        {
            return;
        }
        boost::asio::ip::udp::endpoint Peer;
        {
            std::scoped_lock Guard(UdpPeerMutex_);
            Peer = UdpPeerEndpoint_;
        }
        std::shared_ptr<const std::vector<std::vector<std::uint8_t>>> CachedShards;
        {
            std::scoped_lock Guard(UdpNackMutex_);
            for (const auto& Entry : UdpNackRing_)
            {
                if (Entry.FrameId == FrameId && Entry.SliceIdx == SliceIdx)
                {
                    CachedShards = Entry.Shards;
                    break;
                }
            }
        }
        if (!CachedShards || CachedShards->empty())
        {
            return;
        }
        auto Sock = UdpSocket_;
        auto Alive = UdpAliveToken_;
        boost::asio::post(*UdpStrand_,
            [Sock, Alive, Peer, CachedShards, MissingMask]()
            {
                if (!Alive->load(std::memory_order_acquire) || !Sock->is_open())
                {
                    return;
                }
                boost::system::error_code Ec;
                const std::size_t Count = std::min<std::size_t>(CachedShards->size(), 64u);
                for (std::size_t I = 0; I < Count; ++I)
                {
                    if ((MissingMask & (1ull << I)) != 0)
                    {
                        Sock->send_to(boost::asio::buffer((*CachedShards)[I]), Peer, 0, Ec);
                    }
                }
            });
    }

    auto MobileDirectHost::Impl::SendUdpControlOrAudio(std::uint8_t Kind,
        std::span<const std::uint8_t> Payload)
        -> void
    {
        if (!UdpSocket_ || !UdpStrand_ || !UdpClientActive_.load(std::memory_order_acquire))
        {
            return;
        }
        boost::asio::ip::udp::endpoint Peer;
        {
            std::scoped_lock Guard(UdpPeerMutex_);
            Peer = UdpPeerEndpoint_;
        }
        auto Packet = std::make_shared<std::vector<std::uint8_t>>(4 + Payload.size() + 8);
        (*Packet)[0] = 'L';
        (*Packet)[1] = 'U';
        (*Packet)[2] = Kind;
        (*Packet)[3] = 0;
        if (!Payload.empty())
        {
            std::copy(Payload.begin(), Payload.end(), Packet->begin() + 4);
        }
        const std::uint64_t Mac = lr::SipHash13(SipKey0_, SipKey1_,
            std::span<const std::uint8_t>(Packet->data(), 4 + Payload.size()));
        lr::detail::WriteBe64(Packet->data() + 4 + Payload.size(), Mac);
        auto Sock = UdpSocket_;
        auto Alive = UdpAliveToken_;
        boost::asio::post(*UdpStrand_,
            [Sock, Alive, Peer, Packet]()
            {
                if (!Alive->load(std::memory_order_acquire) || !Sock->is_open())
                {
                    return;
                }
                boost::system::error_code Ec;
                Sock->send_to(boost::asio::buffer(*Packet), Peer, 0, Ec);
            });
    }

    auto MobileDirectHost::Impl::DispatchUdpVideoFrame(std::uint32_t FrameId,
        std::span<const std::uint8_t> Header, std::span<const std::uint8_t> Payload, bool IsKey,
        std::uint32_t TsUs32)
        -> bool
    {
        if (!UdpSocket_ || !UdpStrand_ || !UdpComputeStrand_ || !UdpEncCtx_ ||
            !UdpClientActive_.load(std::memory_order_acquire))
        {
            return false;
        }
        const std::size_t PlainLen = Header.size() + Payload.size();
        const std::size_t CipherLen = detail::AeadNonceSize + PlainLen + detail::AeadTagSize;
        if (CipherLen > detail::MaxUdpFrameSlices * detail::UdpMaxSliceBytes)
        {
            return false;
        }
        // 1) 在视频热路径单次整帧 AES-256-GCM 加密（输出 [Nonce(12) + Ciphertext + Tag(16)]）
        auto CipherFrame = std::make_shared<std::vector<std::uint8_t>>(CipherLen);
        const auto Nonce = detail::BuildAeadNonce(detail::MobileHostToClientDir, ++UdpCryptoCounter_);
        std::copy(Nonce.begin(), Nonce.end(), CipherFrame->begin());
        int Out1 = 0;
        int Out2 = 0;
        int FinalLen = 0;
        if (EVP_EncryptInit_ex(UdpEncCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
            EVP_EncryptUpdate(UdpEncCtx_.get(), CipherFrame->data() + detail::AeadNonceSize, &Out1,
                Header.data(), static_cast<int>(Header.size())) != 1 ||
            EVP_EncryptUpdate(UdpEncCtx_.get(), CipherFrame->data() + detail::AeadNonceSize + Out1,
                &Out2, Payload.data(), static_cast<int>(Payload.size())) != 1 ||
            EVP_EncryptFinal_ex(UdpEncCtx_.get(),
                CipherFrame->data() + detail::AeadNonceSize + Out1 + Out2, &FinalLen) != 1 ||
            EVP_CIPHER_CTX_ctrl(UdpEncCtx_.get(), EVP_CTRL_GCM_GET_TAG,
                static_cast<int>(detail::AeadTagSize),
                CipherFrame->data() + detail::AeadNonceSize + Out1 + Out2 + FinalLen) != 1)
        {
            return false;
        }
        BytesSent_.fetch_add(CipherFrame->size(), std::memory_order_relaxed);

        boost::asio::ip::udp::endpoint Peer;
        {
            std::scoped_lock Guard(UdpPeerMutex_);
            Peer = UdpPeerEndpoint_;
        }
        const unsigned FecPct = IsKey
            ? std::max(20u, AdaptiveFecPercent_.load(std::memory_order_relaxed))
            : AdaptiveFecPercent_.load(std::memory_order_relaxed);
        auto Sock = UdpSocket_;
        auto Alive = UdpAliveToken_;
        auto Strand = *UdpStrand_;
        const std::uint64_t K0 = SipKey0_;
        const std::uint64_t K1 = SipKey1_;

        // 2) 卸载到有序 ComputeStrand 执行 AVX2 GF(2^8) Reed-Solomon FEC 分片计算（严禁阻塞采集/网络线程，且保帧序）
        auto Self = shared_from_this();
        boost::asio::post(*UdpComputeStrand_,
            [Self, Sock, Alive, Strand, Peer, CipherFrame, FrameId, IsKey, TsUs32, FecPct, K0, K1]()
            {
                if (!Alive->load(std::memory_order_acquire) ||
                    Self->Stopping_.load(std::memory_order_acquire))
                {
                    return;
                }
                const std::size_t TotalLen = CipherFrame->size();
                const std::size_t SliceCount = std::clamp<std::size_t>(
                    (TotalLen + detail::UdpMaxSliceBytes - 1u) / detail::UdpMaxSliceBytes, 1u,
                    detail::MaxUdpFrameSlices);
                for (std::size_t SliceIdx = 0; SliceIdx < SliceCount; ++SliceIdx)
                {
                    const std::size_t SliceBegin = (TotalLen * SliceIdx) / SliceCount;
                    const std::size_t SliceEnd = (TotalLen * (SliceIdx + 1u)) / SliceCount;
                    const std::size_t SliceLen = SliceEnd - SliceBegin;
                    if (SliceLen == 0)
                    {
                        continue;
                    }
                    const std::size_t DataShards = std::clamp<std::size_t>(
                        (SliceLen + detail::UdpMaxShardPayload - 1u) / detail::UdpMaxShardPayload, 1u,
                        lr::ReedSolomonFec::MaxDataShards);
                    const std::size_t ShardSize = (SliceLen + DataShards - 1u) / DataShards;
                    const std::size_t ParityShards = std::clamp<std::size_t>(
                        (DataShards * FecPct + 99u) / 100u, 1u, lr::ReedSolomonFec::MaxParityShards);
                    const std::uint8_t SliceInfo = SliceCount > 1u
                        ? static_cast<std::uint8_t>((SliceCount << 4) | (SliceIdx & 0x0Fu))
                        : 0u;

                    const std::size_t TotalShards = DataShards + ParityShards;
                    auto Shards = std::make_shared<std::vector<std::vector<std::uint8_t>>>();
                    Shards->resize(TotalShards);
                    std::vector<std::span<const std::uint8_t>> DataViews;
                    std::vector<std::span<std::uint8_t>> ParityViews;
                    DataViews.reserve(DataShards);
                    ParityViews.reserve(ParityShards);

                    for (std::size_t I = 0; I < TotalShards; ++I)
                    {
                        auto& Pkt = (*Shards)[I];
                        Pkt.assign(detail::UdpShardHeaderSize + ShardSize, 0);
                        Pkt[0] = 'L';
                        Pkt[1] = 'U';
                        Pkt[2] = detail::UdpKindVideoShard;
                        Pkt[3] = static_cast<std::uint8_t>(
                            (IsKey ? 1u : 0u) | (I >= DataShards ? 2u : 0u));
                        lr::detail::WriteBe32(Pkt.data() + 4, FrameId);
                        Pkt[8] = static_cast<std::uint8_t>(I);
                        Pkt[9] = static_cast<std::uint8_t>(DataShards);
                        Pkt[10] = static_cast<std::uint8_t>(ParityShards);
                        Pkt[11] = SliceInfo;
                        lr::detail::WriteBe32(Pkt.data() + 12, static_cast<std::uint32_t>(SliceLen));
                        lr::detail::WriteBe32(Pkt.data() + 16, TsUs32);
                        if (I < DataShards)
                        {
                            const std::size_t Offset = I * ShardSize;
                            if (Offset < SliceLen)
                            {
                                const std::size_t CopyLen = std::min(ShardSize, SliceLen - Offset);
                                std::memcpy(Pkt.data() + detail::UdpShardHeaderSize,
                                    CipherFrame->data() + SliceBegin + Offset, CopyLen);
                            }
                            DataViews.emplace_back(
                                Pkt.data() + detail::UdpShardHeaderSize, ShardSize);
                        }
                        else
                        {
                            ParityViews.emplace_back(
                                Pkt.data() + detail::UdpShardHeaderSize, ShardSize);
                        }
                    }

                    const auto& Fec = lr::ReedSolomonFec::Cached(DataShards, ParityShards);
                    (void)Fec.Encode(DataViews, ParityViews);

                    // 为每个分片写入 64 位 SipHash-1-3 认证标签（覆盖头部前 20B + 分片载荷）
                    for (std::size_t I = 0; I < TotalShards; ++I)
                    {
                        auto& Pkt = (*Shards)[I];
                        std::uint64_t Mac =
                            lr::SipHash13(K0, K1, std::span<const std::uint8_t>(Pkt.data(), 20));
                        Mac ^= lr::SipHash13(K0 ^ 0x9E3779B97F4A7C15ull, K1,
                            std::span<const std::uint8_t>(
                                Pkt.data() + detail::UdpShardHeaderSize, ShardSize));
                        lr::detail::WriteBe64(Pkt.data() + 20, Mac);
                    }

                    // 零拷贝共享存入 NACK 环形缓存供丢包选择性补发
                    std::shared_ptr<const std::vector<std::vector<std::uint8_t>>> ConstShards = Shards;
                    {
                        std::scoped_lock Guard(Self->UdpNackMutex_);
                        if (Self->UdpNackRing_.size() >= detail::UdpNackHistoryFrames)
                        {
                            Self->UdpNackRing_.erase(Self->UdpNackRing_.begin());
                        }
                        Self->UdpNackRing_.push_back(UdpFrameCacheEntry{
                            FrameId, static_cast<std::uint8_t>(SliceIdx), ConstShards});
                    }

                    // 3) 投递回 Boost.Asio 网络 strand 有序非阻塞发送；超大多切片关键帧施加轻微微平滑，避免突发撑爆 Wi-Fi AP 队列
                    const bool PaceMultiSlice = SliceCount >= 3u && SliceIdx > 0u;
                    boost::asio::post(Strand,
                        [Sock, Alive, Peer, ConstShards, PaceMultiSlice]()
                        {
                            if (!Alive->load(std::memory_order_acquire) || !Sock->is_open())
                            {
                                return;
                            }
                            if (PaceMultiSlice)
                            {
                                const auto TargetTime =
                                    std::chrono::steady_clock::now() + std::chrono::microseconds(200);
                                while (std::chrono::steady_clock::now() < TargetTime)
                                {
                                    std::this_thread::yield();
                                }
                            }
                            boost::system::error_code Ec;
                            for (const auto& Pkt : *ConstShards)
                            {
                                Sock->send_to(boost::asio::buffer(Pkt), Peer, 0, Ec);
                            }
                        });
                }
            });
        return true;
    }
} // namespace lr::media
