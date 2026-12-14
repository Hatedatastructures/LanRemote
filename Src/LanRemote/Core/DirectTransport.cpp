#include <LanRemote/Core/DirectTransport.hpp>

#include <algorithm>
#include <cstring>

namespace lr
{
    namespace
    {
        constexpr std::uint8_t Magic0 = 'L';
        constexpr std::uint8_t Magic1 = 'R';
        constexpr std::size_t MaxCursorDim = 256;

        auto WriteU16(std::uint8_t* Dst, std::uint16_t Value) noexcept
            -> void
        {
            Dst[0] = static_cast<std::uint8_t>(Value >> 8);
            Dst[1] = static_cast<std::uint8_t>(Value & 0xFFu);
        }

        auto WriteU32(std::uint8_t* Dst, std::uint32_t Value) noexcept
            -> void
        {
            Dst[0] = static_cast<std::uint8_t>(Value >> 24);
            Dst[1] = static_cast<std::uint8_t>((Value >> 16) & 0xFFu);
            Dst[2] = static_cast<std::uint8_t>((Value >> 8) & 0xFFu);
            Dst[3] = static_cast<std::uint8_t>(Value & 0xFFu);
        }

        auto WriteU64(std::uint8_t* Dst, std::uint64_t Value) noexcept
            -> void
        {
            WriteU32(Dst, static_cast<std::uint32_t>(Value >> 32));
            WriteU32(Dst + 4, static_cast<std::uint32_t>(Value & 0xFFFFFFFFu));
        }

        auto ReadU16(const std::uint8_t* Src) noexcept
            -> std::uint16_t
        {
            return static_cast<std::uint16_t>((std::uint16_t{Src[0]} << 8) | Src[1]);
        }

        auto ReadU32(const std::uint8_t* Src) noexcept
            -> std::uint32_t
        {
            return (std::uint32_t{Src[0]} << 24) | (std::uint32_t{Src[1]} << 16) |
                (std::uint32_t{Src[2]} << 8) | std::uint32_t{Src[3]};
        }

        auto ReadU64(const std::uint8_t* Src) noexcept
            -> std::uint64_t
        {
            return (std::uint64_t{ReadU32(Src)} << 32) | ReadU32(Src + 4);
        }

        auto IsNewerU32(std::uint32_t Candidate, std::uint32_t Reference) noexcept
            -> bool
        {
            const auto Diff = Candidate - Reference;
            return Diff != 0 && Diff < 0x80000000u;
        }

        constexpr auto RotL64(std::uint64_t X, unsigned Bits) noexcept
            -> std::uint64_t
        {
            return (X << Bits) | (X >> (64u - Bits));
        }

        constexpr auto SipRound(std::uint64_t& V0, std::uint64_t& V1, std::uint64_t& V2,
            std::uint64_t& V3) noexcept
            -> void
        {
            V0 += V1;
            V1 = RotL64(V1, 13);
            V1 ^= V0;
            V0 = RotL64(V0, 32);
            V2 += V3;
            V3 = RotL64(V3, 16);
            V3 ^= V2;
            V0 += V3;
            V3 = RotL64(V3, 21);
            V3 ^= V0;
            V2 += V1;
            V1 = RotL64(V1, 17);
            V1 ^= V2;
            V2 = RotL64(V2, 32);
        }
    } // namespace

    auto SipHash13(std::uint64_t Key0, std::uint64_t Key1, std::span<const std::uint8_t> Data) noexcept
        -> std::uint64_t
    {
        std::uint64_t V0 = 0x736f6d6570736575ull ^ Key0;
        std::uint64_t V1 = 0x646f72616e646f6dull ^ Key1;
        std::uint64_t V2 = 0x6c7967656e657261ull ^ Key0;
        std::uint64_t V3 = 0x7465646279746573ull ^ Key1;

        const std::size_t Length = Data.size();
        const auto* Ptr = Data.data();
        const std::size_t Blocks = Length / 8u;
        for (std::size_t I = 0; I < Blocks; ++I)
        {
            std::uint64_t M = 0;
            std::memcpy(&M, Ptr + I * 8u, 8u);
            V3 ^= M;
            SipRound(V0, V1, V2, V3);
            V0 ^= M;
        }
        std::uint64_t Tail = static_cast<std::uint64_t>(Length & 0xFFu) << 56;
        const auto* Rem = Ptr + Blocks * 8u;
        switch (Length & 7u)
        {
        case 7:
            Tail |= std::uint64_t{Rem[6]} << 48;
            [[fallthrough]];
        case 6:
            Tail |= std::uint64_t{Rem[5]} << 40;
            [[fallthrough]];
        case 5:
            Tail |= std::uint64_t{Rem[4]} << 32;
            [[fallthrough]];
        case 4:
            Tail |= std::uint64_t{Rem[3]} << 24;
            [[fallthrough]];
        case 3:
            Tail |= std::uint64_t{Rem[2]} << 16;
            [[fallthrough]];
        case 2:
            Tail |= std::uint64_t{Rem[1]} << 8;
            [[fallthrough]];
        case 1:
            Tail |= std::uint64_t{Rem[0]};
            break;
        default:
            break;
        }
        V3 ^= Tail;
        SipRound(V0, V1, V2, V3);
        V0 ^= Tail;
        V2 ^= 0xFFu;
        SipRound(V0, V1, V2, V3);
        SipRound(V0, V1, V2, V3);
        SipRound(V0, V1, V2, V3);
        return V0 ^ V1 ^ V2 ^ V3;
    }

    auto EncodeDirectShardHeader(const DirectShardHeader& Header)
        -> std::array<std::uint8_t, DirectShardHeaderSize>
    {
        std::array<std::uint8_t, DirectShardHeaderSize> Out{};
        Out[0] = Magic0;
        Out[1] = Magic1;
        Out[2] = static_cast<std::uint8_t>(Header.Kind);
        Out[3] = Header.Flags;
        WriteU32(Out.data() + 4, Header.FrameId);
        Out[8] = Header.ShardIndex;
        Out[9] = Header.DataShards;
        Out[10] = Header.ParityShards;
        Out[11] = static_cast<std::uint8_t>((Header.FrameBytes >> 16) & 0xFFu);
        Out[12] = static_cast<std::uint8_t>((Header.FrameBytes >> 8) & 0xFFu);
        Out[13] = static_cast<std::uint8_t>(Header.FrameBytes & 0xFFu);
        WriteU32(Out.data() + 14, Header.TimestampUs);
        return Out;
    }

    auto DecodeDirectShardHeader(std::span<const std::uint8_t> Bytes)
        -> std::optional<DirectShardHeader>
    {
        if (Bytes.size() < DirectShardHeaderSize || Bytes[0] != Magic0 || Bytes[1] != Magic1)
        {
            return {};
        }
        const auto Kind = static_cast<DirectPacketKind>(Bytes[2]);
        if (Kind != DirectPacketKind::VideoShard)
        {
            return {};
        }
        DirectShardHeader Header;
        Header.Kind = Kind;
        Header.Flags = Bytes[3];
        Header.FrameId = ReadU32(Bytes.data() + 4);
        Header.ShardIndex = Bytes[8];
        Header.DataShards = Bytes[9];
        Header.ParityShards = Bytes[10];
        Header.FrameBytes = (std::uint32_t{Bytes[11]} << 16) | (std::uint32_t{Bytes[12]} << 8) |
            std::uint32_t{Bytes[13]};
        Header.TimestampUs = ReadU32(Bytes.data() + 14);
        if (Header.DataShards == 0 || Header.DataShards > ReedSolomonFec::MaxDataShards ||
            Header.ParityShards == 0 || Header.ParityShards > ReedSolomonFec::MaxParityShards ||
            Header.ShardIndex >= static_cast<unsigned>(Header.DataShards) + Header.ParityShards ||
            Header.FrameBytes == 0)
        {
            return {};
        }
        return Header;
    }

    auto DirectFragmenter::Fragment(std::uint32_t FrameId, std::span<const std::uint8_t> Payload,
        bool Keyframe, std::uint32_t TimestampUs, unsigned FecPercent, std::size_t MaxShardPayload,
        std::uint8_t ExtraFlags)
        -> std::size_t
    {
        PacketCount_ = 0;
        PacketSize_ = 0;
        if (Payload.empty() || Payload.size() > 0xFFFFFFu || MaxShardPayload == 0)
        {
            return 0;
        }
        std::size_t DataShards = (Payload.size() + MaxShardPayload - 1) / MaxShardPayload;
        std::size_t ShardSize = MaxShardPayload;
        if (DataShards > ReedSolomonFec::MaxDataShards)
        {
            DataShards = ReedSolomonFec::MaxDataShards;
            ShardSize = (Payload.size() + DataShards - 1) / DataShards;
        }
        else if (DataShards == 1)
        {
            ShardSize = Payload.size();
        }
        else
        {
            ShardSize = (Payload.size() + DataShards - 1) / DataShards;
        }
        const unsigned EffectivePercent = Keyframe ? std::max(FecPercent, 25u) : FecPercent;
        const std::size_t ParityShards = std::clamp<std::size_t>(
            (DataShards * EffectivePercent + 99) / 100, 1, ReedSolomonFec::MaxParityShards);
        const std::size_t TotalShards = DataShards + ParityShards;
        const std::size_t PacketBytes = DirectShardHeaderSize + ShardSize;
        // 32 字节对齐步幅，确保每个分片载荷对 AVX2 向量化加载友好且不跨多余缓存行。
        const std::size_t Stride = (PacketBytes + 31u) & ~std::size_t{31};
        const std::size_t Needed = TotalShards * Stride;
        if (Slab_.size() < Needed)
        {
            Slab_.resize(Needed);
        }

        std::array<std::span<const std::uint8_t>, ReedSolomonFec::MaxDataShards> DataViews{};
        std::array<std::span<std::uint8_t>, ReedSolomonFec::MaxParityShards> ParityViews{};

        DirectShardHeader Header;
        Header.Kind = DirectPacketKind::VideoShard;
        Header.Flags = static_cast<std::uint8_t>((Keyframe ? DirectFlagKeyframe : 0u) | ExtraFlags);
        Header.FrameId = FrameId;
        Header.DataShards = static_cast<std::uint8_t>(DataShards);
        Header.ParityShards = static_cast<std::uint8_t>(ParityShards);
        Header.FrameBytes = static_cast<std::uint32_t>(Payload.size());
        Header.TimestampUs = TimestampUs;

        for (std::size_t I = 0; I < TotalShards; ++I)
        {
            auto* Slot = Slab_.data() + I * Stride;
            Header.ShardIndex = static_cast<std::uint8_t>(I);
            const auto EncodedHeader = EncodeDirectShardHeader(Header);
            std::memcpy(Slot, EncodedHeader.data(), DirectShardHeaderSize);

            auto* Body = Slot + DirectShardHeaderSize;
            if (I < DataShards)
            {
                const std::size_t Offset = I * ShardSize;
                const std::size_t CopyLen =
                    Offset < Payload.size() ? std::min(ShardSize, Payload.size() - Offset) : 0;
                if (CopyLen > 0)
                {
                    std::memcpy(Body, Payload.data() + Offset, CopyLen);
                }
                if (CopyLen < ShardSize)
                {
                    std::memset(Body + CopyLen, 0, ShardSize - CopyLen);
                }
                DataViews[I] = std::span<const std::uint8_t>(Body, ShardSize);
            }
            else
            {
                ParityViews[I - DataShards] = std::span<std::uint8_t>(Body, ShardSize);
            }
        }

        const auto& Fec = ReedSolomonFec::Cached(DataShards, ParityShards);
        if (!Fec.Encode(std::span(DataViews).first(DataShards),
                std::span(ParityViews).first(ParityShards)))
        {
            return 0;
        }
        PacketCount_ = TotalShards;
        PacketSize_ = PacketBytes;
        Stride_ = Stride;
        return TotalShards;
    }

    auto DirectFragmenter::ShrinkIfOversized(std::size_t MaxRetainedBytes)
        -> void
    {
        if (Slab_.capacity() > MaxRetainedBytes)
        {
            Slab_.clear();
            Slab_.shrink_to_fit();
            PacketCount_ = 0;
            PacketSize_ = 0;
            Stride_ = 0;
        }
    }

    auto FragmentVideoFrame(std::uint32_t FrameId, std::span<const std::uint8_t> Payload, bool Keyframe,
        std::uint32_t TimestampUs, unsigned FecPercent, std::size_t MaxShardPayload)
        -> std::vector<std::vector<std::uint8_t>>
    {
        thread_local DirectFragmenter Shared;
        const auto Count = Shared.Fragment(FrameId, Payload, Keyframe, TimestampUs, FecPercent,
            MaxShardPayload);
        std::vector<std::vector<std::uint8_t>> Packets;
        Packets.reserve(Count);
        for (std::size_t I = 0; I < Count; ++I)
        {
            const auto View = Shared.PacketAt(I);
            Packets.emplace_back(View.begin(), View.end());
        }
        return Packets;
    }

    auto DirectVideoReassembler::PushShardInto(std::span<const std::uint8_t> Packet,
        AssembledVideoFrame& Output, std::uint64_t ArrivalUs)
        -> bool
    {
        const auto Header = DecodeDirectShardHeader(Packet);
        if (!Header)
        {
            return false;
        }
        const auto ShardPayload = Packet.subspan(DirectShardHeaderSize);
        if (ShardPayload.empty())
        {
            return false;
        }
        if (LastDelivered_ && !IsNewerU32(Header->FrameId, *LastDelivered_))
        {
            return false;
        }
        if (HighestDelivered_)
        {
            if (Header->FrameId == *HighestDelivered_)
            {
                return false;
            }
            if (IsNewerU32(*HighestDelivered_, Header->FrameId))
            {
                const std::uint32_t Diff = *HighestDelivered_ - Header->FrameId;
                if (Diff < 64u && (DeliveredMask_ & (std::uint64_t{1} << Diff)) != 0)
                {
                    // 忽略已交付帧/分块的迟到 FEC 冗余分片，杜绝重建僵尸槽位并在窗口滑动时误计丢帧！
                    return false;
                }
            }
        }
        const auto TotalShards = static_cast<std::size_t>(Header->DataShards) + Header->ParityShards;
        FrameSlot* Target = nullptr;
        FrameSlot* FreeSlot = nullptr;
        FrameSlot* OldestSlot = nullptr;
        for (auto& Candidate : Slots_)
        {
            if (Candidate.Active && Candidate.FrameId == Header->FrameId)
            {
                Target = &Candidate;
                break;
            }
            if (!Candidate.Active && !FreeSlot)
            {
                FreeSlot = &Candidate;
            }
            if (Candidate.Active &&
                (!OldestSlot || IsNewerU32(OldestSlot->FrameId, Candidate.FrameId)))
            {
                OldestSlot = &Candidate;
            }
        }
        if (!Target)
        {
            if (FreeSlot)
            {
                Target = FreeSlot;
            }
            else
            {
                // 槽位全满时拒绝比最旧活跃槽更老的迟到分片，绝不淘汰更新的正在重组帧。
                if (!OldestSlot || !IsNewerU32(Header->FrameId, OldestSlot->FrameId))
                {
                    return false;
                }
                Target = OldestSlot;
                ++DroppedFrames_;
            }
            const std::size_t Stride = (ShardPayload.size() + 31u) & ~std::size_t{31};
            const std::size_t Needed = TotalShards * Stride;
            if (Target->Slab.size() < Needed)
            {
                Target->Slab.resize(Needed);
            }
            Target->Active = true;
            Target->FrameId = Header->FrameId;
            Target->FrameBytes = Header->FrameBytes;
            Target->TimestampUs = Header->TimestampUs;
            Target->DataShards = Header->DataShards;
            Target->ParityShards = Header->ParityShards;
            Target->Flags = Header->Flags;
            Target->Keyframe = (Header->Flags & DirectFlagKeyframe) != 0;
            Target->ShardSize = ShardPayload.size();
            Target->Stride = Stride;
            Target->ReceivedCount = 0;
            Target->FirstSeenUs = ArrivalUs;
            Target->NackSent = false;
            std::fill_n(Target->Present.begin(), TotalShards, false);
        }
        auto& Slot = *Target;
        if (Slot.DataShards != Header->DataShards || Slot.ParityShards != Header->ParityShards ||
            Slot.FrameBytes != Header->FrameBytes || Slot.ShardSize != ShardPayload.size())
        {
            return false;
        }
        if (Slot.Present[Header->ShardIndex])
        {
            return false;
        }
        std::memcpy(Slot.Slab.data() + Header->ShardIndex * Slot.Stride, ShardPayload.data(),
            Slot.ShardSize);
        Slot.Present[Header->ShardIndex] = true;
        ++Slot.ReceivedCount;
        if (Slot.ReceivedCount < Slot.DataShards)
        {
            return false;
        }

        bool NeedsRecovery = false;
        for (std::size_t I = 0; I < Slot.DataShards; ++I)
        {
            if (!Slot.Present[I])
            {
                NeedsRecovery = true;
                break;
            }
        }
        if (NeedsRecovery)
        {
            std::array<std::span<std::uint8_t>,
                ReedSolomonFec::MaxDataShards + ReedSolomonFec::MaxParityShards>
                Views{};
            for (std::size_t I = 0; I < TotalShards; ++I)
            {
                Views[I] = std::span<std::uint8_t>(Slot.Slab.data() + I * Slot.Stride, Slot.ShardSize);
            }
            const auto& Fec = ReedSolomonFec::Cached(Slot.DataShards, Slot.ParityShards);
            if (!Fec.Reconstruct(std::span(Views).first(TotalShards),
                    std::span(Slot.Present).first(TotalShards)))
            {
                return false;
            }
            ++RecoveredFrames_;
        }

        const auto MaxBytes = std::size_t{Slot.DataShards} * Slot.ShardSize;
        if (Slot.FrameBytes > MaxBytes)
        {
            Slot.Active = false;
            return false;
        }
        Output.FrameId = Slot.FrameId;
        Output.Keyframe = Slot.Keyframe;
        Output.SliceIndex = UnpackSliceIndex(Slot.Flags);
        Output.SliceCount = UnpackSliceCount(Slot.Flags);
        Output.TimestampUs = Slot.TimestampUs;
        Output.RecoveredByFec = NeedsRecovery;
        Output.Payload.resize(Slot.FrameBytes);
        std::size_t Copied = 0;
        for (std::size_t I = 0; I < Slot.DataShards && Copied < Slot.FrameBytes; ++I)
        {
            const auto Chunk = std::min(Slot.ShardSize, std::size_t{Slot.FrameBytes} - Copied);
            std::memcpy(Output.Payload.data() + Copied, Slot.Slab.data() + I * Slot.Stride, Chunk);
            Copied += Chunk;
        }
        const auto Delivered = Output.FrameId;
        if (!HighestDelivered_)
        {
            HighestDelivered_ = Delivered;
            DeliveredMask_ = 1ull;
        }
        else if (IsNewerU32(Delivered, *HighestDelivered_))
        {
            const std::uint32_t Shift = Delivered - *HighestDelivered_;
            DeliveredMask_ = Shift >= 64u ? 1ull : ((DeliveredMask_ << Shift) | 1ull);
            HighestDelivered_ = Delivered;
        }
        else
        {
            const std::uint32_t Diff = *HighestDelivered_ - Delivered;
            if (Diff < 64u)
            {
                DeliveredMask_ |= (std::uint64_t{1} << Diff);
            }
        }
        const bool SlicedMode = Output.SliceCount > 1;
        const auto HighestFrame = *HighestDelivered_;
        const auto DeliveredFrameGroup = SlicedMode ? (HighestFrame >> 2) : HighestFrame;
        // 非切片多块大帧（>32KB 拆成多个连续 ChunkSeq）下，保留 6 个序号的乱序容忍窗：
        // 避免较小尾块（如 2KB/3 片）在 Wi-Fi 上比前块（32KB/26 片+FEC）早到 1 包就把前块误杀导致整帧丢弃！
        constexpr std::uint32_t ReorderTolerance = 6u;
        const auto EvictThreshold = SlicedMode
            ? ((DeliveredFrameGroup << 2) - 1u)
            : (HighestFrame > ReorderTolerance ? (HighestFrame - ReorderTolerance) : 0u);
        if (!LastDelivered_ || IsNewerU32(EvictThreshold, *LastDelivered_))
        {
            LastDelivered_ = EvictThreshold;
        }
        // 仅淘汰严格落后于乱序容忍窗的陈旧槽位，保留同一帧的并发分块与 Slab 容量复用。
        for (auto& Candidate : Slots_)
        {
            if (!Candidate.Active)
            {
                continue;
            }
            if (Candidate.FrameId == Delivered)
            {
                Candidate.Active = false;
            }
            else if (SlicedMode)
            {
                const auto CandGroup = Candidate.FrameId >> 2;
                if (CandGroup != DeliveredFrameGroup && !IsNewerU32(CandGroup, DeliveredFrameGroup))
                {
                    Candidate.Active = false;
                    ++DroppedFrames_;
                }
            }
            else if (EvictThreshold > 0 && !IsNewerU32(Candidate.FrameId, EvictThreshold))
            {
                Candidate.Active = false;
                ++DroppedFrames_;
            }
        }
        return true;
    }

    auto DirectVideoReassembler::PushShard(std::span<const std::uint8_t> Packet)
        -> std::optional<AssembledVideoFrame>
    {
        AssembledVideoFrame Output;
        if (!PushShardInto(Packet, Output))
        {
            return {};
        }
        return Output;
    }

    auto DirectVideoReassembler::CollectNackRequests(std::uint64_t NowUs, std::uint64_t MinAgeUs,
        std::vector<DirectNackRequest>& Out)
        -> void
    {
        Out.clear();
        for (auto& Slot : Slots_)
        {
            if (!Slot.Active || Slot.NackSent || Slot.FirstSeenUs == 0 ||
                Slot.ReceivedCount >= Slot.DataShards || NowUs < Slot.FirstSeenUs + MinAgeUs)
            {
                continue;
            }
            std::uint64_t Mask = 0;
            const std::size_t Limit = std::min<std::size_t>(Slot.DataShards, 64u);
            for (std::size_t I = 0; I < Limit; ++I)
            {
                if (!Slot.Present[I])
                {
                    Mask |= (std::uint64_t{1} << I);
                }
            }
            if (Mask != 0)
            {
                Slot.NackSent = true;
                Out.push_back(DirectNackRequest{Slot.FrameId, Mask});
            }
        }
    }

    auto DirectVideoReassembler::Reset()
        -> void
    {
        for (auto& Slot : Slots_)
        {
            Slot.Active = false;
        }
        LastDelivered_.reset();
        HighestDelivered_.reset();
        DeliveredMask_ = 0;
    }

    auto DirectVideoReassembler::MemoryBytes() const noexcept
        -> std::size_t
    {
        std::size_t Total = 0;
        for (const auto& Slot : Slots_)
        {
            Total += Slot.Slab.capacity();
        }
        return Total;
    }

    auto DirectVideoReassembler::ShrinkIfOversized(std::size_t MaxSlotBytes)
        -> void
    {
        for (auto& Slot : Slots_)
        {
            if (!Slot.Active && Slot.Slab.capacity() > MaxSlotBytes)
            {
                Slot.Slab.clear();
                Slot.Slab.shrink_to_fit();
            }
        }
    }

    auto EncodeFastInput(const FastInputDatagram& Datagram)
        -> std::array<std::uint8_t, FastInputDatagramSize>
    {
        std::array<std::uint8_t, FastInputDatagramSize> Out{};
        Out[0] = Magic0;
        Out[1] = Magic1;
        Out[2] = static_cast<std::uint8_t>(DirectPacketKind::InputFast);
        Out[3] = Datagram.Flags;
        WriteU32(Out.data() + 4, Datagram.Sequence);
        WriteU32(Out.data() + 8, static_cast<std::uint32_t>(Datagram.CumulativeDx));
        WriteU32(Out.data() + 12, static_cast<std::uint32_t>(Datagram.CumulativeDy));
        WriteU16(Out.data() + 16, Datagram.AbsX);
        WriteU16(Out.data() + 18, Datagram.AbsY);
        return Out;
    }

    auto DecodeFastInput(std::span<const std::uint8_t> Bytes)
        -> std::optional<FastInputDatagram>
    {
        if (Bytes.size() != FastInputDatagramSize || Bytes[0] != Magic0 || Bytes[1] != Magic1 ||
            static_cast<DirectPacketKind>(Bytes[2]) != DirectPacketKind::InputFast)
        {
            return {};
        }
        FastInputDatagram Result;
        Result.Flags = Bytes[3];
        Result.Sequence = ReadU32(Bytes.data() + 4);
        Result.CumulativeDx = static_cast<std::int32_t>(ReadU32(Bytes.data() + 8));
        Result.CumulativeDy = static_cast<std::int32_t>(ReadU32(Bytes.data() + 12));
        Result.AbsX = ReadU16(Bytes.data() + 16);
        Result.AbsY = ReadU16(Bytes.data() + 18);
        return Result;
    }

    auto CumulativePointerTracker::Apply(const FastInputDatagram& Packet)
        -> std::optional<Delta>
    {
        if (Initialized_ && !IsNewerU32(Packet.Sequence, LastSequence_))
        {
            return {};
        }
        Delta Out{};
        if ((Packet.Flags & FastInputHasRelative) != 0)
        {
            if (Initialized_)
            {
                // 采用无符号差值强转有符号，保证 32 位累计位移自然回绕不发生未定义溢出。
                Out.Dx = static_cast<std::int32_t>(
                    static_cast<std::uint32_t>(Packet.CumulativeDx) -
                    static_cast<std::uint32_t>(LastDx_));
                Out.Dy = static_cast<std::int32_t>(
                    static_cast<std::uint32_t>(Packet.CumulativeDy) -
                    static_cast<std::uint32_t>(LastDy_));
            }
            else
            {
                Out.Dx = Packet.CumulativeDx;
                Out.Dy = Packet.CumulativeDy;
            }
            LastDx_ = Packet.CumulativeDx;
            LastDy_ = Packet.CumulativeDy;
        }
        if ((Packet.Flags & FastInputHasAbsolute) != 0)
        {
            Out.Absolute = std::array{Packet.AbsX, Packet.AbsY};
        }
        LastSequence_ = Packet.Sequence;
        Initialized_ = true;
        if (Out.Dx == 0 && Out.Dy == 0 && !Out.Absolute)
        {
            return {};
        }
        return Out;
    }

    auto CumulativePointerTracker::Reset()
        -> void
    {
        Initialized_ = false;
        LastSequence_ = 0;
        LastDx_ = 0;
        LastDy_ = 0;
    }

    auto HashBytes64(std::span<const std::uint8_t> Data) noexcept
        -> std::uint64_t
    {
        std::uint64_t Hash = 14695981039346656037ull;
        for (const auto Byte : Data)
        {
            Hash ^= Byte;
            Hash *= 1099511628211ull;
        }
        return Hash;
    }

    auto EncodeCursorShape(const CursorShapeMessage& Message)
        -> std::vector<std::uint8_t>
    {
        if (Message.Width > MaxCursorDim || Message.Height > MaxCursorDim)
        {
            return {};
        }
        const std::size_t ExpectedPixels = std::size_t{Message.Width} * Message.Height * 4;
        if (!Message.BgraPixels.empty() && Message.BgraPixels.size() != ExpectedPixels)
        {
            return {};
        }
        constexpr std::size_t CursorHeaderSize = 20;
        std::vector<std::uint8_t> Out(CursorHeaderSize + Message.BgraPixels.size(), 0);
        Out[0] = Magic0;
        Out[1] = Magic1;
        Out[2] = static_cast<std::uint8_t>(DirectPacketKind::CursorShape);
        Out[3] = Message.Visible ? 1u : 0u;
        WriteU16(Out.data() + 4, Message.Width);
        WriteU16(Out.data() + 6, Message.Height);
        WriteU16(Out.data() + 8, Message.HotX);
        WriteU16(Out.data() + 10, Message.HotY);
        WriteU64(Out.data() + 12, Message.ShapeHash);
        if (!Message.BgraPixels.empty())
        {
            std::memcpy(Out.data() + CursorHeaderSize, Message.BgraPixels.data(), Message.BgraPixels.size());
        }
        return Out;
    }

    auto DecodeCursorShape(std::span<const std::uint8_t> Bytes)
        -> std::optional<CursorShapeMessage>
    {
        constexpr std::size_t CursorHeaderSize = 20;
        if (Bytes.size() < CursorHeaderSize || Bytes[0] != Magic0 || Bytes[1] != Magic1 ||
            static_cast<DirectPacketKind>(Bytes[2]) != DirectPacketKind::CursorShape)
        {
            return {};
        }
        CursorShapeMessage Result;
        Result.Visible = (Bytes[3] & 1u) != 0;
        Result.Width = ReadU16(Bytes.data() + 4);
        Result.Height = ReadU16(Bytes.data() + 6);
        Result.HotX = ReadU16(Bytes.data() + 8);
        Result.HotY = ReadU16(Bytes.data() + 10);
        Result.ShapeHash = ReadU64(Bytes.data() + 12);
        if (Result.Width > MaxCursorDim || Result.Height > MaxCursorDim)
        {
            return {};
        }
        const auto PixelBytes = Bytes.size() - CursorHeaderSize;
        const std::size_t ExpectedPixels = std::size_t{Result.Width} * Result.Height * 4;
        if (PixelBytes != 0 && PixelBytes != ExpectedPixels)
        {
            return {};
        }
        if (PixelBytes != 0)
        {
            Result.BgraPixels.assign(Bytes.begin() + CursorHeaderSize, Bytes.end());
        }
        return Result;
    }
} // namespace lr
