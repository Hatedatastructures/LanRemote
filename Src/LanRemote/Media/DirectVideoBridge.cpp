#include <LanRemote/Media/Detail/EndpointState.hpp>

#ifdef _WIN32
#include <LanRemote/Media/Detail/DirectSenderBbr.hpp>
#include <LanRemote/Media/Detail/EncoderControl.hpp>
#include <LanRemote/Media/Detail/GstHelpers.hpp>
#include <LanRemote/Core/Detail/WireCodec.hpp>

#include <windows.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video-event.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#endif

namespace lr::media
{
#ifdef _WIN32
    namespace
    {
        constexpr std::size_t DirectChunkHeaderSize = 8;
        // 32 KiB 分块（约 24 个 1400B 分片 = 2 次 12 包 USO 批发），杜绝百兆网口/Wi-Fi 6 单帧大突发灌爆路由器缓冲。
        constexpr std::size_t DirectMaxChunkPayload = 32000;

        /** @brief 接收端分块 AU 重组槽位。 */
        struct AuSlot
        {
            bool Active = false;
            std::uint32_t AuId = 0;
            bool IsKeyframe = false;
            std::size_t ExpectedChunks = 0;
            std::size_t ReceivedChunks = 0;
            Clock::time_point FirstSeen{};
            std::vector<std::vector<std::uint8_t>> Parts;
            std::vector<bool> PartPresent;
        };

        auto FindOrAllocateSlot(std::array<AuSlot, 4>& AuSlots, std::uint32_t AuId, bool IsKeyframe,
            std::size_t ChunkCount, std::atomic<std::uint64_t>& Dropped)
            -> AuSlot*
        {
            for (auto& Slot : AuSlots)
            {
                if (Slot.Active && Slot.AuId == AuId)
                {
                    return &Slot;
                }
            }
            AuSlot* Target = nullptr;
            for (auto& Slot : AuSlots)
            {
                if (!Slot.Active)
                {
                    Target = &Slot;
                    break;
                }
            }
            if (!Target)
            {
                Target = &AuSlots[0];
                for (auto& Slot : AuSlots)
                {
                    if (detail::NewerSequence(Target->AuId, Slot.AuId))
                    {
                        Target = &Slot;
                    }
                }
                Dropped.fetch_add(1, std::memory_order_relaxed);
            }
            Target->Active = true;
            Target->AuId = AuId;
            Target->IsKeyframe = IsKeyframe;
            Target->ExpectedChunks = ChunkCount;
            Target->ReceivedChunks = 0;
            Target->FirstSeen = Clock::now();
            if (Target->Parts.size() < ChunkCount)
            {
                Target->Parts.resize(ChunkCount);
            }
            Target->PartPresent.assign(ChunkCount, false);
            return Target;
        }
    } // namespace

    auto Endpoint::EndpointState::AttachDirectSender(VideoCodec Codec, bool Nvenc)
        -> void
    {
        Backend = std::string(Nvenc ? "DirectLan USO+FEC / NVENC " : "DirectLan USO+FEC / ") +
            detail::CodecTagName(Codec);
        DirectTransport = std::make_unique<DirectLanTransport>(
            Options.Local, 0, *Options.DirectLanKey, true);
        DirectAppElement = gst_bin_get_by_name(GST_BIN(Video), "direct_sink");
    }

    auto Endpoint::EndpointState::AttachDirectReceiver(VideoCodec Codec)
        -> void
    {
        DirectTransport = std::make_unique<DirectLanTransport>(
            Options.Local, 0, *Options.DirectLanKey, false);
        DirectTransport->SetPeer(*Options.DirectLanPeer);
        DirectAppElement = gst_bin_get_by_name(GST_BIN(Video), "direct_src");
        if (const auto SrcPad = detail::StaticPad(DirectAppElement, "src"))
        {
            gst_pad_add_probe(
                SrcPad.get(), GST_PAD_PROBE_TYPE_EVENT_UPSTREAM,
                +[](GstPad*, GstPadProbeInfo* Info, gpointer Data) -> GstPadProbeReturn
                {
                    auto* Event = GST_PAD_PROBE_INFO_EVENT(Info);
                    if (Event && gst_video_event_is_force_key_unit(Event))
                    {
                        auto& Self = *static_cast<EndpointState*>(Data);
                        Self.DirectForceKeyframe.store(true, std::memory_order_release);
                        if (Self.DirectSampleEvent)
                        {
                            SetEvent(Self.DirectSampleEvent);
                        }
                    }
                    return GST_PAD_PROBE_OK;
                },
                this, nullptr);
        }
        Backend = std::string("DirectLan URO+FEC / D3D11 ") + detail::CodecTagName(Codec);
    }

    auto Endpoint::EndpointState::StartDirectBridge()
        -> void
    {
        if (!DirectTransport)
        {
            return;
        }
        if (Options.Sending)
        {
            StartDirectSenderWorker();
        }
        else
        {
            StartDirectReceiverWorker();
        }
    }

    auto Endpoint::EndpointState::StartDirectSenderWorker()
        -> void
    {
        if (!DirectTransport || !DirectAppElement)
        {
            return;
        }
        if (!DirectSampleEvent)
        {
            DirectSampleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        }
        if (DirectSampleEvent)
        {
            GstAppSinkCallbacks Callbacks{};
            Callbacks.new_sample = +[](GstAppSink*, gpointer User) -> GstFlowReturn
            {
                detail::ElevateMediaThreadPriority();
                if (User)
                {
                    SetEvent(static_cast<HANDLE>(User));
                }
                return GST_FLOW_OK;
            };
            gst_app_sink_set_callbacks(
                GST_APP_SINK(DirectAppElement), &Callbacks, DirectSampleEvent, nullptr);
        }
        DirectWorker = std::jthread(
            [this](std::stop_token Stop)
            {
                BoostGamingThreadPriority();
                std::uint32_t AuId = 0;
                std::uint32_t ChunkSeq = 0;
                std::vector<std::uint8_t> ChunkScratch;
                ChunkScratch.reserve(DirectChunkHeaderSize + DirectMaxChunkPayload);
                detail::DirectSenderBbr Bbr(DesiredKbps.load(std::memory_order_acquire));
                Clock::time_point LastSenderKeyframe{};

                const auto ServiceControl = [&]()
                {
                    const auto NowCtrl = Clock::now();
                    {
                        std::optional<Address> NextPeer;
                        {
                            std::scoped_lock Lock(DirectPeerMutex);
                            NextPeer = std::exchange(PendingDirectPeer, std::nullopt);
                        }
                        if (NextPeer)
                        {
                            DirectTransport->SetPeer(*NextPeer);
                            DirectPeerReady.store(true, std::memory_order_release);
                            DirectForceKeyframe.store(true, std::memory_order_release);
                        }
                    }
                    DirectTransport->PollControl(64);
                    if (DirectTransport->ConsumeKeyframeRequest())
                    {
                        DirectForceKeyframe.store(true, std::memory_order_release);
                    }
                    if (const auto Fb = DirectTransport->ConsumeFeedback())
                    {
                        if (const auto NextRate = Bbr.OnFeedback(*Fb,
                                DesiredKbps.load(std::memory_order_acquire),
                                TargetKbps.load(std::memory_order_relaxed), NowCtrl,
                                FullBitrate.load(std::memory_order_acquire)))
                        {
                            SetBitrate(*NextRate);
                        }
                    }
                    if (DirectForceKeyframe.load(std::memory_order_acquire) && MediaElement &&
                        (LastSenderKeyframe == Clock::time_point{} ||
                            NowCtrl - LastSenderKeyframe >= std::chrono::milliseconds(60)))
                    {
                        DirectForceKeyframe.store(false, std::memory_order_release);
                        LastSenderKeyframe = NowCtrl;
                        (void)detail::SendUpstreamForceKeyUnit(MediaElement, 0);
                        if (NativeCapture)
                        {
                            NativeCapture->ReplayLastFrame();
                        }
                    }
                };

                while (!Stop.stop_requested() && !Stopping.load(std::memory_order_acquire))
                {
                    ServiceControl();
                    GstSample* Sample = gst_app_sink_try_pull_sample(GST_APP_SINK(DirectAppElement), 0);
                    if (!Sample)
                    {
                        (void)DirectTransport->WaitReadableOrEvent(DirectSampleEvent, 15);
                        continue;
                    }
                    do
                    {
                        GstBuffer* Buf = gst_sample_get_buffer(Sample);
                        if (Buf && DirectPeerReady.load(std::memory_order_acquire))
                        {
                            GstMapInfo Map{};
                            if (gst_buffer_map(Buf, &Map, GST_MAP_READ))
                            {
                                const bool IsKeyframe =
                                    !GST_BUFFER_FLAG_IS_SET(Buf, GST_BUFFER_FLAG_DELTA_UNIT);
                                const std::uint32_t NowUs = static_cast<std::uint32_t>(
                                    std::chrono::duration_cast<std::chrono::microseconds>(
                                        Clock::now().time_since_epoch())
                                        .count());
                                const std::size_t TotalBytes = Map.size;
                                const std::size_t ChunkCount = std::max<std::size_t>(
                                    1, (TotalBytes + DirectMaxChunkPayload - 1) / DirectMaxChunkPayload);
                                if (ChunkCount <= 255 && TotalBytes > 0)
                                {
                                    ++AuId;
                                    const unsigned FecPct = IsKeyframe ? 20u : 12u;
                                    // 单块普通 P 帧 0µs 零等待直发；多块超大拖拽/IDR 帧按链路实测速率微整形发包，
                                    // 防止单帧 200~400 KiB 在 0.2ms 内灌爆百兆/Wi-Fi 路由器队列导致 50ms 缓冲膨胀与尾包连丢。
                                    const unsigned ActiveRateKbps = std::max(
                                        40000u,
                                        Bbr.BottleneckKbps >= 8000u
                                            ? (Bbr.BottleneckKbps * 115u) / 100u
                                            : std::max(Bbr.BbrKbps, TargetKbps.load(std::memory_order_relaxed)) *
                                                125u / 100u);
                                    auto NextChunkDue = Clock::now();
                                    for (std::size_t Idx = 0; Idx < ChunkCount; ++Idx)
                                    {
                                        if (Idx > 0 && ChunkCount >= 2)
                                        {
                                            DirectTransport->PollControl(8);
                                            while (Clock::now() < NextChunkDue &&
                                                !Stop.stop_requested() &&
                                                !Stopping.load(std::memory_order_acquire))
                                            {
                                                DirectTransport->PollControl(4);
                                                SwitchToThread();
                                            }
                                        }
                                        const std::size_t Offset = Idx * DirectMaxChunkPayload;
                                        const std::size_t Len =
                                            std::min(DirectMaxChunkPayload, TotalBytes - Offset);
                                        ChunkScratch.resize(DirectChunkHeaderSize + Len);
                                        lr::detail::WriteBe32(ChunkScratch.data(), AuId);
                                        ChunkScratch[4] = static_cast<std::uint8_t>(Idx & 0xFFu);
                                        ChunkScratch[5] = static_cast<std::uint8_t>(ChunkCount & 0xFFu);
                                        ChunkScratch[6] = IsKeyframe ? 1u : 0u;
                                        ChunkScratch[7] = 0u;
                                        std::memcpy(ChunkScratch.data() + DirectChunkHeaderSize,
                                            Map.data + Offset, Len);
                                        (void)DirectTransport->SendVideoFrame(
                                            ++ChunkSeq, ChunkScratch, IsKeyframe, NowUs, FecPct);
                                        if (ChunkCount >= 2 && Idx + 1 < ChunkCount)
                                        {
                                            const auto WireBits =
                                                static_cast<std::uint64_t>(Len + 2048u) * 8ull * (100u + FecPct) /
                                                100u;
                                            const auto PaceUs = std::clamp<std::int64_t>(
                                                static_cast<std::int64_t>(
                                                    (WireBits * 1000ull) / ActiveRateKbps),
                                                0, 2200);
                                            NextChunkDue = Clock::now() + std::chrono::microseconds(PaceUs);
                                        }
                                    }
                                    const auto TotalSent = DirectTransport->BytesSent();
                                    const auto Prev = RtpBytes.exchange(TotalSent, std::memory_order_relaxed);
                                    if (!Prev && TotalSent)
                                    {
                                        MarkFirst(RtpTick);
                                    }
                                }
                                gst_buffer_unmap(Buf, &Map);
                            }
                        }
                        gst_sample_unref(Sample);
                        ServiceControl();
                        Sample = Stopping.load(std::memory_order_acquire)
                            ? nullptr
                            : gst_app_sink_try_pull_sample(GST_APP_SINK(DirectAppElement), 0);
                    } while (Sample);
                }
            });
    }

    auto Endpoint::EndpointState::StartDirectReceiverWorker()
        -> void
    {
        if (!DirectTransport || !DirectAppElement)
        {
            return;
        }
        if (!DirectSampleEvent)
        {
            DirectSampleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        }
        DirectWorker = std::jthread(
            [this](std::stop_token Stop)
            {
                BoostGamingThreadPriority();
                std::array<AuSlot, 4> AuSlots{};
                AssembledVideoFrame Chunk;
                std::uint32_t LastPushedAuId = 0;
                bool HasPushedAu = false;
                std::vector<std::uint8_t> Merged;
                Merged.reserve(256 * 1024);
                std::uint64_t LastTransportDrops = 0;
                std::uint64_t LastFbDrops = 0;
                std::uint64_t LastFbBytes = 0;
                auto LastFbTime = Clock::now();
                auto NextPing = Clock::now();
                auto LastNackCheck = Clock::now();
                Clock::time_point LastKeyframeReq{};
                bool GotKeyframe = false;

                const auto RequestKeyframeNow = [&]()
                {
                    DirectForceKeyframe.store(true, std::memory_order_release);
                    if (DirectSampleEvent)
                    {
                        SetEvent(DirectSampleEvent);
                    }
                };

                const auto PushAu = [&](std::uint32_t AuId, const std::uint8_t* Data, std::size_t Size,
                                        bool IsKeyframe)
                {
                    if (!Size || Stopping.load(std::memory_order_acquire))
                    {
                        return;
                    }
                    if (HasPushedAu && !detail::NewerSequence(AuId, LastPushedAuId))
                    {
                        return;
                    }
                    // 接收端检测 100% 丢失的单块 P 帧空洞或上游积压 >=4 帧，立即拒收断链 P 帧并极速重请 IDR。
                    const bool Gap = HasPushedAu && !IsKeyframe && (AuId != LastPushedAuId + 1u);
                    const auto Backlog = gst_app_src_get_current_level_buffers(GST_APP_SRC(DirectAppElement));
                    if (!IsKeyframe && (Gap || Backlog >= 4))
                    {
                        GotKeyframe = false;
                        DirectDropped.fetch_add(1, std::memory_order_relaxed);
                        RequestKeyframeNow();
                        return;
                    }
                    if (!GotKeyframe)
                    {
                        if (!IsKeyframe)
                        {
                            RequestKeyframeNow();
                            return;
                        }
                        GotKeyframe = true;
                    }
                    if (IsKeyframe)
                    {
                        // 已收到新的完整关键帧，立即清除旧的待发 IDR 请求防止后续多余重发。
                        DirectForceKeyframe.store(false, std::memory_order_release);
                    }
                    GstBuffer* Buf = gst_buffer_new_allocate(nullptr, Size, nullptr);
                    if (!Buf)
                    {
                        return;
                    }
                    gst_buffer_fill(Buf, 0, Data, Size);
                    if (!IsKeyframe)
                    {
                        GST_BUFFER_FLAG_SET(Buf, GST_BUFFER_FLAG_DELTA_UNIT);
                    }
                    else if (Gap)
                    {
                        GST_BUFFER_FLAG_SET(Buf, GST_BUFFER_FLAG_DISCONT);
                    }
                    const auto Flow = gst_app_src_push_buffer(GST_APP_SRC(DirectAppElement), Buf);
                    if (Flow != GST_FLOW_OK && !Stopping.load(std::memory_order_acquire))
                    {
                        RequestKeyframeNow();
                    }
                    LastPushedAuId = AuId;
                    HasPushedAu = true;
                    // 淘汰严格旧于当前已推送 AU 的残缺槽位。
                    for (auto& Slot : AuSlots)
                    {
                        if (Slot.Active && !detail::NewerSequence(Slot.AuId, AuId))
                        {
                            Slot.Active = false;
                            DirectDropped.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                };

                // 立即发送首包 Ping + 关键帧请求以建立双向 UDP 路由并秒出首帧。
                RequestKeyframeNow();
                while (!Stop.stop_requested() && !Stopping.load(std::memory_order_acquire))
                {
                    const auto Now = Clock::now();
                    const double CurRttMs = DirectTransport->LastRttMs();
                    if (Now >= NextPing)
                    {
                        const auto NowUs = static_cast<std::uint64_t>(
                            std::chrono::duration_cast<std::chrono::microseconds>(Now.time_since_epoch())
                                .count());
                        (void)DirectTransport->SendPing(NowUs);
                        const double FbSec = std::chrono::duration<double>(Now - LastFbTime).count();
                        if (FbSec >= 0.20)
                        {
                            const auto CurDrops = DirectDropped.load(std::memory_order_relaxed);
                            const auto CurBytes = DirectTransport->BytesReceived();
                            const auto DeltaDrops = CurDrops >= LastFbDrops ? CurDrops - LastFbDrops : 0ull;
                            const auto DeltaBytes = CurBytes >= LastFbBytes ? CurBytes - LastFbBytes : 0ull;
                            DirectLanTransport::FeedbackReport Fb{};
                            Fb.RttUs = CurRttMs > 0.0 ? static_cast<std::uint32_t>(CurRttMs * 1000.0) : 0u;
                            Fb.DeltaDropped =
                                static_cast<std::uint32_t>(std::min<std::uint64_t>(DeltaDrops, 100000));
                            Fb.RxKbps =
                                static_cast<std::uint32_t>((static_cast<double>(DeltaBytes) * 0.008) / FbSec);
                            (void)DirectTransport->SendFeedback(Fb);
                            LastFbDrops = CurDrops;
                            LastFbBytes = CurBytes;
                            LastFbTime = Now;
                        }
                        NextPing = Now + std::chrono::milliseconds(200);
                    }
                    if (Now - LastNackCheck >= std::chrono::milliseconds(3))
                    {
                        LastNackCheck = Now;
                        (void)DirectTransport->SendPendingNacks();
                    }
                    // 静态桌面残缺尾帧超时检测：给 Wi-Fi 轻抖动 + 3ms NACK 补发留出合理窗口（26~90ms），避免误杀触发 IDR 风暴。
                    bool HasPendingAu = false;
                    const auto SlotTimeoutMs = std::clamp<std::int64_t>(
                        CurRttMs > 0.0 ? static_cast<std::int64_t>(CurRttMs * 3.0 + 18.0) : 28, 26, 90);
                    for (auto& Slot : AuSlots)
                    {
                        if (!Slot.Active)
                        {
                            continue;
                        }
                        if (std::chrono::duration_cast<std::chrono::milliseconds>(Now - Slot.FirstSeen)
                                .count() >= SlotTimeoutMs)
                        {
                            Slot.Active = false;
                            GotKeyframe = false;
                            DirectDropped.fetch_add(1, std::memory_order_relaxed);
                            RequestKeyframeNow();
                        }
                        else
                        {
                            HasPendingAu = true;
                        }
                    }
                    // RTT 自适应关键帧冷却（40~150ms），加速 1% Low 帧恢复。
                    const auto KeyCooldownMs = std::clamp<std::int64_t>(
                        CurRttMs > 0.0 ? static_cast<std::int64_t>(CurRttMs * 3.0 + 25.0) : 60, 40, 150);
                    if (DirectForceKeyframe.load(std::memory_order_acquire) &&
                        (LastKeyframeReq == Clock::time_point{} ||
                            Now - LastKeyframeReq >= std::chrono::milliseconds(KeyCooldownMs)))
                    {
                        if (DirectTransport->SendKeyframeRequest())
                        {
                            DirectForceKeyframe.store(false, std::memory_order_release);
                            LastKeyframeReq = Now;
                        }
                    }
                    if (!DirectTransport->WaitReadableOrEvent(DirectSampleEvent, HasPendingAu ? 3 : 12))
                    {
                        continue;
                    }
                    while (!Stop.stop_requested() && !Stopping.load(std::memory_order_acquire) &&
                        DirectTransport->PollVideoFrameInto(Chunk, 512))
                    {
                        const auto TotalRx = DirectTransport->BytesReceived();
                        const auto PrevRx = RtpBytes.exchange(TotalRx, std::memory_order_relaxed);
                        if (!PrevRx && TotalRx)
                        {
                            MarkFirst(RtpTick);
                        }
                        if (Chunk.Payload.size() <= DirectChunkHeaderSize)
                        {
                            continue;
                        }
                        const auto* Hdr = Chunk.Payload.data();
                        const std::uint32_t AuId = lr::detail::ReadBe32(Hdr);
                        const std::size_t ChunkIdx = Hdr[4];
                        const std::size_t ChunkCount = Hdr[5];
                        const bool IsKeyframe = Hdr[6] != 0;
                        if (ChunkCount == 0 || ChunkIdx >= ChunkCount)
                        {
                            continue;
                        }
                        if (HasPushedAu && !detail::NewerSequence(AuId, LastPushedAuId))
                        {
                            continue;
                        }
                        if (ChunkCount == 1)
                        {
                            PushAu(AuId, Hdr + DirectChunkHeaderSize,
                                Chunk.Payload.size() - DirectChunkHeaderSize, IsKeyframe);
                            continue;
                        }
                        AuSlot* Target = FindOrAllocateSlot(
                            AuSlots, AuId, IsKeyframe, ChunkCount, DirectDropped);
                        if (ChunkIdx < Target->ExpectedChunks && !Target->PartPresent[ChunkIdx])
                        {
                            const std::size_t BodyLen = Chunk.Payload.size() - DirectChunkHeaderSize;
                            Target->Parts[ChunkIdx].assign(
                                Hdr + DirectChunkHeaderSize, Hdr + DirectChunkHeaderSize + BodyLen);
                            Target->PartPresent[ChunkIdx] = true;
                            ++Target->ReceivedChunks;
                            if (Target->ReceivedChunks == Target->ExpectedChunks)
                            {
                                std::size_t FullLen = 0;
                                for (std::size_t I = 0; I < Target->ExpectedChunks; ++I)
                                {
                                    FullLen += Target->Parts[I].size();
                                }
                                Merged.resize(FullLen);
                                std::size_t Pos = 0;
                                for (std::size_t I = 0; I < Target->ExpectedChunks; ++I)
                                {
                                    std::memcpy(
                                        Merged.data() + Pos, Target->Parts[I].data(), Target->Parts[I].size());
                                    Pos += Target->Parts[I].size();
                                }
                                const auto ReadyAuId = Target->AuId;
                                const bool ReadyKey = Target->IsKeyframe;
                                Target->Active = false;
                                PushAu(ReadyAuId, Merged.data(), Merged.size(), ReadyKey);
                            }
                        }
                    }
                    const auto DlStats = DirectTransport->ReadStats();
                    if (DlStats.VideoFramesDropped > LastTransportDrops)
                    {
                        DirectDropped.fetch_add(
                            DlStats.VideoFramesDropped - LastTransportDrops, std::memory_order_relaxed);
                        LastTransportDrops = DlStats.VideoFramesDropped;
                        RequestKeyframeNow();
                    }
                    if (const double Rtt = DirectTransport->LastRttMs(); Rtt >= 0.0)
                    {
                        NetworkStats->Rtt.store(Rtt, std::memory_order_relaxed);
                    }
                    NetworkStats->Lost.store(
                        static_cast<std::int64_t>(DlStats.VideoFramesDropped), std::memory_order_relaxed);
                    NetworkStats->Received.store(DlStats.PacketsReceived, std::memory_order_relaxed);
                }
            });
    }

    auto Endpoint::EndpointState::StopDirectWorker()
        -> void
    {
        if (DirectAppElement)
        {
            if (Options.Sending)
            {
                gst_app_sink_set_drop(GST_APP_SINK(DirectAppElement), TRUE);
            }
            else
            {
                gst_app_src_end_of_stream(GST_APP_SRC(DirectAppElement));
            }
        }
        if (DirectSampleEvent)
        {
            SetEvent(DirectSampleEvent);
        }
        if (DirectWorker.joinable())
        {
            DirectWorker.request_stop();
            DirectWorker.join();
        }
    }

    auto Endpoint::EndpointState::CleanupDirectBridge()
        -> void
    {
        if (DirectAppElement && Options.Sending)
        {
            GstAppSinkCallbacks EmptyCallbacks{};
            gst_app_sink_set_callbacks(GST_APP_SINK(DirectAppElement), &EmptyCallbacks, nullptr, nullptr);
        }
        if (DirectSampleEvent)
        {
            CloseHandle(DirectSampleEvent);
            DirectSampleEvent = nullptr;
        }
        if (DirectAppElement)
        {
            gst_object_unref(DirectAppElement);
            DirectAppElement = nullptr;
        }
        DirectTransport.reset();
    }
#endif

    std::optional<std::uint16_t> Endpoint::DirectLanLocalPort() const
    {
#ifdef _WIN32
        if (State && State->DirectTransport)
        {
            return State->DirectTransport->LocalPort();
        }
#endif
        return {};
    }

    void Endpoint::SetDirectLanPeer(Address Peer)
    {
#ifdef _WIN32
        if (!State || !State->DirectTransport)
        {
            return;
        }
        {
            std::scoped_lock Lock(State->DirectPeerMutex);
            State->PendingDirectPeer = Peer;
        }
        State->DirectForceKeyframe.store(true, std::memory_order_release);
        if (State->DirectSampleEvent)
        {
            SetEvent(State->DirectSampleEvent);
        }
#else
        (void)Peer;
#endif
    }
} // namespace lr::media
