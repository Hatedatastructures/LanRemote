/** @file
 * @brief 使用固定种子重放协议边界、跨序号乱序、选择性重发和纠错恢复。
 */
#include <LanRemote/Core/DirectTransport.hpp>
#include <LanRemote/Core/Fec.hpp>
#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Core/Protocol.hpp>
#include <LanRemote/Media/Detail/CaptureTiming.hpp>
#include <LanRemote/Media/Detail/FrameActivity.hpp>
#include <LanRemote/Media/Detail/FrameProgress.hpp>
#include <LanRemote/Media/Detail/InputRetries.hpp>
#include <LanRemote/Media/Detail/Sequence.hpp>
#include <LanRemote/PhoneControl/Detail/PhoneCommands.hpp>
#include <LanRemote/PhoneControl/Detail/PhonePcm.hpp>
#include <LanRemote/PhoneControl/Detail/PhoneTarget.hpp>
#include <LanRemote/Platform/Windows/Detail/FilePicker.hpp>
#include <LanRemote/Platform/Windows/Detail/Runtime/InputRoute.hpp>
#include <LanRemote/Terminal/Detail/OutputHistory.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <iterator>
#include <latch>
#include <limits>
#include <numeric>
#include <random>
#include <set>
#include <source_location>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace
{
    auto Check(bool Valid, std::source_location Site = std::source_location::current()) -> void
    {
        if (!Valid)
        {
            throw std::runtime_error(
                std::string(Site.function_name()) + " line " + std::to_string(Site.line()));
        }
    }

    /** @brief 用不回绕的 64 位集合核对 32 位序号窗口，包含重复、空洞、长跳和回绕。 */
    auto InputSequences(std::mt19937& Random) -> void
    {
        using namespace lr::media::detail;
        SequenceWindow Window;
        std::uint64_t Latest = 0xfffffffcULL;
        std::set<std::uint64_t> Seen;
        Check(Window.Accept(static_cast<std::uint32_t>(Latest)));
        Seen.insert(Latest);
        for (unsigned I = 0; I < 1024; ++I)
        {
            const auto Prior = static_cast<std::uint32_t>(Latest);
            const auto Delta = I < 6 ? 1 : static_cast<int>(Random() % 151) - 80;
            const auto Point =
                Delta < 0 ? Latest - static_cast<unsigned>(-Delta) : Latest + static_cast<unsigned>(Delta);
            const auto Id = static_cast<std::uint32_t>(Point);
            Check(NewerSequence(Id, Prior) == (Point > Latest));
            const bool Fresh = Point + 64 > Latest && Seen.insert(Point).second;
            Check(Window.Accept(Id) == Fresh);
            Check(!Window.Accept(Id));
            Latest = std::max(Latest, Point);
            const auto Head = static_cast<std::uint32_t>(Latest);
            Check(!Window.Accept(Head - 64));
            Check(!Window.Accept(Head + 0x80000000u));
        }
    }

    /** @brief 交叉切换移动、点击的发送路径。只允许附带同屏最新绝对坐标。 */
    auto InputRouting(std::mt19937& Random) -> void
    {
        using enum lr::InputKind;

        struct Sender
        {
            bool Ready = false;
            std::optional<lr::Input> Prefix;

            auto TrySend(lr::Input, std::uint16_t) const -> bool
            {
                return Ready;
            }

            auto TrySendReliable(lr::Input, std::uint16_t, std::optional<lr::Input> Point = {}) -> bool
            {
                Prefix = Ready ? Point : std::nullopt;
                return Ready;
            }
        };

        const auto Display = static_cast<unsigned>(Random() % 10);
        const lr::Input Last{Move, static_cast<std::uint16_t>(Random()),
            static_cast<std::uint16_t>(Random())};
        for (unsigned Mask = 0; Mask < 8; ++Mask)
        {
            for (const auto Edge : {Button, Wheel})
            {
                lr::windows::runtime::InputRoute Route;
                Sender Fast;
                Fast.Ready = (Mask & 1) != 0;
                Check(Route.Send(Fast, {Move, 1, 2}, Display).Sent == Fast.Ready);
                Fast.Ready = (Mask & 2) != 0;
                Check(Route.Send(Fast, Last, Display).Sent == Fast.Ready);
                Fast.Ready = (Mask & 4) != 0;
                const auto Result = Route.Send(Fast, {Edge, 1, 1}, Display);
                Check(Result.Sent == Fast.Ready && Fast.Prefix.has_value() == Fast.Ready);
                Check(Result.Before.has_value() == ((Mask & 6) == 2));
                for (const auto& Point : {Fast.Prefix, Result.Before})
                {
                    Check(!Point || lr::EncodeInput(*Point) == lr::EncodeInput(Last));
                }
                Check(!Route.Send(Fast, {Edge, 1, 0}, Display).Before && !Fast.Prefix);
            }
        }
        for (const auto Barrier : {RelativeMove, RawRelativeMove, Release, DisplayTarget})
        {
            lr::windows::runtime::InputRoute Route;
            Sender Fast{true, {}};
            Check(Route.Send(Fast, Last, Display).Sent);
            Check(Route.Send(Fast, {Button, 1, 1}, Display + 1).Sent && !Fast.Prefix);
            Check(Route.Send(Fast, {Barrier}, Display).Sent == (Barrier != DisplayTarget));
            Check(Route.Send(Fast, {Wheel}, Display).Sent && !Fast.Prefix);
        }
    }

    /** @brief 可靠输入的截止时间、确认与重试上限，使用虚拟到期时间，不依赖定时器精度。 */
    auto ReliableInput(std::mt19937& Random) -> void
    {
        using namespace std::chrono_literals;
        using Retries = lr::media::detail::InputRetries<32>;
        Retries Queue;
        Retries::Batch Due;
        const auto Never = Retries::Clock::time_point::max();
        const auto Success = [](const auto&) { return true; };
        const auto Failure = [](const auto&) { return false; };
        Retries::Packet Data{};
        for (auto& Byte : Data)
        {
            Byte = static_cast<std::uint8_t>(Random());
        }
        const std::uint32_t Seq = Random();
        const auto Start = Retries::Clock::now();
        Check(!Queue.Send(Seq, Data, Failure).Sent);
        const auto First = Queue.Send(Seq, Data, Success);
        Check(First.Sent && First.Wake);
        Queue.Collect(Start, true, Due);
        Check(!Due.Count && Due.Next >= Start + 15ms && Due.Next <= Retries::Clock::now() + 15ms);
        for (int Index = 1; Index <= 12; ++Index)
        {
            const auto At = Due.Next;
            Queue.Collect(At - 1ns, true, Due);
            Check(!Due.Count && Due.Next == At);
            Queue.Collect(At, true, Due);
            Check(Due.Count == 1 && Due.Packets[0] == Data && Due.Next == At + (Index <= 4 ? 15ms : 25ms));
        }
        Queue.Collect(Due.Next, true, Due);
        Check(!Due.Count && Due.Next == Never);

        // 容量边缘的失败写入不能挤掉已发包。任意顺序的重复确认只删目标序号。
        std::deque<Retries::Packet> Expected;
        for (unsigned I = 0; I < 128; ++I)
        {
            Data[0] = static_cast<std::uint8_t>(I);
            if (Random() % 5 == 0)
            {
                Check(!Queue.Send(Seq + I, Data, Failure).Sent);
                continue;
            }
            Check(Queue.Send(Seq + I, Data, Success).Sent);
            Expected.push_back(Data);
            if (Expected.size() > 64)
            {
                Expected.pop_front();
            }
        }
        for (unsigned I = 0; I < 128; ++I)
        {
            const auto Number = Random() % 128;
            Queue.Acknowledge(Seq + Number);
            std::erase_if(Expected, [Number](const auto& Packet) { return Packet[0] == Number; });
        }
        Queue.Collect(Retries::Clock::now() + 1s, true, Due);
        Check(Due.Count == Expected.size() &&
            std::ranges::equal(Expected, std::span(Due.Packets).first(Due.Count)));
        Queue.Collect(Due.Next, false, Due);
        Check(!Due.Count && Due.Next == Never);

        // 让确认线程在首次发送返回之前就绪，不能在登记前完成删除。
        std::latch Writing{1}, Confirming{1};
        std::jthread Receiver(
            [&]
            {
                Writing.wait();
                Confirming.count_down();
                Queue.Acknowledge(Seq);
            });
        Check(Queue
                .Send(Seq, Data,
                    [&](const auto&)
                    {
                        Writing.count_down();
                        Confirming.wait();
                        return true;
                    })
                .Sent);
        Receiver.join();
        Queue.Collect(Retries::Clock::now() + 1s, true, Due);
        Check(!Due.Count && Due.Next == Never);
        Check(Queue.Send(Seq, Data, Success).Wake);
        Queue.Clear();
        Queue.Collect(Retries::Clock::now() + 1s, true, Due);
        Check(!Due.Count && Due.Next == Never);
    }

    /** @brief 枚举九次排队、打开、关闭和退出操作。以独立五态模型检查模态窗口的所有权。 */
    auto FilePicker(std::mt19937& Random) -> void
    {
        using Picker = lr::windows::detail::FilePickerState;

        enum Stage
        {
            Idle,
            Queued,
            Showing,
            Closing,
            Closed
        };

        for (unsigned Trace = 0; Trace < (1u << 18); ++Trace)
        {
            Picker Actual;
            Picker::Request Expected{};
            auto State = Idle;
            for (unsigned Step = 0; Step < 9; ++Step)
            {
                switch ((Trace >> (Step * 2)) & 3)
                {
                case 0: {
                    const Picker::Request Request{Random(), Random(), (Random() & 1u) != 0};
                    Check(Actual.Queue(Request) == (State == Idle));
                    if (State == Idle)
                    {
                        Expected = Request;
                        State = Queued;
                    }
                    break;
                }
                case 1: {
                    const auto Request = Actual.Begin();
                    Check(Request.has_value() == (State == Queued));
                    if (Request)
                    {
                        Check(Request->Generation == Expected.Generation && Request->Id == Expected.Id &&
                            Request->Receiving == Expected.Receiving);
                        State = Showing;
                    }
                    break;
                }
                case 2:
                    Check(Actual.DeferClose() == (State == Showing || State == Closing));
                    if (State == Showing)
                    {
                        State = Closing;
                    }
                    break;
                case 3:
                    Check(Actual.Finish() == (State == Closing));
                    if (State == Closing || State == Showing)
                    {
                        State = State == Closing ? Closed : Idle;
                    }
                    break;
                }
                Check(Actual.Pending.has_value() == (State == Queued));
                Check(Actual.Generation.has_value() == (State == Showing || State == Closing));
                Check(!Actual.Generation || *Actual.Generation == Expected.Generation);
                Check(Actual.Closing == (State == Closing || State == Closed));
            }
        }
    }

    /** @brief 环形队列和独立线性模型按每个字节对照，覆盖溢出、合并、关停与重开。 */
    auto PhoneQueue(std::mt19937& Random) -> void
    {
        using namespace lr::phone::detail;
        PhoneCommands Queue;
        Queue.Start();
        std::vector<PhoneCommand> Expected;
        const auto Pop = [&]
        {
            const auto Cmd = Queue.Wait();
            Check(Cmd && Cmd->Type == Expected.front().Type && Cmd->Body == Expected.front().Body);
            Expected.erase(Expected.begin());
        };
        for (unsigned I = 0; I < 512; ++I)
        {
            if (!Expected.empty() && Random() % 4 == 0)
                Pop();
            const auto X = static_cast<std::uint8_t>(Random());
            const auto Y = static_cast<std::uint8_t>(Random());
            const auto Action = static_cast<std::uint8_t>(Random() % 5);
            if (Action == 4)
            {
                std::string Text(Random() % 260, static_cast<char>(X));
                Queue.Push(MsgText, Text);
                Expected.push_back({MsgText, std::move(Text)});
            }
            else
            {
                const auto A = std::min<std::uint8_t>(Action, 2);
                Queue.Push(MsgTouch, {A, 0, X, 0xff, Y, 0});
                const std::uint8_t Body[] = {A, 0, X, 0xff, Y, 0};
                if (A == 2 && !Expected.empty() && Expected.back().Type == MsgTouch &&
                    Expected.back().Body.front() == 2)
                    Expected.pop_back();
                Expected.push_back({MsgTouch, std::string(std::begin(Body), std::end(Body))});
            }
            if (Expected.size() == 65)
            {
                const auto Move = std::find_if(Expected.begin(), Expected.end(),
                    [](const PhoneCommand& Cmd) { return Cmd.Type == MsgTouch && Cmd.Body.front() == 2; });
                Expected.erase(Move == Expected.end() ? Expected.begin() : Move);
            }
        }
        while (!Expected.empty())
            Pop();
        Queue.Push(MsgKeyframe, {});
        const auto End = Queue.Wait();
        Check(End && End->Type == MsgKeyframe && End->Payload().empty());
        std::jthread Reader(
            [&]
            {
                while (Queue.Wait())
                {
                }
            });
        const auto Burst = Random() % 64;
        for (unsigned I = 0; I < Burst; ++I)
            Queue.Push(MsgKey, {0, 1, 0, 0});
        Queue.Stop();
        Reader.join();
        Queue.Push(MsgKey, {0, 1, 1, 0});
        Check(!Queue.Wait());
        Queue.Start();
        Queue.Push(MsgSetAudio, {1});
        const auto Fresh = Queue.Wait();
        Check(Fresh && Fresh->Type == MsgSetAudio);
    }

    /** @brief ba0b5f5 以线性队列为参考，检验 65 ms 上限、跨尾部拷贝与清空。 */
    auto PhoneAudio(std::mt19937& Random) -> void
    {
        using lr::phone::detail::PhonePcm;
        PhonePcm Queue;
        constexpr std::size_t Cap = 12480;
        static_assert(PhonePcm::Capacity == Cap);
        std::deque<std::uint8_t> Expected;
        lr::Bytes Packet(Cap * 2 + 9);
        std::ranges::generate(Packet, [&] { return static_cast<std::uint8_t>(Random()); });
        const auto Read = [&](std::size_t Limit)
        {
            lr::Bytes Out(Limit + 2, 0x7b);
            const auto Count = std::min(Expected.size(), Limit) & ~std::size_t{3};
            Check(Queue.Pop(std::span(Out).subspan(1, Limit)) == Count);
            Check(std::equal(Expected.begin(), Expected.begin() + Count, Out.begin() + 1));
            Check(Out.front() == 0x7b && Out[Count + 1] == 0x7b && Out.back() == 0x7b);
            Expected.erase(Expected.begin(), Expected.begin() + Count);
        };
        for (unsigned I = 0; I < 128; ++I)
        {
            if (Random() % 19 == 0)
            {
                Queue.Clear();
                Expected.clear();
            }
            const auto Size = I % 7 == 0 ? Random() % Packet.size() : Random() % 3841;
            const auto Bytes = std::span(Packet).last(Size);
            Queue.Push(Bytes);
            if (Expected.size() + Size > Cap)
            {
                const auto Keep = Size < Cap / 2 ? Cap / 2 - Size : 0;
                while (Expected.size() > Keep)
                {
                    for (int Byte = 0; Byte < 4 && !Expected.empty(); ++Byte)
                        Expected.pop_front();
                }
            }
            const auto Skip = Size > Cap ? (Size - Cap + 3) / 4 * 4 : 0;
            Expected.insert(Expected.end(), Bytes.begin() + Skip, Bytes.end());
            Check(Expected.size() <= Cap);
            Read(Random() % 3841);
        }
        Read(Cap + 8);
        Read(Cap);
    }

    /** @brief Windows 与 Linux 使用同一输出水位。整帧和分段写入都与线性历史逐字节相等。 */
    auto TerminalHistory(std::mt19937& Random) -> void
    {
        constexpr std::size_t Limit = 2 * 1024 * 1024;
        lr::terminal::OutputHistory History;
        lr::Bytes Source;
        for (const auto Size : {0u, 1u, 32767u, 32768u, 32769u, 1998846u, 1u, 1u, 8192u, 2097152u, 2097351u})
        {
            const auto Before = Source.size();
            Source.resize(Before + Size);
            auto Next = std::span(Source).subspan(Before);
            std::ranges::generate(Next, [&] { return static_cast<std::uint8_t>(Random()); });
            History.Append(Next);
            const auto End = Source.size();
            Check(History.Size() == End);
            const auto First = End - std::min(End, Limit);
            bool Refused = false;
            try
            {
                (void)History.Read(End + 1, true);
            }
            catch (const std::invalid_argument&)
            {
                Refused = true;
            }
            Check(Refused);
            for (const auto Offset : {std::size_t{0}, First, End, Before, Random() % (End + 1)})
            {
                const auto Start = std::max(First, Offset);
                const auto Count = std::min<std::size_t>(End - Start, 32768);
                for (const auto Prefix : std::array<std::uint8_t, 3>{0, 9, 255})
                {
                    const bool Eof = Prefix != 0;
                    const auto Block = History.Read(Offset, Eof, Prefix);
                    Check(Block.Offset == Start && Block.Ended == (Eof && Start + Count == End));
                    Check(Block.Data.size() == Count + Prefix);
                    Check(std::ranges::equal(std::span(Block.Data).subspan(Prefix),
                        std::span(Source).subspan(Start, Count)));
                }
            }
        }
    }

    /** @brief e0294fb 地址命中优先于名称，多个同型号候选仍按原始顺序返回。 */
    auto PhoneTarget(std::mt19937& Random) -> void
    {
        using namespace lr::phone::detail;
        std::array<UsbPhoneCandidate, 8> Phones;
        for (unsigned I = 0; I < Phones.size(); ++I)
        {
            const auto Suffix = std::to_string(I);
            Phones[I] = {"ID-" + Suffix, I % 2 ? "Pad" : "Handset", {}, "192.0.2." + Suffix};
        }
        std::ranges::shuffle(Phones, Random);
        for (const auto& Phone : Phones)
        {
            Check(SelectTargetCandidate(Phones, " \t" + Phone.WlanIp + "\r\n", "PAD") == &Phone);
            Check(SelectTargetCandidate(Phones, "", "id-" + Phone.Serial.substr(3)) == &Phone);
        }
        Check(SelectTargetCandidate(Phones, " ", "\t") == &Phones.front());
        Check(SelectTargetCandidate(Phones, "", " My pAD ") ==
            &*std::ranges::find(Phones, "Pad", &UsbPhoneCandidate::Model));
        Check(!SelectTargetCandidate(Phones, "192.0.2.99", "Other"));
        Check(!SelectTargetCandidate({}, "", ""));
        const auto One = std::span(Phones).first(1);
        Check(SelectTargetCandidate(One, "", "Other") == &Phones.front());
        Check(!SelectTargetCandidate(One, "192.0.2.99", "Other"));
    }

    /** @brief 08fbd51 所有已登记消息均可跨分片传递，含最后一种性能控制帧。 */
    auto Framing(std::mt19937& Random) -> void
    {
        lr::Bytes Stream;
        constexpr auto Last = static_cast<unsigned>(lr::Kind::StreamPerfControl);
        for (unsigned I = 1; I <= Last; ++I)
        {
            const auto Frame = lr::Encode({static_cast<lr::Kind>(I), lr::Bytes(I % 13, std::uint8_t(I))});
            Stream.insert(Stream.end(), Frame.begin(), Frame.end());
        }
        lr::FrameDecoder Decoder;
        unsigned Seen = 0;
        auto Input = std::span<const std::uint8_t>(Stream);
        while (!Input.empty())
        {
            const auto Count = std::min<std::size_t>(Input.size(), 1 + Random() % 2048);
            for (const auto& Message : Decoder.Feed(Input.first(Count)))
            {
                ++Seen;
                Check(static_cast<unsigned>(Message.Kind) == Seen);
                Check(Message.Body == lr::Bytes(Seen % 13, std::uint8_t(Seen)));
            }
            Input = Input.subspan(Count);
        }
        Check(Seen == Last);
        auto Invalid = lr::EncodeHeader(lr::Kind::Pending, 0);
        Invalid[3] = static_cast<std::uint8_t>(Last + 1 + Random() % (255 - Last));
        Stream.insert(Stream.end(), Invalid.begin(), Invalid.end());
        for (int Attempt = 0; Attempt < 2; ++Attempt)
        {
            try
            {
                (void)Decoder.Feed(Stream);
                Check(false);
            }
            catch (const lr::ProtocolError&)
            {
                Stream.clear();
            }
        }
        Decoder.Reset();
        Check(Decoder.Feed(lr::Encode({lr::Kind::StreamPerfControl, {}})).size() == 1);
    }

    /** @brief 极窄视口与长边视频的投影不得因整数截断而消失。 */
    auto ThinViewport(std::mt19937& Random) -> void
    {
        const unsigned Edge = 17 + Random() % 7664u;
        const auto Portrait = lr::FitVideo({0, 0, 1, 1}, 16, Edge);
        const auto Landscape = lr::FitVideo({0, 0, 1, 1}, Edge, 16);
        Check(Portrait.Width == 1 && Portrait.Height == 1);
        Check(Landscape.Width == 1 && Landscape.Height == 1);
    }

    /** @brief 输入后只有最后一次画面变化。先取帧再限速会丢掉它，等待期间不应消费该变化。 */
    auto CaptureTiming(std::mt19937& Random) -> void
    {
        using namespace lr::media::detail;
        using namespace std::chrono_literals;
        using Ns = std::chrono::nanoseconds;
        const auto Start = lr::Clock::time_point{10s};
        for (unsigned Fps = 1; Fps <= 240; ++Fps)
        {
            for (unsigned Limit : {0u, 1u, 15u, 60u, 144u, 240u, 500u})
            {
                const auto Rate = Limit ? std::min(Limit, 240u) : Fps;
                const auto Period = CapturePeriod(Fps, Limit);
                Check(Period * Rate <= 1s && (Period + 1ns) * Rate > 1s);
                const auto Next = AfterCapture({}, Start, Period);
                const auto Due = CaptureDue(Next, Period);
                const auto Early = Start + Ns(Random() % (Period.count() / 2));
                Check(Next == Start + Period && Due > Early);
                Check(AfterCapture(Next, Early, Period) == Next);
                for (const auto Arrival : {Early, Due - 1ns, Due, Due + 1ns, Next, Next + Period * 2})
                {
                    const auto Wgc = WgcDue(Next, Fps, Limit);
                    Check((Arrival < Wgc) == (Rate < 120 && Next > Arrival + Period / 3));
                    Check(Wgc <= Arrival + Period);
                    const auto Acquire = std::max(Due, Arrival);
                    Check(Acquire >= Arrival && Acquire - Arrival <= Period);
                    Check((Arrival < Due) == (Next > Arrival + Period / 4));
                    const auto Following = AfterCapture(Next, Acquire, Period);
                    Check(Following >= Acquire && CaptureDue(Following, Period) <= Acquire + Period + 1ns);
                    Check(Following == (Acquire > Next + Period ? Acquire : Next) + Period);
                }
            }
        }
    }

    /** @brief 独立 64 位时间线。接收缺口、上游积压和提交失败均终止当前预测链。 */
    auto VideoOrder(std::mt19937& Random) -> void
    {
        using lr::media::detail::DirectVideoOrder;
        using Result = DirectVideoOrder::Result;
        DirectVideoOrder Order;
        std::uint64_t Last = 0xfffffffcu;
        bool Ready = true;
        Check(Order.Offer(21, false, 0, [](bool) { return true; }) == Result::AwaitKey);
        Check(Order.Offer(static_cast<std::uint32_t>(Last), true, 0,
            [](bool Reset) { return !Reset; }) == Result::Accepted);
        for (unsigned I = 0; I < 1024; ++I)
        {
            if (I >= 6 && Random() % 19 == 0)
            {
                Order.Lost();
                Ready = false;
            }
            const auto Point = I < 6 || Random() % 3 ? Last + 1 : Last + Random() % 7 - 3;
            const auto Id = static_cast<std::uint32_t>(Point);
            const auto Key = I >= 6 && Random() % 3 == 0;
            const auto Full = I >= 6 && Random() % 7 == 0;
            const auto Success = I < 6 || Random() % 5 != 0;
            const auto Continuous = Ready && Point == Last + 1;
            const auto Allowed = Point > Last && (Key || (Continuous && !Full));
            bool Called = false;
            Check(Order.IsNew(Id) == (Point > Last));
            const auto Status = Order.Offer(Id, Key, Full ? 4 : 3, [&](bool Reset)
                {
                    Check(!Called && Reset == !Continuous && (!Reset || Key));
                    Called = true;
                    return Success;
                });
            Check(Called == Allowed);
            Check((Status == Result::Stale) == (Point <= Last));
            if (Point <= Last)
                continue;
            Ready = Allowed && Success;
            Check((Status == Result::Accepted) == Ready);
            if (Ready)
                Last = Point;
            Check(Order.IsNew(Id) == !Ready);
        }
    }

    /** @brief 目标分片长度可大于载荷，整型上界和单字节分片都应覆盖全部载荷。 */
    auto ShardBounds(std::mt19937& Random) -> void
    {
        const lr::Bytes Payload(2 + Random() % 4096, std::uint8_t{0xa5});
        lr::DirectFragmenter Sender;
        Check(Sender.Fragment(0, Payload, false, 1, 20, 0) == 0);
        for (const auto Limit :
            {std::size_t{1}, Payload.size() - 1, Payload.size(), std::numeric_limits<std::size_t>::max()})
        {
            Check(Sender.Fragment(1, Payload, false, 1, 20, Limit) > 0);
            const auto Header = lr::DecodeDirectShardHeader(Sender.PacketAt(0));
            const auto Count = std::min<std::size_t>(64,
                Payload.size() / Limit + static_cast<std::size_t>(Payload.size() % Limit != 0));
            Check(Header && Header->DataShards == Count);
            const auto Padded = Count * (Sender.PacketSize() - lr::DirectShardHeaderSize);
            Check(Padded >= Payload.size() && Padded - Payload.size() < Count);
            const auto Width = Padded / Count;
            for (std::size_t I = 0; I < Count; ++I)
            {
                const auto Body = Sender.PacketAt(I).subspan(lr::DirectShardHeaderSize);
                for (std::size_t J = 0; J < Width; ++J)
                    Check(Body[J] == (I * Width + J < Payload.size() ? 0xa5 : 0));
            }
        }
    }

    /** @brief 65 字节按单字节上限拆分，受 64 片限制，每片两字节，最后 31 片只有填充。 */
    auto PaddedShards(std::mt19937& Random) -> void
    {
        lr::Bytes Expected(65);
        for (auto& Value : Expected)
            Value = static_cast<std::uint8_t>(Random());
        const auto Shards = lr::FragmentVideoFrame(1, Expected, false, 1, 20, 1);
        Check(Shards.size() > 64);
        for (unsigned I = 33; I < 64; ++I)
        {
            const auto Body = std::span(Shards[I]).subspan(lr::DirectShardHeaderSize);
            Check(Body.size() == 2 && !Body[0] && !Body[1]);
        }
        lr::DirectVideoReassembler Receiver;
        lr::AssembledVideoFrame Got;
        for (unsigned I = 1; I <= 64; ++I)
            Check(Receiver.PushShardInto(Shards[I], Got) == (I == 64));
        Check(Got.Payload == Expected && Got.RecoveredByFec);
    }

    /** @brief 以有序多重集合对照帧率窗口。覆盖空闲、保活、重复时间戳和通知边界。 */
    auto ActivityWindow(std::mt19937& Random) -> void
    {
        lr::media::detail::FrameActivity History;
        std::deque<std::int64_t> Arrivals;
        std::int64_t Time = 0, Previous = 0, Notified = 0;
        bool Active = false;
        constexpr int Steps[] = {-100, 0, 1, 1999, 2000, 4166, 16667, 32999, 33000, 150000, 150001,
            300000, 350000, 350001, 500000, 1000000, 1000001};
        for (unsigned I = 0; I < 1024; ++I)
        {
            Time += I % 96 < 48 ? 4166 : Steps[Random() % std::size(Steps)];
            const bool Enabled = (Random() & 7) != 0;
            const bool Moving = Previous > 0 && Time >= Previous && Time - Previous <= 150000;
            const bool Notify = Enabled && Moving && (!Active || Time - Notified >= 33000);
            Check(History.Record(Time, Enabled) == Notify);
            if (Notify)
                Notified = Time;
            if (Enabled)
                Active = Moving;
            Previous = Time;
            Arrivals.push_back(Time);
            if (Arrivals.size() > 32)
                Arrivals.pop_front();
            const auto Now = Time + (I % 2 ? Steps[Random() % std::size(Steps)] : 0);
            std::multiset<std::int64_t, std::greater<>> Recent;
            for (const auto T : Arrivals)
                if (0 < T && T <= Now && Now - T <= 1000000)
                    Recent.insert(T);
            double Expected = static_cast<double>(Recent.size());
            if (!Recent.empty() && Now - *Recent.begin() <= 350000)
            {
                const auto Newest = *Recent.begin();
                auto Last = Newest;
                unsigned Gaps = 0;
                for (auto It = std::next(Recent.begin()); It != Recent.end(); ++It)
                {
                    if (*It == Last || Last - *It > 150000 || Newest - *It > 300000)
                        break;
                    Last = *It;
                    ++Gaps;
                }
                if (Newest - Last >= 2000)
                    Expected = std::clamp(Gaps / ((Newest - Last) / 1e6), 1.0, 240.0);
            }
            Check(History.Rate(Now) == Expected);
        }
    }

    /** @brief 一条视频 pad 发布计数和尺寸。即使读者跨过多帧，也不得拼接两帧的字段。 */
    auto FrameSamples(std::mt19937& Random) -> void
    {
        lr::media::detail::FrameProgress Progress;
        Check(!Progress.Any() && !Progress.Read().Frames);
        const auto Step = static_cast<std::uint32_t>(Random()) | 1u;
        constexpr unsigned Count = 131072;
        std::atomic_bool Valid{true};
        std::latch Ready(3);
        std::array<std::jthread, 3> Readers;
        for (auto& Reader : Readers)
        {
            Reader = std::jthread([&](std::stop_token Stop)
                {
                    Ready.count_down();
                    std::uint64_t Last = 0;
                    while (!Stop.stop_requested() && Last < Count)
                    {
                        const auto Frame = Progress.Read();
                        const auto Size = static_cast<std::uint32_t>(Frame.Frames) * Step;
                        if (Frame.Frames < Last || Frame.Width != Size >> 16 || Frame.Height != (Size & 65535u))
                        {
                            Valid = false;
                            break;
                        }
                        Last = Frame.Frames;
                    }
                });
        }
        Ready.wait();
        for (unsigned I = 1; I <= Count; ++I)
            Progress.Publish(I * Step);
        for (auto& Reader : Readers)
            Reader.join();
        Check(Valid && Progress.Any() && Progress.Read().Frames == Count);
    }

    /** @brief 交错送达的变长帧共享输出。未收齐、重复包和回收空闲槽均不得改变上次交付。 */
    auto ReuseShards(std::mt19937& Random) -> void
    {
        lr::DirectVideoReassembler Receiver;
        lr::AssembledVideoFrame Output;
        Output.Payload = {42};
        const auto First = static_cast<std::uint32_t>(Random());
        std::uint64_t Recovered = 0;
        for (unsigned Batch = 0; Batch < 6; ++Batch)
        {
            std::array<lr::DirectFragmenter, 4> Senders;
            std::array<lr::Bytes, 4> Frames;
            std::array<std::vector<std::size_t>, 4> Orders;
            const auto Base = First + 4u * Batch;
            for (unsigned I = 0; I < 4; ++I)
            {
                auto& Bytes = Frames[I];
                Bytes.resize(2 + Random() % (I % 2 ? 96000 : 1536));
                std::generate(Bytes.begin(), Bytes.end(), [&] { return static_cast<std::uint8_t>(Random()); });
                auto& Order = Orders[I];
                const auto Limit = std::min<std::size_t>(Bytes.size() - 1, 1 + Random() % 921);
                Order.resize(Senders[I].Fragment(Base + I, Bytes, I == 0, Base, 35, Limit));
                std::iota(Order.begin(), Order.end(), 0);
                const auto Header = lr::DecodeDirectShardHeader(Senders[I].PacketAt(0));
                Check(Header && Header->DataShards > 1);
                if (I != 0)
                    std::shuffle(Order.begin(), Order.end(), Random);
                Order.resize(Header->DataShards);
                Check(!Receiver.PushShardInto(Senders[I].PacketAt(Order.front()), Output));
            }
            Receiver.ShrinkIfOversized(0);
            for (int I = 3; I >= 0; --I)
            {
                const auto& Order = Orders[I];
                const auto Previous = Output;
                const auto* Storage = Output.Payload.data();
                const auto Unchanged = [&]
                {
                    Check(Output.FrameId == Previous.FrameId && Output.Keyframe == Previous.Keyframe &&
                        Output.TimestampUs == Previous.TimestampUs && Output.RecoveredByFec == Previous.RecoveredByFec &&
                        Output.Payload.data() == Storage && Output.Payload == Previous.Payload);
                };
                for (std::size_t J = 0; J + 1 < Order.size(); ++J)
                {
                    Check(!Receiver.PushShardInto(Senders[I].PacketAt(Order[J]), Output));
                    Unchanged();
                }
                const bool Lost = std::ranges::max(Order) >= Order.size();
                Check(Receiver.PushShardInto(Senders[I].PacketAt(Order.back()), Output));
                Check(Output.FrameId == Base + static_cast<unsigned>(I) && Output.TimestampUs == Base &&
                    Output.Keyframe == (I == 0) && Output.RecoveredByFec == Lost && Output.Payload == Frames[I]);
                Recovered += Lost;
                Check(!Receiver.PushShardInto(Senders[I].PacketAt(Order.front()), Output));
            }
            Check(Receiver.RecoveredFrames() == Recovered && !Receiver.DroppedFrames());
        }
    }

    /** @brief 窗口内相邻编号跨零后仍能倒序收齐且只交付一次。 */
    auto Reorder(std::mt19937& Random) -> void
    {
        lr::DirectVideoReassembler Receiver;
        const auto Highest = Random() % 6u;
        for (unsigned Back = 0; Back <= 6; ++Back)
        {
            const auto Id = Highest - Back;
            const auto Shards = lr::FragmentVideoFrame(Id, lr::Bytes{std::uint8_t(Back)}, false, 1);
            const auto Frame = Receiver.PushShard(Shards.front());
            Check(bool(Frame) == (Back < 6));
            Check(!Receiver.PushShard(Shards.back()));
        }
    }

    /** @brief 未来切片组的首片先到时，完成上一组不得清除它。 */
    auto Slices(std::mt19937& Random) -> void
    {
        lr::DirectVideoReassembler Receiver;
        lr::DirectFragmenter Sender;
        const auto Index = static_cast<std::uint8_t>(Random() % 4u);
        const auto Flags = lr::PackSliceFlags(false, Index, 4);
        const lr::Bytes Data{Index, 42};
        Check(Sender.Fragment(Index, Data, false, 0, 10, 1, Flags) == 3);
        Check(!Receiver.PushShard(Sender.PacketAt(0)));
        lr::DirectFragmenter Previous;
        Check(Previous.Fragment(0xfffffffcu + Index, Data, false, 0, 10, 2, Flags) == 2);
        Check(Receiver.PushShard(Previous.PacketAt(0)).has_value());
        const auto Frame = Receiver.PushShard(Sender.PacketAt(1));
        Check(Frame && Frame->Payload == Data && Receiver.DroppedFrames() == 0);
    }

    /** @brief c5da234 缺片掩码逐位对应数据片，时间未足、重复调用与重置后均不补发。 */
    auto Nack(std::mt19937& Random) -> void
    {
        lr::DirectVideoReassembler Receiver;
        lr::AssembledVideoFrame Frame;
        const auto Id = Random();
        const auto Shards = lr::FragmentVideoFrame(Id, lr::Bytes(64, 7), false, 1, 20, 1);
        std::uint64_t Missing = (std::uint64_t{Random()} << 32) | Random();
        Missing = (Missing | 1u) & ~std::uint64_t{2};
        const std::uint64_t Start = std::numeric_limits<std::uint64_t>::max() - 100;
        for (unsigned I = 0; I < 64; ++I)
        {
            if ((Missing & (std::uint64_t{1} << I)) == 0)
            {
                Check(!Receiver.PushShardInto(Shards[I], Frame, Start));
            }
        }
        std::vector<lr::DirectNackRequest> Requests;
        Receiver.CollectNackRequests(Start + 99, 101, Requests);
        Check(Requests.empty());
        Receiver.CollectNackRequests(Start + 100, 100, Requests);
        Check(Requests.size() == 1 && Requests[0].FrameId == Id && Requests[0].MissingMask == Missing);
        Receiver.CollectNackRequests(Start + 100, 100, Requests);
        Check(Requests.empty());
        Receiver.Reset();
        Check(!Receiver.PushShardInto(Shards[0], Frame, 1));
        Receiver.Reset();
        Receiver.CollectNackRequests(10, 2, Requests);
        Check(Requests.empty());
    }

    /** @brief 对照独立分片编码，检查 18/28 字节包头、尾部填充、额外步幅与短缓冲。 */
    auto Interleaved(std::mt19937& Random) -> void
    {
        const auto K = 1 + Random() % 64;
        const auto M = 1 + Random() % 32;
        const auto& Code = lr::ReedSolomonFec::Cached(K, M);
        lr::Bytes Payload(1 + Random() % 65536);
        std::ranges::generate(Payload, [&] { return static_cast<std::uint8_t>(Random()); });
        const auto Width = (Payload.size() + K - 1) / K;
        const auto Header = 18 + 10 * (Random() % 2);
        const auto Stride = Width + Header + Random() % 32;
        lr::Bytes Packets((K + M) * Stride, 0x7b);
        auto Expected = Packets;
        const auto Length = (K + M - 1) * Stride + Width;
        auto Bodies = std::span(Packets).subspan(Header, Length);
        Check(!Code.EncodeInterleaved({}, Bodies, Stride));
        Check(!Code.EncodeInterleaved(Payload, Bodies, Width - 1));
        Check(!Code.EncodeInterleaved(Payload, Bodies.first(Length - 1), Stride));
        Check(!Code.EncodeInterleaved(Payload, Bodies, std::numeric_limits<std::size_t>::max()));
        Check(Packets == Expected);
        Check(Code.EncodeInterleaved(Payload, Bodies, Stride));
        Payload.resize(Width * K);
        std::vector<std::span<const std::uint8_t>> Source;
        std::vector<std::span<std::uint8_t>> Parity;
        for (std::size_t I = 0; I < K; ++I)
        {
            Source.emplace_back(Payload.data() + Width * I, Width);
            std::ranges::copy(Source.back(), Expected.data() + I * Stride + Header);
        }
        for (std::size_t I = K; I < K + M; ++I)
        {
            Parity.emplace_back(Expected.data() + I * Stride + Header, Width);
        }
        Check(Code.Encode(Source, Parity) && Packets == Expected);
    }

    /** @brief 覆盖全部 K/M 组合。少一片失败且不改输出，补齐后恢复任意缺失位置。 */
    auto Recover(std::mt19937& Random) -> void
    {
        using Code = lr::ReedSolomonFec;
        constexpr std::array<std::size_t, 10> Sizes{0, 1, 15, 16, 31, 32, 63, 64, 65, 1279};
        for (std::size_t K = 1; K <= Code::MaxDataShards; ++K)
        {
            for (std::size_t M = 1; M <= Code::MaxParityShards; ++M)
            {
                const auto& Fec = Code::Cached(K, M);
                std::vector<lr::Bytes> Blocks(K + M, lr::Bytes(Sizes[Random() % Sizes.size()]));
                std::vector<std::span<std::uint8_t>> Views;
                std::vector<std::span<const std::uint8_t>> Source;
                for (auto& Block : Blocks)
                {
                    std::ranges::generate(Block, [&] { return static_cast<std::uint8_t>(Random()); });
                    Views.emplace_back(Block);
                    Source.emplace_back(Block);
                }
                Check(Fec.Encode(std::span(Source).first(K), std::span(Views).subspan(K)));
                const auto Original = Blocks;
                std::array<bool, Code::MaxDataShards + Code::MaxParityShards> Flags{};
                auto Present = std::span(Flags).first(K + M);
                std::vector<std::size_t> Order(K + M);
                std::iota(Order.begin(), Order.end(), 0);
                std::shuffle(Order.begin(), Order.end(), Random);
                for (std::size_t I = 0; I < K - 1; ++I)
                {
                    Present[Order[I]] = true;
                }
                for (std::size_t I = K; I < Order.size(); ++I)
                {
                    std::ranges::fill(Blocks[Order[I]], std::uint8_t{0xa5});
                }
                const auto Before = Blocks;
                const auto Mask = Flags;
                Check(!Fec.Reconstruct(Views, Present) && Before == Blocks && Flags == Mask);
                Present[Order[K - 1]] = true;
                Check(Fec.Reconstruct(Views, Present));
                for (std::size_t I = 0; I < K + M; ++I)
                {
                    if (I < K)
                    {
                        Check(Present[I] && Blocks[I] == Original[I]);
                    }
                    else
                    {
                        Check(Blocks[I] == Before[I] && Present[I] == (Mask[I] || I == Order[K - 1]));
                    }
                }
            }
        }
    }
} // namespace

int main()
{
    bool Failed = false;
    const auto Run = [&](auto Property, unsigned Count)
    {
        std::mt19937 Random(0x4c523532u);
        for (unsigned Trial = 0; Trial < Count; ++Trial)
        {
            try
            {
                Property(Random);
            }
            catch (const std::exception& Error)
            {
                std::cerr << Error.what() << " trial " << Trial << '\n';
                Failed = true;
                break;
            }
        }
    };
    Run(Framing, 256);
    Run(FilePicker, 1);
    Run(InputSequences, 256);
    Run(VideoOrder, 256);
    Run(CaptureTiming, 16);
    Run(InputRouting, 128);
    Run(ReliableInput, 128);
    Run(PhoneQueue, 256);
    Run(PhoneAudio, 64);
    Run(TerminalHistory, 3);
    Run(PhoneTarget, 256);
    Run(ThinViewport, 256);
    Run(ShardBounds, 256);
    Run(PaddedShards, 64);
    Run(FrameSamples, 8);
    Run(ActivityWindow, 32);
    Run(ReuseShards, 32);
    Run(Reorder, 256);
    Run(Slices, 256);
    Run(Nack, 256);
    Run(Interleaved, 512);
    Run(Recover, 1);
    return Failed ? 1 : 0;
}
