#include "DirectLanState.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>

namespace lr::media
{
    auto DirectLanTransport::TransportState::DecryptWholeFrameInPlace(
        std::vector<std::uint8_t>& CipherAndTag) noexcept
        -> bool
    {
        if (CipherAndTag.size() <= detail::DirectLanOverheadSize)
        {
            ++Stats_.AuthFailures;
            return false;
        }
        const auto Counter = lr::detail::ReadBe64(CipherAndTag.data());
        const auto Nonce = detail::BuildAeadNonce(RecvPrefix_, Counter);
        const auto CipherLen = CipherAndTag.size() - detail::DirectLanOverheadSize;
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
            EVP_CIPHER_CTX_ctrl(DecryptCtx_.get(), EVP_CTRL_GCM_SET_TAG,
                static_cast<int>(detail::AeadTagSize), const_cast<std::uint8_t*>(TagPtr)) != 1 ||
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

    auto DirectLanTransport::TransportState::VerifyFastShard(std::span<const std::uint8_t> Wire) noexcept
        -> std::span<const std::uint8_t>
    {
        if (Wire.size() <= 1u + DirectShardHeaderSize + detail::DirectLanSipMacSize ||
            Wire[0] != detail::WireFrameShardTag)
        {
            ++Stats_.AuthFailures;
            return {};
        }
        const auto BodyLen = Wire.size() - detail::DirectLanSipMacSize;
        const auto Expected = SipHash13(MacKey0_, MacKey1_, Wire.first(BodyLen));
        const auto Actual = lr::detail::ReadBe64(Wire.data() + BodyLen);
        if (Expected != Actual)
        {
            ++Stats_.AuthFailures;
            return {};
        }
        ++Stats_.PacketsReceived;
        return Wire.subspan(1u, BodyLen - 1u);
    }

    auto DirectLanTransport::TransportState::DecryptPacket(std::span<const std::uint8_t> Wire,
        std::size_t& PlainLen) noexcept
        -> bool
    {
        if (Wire.size() <= 1u + detail::DirectLanOverheadSize ||
            Wire.size() > detail::DirectLanMaxDatagramSize || Wire[0] != detail::WireSingleAeadTag)
        {
            ++Stats_.AuthFailures;
            return false;
        }
        const auto Counter = lr::detail::ReadBe64(Wire.data() + 1);
        const auto Nonce = detail::BuildAeadNonce(RecvPrefix_, Counter);
        const auto CipherLen = Wire.size() - 1u - detail::DirectLanOverheadSize;
        const auto* TagPtr = Wire.data() + 9 + CipherLen;

        int OutLen = 0;
        int FinalLen = 0;
        if (EVP_DecryptInit_ex(DecryptCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
            EVP_DecryptUpdate(DecryptCtx_.get(), PlainScratch_.data(), &OutLen, Wire.data() + 9,
                static_cast<int>(CipherLen)) != 1 ||
            EVP_CIPHER_CTX_ctrl(DecryptCtx_.get(), EVP_CTRL_GCM_SET_TAG,
                static_cast<int>(detail::AeadTagSize), const_cast<std::uint8_t*>(TagPtr)) != 1 ||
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
    auto DirectLanTransport::TransportState::ProcessWireDatagram(std::span<const std::uint8_t> Wire,
        std::size_t& Processed, PacketHandler&& OnPlaintext)
        -> bool
    {
        if (Wire.empty())
        {
            return false;
        }
        if (Wire[0] == detail::WireFrameShardTag)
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
                const auto SentUs = lr::detail::ReadBe64(Plain.data() + 4);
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
                const FeedbackReport Incoming{
                    lr::detail::ReadBe32(Plain.data() + 4),
                    lr::detail::ReadBe32(Plain.data() + 8),
                    lr::detail::ReadBe32(Plain.data() + 12),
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
            if (Kind == DirectPacketKind::Nack && Plain.size() >= 16)
            {
                RetransmitNack(
                    lr::detail::ReadBe32(Plain.data() + 4), lr::detail::ReadBe64(Plain.data() + 8));
                return false;
            }
            return OnPlaintext(Plain, false);
        }
        return false;
    }

    template <class PacketHandler>
    auto DirectLanTransport::TransportState::DrainDatagrams(std::size_t MaxPackets,
        PacketHandler&& OnPlaintext)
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
                    if (StopEarly || Processed >= MaxPackets)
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
                static_cast<int>(RecvScratch_.size()), 0, reinterpret_cast<sockaddr*>(&From),
                &FromLen);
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
        (void)MaxReads;
        (void)TotalReads;
        (void)OnPlaintext;
#endif
        return Processed;
    }

    auto DirectLanTransport::PollVideoFrameInto(AssembledVideoFrame& Output, std::size_t MaxPackets)
        -> bool
    {
        bool Delivered = false;
        const auto NowUs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch())
                .count());
        State_->DrainDatagrams(MaxPackets,
            [&](std::span<const std::uint8_t> Plain, bool FrameLevelEncrypted) -> bool
            {
                if (!Delivered && static_cast<DirectPacketKind>(Plain[2]) == DirectPacketKind::VideoShard &&
                    State_->Reassembler_.PushShardInto(Plain, Output, NowUs))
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
        const auto NowUs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch())
                .count());
        State_->DrainDatagrams(MaxPackets,
            [&](std::span<const std::uint8_t> Plain, bool FrameLevelEncrypted) -> bool
            {
                const auto Kind = static_cast<DirectPacketKind>(Plain[2]);
                if (Kind == DirectPacketKind::VideoShard)
                {
                    AssembledVideoFrame Frame;
                    if (State_->Reassembler_.PushShardInto(Plain, Frame, NowUs))
                    {
                        if (!FrameLevelEncrypted || State_->DecryptWholeFrameInPlace(Frame.Payload))
                        {
                            if (Frame.SliceCount > 1)
                            {
                                Frame.FrameId >>= 2;
                            }
                            ++State_->Stats_.VideoFramesDelivered;
                            Result.VideoFrames.push_back(std::move(Frame));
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

    auto DirectLanTransport::PollControl(std::size_t MaxPackets)
        -> void
    {
        (void)State_->DrainDatagrams(MaxPackets,
            [](std::span<const std::uint8_t>, bool) -> bool { return false; });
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
        {
            return true;
        }
        return WaitReadable(std::min(TimeoutMs, 2u));
#else
        (void)WakeEvent;
        (void)TimeoutMs;
        return false;
#endif
    }
} // namespace lr::media
