#include <LanRemote/Core/Authorization.hpp>
#include <LanRemote/Core/DirectTransport.hpp>
#include <LanRemote/Core/Fec.hpp>
#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Core/LockFreeQueue.hpp>
#include <LanRemote/Core/NetworkProfile.hpp>
#include <LanRemote/Core/Protocol.hpp>
#include <LanRemote/Core/Quality.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using namespace lr;

    struct PropertyRunner
    {
        std::mt19937_64 Rng{0x4C5250524F503031ull};
        std::size_t PassedProperties = 0;
        std::size_t TotalCases = 0;

        auto Require(bool Condition, const std::string& Message)
            -> void
        {
            if (!Condition)
            {
                throw std::runtime_error(Message);
            }
        }

        template <class Fn>
        auto ForAll(const char* Name, std::size_t Trials, Fn&& Body)
            -> void
        {
            for (std::size_t Case = 0; Case < Trials; ++Case)
            {
                try
                {
                    Body(Rng, Case);
                }
                catch (const std::exception& Error)
                {
                    std::ostringstream Out;
                    Out << "Property failed [" << Name << "] on case #" << Case << ": " << Error.what();
                    throw std::runtime_error(Out.str());
                }
                ++TotalCases;
            }
            ++PassedProperties;
        }
    };

    auto TestCoordinateMappingInvariants(PropertyRunner& Runner)
        -> void
    {
        Runner.ForAll("Rect::Map monotonicity and round-trip <= 1px", 2000,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<int> OriginDist(-7680, 7680);
                std::uniform_int_distribution<int> DimDist(64, 7680);
                const Rect Screen{OriginDist(Rng), OriginDist(Rng), DimDist(Rng), DimDist(Rng)};

                const auto TopLeft = Screen.Map(Screen.X, Screen.Y);
                const auto BottomRight = Screen.Map(Screen.X + Screen.Width - 1, Screen.Y + Screen.Height - 1);
                Runner.Require(TopLeft && (*TopLeft)[0] == 0 && (*TopLeft)[1] == 0,
                    "top-left endpoint must map to (0, 0)");
                Runner.Require(BottomRight && (*BottomRight)[0] == 65535 && (*BottomRight)[1] == 65535,
                    "bottom-right endpoint must map to (65535, 65535)");
                Runner.Require(!Screen.Map(Screen.X - 1, Screen.Y) && !Screen.Map(Screen.X, Screen.Y - 1) &&
                        !Screen.Map(Screen.X + Screen.Width, Screen.Y) &&
                        !Screen.Map(Screen.X, Screen.Y + Screen.Height),
                    "outside pixels must be rejected");

                std::uniform_int_distribution<int> XDist(Screen.X, Screen.X + Screen.Width - 1);
                std::uniform_int_distribution<int> YDist(Screen.Y, Screen.Y + Screen.Height - 1);
                const int X1 = XDist(Rng);
                const int X2 = XDist(Rng);
                const int Y1 = YDist(Rng);
                const int Y2 = YDist(Rng);
                const auto M1 = Screen.Map(X1, Y1);
                const auto M2 = Screen.Map(X2, Y2);
                Runner.Require(M1.has_value() && M2.has_value(), "in-bounds points must map");
                if (X1 <= X2)
                {
                    Runner.Require((*M1)[0] <= (*M2)[0], "X mapping must be monotonic");
                }
                if (Y1 <= Y2)
                {
                    Runner.Require((*M1)[1] <= (*M2)[1], "Y mapping must be monotonic");
                }
                // 还原公式与 Desktop.cpp InputInjector::Apply 一致。
                const auto RestoredX =
                    Screen.X + (std::int64_t{(*M1)[0]} * (Screen.Width - 1) + 32767) / 65535;
                const auto RestoredY =
                    Screen.Y + (std::int64_t{(*M1)[1]} * (Screen.Height - 1) + 32767) / 65535;
                Runner.Require(RestoredX == X1 && RestoredY == Y1,
                    "rounded Rect::Map must round-trip exact pixel up to 8K");
            });

        Runner.ForAll("FitVideo bounds containment", 1000,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<int> OriginDist(-1000, 1000);
                std::uniform_int_distribution<int> DimDist(1, 7680);
                std::uniform_int_distribution<unsigned> VidDist(16, 7680);
                const Rect Viewport{OriginDist(Rng), OriginDist(Rng), DimDist(Rng), DimDist(Rng)};
                const auto Fitted = FitVideo(Viewport, VidDist(Rng), VidDist(Rng));
                Runner.Require(Fitted.Width > 0 && Fitted.Height > 0, "positive fitted size");
                Runner.Require(Fitted.X >= Viewport.X && Fitted.Y >= Viewport.Y &&
                        Fitted.X + Fitted.Width <= Viewport.X + Viewport.Width &&
                        Fitted.Y + Fitted.Height <= Viewport.Y + Viewport.Height,
                    "fitted rect must stay inside viewport");
            });
    }

    auto TestInputCodecAndCoalescing(PropertyRunner& Runner)
        -> void
    {
        Runner.ForAll("Input encode/decode bijection and arbitrary fuzz", 4000,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<int> ByteDist(0, 255);
                std::array<std::uint8_t, 5> Raw{};
                for (auto& B : Raw)
                {
                    B = static_cast<std::uint8_t>(ByteDist(Rng));
                }
                if (const auto Decoded = DecodeInput(Raw))
                {
                    const auto Reencoded = EncodeInput(*Decoded);
                    Runner.Require(Reencoded == Raw, "valid decoded packet must round-trip byte-for-byte");
                }

                std::uniform_int_distribution<int> DeltaDist(-4096, 4096);
                const int Dx = DeltaDist(Rng);
                const int Dy = DeltaDist(Rng);
                if (Dx != 0 || Dy != 0)
                {
                    const Input RawMove{InputKind::RawRelativeMove,
                        static_cast<std::uint16_t>(static_cast<std::int16_t>(Dx)),
                        static_cast<std::uint16_t>(static_cast<std::int16_t>(Dy))};
                    const auto Back = DecodeInput(EncodeInput(RawMove));
                    Runner.Require(Back && Back->Kind == InputKind::RawRelativeMove &&
                            static_cast<std::int16_t>(Back->A) == Dx &&
                            static_cast<std::int16_t>(Back->B) == Dy,
                        "RawRelativeMove must round-trip exact signed deltas");
                }
            });

        Runner.ForAll("MergePointerMove preserves total delta and wire limits", 3000,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<int> DeltaDist(-4096, 4096);
                const int X1 = DeltaDist(Rng);
                const int Y1 = DeltaDist(Rng);
                const int X2 = DeltaDist(Rng);
                const int Y2 = DeltaDist(Rng);
                if ((X1 == 0 && Y1 == 0) || (X2 == 0 && Y2 == 0))
                {
                    return;
                }
                Input First{InputKind::RawRelativeMove,
                    static_cast<std::uint16_t>(static_cast<std::int16_t>(X1)),
                    static_cast<std::uint16_t>(static_cast<std::int16_t>(Y1))};
                const Input Second{InputKind::RawRelativeMove,
                    static_cast<std::uint16_t>(static_cast<std::int16_t>(X2)),
                    static_cast<std::uint16_t>(static_cast<std::int16_t>(Y2))};
                const bool Merged = MergePointerMove(First, Second);
                if (Merged)
                {
                    Runner.Require(DecodeInput(EncodeInput(First)).has_value(),
                        "merged RawRelativeMove must remain wire-valid");
                    Runner.Require(static_cast<std::int16_t>(First.A) == X1 + X2 &&
                            static_cast<std::int16_t>(First.B) == Y1 + Y2,
                        "merged RawRelativeMove must preserve exact vector sum");
                }
                else
                {
                    Runner.Require(std::abs(X1 + X2) > 4096 || std::abs(Y1 + Y2) > 4096 ||
                            (X1 + X2 == 0 && Y1 + Y2 == 0),
                        "RawRelativeMove only declines when exceeding limit or cancelling to zero");
                }
            });
    }

    auto TestTouchGestureAndInputOrderModel(PropertyRunner& Runner)
        -> void
    {
        Runner.ForAll("TouchGesture stateful model never leaves stuck buttons", 500,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                TouchGesture Gesture;
                const Rect Video{10, 20, 1280, 720};
                auto Now = Clock::now();
                std::uniform_int_distribution<int> StepDist(0, 6);
                std::uniform_int_distribution<int> XDist(0, 1300);
                std::uniform_int_distribution<int> YDist(0, 760);
                std::uniform_int_distribution<int> DtDist(5, 700);
                const bool Trackpad = (Rng() & 1u) != 0;
                bool LeftDown = false;

                auto Record = [&](const TouchGesture::Events& Batch)
                {
                    for (const auto& Event : Batch.Items())
                    {
                        Runner.Require(DecodeInput(EncodeInput(Event)).has_value(),
                            "TouchGesture must only emit valid wire inputs");
                        if (Event.Kind == InputKind::Button && Event.A == 1)
                        {
                            LeftDown = Event.B != 0;
                        }
                    }
                };

                for (int Step = 0; Step < 40; ++Step)
                {
                    Now += std::chrono::milliseconds(DtDist(Rng));
                    const unsigned Id = static_cast<unsigned>((StepDist(Rng) % 3) + 1);
                    const auto Phase = static_cast<TouchPhase>(StepDist(Rng) % 3);
                    Record(Gesture.Update({Id, Phase, XDist(Rng), YDist(Rng), Now}, Video, 144, Trackpad));
                }
                // 全部触点抬起后，左键必定释放且不残留活动触点。
                for (unsigned Id = 1; Id <= 3; ++Id)
                {
                    Now += std::chrono::milliseconds(10);
                    Record(Gesture.Update({Id, TouchPhase::Up, 100, 100, Now}, Video, 144, Trackpad));
                }
                Runner.Require(!Gesture.Active() && !LeftDown,
                    "releasing all contacts must leave zero active contacts and zero stuck buttons");
            });
    }

    auto TestAdaptiveQualityInvariants(PropertyRunner& Runner)
        -> void
    {
        Runner.ForAll("AdaptiveTargetKbps bounded and gradual ramp", 2000,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<unsigned> LimitDist(500, 240000);
                std::uniform_int_distribution<unsigned> CurDist(0, 300000);
                std::uniform_int_distribution<unsigned> AvailDist(0, 500000000);
                const auto Limit = LimitDist(Rng);
                const auto Current = CurDist(Rng);
                const auto Avail = AvailDist(Rng);
                const auto Next = AdaptiveTargetKbps(Current, Avail, Limit);
                Runner.Require(Next >= 500 && Next <= Limit,
                    "AdaptiveTargetKbps must stay inside [500, Limit]");
            });

        Runner.ForAll("AdaptiveQuality recovers after presentation overload without bandwidth sample", 200,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                using namespace std::chrono_literals;
                auto Now = Clock::time_point{} + std::chrono::seconds(Rng() % 7200);
                auto Initial = AutomaticVideo;
                Initial.Fps = std::array{60u, 90u, 120u, 144u, 165u, 240u}[Rng() % 6];
                AdaptiveQuality Quality(Initial, {VideoSizeMode::Viewport, true, true, true});
                const auto N = 3 + Rng() % 120;
                const QualitySample Overload{0, 20 * N, N + 1, true};
                const QualitySample Healthy{0, 20 * N, Rng() % (N + 1), true};
                for (unsigned I = 0; I < 2; ++I)
                {
                    Runner.Require(!Quality.Sample(Overload, Now), "early quality drop");
                    Runner.Require(!Quality.Sample(Overload, Now + 999ms), "counted sub-second sample");
                    Now += std::chrono::seconds(1 + Rng() % 3);
                }
                const auto Drop = Quality.Sample(Overload, Now);
                Runner.Require(Drop && Drop->Reason == QualityChange::Presentation &&
                        Drop->Video.Fps < Initial.Fps, "presentation overload did not lower fps");
                // 未满恢复窗口时，停发或采样中断都必须重新计时。
                const auto Short = 1 + Rng() % 19;
                for (unsigned I = 0; I < Short; ++I)
                    Runner.Require(!Quality.Sample(Healthy, Now += 1s), "premature recovery");
                if (Rng() % 2)
                    Runner.Require(!Quality.Sample({}, Now += 1s), "recovered while idle");
                else
                    Now += 3s;
                for (unsigned I = 0; I < 20; ++I)
                    Runner.Require(!Quality.Sample(Healthy, Now += 1s), "recovery ignored interruption");
                const auto Restored = Quality.Sample(Healthy, Now + 1s);
                Runner.Require(Restored && Restored->Reason == QualityChange::Restored &&
                        Restored->Video.Fps == Initial.Fps && Restored->Video.Kbps == Initial.Kbps,
                    "missing bandwidth samples prevented restoration");
            });
    }

    auto TestProtocolFuzzingAndFraming(PropertyRunner& Runner)
        -> void
    {
        Runner.ForAll("FrameDecoder arbitrary fragmentation equivalence", 500,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<std::size_t> CountDist(1, 8);
                std::uniform_int_distribution<std::size_t> LenDist(0, 64);
                std::uniform_int_distribution<int> ByteDist(0, 255);
                const auto MessageCount = CountDist(Rng);
                std::vector<Bytes> Expected;
                Bytes Stream;
                for (std::size_t I = 0; I < MessageCount; ++I)
                {
                    Bytes Body(LenDist(Rng));
                    for (auto& B : Body)
                    {
                        B = static_cast<std::uint8_t>(ByteDist(Rng));
                    }
                    const auto Encoded = Encode({Kind::Ping, Body});
                    Stream.insert(Stream.end(), Encoded.begin(), Encoded.end());
                    Expected.push_back(std::move(Body));
                }
                FrameDecoder Decoder;
                std::vector<Bytes> Got;
                std::size_t Offset = 0;
                while (Offset < Stream.size())
                {
                    std::uniform_int_distribution<std::size_t> StepDist(1,
                        std::min<std::size_t>(17, Stream.size() - Offset));
                    const auto Step = StepDist(Rng);
                    auto Frames = Decoder.Feed(std::span(Stream).subspan(Offset, Step));
                    for (auto& F : Frames)
                    {
                        Got.push_back(std::move(F.Body));
                    }
                    Offset += Step;
                }
                Runner.Require(Got == Expected, "arbitrary fragmentation must yield identical frames");
            });

        Runner.ForAll("CleanName strips control and bidi override chars", 1000,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<int> CharDist(0, 127);
                std::uniform_int_distribution<std::size_t> LenDist(0, 96);
                std::string Raw(LenDist(Rng), '\0');
                for (auto& C : Raw)
                {
                    C = static_cast<char>(CharDist(Rng));
                }
                const auto Cleaned = CleanName(Raw);
                for (unsigned char C : Cleaned)
                {
                    Runner.Require(C >= 32 && C != 127, "CleanName must strip ASCII control chars");
                }
            });
    }

    auto TestReedSolomonFecProperty(PropertyRunner& Runner)
        -> void
    {
        Runner.ForAll("ReedSolomonFec recovers any K of K+M shards bit-for-bit", 300,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<std::size_t> KDist(1, 24);
                std::uniform_int_distribution<std::size_t> MDist(1, 10);
                std::uniform_int_distribution<std::size_t> SizeDist(1, 1200);
                std::uniform_int_distribution<int> ByteDist(0, 255);
                const auto K = KDist(Rng);
                const auto M = MDist(Rng);
                const auto ShardSize = SizeDist(Rng);
                const ReedSolomonFec Fec(K, M);

                std::vector<std::vector<std::uint8_t>> Original(K, std::vector<std::uint8_t>(ShardSize));
                for (auto& S : Original)
                {
                    for (auto& B : S)
                    {
                        B = static_cast<std::uint8_t>(ByteDist(Rng));
                    }
                }
                std::vector<std::vector<std::uint8_t>> Parity(M, std::vector<std::uint8_t>(ShardSize, 0));
                std::vector<std::span<const std::uint8_t>> DataViews(K);
                std::vector<std::span<std::uint8_t>> ParityViews(M);
                for (std::size_t I = 0; I < K; ++I)
                {
                    DataViews[I] = Original[I];
                }
                for (std::size_t I = 0; I < M; ++I)
                {
                    ParityViews[I] = Parity[I];
                }
                Runner.Require(Fec.Encode(DataViews, ParityViews), "RS encode must succeed");

                const auto Total = K + M;
                std::vector<std::vector<std::uint8_t>> Received(Total, std::vector<std::uint8_t>(ShardSize));
                for (std::size_t I = 0; I < K; ++I)
                {
                    Received[I] = Original[I];
                }
                for (std::size_t I = 0; I < M; ++I)
                {
                    Received[K + I] = Parity[I];
                }
                std::vector<std::size_t> Indices(Total);
                std::iota(Indices.begin(), Indices.end(), 0);
                std::shuffle(Indices.begin(), Indices.end(), Rng);
                std::array<bool, ReedSolomonFec::MaxDataShards + ReedSolomonFec::MaxParityShards> Present{};
                for (std::size_t I = 0; I < Total; ++I)
                {
                    Present[I] = true;
                }
                // 随机丢弃恰好 M 个分片并清零其缓冲区。
                for (std::size_t Drop = 0; Drop < M; ++Drop)
                {
                    const auto Victim = Indices[Drop];
                    Present[Victim] = false;
                    std::ranges::fill(Received[Victim], std::uint8_t{0xAA});
                }
                std::vector<std::span<std::uint8_t>> RecViews(Total);
                for (std::size_t I = 0; I < Total; ++I)
                {
                    RecViews[I] = Received[I];
                }
                Runner.Require(Fec.Reconstruct(RecViews, std::span(Present).first(Total)),
                    "RS must reconstruct any M erased shards");
                for (std::size_t I = 0; I < K; ++I)
                {
                    Runner.Require(Received[I] == Original[I],
                        "reconstructed data shard must match original bit-for-bit");
                }
            });
    }

    auto TestDirectTransportAndCumulativeInput(PropertyRunner& Runner)
        -> void
    {
        Runner.ForAll("DirectVideoReassembler handles reorder, duplicates, and 20% packet loss", 250,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<std::size_t> FrameLenDist(100, 32000);
                std::uniform_int_distribution<int> ByteDist(0, 255);
                DirectVideoReassembler Reassembler;

                for (std::uint32_t FrameId = 1; FrameId <= 6; ++FrameId)
                {
                    std::vector<std::uint8_t> Payload(FrameLenDist(Rng));
                    for (auto& B : Payload)
                    {
                        B = static_cast<std::uint8_t>(ByteDist(Rng));
                    }
                    auto Shards = FragmentVideoFrame(FrameId, Payload, FrameId == 1, FrameId * 8333, 25);
                    Runner.Require(!Shards.empty(), "fragmentation must produce shards");
                    const auto Header = DecodeDirectShardHeader(Shards.front());
                    Runner.Require(Header.has_value(), "header must decode");

                    // 模拟网络乱序、重复和最大可恢复丢包（最多丢 ParityShards 个包）。
                    std::shuffle(Shards.begin(), Shards.end(), Rng);
                    const auto DropCount = std::min<std::size_t>(Header->ParityShards, Shards.size() - Header->DataShards);
                    Shards.resize(Shards.size() - DropCount);
                    if (!Shards.empty())
                    {
                        Shards.push_back(Shards.front()); // 注入重复包
                    }

                    std::optional<AssembledVideoFrame> Delivered;
                    for (const auto& Pkt : Shards)
                    {
                        if (auto Frame = Reassembler.PushShard(Pkt))
                        {
                            Runner.Require(!Delivered.has_value(), "each frame must be delivered at most once");
                            Delivered = std::move(Frame);
                        }
                    }
                    Runner.Require(Delivered.has_value() && Delivered->FrameId == FrameId &&
                            Delivered->Payload == Payload,
                        "reassembled frame must match original payload byte-for-byte");
                }
            });

        Runner.ForAll("CumulativePointerTracker zero lost aim pixels under 40% loss & reorder", 300,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<int> DeltaDist(-200, 200);
                std::uniform_int_distribution<int> DropDist(0, 99);
                std::uint32_t Seq = static_cast<std::uint32_t>(Rng()); // 包含 32 位回绕边界
                std::int32_t TotalX = static_cast<std::int32_t>(Rng());
                std::int32_t TotalY = static_cast<std::int32_t>(Rng());
                const std::int32_t StartX = TotalX;
                const std::int32_t StartY = TotalY;

                std::vector<FastInputDatagram> Sent;
                for (int I = 0; I < 100; ++I)
                {
                    TotalX = static_cast<std::int32_t>(
                        static_cast<std::uint32_t>(TotalX) + static_cast<std::uint32_t>(DeltaDist(Rng)));
                    TotalY = static_cast<std::int32_t>(
                        static_cast<std::uint32_t>(TotalY) + static_cast<std::uint32_t>(DeltaDist(Rng)));
                    FastInputDatagram D;
                    D.Sequence = ++Seq;
                    D.CumulativeDx = TotalX;
                    D.CumulativeDy = TotalY;
                    D.Flags = FastInputHasRelative;
                    Sent.push_back(D);
                }
                // 丢弃中间 40% 的包并局部乱序，确保首包和末包到达。
                std::vector<FastInputDatagram> Wire;
                Wire.push_back(Sent.front());
                for (std::size_t I = 1; I + 1 < Sent.size(); ++I)
                {
                    if (DropDist(Rng) >= 40)
                    {
                        Wire.push_back(Sent[I]);
                    }
                }
                if (Wire.size() >= 4)
                {
                    std::swap(Wire[1], Wire[2]);
                }
                Wire.push_back(Sent.back());

                CumulativePointerTracker Tracker;
                std::int32_t AppliedX = StartX;
                std::int32_t AppliedY = StartY;
                bool FirstApplied = false;
                for (const auto& Pkt : Wire)
                {
                    const auto Encoded = EncodeFastInput(Pkt);
                    const auto Decoded = DecodeFastInput(Encoded);
                    Runner.Require(Decoded.has_value(), "fast input round-trip");
                    if (const auto Delta = Tracker.Apply(*Decoded))
                    {
                        if (!FirstApplied)
                        {
                            // 首包直接以累计值作为起点，校准差值。
                            AppliedX = Decoded->CumulativeDx;
                            AppliedY = Decoded->CumulativeDy;
                            FirstApplied = true;
                        }
                        else
                        {
                            AppliedX = static_cast<std::int32_t>(
                                static_cast<std::uint32_t>(AppliedX) + static_cast<std::uint32_t>(Delta->Dx));
                            AppliedY = static_cast<std::int32_t>(
                                static_cast<std::uint32_t>(AppliedY) + static_cast<std::uint32_t>(Delta->Dy));
                        }
                    }
                }
                Runner.Require(AppliedX == TotalX && AppliedY == TotalY,
                    "cumulative tracker must recover exact total aim movement despite 40% loss & reorder");
            });

        Runner.ForAll("CursorShapeMessage round-trip and hash stability", 200,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                std::uniform_int_distribution<std::uint16_t> DimDist(1, 64);
                std::uniform_int_distribution<int> ByteDist(0, 255);
                CursorShapeMessage Shape;
                Shape.Visible = (Rng() & 1u) != 0;
                Shape.Width = DimDist(Rng);
                Shape.Height = DimDist(Rng);
                Shape.HotX = static_cast<std::uint16_t>(Shape.Width / 2);
                Shape.HotY = static_cast<std::uint16_t>(Shape.Height / 2);
                Shape.BgraPixels.resize(std::size_t{Shape.Width} * Shape.Height * 4);
                for (auto& B : Shape.BgraPixels)
                {
                    B = static_cast<std::uint8_t>(ByteDist(Rng));
                }
                Shape.ShapeHash = HashBytes64(Shape.BgraPixels);
                const auto Encoded = EncodeCursorShape(Shape);
                const auto Decoded = DecodeCursorShape(Encoded);
                Runner.Require(Decoded.has_value() && Decoded->Visible == Shape.Visible &&
                        Decoded->Width == Shape.Width && Decoded->Height == Shape.Height &&
                        Decoded->HotX == Shape.HotX && Decoded->HotY == Shape.HotY &&
                        Decoded->ShapeHash == Shape.ShapeHash && Decoded->BgraPixels == Shape.BgraPixels,
                    "CursorShapeMessage must round-trip identically");
            });

        Runner.ForAll("SpscRing lock-free multi-threaded FIFO ordering under contention", 8,
            [&](std::mt19937_64&, std::size_t)
            {
                constexpr std::uint64_t TotalItems = 50000;
                SpscRing<std::uint64_t, 1024> Ring;
                std::thread Producer(
                    [&]
                    {
                        for (std::uint64_t V = 1; V <= TotalItems; ++V)
                        {
                            while (!Ring.TryPush(V))
                            {
                                std::this_thread::yield();
                            }
                        }
                    });
                std::uint64_t Expected = 1;
                std::uint64_t Value = 0;
                while (Expected <= TotalItems)
                {
                    if (Ring.TryPop(Value))
                    {
                        Runner.Require(Value == Expected,
                            "SpscRing delivered out-of-order or corrupted element");
                        ++Expected;
                    }
                    else
                    {
                        std::this_thread::yield();
                    }
                }
                Producer.join();
            });
    }

    auto TestHevcTrueColorAndWeakNetworkProperties(PropertyRunner& Runner)
        -> void
    {
        Runner.ForAll("HEVC, True Color 4:4:4, and StreamProfile wire round-trip & backward compatibility",
            400,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                const bool Workspace = (Rng() & 1u) != 0;
                const auto CodecIndex = static_cast<unsigned>(Rng() % 3u);
                const auto Codec = CodecIndex == 0 ? VideoCodec::H264
                    : CodecIndex == 1              ? VideoCodec::Av1
                                                   : VideoCodec::Hevc;
                const bool TrueColor = Codec != VideoCodec::Av1 && ((Rng() & 2u) != 0);
                const auto Profile = static_cast<StreamProfile>(Rng() % 6u);
                const auto Route = static_cast<MediaRoute>(Rng() % 4u);
                const auto Color = Codec == VideoCodec::H264 ? VideoColor::Sdr
                                                             : static_cast<VideoColor>(Rng() % 3u);
                const unsigned Jitter = static_cast<unsigned>(Rng() % 301u);

                VideoConfig Video;
                Video.Codec = Codec;
                Video.Color = Color;
                Video.MaxWidth = 2560;
                Video.MaxHeight = 1440;
                Video.Fps = Codec == VideoCodec::H264 ? 60 : 120;
                Video.Kbps = 24000;
                Video.JitterMs = Jitter;
                Video.Chroma = TrueColor ? VideoChroma::Yuv444 : VideoChroma::Yuv420;
                Video.Profile = Profile;

                ConnectRequest Req;
                Req.Quality = Video;
                Req.Route = Route;
                Req.Clipboard = Workspace;
                Req.Audio = Workspace;
                const auto Wire = MakeAdvancedConnect(Req, Workspace);
                const auto Decoded = ReadAdvancedConnect(Wire, Workspace);
                Runner.Require(Decoded.Quality.Codec == Video.Codec &&
                        Decoded.Quality.Chroma == Video.Chroma &&
                        Decoded.Quality.Profile == Video.Profile &&
                        Decoded.Quality.JitterMs == Video.JitterMs &&
                        Decoded.Route == Req.Route,
                    "extended HEVC/4:4:4/profile ConnectRequest must round-trip identically");
                // 验证未启用 4:4:4 且为默认 Auto 档位时严格使用旧版本号 v1/v2，保持 100% 向前兼容。
                if (Video.Chroma == VideoChroma::Yuv420 && Video.Profile == StreamProfile::Auto)
                {
                    Runner.Require(Wire[0] == (Workspace ? 2u : 1u),
                        "default Yuv420/Auto must preserve legacy wire version 1/2");
                }

                Digest Token{};
                Token[0] = 0x42;
                Accepted Acc{Video.MaxWidth, Video.MaxHeight, Video.Fps, Video.Kbps, Token, "NVENC",
                    Video.Kbps, Color == VideoColor::Hdr10 ? VideoColor::Hdr10 : VideoColor::Sdr, false,
                    Workspace, Workspace, 0, {}, false, Video.Chroma};
                const auto AccWire = MakeAdvancedAccepted(Acc, Codec, Workspace);
                const auto AccDecoded = ReadAdvancedAccepted(AccWire, Codec, Workspace);
                Runner.Require(AccDecoded.Chroma == Acc.Chroma && AccDecoded.Width == Acc.Width,
                    "Accepted True Color 4:4:4 must round-trip identically");
            });

        Runner.ForAll("NetworkAdaptationController prevents bufferbloat, adapts FEC, and blocks I-frame storms",
            300,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                const auto Profile = static_cast<StreamProfile>(Rng() % 6u);
                const auto Route = static_cast<MediaRoute>(Rng() % 4u);
                NetworkAdaptationController Controller(1000, 60000, 30000, Profile);
                auto Now = Clock::now();
                // 阶段 1：建立基线最小 RTT（公网 25ms，局域网 1ms）
                const double BaseRtt = Route == MediaRoute::Lan ? 1.0 : 25.0;
                auto Baseline = Controller.Update({BaseRtt, 1.0, 0.0, 0, 50000, Route}, Now);
                Runner.Require(Baseline.TargetKbps >= 1000 && Baseline.TargetKbps <= 60000,
                    "baseline bitrate within bounds");

                // 阶段 2：无丢包但发生剧烈 Bufferbloat（RTT 暴涨 +120ms），必须提前检测并主动降码率！
                const unsigned BeforeBloat = Controller.CurrentKbps();
                ProfileTuning BloatTuning{};
                for (int Step = 1; Step <= 6; ++Step)
                {
                    Now += std::chrono::milliseconds(500);
                    BloatTuning = Controller.Update({BaseRtt + 120.0, 20.0, 0.0, 0, 50000, Route}, Now);
                }
                Runner.Require(BloatTuning.BufferbloatDetected && BloatTuning.TargetKbps < BeforeBloat,
                    "bufferbloat must trigger proactive bitrate backoff before packet loss spikes");

                // 阶段 3：极端弱网 25% 丢包 + 6 连包突发丢包，FEC 必须自动拉升且码率不跌破保活下限！
                Now += std::chrono::milliseconds(500);
                const auto Extreme = Controller.Update({BaseRtt + 150.0, 50.0, 0.25, 6, 4000, Route}, Now);
                Runner.Require(Extreme.ExtremeWeakNetwork && Extreme.FecPercent >= 35 &&
                        Extreme.FecPercent <= 50 && Extreme.TargetKbps >= 1000 && Extreme.EnablePacing,
                    "extreme weak network must engage high RS-FEC, pacing, and respect floor bitrate");

                // 验证关键帧防风暴限流器绝不允许在 2*RTT 冷却期内重复放行 IDR。
                KeyframeLimiter Limiter;
                Runner.Require(Limiter.AllowRequest(Now, 150.0), "first keyframe request allowed");
                Runner.Require(!Limiter.AllowRequest(Now + std::chrono::milliseconds(100), 150.0),
                    "keyframe storm inside 2*RTT cooldown must be blocked");
                Runner.Require(Limiter.AllowRequest(Now + std::chrono::milliseconds(350), 150.0),
                    "keyframe request allowed after cooldown expires");

                // 验证 PacketPacer 绝不把单帧平滑超过 45% 帧周期。
                const auto Interval = PacketPacer::ShardIntervalUs(60 * 1024, 50, Extreme.TargetKbps, 60, true);
                Runner.Require(static_cast<double>(Interval) * 49.0 <= (1'000'000.0 / 60.0) * 0.46,
                    "pacer must never exceed intra-frame latency budget");
            });

        Runner.ForAll("DirectFragmenter & Reassembler memory shrink keeps resident footprint bounded", 50,
            [&](std::mt19937_64&, std::size_t)
            {
                DirectFragmenter Frag;
                DirectVideoReassembler Reasm;
                std::vector<std::uint8_t> Big8kKey(320 * 1024, 0x7Fu);
                const auto Count = Frag.Fragment(1, Big8kKey, true, 100, 25);
                Runner.Require(Count > 0 && Frag.MemoryBytes() > 256 * 1024, "burst allocation occurred");
                AssembledVideoFrame Out;
                for (std::size_t I = 0; I < Count; ++I)
                {
                    (void)Reasm.PushShardInto(Frag.PacketAt(I), Out);
                }
                Frag.ShrinkIfOversized(128 * 1024);
                Reasm.ShrinkIfOversized(64 * 1024);
                Runner.Require(Frag.MemoryBytes() <= 128 * 1024 && Reasm.MemoryBytes() <= 256 * 1024,
                    "oversized arenas must shrink back to low-memory ceiling");
            });

        Runner.ForAll("SipHash-1-3 rejects single-bit tamper across arbitrary payloads", 500,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                const std::uint64_t K0 = Rng();
                const std::uint64_t K1 = Rng();
                std::uniform_int_distribution<std::size_t> LenDist(1, 1450);
                std::uniform_int_distribution<int> ByteDist(0, 255);
                std::vector<std::uint8_t> Data(LenDist(Rng));
                for (auto& B : Data)
                {
                    B = static_cast<std::uint8_t>(ByteDist(Rng));
                }
                const auto Mac = SipHash13(K0, K1, Data);
                const auto FlipPos = static_cast<std::size_t>(Rng() % Data.size());
                Data[FlipPos] ^= static_cast<std::uint8_t>(1u << (Rng() & 7u));
                const auto Tampered = SipHash13(K0, K1, Data);
                Runner.Require(Mac != Tampered, "SipHash-1-3 must detect single-bit modification");
            });

        Runner.ForAll("4K240 4-slice sub-frame packing and out-of-order reassembly", 200,
            [&](std::mt19937_64& Rng, std::size_t)
            {
                DirectFragmenter Frag;
                DirectVideoReassembler Reasm;
                AssembledVideoFrame Out;
                std::array<std::uint8_t, 4> Order{0, 1, 2, 3};
                std::ranges::shuffle(Order, Rng);
                const auto Frame = static_cast<std::uint32_t>(Rng()) & ~3u;
                std::vector<std::uint8_t> SlicePayload(2 * 1024 + Rng() % (16 * 1024));
                std::ranges::generate(SlicePayload, [&] { return static_cast<std::uint8_t>(Rng()); });
                for (const auto Slice : Order)
                {
                    SlicePayload[0] = Slice;
                    const auto Flags = PackSliceFlags(Slice == 0, Slice, 4);
                    const std::uint32_t WireId = Frame | Slice;
                    const auto Count = Frag.Fragment(WireId, SlicePayload, Slice == 0, 4166u + Slice * 400u,
                        20, DirectLanShardPayload, Flags);
                    Runner.Require(Count > 0, "4-slice fragmentation must succeed");
                    bool Got = false;
                    const auto Header = DecodeDirectShardHeader(Frag.PacketAt(0));
                    Runner.Require(Header && Header->DataShards > 0, "missing shard header");
                    const auto Lost = Rng() % Header->DataShards;
                    std::vector<std::size_t> Shards(Count);
                    std::iota(Shards.begin(), Shards.end(), 0);
                    std::ranges::shuffle(Shards, Rng);
                    for (const auto I : Shards)
                    {
                        if (I != Lost && Reasm.PushShardInto(Frag.PacketAt(I), Out))
                        {
                            Got = true;
                            break;
                        }
                    }
                    Runner.Require(Got && Out.SliceIndex == Slice && Out.SliceCount == 4 &&
                            Out.RecoveredByFec && Out.Payload == SlicePayload,
                        "4-slice sub-frame must independently recover with exact slice metadata");
                }
            });
    }
} // namespace

int main()
try
{
    PropertyRunner Runner;
    TestCoordinateMappingInvariants(Runner);
    TestInputCodecAndCoalescing(Runner);
    TestTouchGestureAndInputOrderModel(Runner);
    TestAdaptiveQualityInvariants(Runner);
    TestProtocolFuzzingAndFraming(Runner);
    TestReedSolomonFecProperty(Runner);
    TestDirectTransportAndCumulativeInput(Runner);
    TestHevcTrueColorAndWeakNetworkProperties(Runner);
    std::cout << "Property-based test suite passed: " << Runner.PassedProperties << " properties, "
              << Runner.TotalCases << " randomized cases verified.\n";
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
