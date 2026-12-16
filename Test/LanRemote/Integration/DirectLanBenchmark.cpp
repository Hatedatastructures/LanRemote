#include <LanRemote/Core/Fec.hpp>
#include <LanRemote/Core/LockFreeQueue.hpp>
#include <LanRemote/Media/Detail/DirectSenderBbr.hpp>
#include <LanRemote/Media/DirectLan.hpp>
#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/System.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
    using namespace lr;
    using namespace lr::media;

    void Check(bool Ok, const char* Message)
    {
        if (!Ok)
        {
            throw std::runtime_error(Message);
        }
    }

    // 端口协商时编码器已经在运行。接收端没有看见开头的 SPS/PPS，也必须从下一次 IDR 开始解码。
    void CheckLateJoin(const DirectLanTransport::SessionKey& Key, IPv4 Local)
    {
        VideoConfig Video;
        Video.MaxWidth = 1280;
        Video.MaxHeight = 720;
        Video.Codec = VideoCodec::H264;
        if (!UseNvencH264(true) || !SupportsVideoFormat(true, Video) || !SupportsVideoFormat(false, Video))
        {
            std::cout << "DirectLan H.264 late join unavailable\n";
            return;
        }
        for (const auto Skip : {3u, 11u, 25u})
        {
            Options Send{true, Video, Local, Local, nullptr, 0, true, {}, [] {}};
            Send.DirectLanKey = Key;
            Send.NvencH264 = true;
            Endpoint Sender(std::move(Send));
            Sender.Start();
            // 首轮不提前准备。其余两轮分别覆盖显式丢弃和移交给当前接收端。
            auto Prepared = Skip == 3 ? nullptr : PrepareReceiverDevice(Video);
            if (Skip == 11)
                Prepared.reset();
            const auto Deadline = Clock::now() + std::chrono::seconds(5);
            while (Sender.ReadStats().Frames < Skip && Clock::now() < Deadline)
            {
                Sender.Poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const auto Encoded = Sender.ReadStats();
            Check(Encoded.FirstKeyframe && Encoded.Frames >= Skip && Sender.DirectLanLocalPort(),
                "no synthetic IDR before peer discovery");
            Options Receive{false, Video, Local, Local, nullptr, 0, false, {}, [] {}};
            Receive.PreparedDevice = std::move(Prepared);
            const std::weak_ptr<ReceiverDevice> Ticket = Receive.PreparedDevice;
            Receive.DirectLanKey = Key;
            Receive.DirectLanPeer = Address{Local, *Sender.DirectLanLocalPort()};
            Endpoint Receiver(std::move(Receive));
            Receiver.Start();
            Check(Receiver.DirectLanLocalPort().has_value(), "no direct receiver");
            Sender.SetDirectLanPeer({Local, *Receiver.DirectLanLocalPort()});
            const auto Joined = Clock::now();
            while (Receiver.ReadStats().Frames < 4 && Clock::now() - Joined < std::chrono::seconds(4))
            {
                Sender.Poll();
                Receiver.Poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const auto Decoded = Receiver.ReadStats();
            Check(Ticket.expired(), "receiver retained its one-time device request");
            Check(Decoded.Frames >= 4 && Decoded.FirstDecode && Decoded.Width == Video.MaxWidth &&
                    Decoded.Height == Video.MaxHeight,
                "late receiver could not decode DirectLan H.264 independently");
            std::cout << "DirectLan H.264 late join after " << Encoded.Frames << " frames passed\n";
        }
    }

    auto Percentile(std::vector<double> Values, double P)
        -> double
    {
        if (Values.empty())
        {
            return 0.0;
        }
        std::ranges::sort(Values);
        const auto Index = static_cast<std::size_t>(std::clamp(P * static_cast<double>(Values.size() - 1),
            0.0, static_cast<double>(Values.size() - 1)));
        return Values[Index];
    }
} // namespace

int main(int ArgCount, char** Args)
try
{
    const bool Synthetic = ArgCount == 2 && std::string_view(Args[1]) == "--synthetic";
    Check(Synthetic || ArgCount == 1, "unexpected arguments");
    using Steady = std::chrono::steady_clock;
    ScopedHighResTimer HighResTimer;
    BoostGamingThreadPriority();

    // =========================================================================
    // Stage 1: AVX2/SSSE3 SIMD GF(2^8) Reed-Solomon FEC 硬件极限吞吐基准
    // =========================================================================
    constexpr std::size_t FecK = 32;
    constexpr std::size_t FecM = 6;
    constexpr std::size_t FecShardBytes = 1280; // 40 KiB 4K 帧
    const auto& FecCodec = ReedSolomonFec::Cached(FecK, FecM);
    std::vector<std::uint8_t> FecDataSlab(FecK * FecShardBytes, 0x3Cu);
    std::vector<std::uint8_t> FecParitySlab(FecM * FecShardBytes, 0);
    std::array<std::span<const std::uint8_t>, FecK> FecDataViews{};
    std::array<std::span<std::uint8_t>, FecM> FecParityViews{};
    for (std::size_t I = 0; I < FecK; ++I)
    {
        FecDataSlab[I * FecShardBytes] = static_cast<std::uint8_t>(I + 1);
        FecDataViews[I] = std::span<const std::uint8_t>(FecDataSlab.data() + I * FecShardBytes, FecShardBytes);
    }
    for (std::size_t I = 0; I < FecM; ++I)
    {
        FecParityViews[I] = std::span<std::uint8_t>(FecParitySlab.data() + I * FecShardBytes, FecShardBytes);
    }
    // 预热
    Check(FecCodec.Encode(FecDataViews, FecParityViews), "SIMD RS-FEC warmup failed");
    constexpr std::size_t FecIters = 2000;
    const auto FecT0 = Steady::now();
    for (std::size_t I = 0; I < FecIters; ++I)
    {
        Check(FecCodec.Encode(FecDataViews, FecParityViews), "SIMD RS-FEC encode failed");
    }
    const auto FecSec = std::chrono::duration<double>(Steady::now() - FecT0).count();
    const double FecUsPerFrame = (FecSec * 1e6) / static_cast<double>(FecIters);
    // 计算实际 GF 乘加处理的有效数据带宽（K * M * ShardBytes 每轮）和帧有效载荷带宽（K * ShardBytes）
    const double FecPayloadGBps =
        (static_cast<double>(FecIters) * FecK * FecShardBytes / 1e9) / std::max(FecSec, 1e-9);
    const double FecMatrixGBps =
        (static_cast<double>(FecIters) * FecK * FecM * FecShardBytes / 1e9) / std::max(FecSec, 1e-9);

    // =========================================================================
    // Stage 2: 零分配分片 + 20% 突发丢包瞬间纠错重组压测（500 帧 40 KiB 4K 帧）
    // =========================================================================
    DirectFragmenter Fragmenter;
    DirectVideoReassembler Reassembler;
    AssembledVideoFrame ReusableOut;
    std::vector<std::uint8_t> Frame40K(40 * 1024, 0x5Au);
    for (std::size_t I = 0; I < Frame40K.size(); ++I)
    {
        Frame40K[I] = static_cast<std::uint8_t>((I * 37u + 11u) & 0xFFu);
    }
    // 预热 Arena（稳态后 0 次堆分配）
    Check(Fragmenter.Fragment(1, Frame40K, true, 100, 20) > 0, "fragmenter warmup failed");
    const auto ReasmT0 = Steady::now();
    constexpr std::uint32_t LossFrames = 500;
    for (std::uint32_t F = 10; F < 10 + LossFrames; ++F)
    {
        Frame40K[0] = static_cast<std::uint8_t>(F & 0xFFu);
        const auto Shards = Fragmenter.Fragment(F, Frame40K, false, F * 4166, 20);
        Check(Shards > 0, "fragmenter failed");
        // 每帧故意连续丢弃前 5 个分片（模拟 Wi-Fi 突发丢包），验证 100% 零重传瞬时恢复！
        bool Delivered = false;
        for (std::size_t S = 5; S < Shards; ++S)
        {
            if (Reassembler.PushShardInto(Fragmenter.PacketAt(S), ReusableOut))
            {
                Delivered = true;
                break;
            }
        }
        Check(Delivered && ReusableOut.RecoveredByFec && ReusableOut.FrameId == F &&
                ReusableOut.Payload.size() == Frame40K.size() && ReusableOut.Payload[0] == Frame40K[0],
            "zero-alloc burst-loss FEC recovery failed");
    }
    const auto ReasmSec = std::chrono::duration<double>(Steady::now() - ReasmT0).count();
    const double BurstRecoveryUsPerFrame = (ReasmSec * 1e6) / static_cast<double>(LossFrames);
    Check(Reassembler.RecoveredFrames() == LossFrames && Reassembler.DroppedFrames() == 0,
        "burst-loss FEC stats mismatch");

    // =========================================================================
    // Stage 3: 零 GStreamer AEAD + USO/UDP 直连引擎全链路基准
    // =========================================================================
    const DirectLanTransport::SessionKey Key{
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01,
        0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x20};
    const auto Loopback = *IPv4::Parse("127.0.0.1");

    const auto ColdStartBegin = Steady::now();
    DirectLanTransport Host(Loopback, 0, Key, true);
    DirectLanTransport Viewer(Loopback, 0, Key, false);
    Host.SetPeer({Loopback, Viewer.LocalPort()});
    Viewer.SetPeer({Loopback, Host.LocalPort()});

    Check(Host.SendVideoFrame(1, Frame40K, true, 1000, 25) > 0, "host failed to send first keyframe");
    bool GotFirst = false;
    for (int Spin = 0; Spin < 4000 && !GotFirst; ++Spin)
    {
        GotFirst = Viewer.PollVideoFrameInto(ReusableOut, 256);
    }
    const auto ColdStartMs =
        std::chrono::duration<double, std::milli>(Steady::now() - ColdStartBegin).count();
    Check(GotFirst && ReusableOut.Payload == Frame40K, "first direct-LAN video frame did not match");

    // 预热零冷启动热切换（ActivateSession → 首帧 4K 关键帧交付耗时）
    const DirectLanTransport::SessionKey HotKey{
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0,
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x1F};
    const auto WarmStartBegin = Steady::now();
    Host.ActivateSession({Loopback, Viewer.LocalPort()}, HotKey, true);
    Viewer.ActivateSession({Loopback, Host.LocalPort()}, HotKey, false);
    Check(Host.SendVideoFrame(1, Frame40K, true, 2000, 20) > 0, "warm-start keyframe send failed");
    bool GotWarmFirst = false;
    for (int Spin = 0; Spin < 4000 && !GotWarmFirst; ++Spin)
    {
        GotWarmFirst = Viewer.PollVideoFrameInto(ReusableOut, 256);
    }
    const auto WarmStartUs =
        std::chrono::duration<double, std::micro>(Steady::now() - WarmStartBegin).count();
    Check(GotWarmFirst && ReusableOut.Payload == Frame40K, "warm-start keyframe mismatch");

    // 4K@240Hz 四切片子帧流水线基准（240 帧 × 4 切片 = 960 个 10 KiB 切片）
    std::vector<double> SliceLatencyUs;
    SliceLatencyUs.reserve(960);
    std::vector<std::uint8_t> Slice10K(10 * 1024, 0x6Cu);
    for (std::uint32_t F = 10; F < 250; ++F)
    {
        for (std::uint8_t S = 0; S < 4; ++S)
        {
            Slice10K[0] = static_cast<std::uint8_t>((F + S) & 0xFFu);
            const auto T0 = Steady::now();
            Check(Host.SendVideoSlice(F, S, 4, Slice10K, F == 10 && S == 0, F * 4166u + S * 350u, 15) > 0,
                "4K240 slice send failed");
            bool GotSlice = false;
            for (int Spin = 0; Spin < 4000 && !GotSlice; ++Spin)
            {
                if (Viewer.PollVideoFrameInto(ReusableOut, 128) && ReusableOut.FrameId == F &&
                    ReusableOut.SliceIndex == S && ReusableOut.SliceCount == 4)
                {
                    Check(ReusableOut.Payload == Slice10K, "4K240 slice payload corrupted");
                    GotSlice = true;
                }
            }
            Check(GotSlice, "4K240 slice lost on loopback");
            SliceLatencyUs.push_back(std::chrono::duration<double, std::micro>(Steady::now() - T0).count());
        }
    }
    const double SliceMaxUs = *std::ranges::max_element(SliceLatencyUs);
    // 重置回主序列测试整帧 40 KiB 吞吐
    Host.ActivateSession({Loopback, Viewer.LocalPort()}, Key, true);
    Viewer.ActivateSession({Loopback, Host.LocalPort()}, Key, false);

    std::vector<double> FrameLatencyUs;
    FrameLatencyUs.reserve(240);
    const auto StreamStart = Steady::now();
    for (std::uint32_t FrameId = 2; FrameId <= 241; ++FrameId)
    {
        Frame40K[0] = static_cast<std::uint8_t>(FrameId & 0xFFu);
        Frame40K.back() = static_cast<std::uint8_t>((FrameId >> 8) & 0xFFu);
        const auto T0 = Steady::now();
        Check(Host.SendVideoFrame(FrameId, Frame40K, false, FrameId * 4166, 20) > 0, "send frame failed");
        bool Got = false;
        for (int Spin = 0; Spin < 4000 && !Got; ++Spin)
        {
            if (Viewer.PollVideoFrameInto(ReusableOut, 256) && ReusableOut.FrameId == FrameId)
            {
                Check(ReusableOut.Payload == Frame40K, "frame payload corrupted");
                Got = true;
            }
        }
        Check(Got, "direct-LAN frame lost on loopback");
        FrameLatencyUs.push_back(std::chrono::duration<double, std::micro>(Steady::now() - T0).count());
    }
    const auto StreamSec = std::chrono::duration<double>(Steady::now() - StreamStart).count();
    const double ThroughputMbps = (240.0 * Frame40K.size() * 8.0 / 1e6) / std::max(StreamSec, 1e-6);

    // =========================================================================
    // Stage 4: 无锁 SpscRing 吞吐 + 8000Hz 电竞鼠标 AEAD UDP 直发延迟
    // =========================================================================
    constexpr std::uint64_t RingOps = 200000;
    SpscRing<Input, 1024> InputRing;
    const auto RingT0 = Steady::now();
    std::thread InputProducer(
        [&]
        {
            for (std::uint64_t I = 0; I < RingOps; ++I)
            {
                const Input Ev{InputKind::RawRelativeMove, 2, static_cast<std::uint16_t>(-1)};
                while (!InputRing.TryPush(Ev))
                {
                }
            }
        });
    std::uint64_t Consumed = 0;
    Input Popped{};
    while (Consumed < RingOps)
    {
        if (InputRing.TryPop(Popped))
        {
            ++Consumed;
        }
    }
    InputProducer.join();
    const auto RingSec = std::chrono::duration<double>(Steady::now() - RingT0).count();
    const double RingMops = (static_cast<double>(RingOps) / 1e6) / std::max(RingSec, 1e-9);

    std::vector<double> InputLatencyUs;
    InputLatencyUs.reserve(2000);
    std::int32_t CumX = 0;
    std::int32_t CumY = 0;
    std::int32_t HostAppliedX = 0;
    std::int32_t HostAppliedY = 0;
    for (std::uint32_t Seq = 1; Seq <= 2000; ++Seq)
    {
        CumX += 3;
        CumY -= 2;
        FastInputDatagram InputPkt{Seq, CumX, CumY, 0, 0, FastInputHasRelative};
        const auto T0 = Steady::now();
        Check(Viewer.SendFastInput(InputPkt), "send fast input failed");
        bool Received = false;
        for (int Spin = 0; Spin < 2000 && !Received; ++Spin)
        {
            auto Polled = Host.PollReceive(64);
            for (const auto& D : Polled.PointerDeltas)
            {
                HostAppliedX += D.Dx;
                HostAppliedY += D.Dy;
                Received = true;
            }
        }
        Check(Received, "fast input not received");
        InputLatencyUs.push_back(std::chrono::duration<double, std::micro>(Steady::now() - T0).count());
    }
    Check(HostAppliedX == CumX && HostAppliedY == CumY, "host cumulative relative aim diverged");

    // =========================================================================
    // Stage 5: 真实 DXGI 桌面复制光标提取 + DirectFlip 能力探测 + 热路径缓存
    // =========================================================================
    bool DxgiCursorReady = false;
    if (!Synthetic)
    {
        DirectDxgiCursorCapture DxgiCursor(0);
        DxgiCursorReady = DxgiCursor.Ready();
        if (DxgiCursorReady)
            (void)DxgiCursor.PollCursorShape(0);
    }

    const auto DesktopT0 = Steady::now();
    std::size_t ActiveCount = 0;
    for (int I = 0; !Synthetic && I < 10000; ++I)
    {
        ActiveCount += lr::windows::UserDesktopActive() ? 1u : 0u;
    }
    const auto DesktopUs =
        std::chrono::duration<double, std::micro>(Steady::now() - DesktopT0).count();
    (void)ActiveCount;

    const auto HostStats = Host.ReadStats();
    const auto ViewerStats = Viewer.ReadStats();
    Check(HostStats.AuthFailures == 0 && ViewerStats.AuthFailures == 0,
        "unexpected AEAD auth failures");

    // =========================================================================
    // Stage 6: 极端弱网（25% 突发丢包 + 150ms 公网 Bufferbloat）自适应 FEC 与低内存水位验收
    // =========================================================================
    Host.ConfigureAdaptation(StreamProfile::WeakNetwork, 1500, 40000, 20000);
    const auto WeakNow = Clock::now();
    (void)Host.UpdateNetworkTelemetry({25.0, 2.0, 0.0, 0, 35000, MediaRoute::Internet}, WeakNow);
    const auto WeakDecision = Host.UpdateNetworkTelemetry(
        {175.0, 45.0, 0.25, 6, 8000, MediaRoute::Internet}, WeakNow + std::chrono::seconds(1));
    Check(WeakDecision.ExtremeWeakNetwork && WeakDecision.FecPercent >= 35 && WeakDecision.EnablePacing,
        "weak-network adaptation failed to engage high FEC and pacing");
    // 用弱网解算出的高比例 FEC 实测连续 10 帧 25% 丢包 100% 无损交付！
    DirectFragmenter WeakFrag;
    DirectVideoReassembler WeakReasm;
    AssembledVideoFrame WeakOut;
    for (std::uint32_t F = 1; F <= 10; ++F)
    {
        Frame40K[0] = static_cast<std::uint8_t>(F);
        const auto Total = WeakFrag.Fragment(F, Frame40K, F == 1, F * 16666, WeakDecision.FecPercent);
        const auto Hdr = DecodeDirectShardHeader(WeakFrag.PacketAt(0));
        Check(Hdr.has_value(), "weak-net shard header invalid");
        // 丢弃 25% 的数据分片（每 4 片丢 1 片），验证高比例 RS-FEC 零重传全额救回！
        bool Delivered = false;
        for (std::size_t S = 0; S < Total; ++S)
        {
            if (S < Hdr->DataShards && (S % 4u) == 0u)
            {
                continue;
            }
            if (WeakReasm.PushShardInto(WeakFrag.PacketAt(S), WeakOut))
            {
                Delivered = true;
                break;
            }
        }
        Check(Delivered && WeakOut.RecoveredByFec && WeakOut.Payload == Frame40K,
            "extreme 25% weak-network loss recovery failed");
    }
    // 验证选择性 NACK 请求生成：丢弃超出 FEC 冗余的分片后，CollectNackRequests 精确上报缺失数据分片并补齐恢复。
    {
        DirectFragmenter NackFrag;
        const auto TotalShards = NackFrag.Fragment(90001u, Frame40K, false, 1000u, 10u);
        Check(TotalShards >= 10, "NACK test fragmentation failed");
        DirectVideoReassembler NackReasm;
        AssembledVideoFrame NackOut;
        const std::size_t DropCount = 8; // 故意丢弃 8 片，远超 10% 冗余，仅靠 RS-FEC 无法恢复
        for (std::size_t S = DropCount; S < TotalShards; ++S)
        {
            Check(!NackReasm.PushShardInto(NackFrag.PacketAt(S), NackOut, 100000ull),
                "unexpected early assembly despite heavy shard drop");
        }
        std::vector<DirectNackRequest> Nacks;
        NackReasm.CollectNackRequests(105000ull, 4000ull, Nacks);
        Check(Nacks.size() == 1 && Nacks[0].FrameId == 90001u && (Nacks[0].MissingMask & 0xFFull) == 0xFFull,
            "CollectNackRequests missing expected shard bitmask");
        bool RecoveredAfterNack = false;
        for (std::size_t S = 0; S < DropCount && !RecoveredAfterNack; ++S)
        {
            if ((Nacks[0].MissingMask & (std::uint64_t{1} << S)) != 0 &&
                NackReasm.PushShardInto(NackFrag.PacketAt(S), NackOut, 106000ull))
            {
                RecoveredAfterNack = true;
            }
        }
        Check(RecoveredAfterNack && NackOut.Payload == Frame40K,
            "selective NACK shard retransmission did not reconstruct frame");
    }
    Host.TrimMemory();
    Viewer.TrimMemory();
    const auto TrimmedMemBytes = Host.ReadStats().MemoryBytes;

    // =========================================================================
    // Stage 7: 本机真机硬件 H.265 (HEVC 4:2:0) 与 H.265 真彩 4:4:4 (Y444 零拷贝显存) WebRTC 回环实测
    // =========================================================================
    CheckLateJoin(Key, Loopback);
    auto RunHardwareLoopback = [](VideoCodec Codec, VideoChroma Chroma, StreamProfile Profile,
                                   unsigned Width, unsigned Height, unsigned Fps, unsigned Kbps,
                                   const char* Label)
    {
        VideoConfig Cfg;
        Cfg.Codec = Codec;
        Cfg.Chroma = Chroma;
        Cfg.Profile = Profile;
        Cfg.MaxWidth = Width;
        Cfg.MaxHeight = Height;
        Cfg.Fps = Fps;
        Cfg.Kbps = Kbps;
        Cfg.JitterMs = 4;
        const IPv4 Local{0x7f000001};
        auto Sender = std::make_unique<Endpoint>(
            Options{true, Cfg, Local, Local, nullptr, 0, true, {}, [] {}});
        auto Receiver = std::make_unique<Endpoint>(
            Options{false, Cfg, Local, Local, nullptr, 0, false, {}, [] {}});
        Sender->Start();
        Receiver->Start();
        Sender->Offer();
        std::optional<std::string> Offer;
        std::optional<std::string> Answer;
        bool RemoteOfferSet = false;
        const auto Deadline = Clock::now() + std::chrono::seconds(10);
        while (Clock::now() < Deadline)
        {
            Sender->Poll();
            Receiver->Poll();
            if (!Offer)
            {
                Offer = Sender->LocalDescription();
            }
            if (Offer && !RemoteOfferSet)
            {
                Receiver->SetRemote(*Offer);
                RemoteOfferSet = true;
            }
            if (Offer && !Answer)
            {
                Answer = Receiver->LocalDescription();
            }
            if (Answer)
            {
                Sender->SetRemote(*Answer);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        Check(Offer && Answer, Label);
        const auto TargetFrames = Fps >= 200 ? 60u : 12u;
        const auto FrameDeadline = Clock::now() + std::chrono::seconds(10);
        std::optional<Steady::time_point> FirstFrameAt;
        std::uint64_t FirstFrameCount = 0;
        while (Clock::now() < FrameDeadline)
        {
            Sender->Poll();
            Receiver->Poll();
            const auto Count = Receiver->ReadStats().Frames;
            if (!FirstFrameAt && Count > 0)
            {
                FirstFrameAt = Steady::now();
                FirstFrameCount = Count;
            }
            if (Count >= TargetFrames)
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto SendStats = Sender->ReadStats();
        const auto RecvStats = Receiver->ReadStats();
        Check(RecvStats.Frames >= TargetFrames, Label);
        double MeasuredFps = 0.0;
        if (FirstFrameAt && RecvStats.Frames > FirstFrameCount)
        {
            const double ElapsedSec =
                std::chrono::duration<double>(Steady::now() - *FirstFrameAt).count();
            MeasuredFps = static_cast<double>(RecvStats.Frames - FirstFrameCount) /
                std::max(ElapsedSec, 1e-6);
        }
        return std::tuple{SendStats.Backend, RecvStats.Backend, RecvStats.Caps, RecvStats.Frames,
            MeasuredFps};
    };

    const bool HasHevc420 = SupportsHevcVideo(true, 1920, 1080, false) &&
        SupportsHevcVideo(false, 1920, 1080, false);
    const bool HasHevc444 = SupportsHevcVideo(true, 1920, 1080, true) &&
        SupportsHevcVideo(false, 1920, 1080, true);
    const bool HasHevc4k240 = SupportsHevcVideo(true, 3840, 2160, false) &&
        SupportsHevcVideo(false, 3840, 2160, false);
    std::string Hevc420Report = "unavailable";
    std::string Hevc444Report = "unavailable";
    std::string Hevc4k240Report = "unavailable";
    if (HasHevc420)
    {
        const auto [Enc, Dec, Caps, Frames, Fps] = RunHardwareLoopback(VideoCodec::Hevc, VideoChroma::Yuv420,
            StreamProfile::GamingHighLoad, 1920, 1080, 60, 18000, "HEVC 4:2:0 hardware loopback failed");
        Hevc420Report = Enc + " -> " + Dec + " (frames=" + std::to_string(Frames) + ")";
    }
    if (HasHevc444)
    {
        const auto [Enc, Dec, Caps, Frames, Fps] = RunHardwareLoopback(VideoCodec::Hevc, VideoChroma::Yuv444,
            StreamProfile::TrueColorText, 1920, 1080, 60, 32000,
            "HEVC 4:4:4 True Color hardware loopback failed");
        Check(Caps.find("Y444") != std::string::npos, "HEVC True Color did not negotiate Y444 caps");
        Hevc444Report = Enc + " -> " + Dec + " (Y444, frames=" + std::to_string(Frames) + ")";
    }
    if (HasHevc4k240)
    {
        const auto [Enc, Dec, Caps, Frames, Fps] = RunHardwareLoopback(VideoCodec::Hevc, VideoChroma::Yuv420,
            StreamProfile::LanUltraLowLatency, 3840, 2160, 240, 80000,
            "HEVC 4K240 4-slice hardware loopback failed");
        Hevc4k240Report = Enc + " -> " + Dec + " (4K240 4-slice, frames=" + std::to_string(Frames) +
            ", measured_fps=" + std::to_string(static_cast<int>(Fps + 0.5)) + ")";
    }

    // =========================================================================
    // Stage 6b: DirectSenderBbr 瓶颈上限学习 + 静止防反弹 + 拥塞即时止血校验
    // =========================================================================
    {
        auto T = lr::Clock::now();
        lr::media::detail::DirectSenderBbr Bbr(200000);
        unsigned CurKbps = 200000;
        // 1) 在 85 Mbps 真实瓶颈链路上突发丢包：必须立即（免 600ms 冷却）降码并锁定瓶颈。
        const auto Cut = Bbr.OnFeedback({58800, 12, 85000}, 200000, CurKbps, T);
        Check(Cut.has_value() && *Cut < 80000, "BBR did not immediately cut bitrate below bottleneck");
        CurKbps = *Cut;
        Check(Bbr.BottleneckKbps >= 70000 && Bbr.BottleneckKbps <= 85000,
            "BBR failed to learn real link bottleneck");
        // 2) 静止桌面 20 个窗口（RxKbps=0, RTT=1.7ms）：绝不可虚假拉回 200 Mbps！
        for (int W = 0; W < 20; ++W)
        {
            T += std::chrono::milliseconds(200);
            const auto IdleNext = Bbr.OnFeedback({1700, 0, 0}, 200000, CurKbps, T);
            Check(!IdleNext.has_value(), "BBR spuriously ramped bitrate during idle app-limited desktop");
        }
        // 3) 满载拖拽零丢包（RxKbps=CurKbps*80%, RTT=1.8ms）：应温和恢复至 BottleneckKbps 附近而不冲回 200M。
        for (int W = 0; W < 6; ++W)
        {
            T += std::chrono::milliseconds(300);
            if (const auto SatNext = Bbr.OnFeedback({1800, 0, (CurKbps * 80u) / 100u}, 200000, CurKbps, T))
            {
                CurKbps = *SatNext;
            }
        }
        Check(CurKbps >= 70000 && CurKbps <= 90000,
            "BBR saturated recovery escaped learned bottleneck ceiling");
        // 4) 低流量干净 RTT 随机丢包（RxKbps=14000, RTT=1.8ms）：绝不可污染瓶颈把码率打到 11 Mbps 糊画！
        lr::media::detail::DirectSenderBbr CleanBbr(100000);
        const auto Mild = CleanBbr.OnFeedback({1800, 2, 14000}, 100000, 100000, T, false);
        Check(CleanBbr.BottleneckKbps == 0, "low-traffic random loss poisoned bottleneck ceiling");
        Check(!Mild.has_value() || *Mild >= 90000, "low-traffic random loss crushed bitrate");
        // 5) 无线 75 Mbps 真实物理撞墙（即便上层透传旧标志也绝不可无视拥塞硬灌 200M 撑爆路由器）：
        const auto WallCut = Bbr.OnFeedback({58800, 12, 75000}, 200000, 200000, T, true);
        Check(WallCut.has_value() && *WallCut < 100000 && Bbr.BottleneckKbps <= 80000,
            "physical link congestion failed to cap bitrate below 200M wall");
    }

    std::cout << std::fixed << std::setprecision(3)
              << "=== Stage-by-Stage Hardware-Limit Benchmark ===\n"
              << "  [Stage 1] RS-FEC SIMD backend           = " << ReedSolomonFec::ActiveSimdBackend() << "\n"
              << "  [Stage 1] RS-FEC 40KiB (32+6) time      = " << FecUsPerFrame << " us/frame\n"
              << "  [Stage 1] RS-FEC payload throughput     = " << FecPayloadGBps << " GB/s (GF matrix "
              << FecMatrixGBps << " GB/s)\n"
              << "  [Stage 2] Zero-alloc 5-shard burst loss = " << BurstRecoveryUsPerFrame
              << " us/frame (500/500 recovered, 0 dropped)\n"
              << "  [Stage 3] Cold start / Warm start 1st   = " << ColdStartMs << " ms / "
              << WarmStartUs << " us (" << (WarmStartUs / 1000.0) << " ms)\n"
              << "  [Stage 3] 40KiB 4K Frame-AEAD+USO p50/95= " << Percentile(FrameLatencyUs, 0.50)
              << " / " << Percentile(FrameLatencyUs, 0.95) << " us (max="
              << *std::ranges::max_element(FrameLatencyUs) << " us)\n"
              << "  [Stage 3] 4K240 4-Slice p50/p99/MAX     = " << Percentile(SliceLatencyUs, 0.50)
              << " / " << Percentile(SliceLatencyUs, 0.99) << " / " << SliceMaxUs << " us\n"
              << "  [Stage 3] 4K loopback throughput        = " << ThroughputMbps << " Mbps (USO tx="
              << HostStats.UsoBatchesSent << ", URO rx=" << ViewerStats.UroBatchesReceived << ")\n"
              << "  [Stage 4] SpscRing lock-free throughput = " << RingMops << " M ops/sec\n"
              << "  [Stage 4] Fast input AEAD UDP p50/p95   = " << Percentile(InputLatencyUs, 0.50)
              << " / " << Percentile(InputLatencyUs, 0.95) << " us\n";
    if (Synthetic)
    {
        std::cout << "  [Stage 5] desktop probes skipped\n";
    }
    else
    {
        std::cout << "  [Stage 5] UserDesktopActive 10k calls   = " << DesktopUs << " us ("
                  << (DesktopUs / 10000.0) << " us/call)\n"
                  << "  [Stage 5] DXGI cursor duplication ready = " << (DxgiCursorReady ? "true" : "false") << "\n"
                  << "  [Stage 5] DXGI 1.5 ALLOW_TEARING        = "
                  << (SupportsLowLatencyDirectFlip() ? "true" : "false") << "\n";
    }
    std::cout << "  [Stage 6] Extreme 25% weak-net FEC      = " << WeakDecision.FecPercent
              << "% (10/10 frames 100% recovered, trimmed_mem=" << (TrimmedMemBytes / 1024.0) << " KiB)\n"
              << "  [Stage 7] HEVC 1080p60 HW loopback      = " << Hevc420Report << "\n"
              << "  [Stage 7] HEVC True Color 4:4:4 HW      = " << Hevc444Report << "\n"
              << "  [Stage 7] HEVC 4K240 4-slice HW         = " << Hevc4k240Report << "\n";
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
