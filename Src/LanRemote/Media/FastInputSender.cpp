#include <LanRemote/Media/FastInputChannel.hpp>
#include "FastInputCodec.hpp"
#include "FastInputWorker.hpp"
#include "InputRetries.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace lr::media
{
    namespace
    {
        namespace asio = boost::asio;
        using asio::ip::udp;
    } // namespace

    struct FastInputSender::Impl : detail::FastInputWorker, std::enable_shared_from_this<Impl>
    {
        using Retries = detail::InputRetries<detail::FastPacketSize>;

        Impl(asio::io_context& /*ExternalIo*/, const FastInputOfferInfo& Offer,
            std::vector<Address> HostCandidates)
            : ProbeTimer_(Io_),
              RetransmitTimer_(Io_),
              Key0_(Offer.Key0),
              Key1_(Offer.Key1),
              Origin_(std::chrono::steady_clock::now())
        {
            boost::system::error_code Ec;
            Socket_.open(udp::v4(), Ec);
            if (Ec)
            {
                throw std::runtime_error("fast input sender socket open failed");
            }
            Socket_.bind(udp::endpoint(asio::ip::address_v4::any(), 0), Ec);
            if (Ec)
            {
                throw std::runtime_error("fast input sender socket bind failed");
            }
            detail::ApplyLowLatencyUdpOptions(Socket_);
            NonBlocking_ = Socket_.non_blocking();
            LocalPort_ = Socket_.local_endpoint().port();
            NativeSock_.store(static_cast<std::uintptr_t>(Socket_.native_handle()),
                std::memory_order_release);

            for (const auto& Candidate : HostCandidates)
            {
                if (Candidate.Port != 0 && Candidate.Ip.Value != 0)
                {
                    Candidates_.emplace_back(asio::ip::address_v4(Candidate.Ip.Value), Candidate.Port);
                }
            }
            if (Offer.PublicPort != 0 && Offer.PublicIp.Value != 0)
            {
                Candidates_.emplace_back(asio::ip::address_v4(Offer.PublicIp.Value), Offer.PublicPort);
            }
            if (!Candidates_.empty())
            {
                ActivePeer_ = Candidates_.front();
                ActivePeerPacked_.store(detail::PackEndpoint(ActivePeer_), std::memory_order_release);
            }
        }

        void Start()
        {
            asio::co_spawn(Io_, RecvLoop(), asio::detached);
            asio::co_spawn(Io_, ProbeLoop(), asio::detached);
            asio::co_spawn(Io_, RetransmitLoop(), asio::detached);
            Launch(shared_from_this(), false);
        }

        auto ProbeLoop() -> asio::awaitable<void>
        {
            unsigned FastProbes = 0;
            std::uint32_t Sequence = 0;
            while (!Stopped() && Socket_.is_open())
            {
                bool Ready = Ready_.load(std::memory_order_acquire);
                if (Ready && Clock::now() - LastPong_ > std::chrono::milliseconds(750))
                {
                    Ready = false;
                    Ready_.store(false, std::memory_order_release);
                    FastProbes = 0;
                }
                std::array<std::uint8_t, 10> Zero{};
                const std::uint32_t NowUs = detail::NowLow32Us(Origin_);
                const auto Ping = detail::BuildFastPacket(detail::FastKindPing, ++Sequence, NowUs, 0, Zero,
                    Key0_, Key1_);

                boost::system::error_code SendEc;
                if (Ready)
                {
                    Socket_.send_to(asio::buffer(Ping), ActivePeer_, 0, SendEc);
                    ProbeTimer_.expires_after(std::chrono::milliseconds(200));
                }
                else
                {
                    for (const auto& Target : Candidates_)
                    {
                        Socket_.send_to(asio::buffer(Ping), Target, 0, SendEc);
                    }
                    ++FastProbes;
                    ProbeTimer_.expires_after(FastProbes < 25 ? std::chrono::milliseconds(40)
                                                              : std::chrono::milliseconds(250));
                }
                auto [Ec] = co_await ProbeTimer_.async_wait(asio::as_tuple(asio::use_awaitable));
                if (Ec)
                {
                    break;
                }
            }
        }

        auto SendRawPacket(const std::array<std::uint8_t, detail::FastPacketSize>& Packet) noexcept
            -> bool
        {
            const auto Packed = ActivePeerPacked_.load(std::memory_order_acquire);
            const auto RawSock = NativeSock_.load(std::memory_order_acquire);
            if (!Packed || !RawSock)
            {
                return false;
            }
            sockaddr_in Dest{};
            Dest.sin_family = AF_INET;
            Dest.sin_addr.s_addr = htonl(static_cast<std::uint32_t>(Packed >> 16));
            Dest.sin_port = htons(static_cast<std::uint16_t>(Packed & 0xFFFFu));
            const auto Sent = ::sendto(static_cast<udp::socket::native_handle_type>(RawSock),
                reinterpret_cast<const char*>(Packet.data()), static_cast<int>(Packet.size()), 0,
                reinterpret_cast<const sockaddr*>(&Dest), sizeof(Dest));
            return Sent == static_cast<decltype(Sent)>(Packet.size());
        }

        void HandleCursorByte(std::uint8_t RawShape, std::uint8_t Present)
        {
            if (Present != 1 || RawShape > static_cast<std::uint8_t>(CursorShapeId::UpArrow))
            {
                return;
            }
            const auto Prev = RemoteCursorShape_.exchange(RawShape, std::memory_order_acq_rel);
            if (Prev == RawShape)
            {
                return;
            }
            CursorCallback Callback;
            {
                std::scoped_lock Guard(CursorMutex_);
                Callback = CursorCallback_;
            }
            if (Callback)
            {
                try
                {
                    Callback(static_cast<CursorShapeId>(RawShape));
                }
                catch (...)
                {
                }
            }
        }

        auto RetransmitLoop() -> asio::awaitable<void>
        {
            Retries::Batch Due;
            while (!Stopped())
            {
                PendingReliable_.Collect(Clock::now(), Ready_.load(std::memory_order_acquire), Due);
                for (std::size_t I = 0; I < Due.Count; ++I)
                {
                    (void)SendRawPacket(Due.Packets[I]);
                }
                // 空队列一直等待首个包或关停。只有更早的截止时刻才需要唤醒。
                RetransmitTimer_.expires_at(Due.Next);
                auto [Ec] = co_await RetransmitTimer_.async_wait(asio::as_tuple(asio::use_awaitable));
                if (Ec && Stopped())
                {
                    break;
                }
            }
        }

        auto RecvLoop() -> asio::awaitable<void>
        {
            std::array<std::uint8_t, 128> Buf{};
            udp::endpoint Sender;
            while (!Stopped())
            {
                auto [Ec, Bytes] = co_await Socket_.async_receive_from(asio::buffer(Buf), Sender,
                    asio::as_tuple(asio::use_awaitable));
                if (Stopped())
                    break;
                if (Ec)
                {
                    if (Ec == asio::error::operation_aborted)
                    {
                        break;
                    }
                    continue;
                }
                if (!detail::VerifyFastPacket(std::span<const std::uint8_t>(Buf.data(), Bytes), Key0_,
                        Key1_))
                {
                    continue;
                }
                const std::uint8_t Kind = Buf[2];
                if (Kind == detail::FastKindCursor)
                {
                    HandleCursorByte(Buf[14], Buf[15]);
                    continue;
                }
                if (Kind == detail::FastKindReliableAck)
                {
                    const std::uint32_t AckSeq = lr::detail::ReadBe32(Buf.data() + 4);
                    PendingReliable_.Acknowledge(AckSeq);
                    LastPong_ = Clock::now();
                    HandleCursorByte(Buf[14], Buf[15]);
                    continue;
                }
                if (Kind != detail::FastKindPong)
                {
                    continue;
                }
                const std::uint32_t SentUs = lr::detail::ReadBe32(Buf.data() + 8);
                if (SentUs != 0)
                {
                    const std::uint32_t NowUs = detail::NowLow32Us(Origin_);
                    const std::uint32_t DiffUs = NowUs - SentUs;
                    if (DiffUs < 5'000'000u)
                    {
                        InputRttUs_.store(DiffUs, std::memory_order_relaxed);
                    }
                }
                ActivePeer_ = Sender;
                ActivePeerPacked_.store(detail::PackEndpoint(Sender), std::memory_order_release);
                LastPong_ = Clock::now();
                Ready_.store(true, std::memory_order_release);
                HandleCursorByte(Buf[14], Buf[15]);
            }
        }

        auto TrySend(const Input& Event, std::uint16_t DisplayId) noexcept -> bool
        {
            if (!NonBlocking_ || Stopped() ||
                !Ready_.load(std::memory_order_acquire))
            {
                return false;
            }
            const auto Encoded = EncodeInput(Event);
            const std::uint32_t Seq = InputSeq_.fetch_add(1, std::memory_order_relaxed) + 1;
            const auto Packet = detail::BuildFastPacket(detail::FastKindInput, Seq,
                detail::NowLow32Us(Origin_), DisplayId, Encoded, Key0_, Key1_);
            if (!SendRawPacket(Packet))
            {
                return false;
            }
            PacketsSent_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        auto TrySendReliable(const Input& Event, std::uint16_t DisplayId,
            std::optional<Input> PrecedingMove) noexcept -> bool
        {
            if (!NonBlocking_ || Stopped() ||
                !Ready_.load(std::memory_order_acquire))
            {
                return false;
            }
            std::array<std::uint8_t, 10> Payload{};
            const auto Primary = EncodeInput(Event);
            std::copy_n(Primary.begin(), Primary.size(), Payload.begin());
            if (PrecedingMove && PrecedingMove->Kind == InputKind::Move)
            {
                const auto MovePkt = EncodeInput(*PrecedingMove);
                std::copy_n(MovePkt.begin(), MovePkt.size(), Payload.begin() + 5);
            }
            const std::uint32_t Seq = ReliableSeq_.fetch_add(1, std::memory_order_relaxed) + 1;
            const auto Packet = detail::BuildFastPacket(detail::FastKindReliableInput, Seq,
                detail::NowLow32Us(Origin_), DisplayId, Payload, Key0_, Key1_);
            const auto Result = PendingReliable_.Send(Seq, Packet, [this](const auto& Bytes)
                { return !Stopped() && SendRawPacket(Bytes); });
            if (!Result.Sent)
            {
                return false;
            }
            if (Result.Wake)
            {
                asio::post(Io_,
                    [Weak = weak_from_this()]
                    {
                        if (const auto Self = Weak.lock())
                        {
                            Self->RetransmitTimer_.cancel();
                        }
                    });
            }
            PacketsSent_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        void Close()
        {
            if (!Stopped_.exchange(true, std::memory_order_acq_rel))
            {
                Ready_.store(false, std::memory_order_release);
                NativeSock_.store(0, std::memory_order_release);
                PendingReliable_.Clear();
                CursorCallback Old;
                {
                    std::scoped_lock Guard(CursorMutex_);
                    Old.swap(CursorCallback_);
                }
                Stop(ProbeTimer_, RetransmitTimer_);
            }
            Join();
        }

        asio::steady_timer ProbeTimer_;
        asio::steady_timer RetransmitTimer_;
        Retries PendingReliable_;
        bool NonBlocking_ = false;
        std::mutex CursorMutex_;
        CursorCallback CursorCallback_;
        std::atomic<std::uint8_t> RemoteCursorShape_{static_cast<std::uint8_t>(CursorShapeId::Arrow)};
        std::atomic<std::uintptr_t> NativeSock_{0};
        std::atomic<std::uint64_t> ActivePeerPacked_{0};
        // 收包和探针在同一 Strand 上运行。Ready_ 区分首个响应，起始毫秒也是有效时刻。
        Clock::time_point LastPong_{};
        std::uint64_t Key0_ = 0;
        std::uint64_t Key1_ = 0;
        std::uint16_t LocalPort_ = 0;
        std::chrono::steady_clock::time_point Origin_;
        std::vector<udp::endpoint> Candidates_;
        udp::endpoint ActivePeer_;
        std::atomic_bool Ready_{false};
        std::atomic<std::uint32_t> InputSeq_{0};
        std::atomic<std::uint32_t> ReliableSeq_{0};
        std::atomic<std::uint32_t> InputRttUs_{0xFFFFFFFFu};
        std::atomic<std::uint64_t> PacketsSent_{0};
    };

    FastInputSender::FastInputSender(asio::io_context& Io, const FastInputOfferInfo& Offer,
        std::vector<Address> HostCandidates)
        : State_(std::make_shared<Impl>(Io, Offer, std::move(HostCandidates)))
    {
        State_->Start();
    }

    FastInputSender::~FastInputSender()
    {
        Close();
    }

    auto FastInputSender::LocalPort() const noexcept -> std::uint16_t
    {
        return State_ ? State_->LocalPort_ : 0;
    }

    auto FastInputSender::Ready() const noexcept -> bool
    {
        return State_ && !State_->Stopped() &&
            State_->Ready_.load(std::memory_order_acquire);
    }

    auto FastInputSender::InputRttMs() const noexcept -> double
    {
        if (!State_)
        {
            return -1.0;
        }
        const std::uint32_t Us = State_->InputRttUs_.load(std::memory_order_relaxed);
        return Us == 0xFFFFFFFFu ? -1.0 : static_cast<double>(Us) / 1000.0;
    }

    auto FastInputSender::PacketsSent() const noexcept -> std::uint64_t
    {
        return State_ ? State_->PacketsSent_.load(std::memory_order_relaxed) : 0;
    }

    auto FastInputSender::RemoteCursorShape() const noexcept -> CursorShapeId
    {
        return State_
            ? static_cast<CursorShapeId>(State_->RemoteCursorShape_.load(std::memory_order_acquire))
            : CursorShapeId::Arrow;
    }

    void FastInputSender::SetCursorCallback(CursorCallback OnCursor)
    {
        if (!State_)
        {
            return;
        }
        std::scoped_lock Guard(State_->CursorMutex_);
        if (!State_->Stopped())
            State_->CursorCallback_.swap(OnCursor);
    }

    auto FastInputSender::TrySend(const Input& Event, std::uint16_t DisplayId) noexcept -> bool
    {
        return State_ && State_->TrySend(Event, DisplayId);
    }

    auto FastInputSender::TrySendReliable(const Input& Event, std::uint16_t DisplayId,
        std::optional<Input> PrecedingMove) noexcept -> bool
    {
        return State_ && State_->TrySendReliable(Event, DisplayId, PrecedingMove);
    }

    void FastInputSender::Close()
    {
        if (State_)
        {
            State_->Close();
        }
    }
} // namespace lr::media
