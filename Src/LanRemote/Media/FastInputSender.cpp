#include <LanRemote/Media/FastInputChannel.hpp>
#include "FastInputCodec.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace lr::media
{
    namespace
    {
        namespace asio = boost::asio;
        using asio::ip::udp;
    } // namespace

    struct FastInputSender::Impl : std::enable_shared_from_this<Impl>
    {
        struct PendingReliableEntry
        {
            std::uint32_t Seq = 0;
            std::array<std::uint8_t, detail::FastPacketSize> Packet{};
            std::chrono::steady_clock::time_point NextRetry{};
            unsigned Retries = 0;
        };

        Impl(asio::io_context& /*ExternalIo*/, const FastInputOfferInfo& Offer,
            std::vector<Address> HostCandidates)
            : WorkGuard_(asio::make_work_guard(PrivateIo_)),
              Strand_(asio::make_strand(PrivateIo_)),
              Socket_(Strand_),
              ProbeTimer_(Strand_),
              RetransmitTimer_(Strand_),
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

        ~Impl()
        {
            Close();
        }

        void Start()
        {
            auto Self = shared_from_this();
            asio::co_spawn(Strand_, [Self]() -> asio::awaitable<void> { co_await Self->RecvLoop(); },
                asio::detached);
            asio::co_spawn(Strand_, [Self]() -> asio::awaitable<void> { co_await Self->ProbeLoop(); },
                asio::detached);
            asio::co_spawn(Strand_,
                [Self]() -> asio::awaitable<void> { co_await Self->RetransmitLoop(); }, asio::detached);
            Worker_ = std::thread(
                [this]()
                {
#ifdef _WIN32
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
                    PrivateIo_.run();
                });
        }

        auto ProbeLoop() -> asio::awaitable<void>
        {
            unsigned FastProbes = 0;
            while (!Stopped_.load(std::memory_order_acquire))
            {
                if (Ready_.load(std::memory_order_acquire))
                {
                    const auto LastMs = LastPongMs_.load(std::memory_order_acquire);
                    const auto NowMs = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - Origin_)
                            .count());
                    if (LastMs > 0 && NowMs > LastMs + 750u)
                    {
                        Ready_.store(false, std::memory_order_release);
                        FastProbes = 0;
                    }
                }
                std::array<std::uint8_t, 10> Zero{};
                const std::uint32_t NowUs = detail::NowLow32Us(Origin_);
                const std::uint32_t Seq = PingSeq_.fetch_add(1, std::memory_order_relaxed) + 1;
                const auto Ping = detail::BuildFastPacket(detail::FastKindPing, Seq, NowUs, 0, Zero,
                    Key0_, Key1_);

                if (Ready_.load(std::memory_order_acquire))
                {
                    if (!Socket_.is_open())
                    {
                        break;
                    }
                    boost::system::error_code SendEc;
                    Socket_.send_to(asio::buffer(Ping), ActivePeer_, 0, SendEc);
                    ProbeTimer_.expires_after(std::chrono::milliseconds(200));
                }
                else
                {
                    if (!Socket_.is_open())
                    {
                        break;
                    }
                    boost::system::error_code SendEc;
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
            while (!Stopped_.load(std::memory_order_acquire))
            {
                std::vector<std::array<std::uint8_t, detail::FastPacketSize>> Due;
                bool HasPending = false;
                const auto Now = std::chrono::steady_clock::now();
                {
                    std::scoped_lock Guard(ReliableMutex_);
                    if (!Ready_.load(std::memory_order_acquire))
                    {
                        PendingReliable_.clear();
                    }
                    else
                    {
                        for (auto It = PendingReliable_.begin(); It != PendingReliable_.end();)
                        {
                            if (Now >= It->NextRetry)
                            {
                                if (It->Retries >= 12)
                                {
                                    It = PendingReliable_.erase(It);
                                    continue;
                                }
                                Due.push_back(It->Packet);
                                ++It->Retries;
                                It->NextRetry =
                                    Now + std::chrono::milliseconds(It->Retries <= 4 ? 15 : 25);
                            }
                            ++It;
                        }
                        HasPending = !PendingReliable_.empty();
                    }
                }
                for (const auto& Pkt : Due)
                {
                    (void)SendRawPacket(Pkt);
                }
                RetransmitTimer_.expires_after(std::chrono::milliseconds(HasPending ? 15 : 120));
                auto [Ec] = co_await RetransmitTimer_.async_wait(asio::as_tuple(asio::use_awaitable));
                if (Ec && Stopped_.load(std::memory_order_acquire))
                {
                    break;
                }
            }
        }

        auto RecvLoop() -> asio::awaitable<void>
        {
            std::array<std::uint8_t, 128> Buf{};
            udp::endpoint Sender;
            while (!Stopped_.load(std::memory_order_acquire))
            {
                auto [Ec, Bytes] = co_await Socket_.async_receive_from(asio::buffer(Buf), Sender,
                    asio::as_tuple(asio::use_awaitable));
                if (Ec)
                {
                    if (Stopped_.load(std::memory_order_acquire) || Ec == asio::error::operation_aborted)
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
                    {
                        std::scoped_lock Guard(ReliableMutex_);
                        std::erase_if(PendingReliable_,
                            [AckSeq](const PendingReliableEntry& Entry) { return Entry.Seq == AckSeq; });
                    }
                    LastPongMs_.store(
                        static_cast<std::uint64_t>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - Origin_)
                                .count()),
                        std::memory_order_release);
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
                LastPongMs_.store(
                    static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - Origin_)
                            .count()),
                    std::memory_order_release);
                Ready_.store(true, std::memory_order_release);
                HandleCursorByte(Buf[14], Buf[15]);
            }
        }

        auto TrySend(const Input& Event, std::uint16_t DisplayId) noexcept -> bool
        {
            if (Stopped_.load(std::memory_order_acquire) || !Ready_.load(std::memory_order_acquire))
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
            if (Stopped_.load(std::memory_order_acquire) || !Ready_.load(std::memory_order_acquire))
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
            if (!SendRawPacket(Packet))
            {
                return false;
            }
            bool WakeRetransmit = false;
            try
            {
                std::scoped_lock Guard(ReliableMutex_);
                WakeRetransmit = PendingReliable_.empty();
                if (PendingReliable_.size() >= 64)
                {
                    PendingReliable_.erase(PendingReliable_.begin());
                }
                PendingReliable_.push_back(
                    {Seq, Packet, std::chrono::steady_clock::now() + std::chrono::milliseconds(15), 0});
            }
            catch (...)
            {
            }
            if (WakeRetransmit)
            {
                auto Self = shared_from_this();
                asio::post(Strand_, [Self]() { Self->RetransmitTimer_.cancel(); });
            }
            PacketsSent_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        void Close()
        {
            {
                std::scoped_lock Guard(CursorMutex_);
                CursorCallback_ = {};
            }
            {
                std::scoped_lock Guard(ReliableMutex_);
                PendingReliable_.clear();
            }
            if (!Stopped_.exchange(true, std::memory_order_acq_rel))
            {
                Ready_.store(false, std::memory_order_release);
                NativeSock_.store(0, std::memory_order_release);
                asio::post(Strand_,
                    [this]()
                    {
                        ProbeTimer_.cancel();
                        RetransmitTimer_.cancel();
                        boost::system::error_code Ec;
                        Socket_.close(Ec);
                        WorkGuard_.reset();
                    });
            }
            std::thread ToJoin;
            {
                std::scoped_lock Guard(WorkerMutex_);
                if (Worker_.joinable() && Worker_.get_id() != std::this_thread::get_id())
                {
                    ToJoin = std::move(Worker_);
                }
            }
            if (ToJoin.joinable())
            {
                ToJoin.join();
            }
        }

        asio::io_context PrivateIo_;
        asio::executor_work_guard<asio::io_context::executor_type> WorkGuard_;
        asio::strand<asio::io_context::executor_type> Strand_;
        udp::socket Socket_;
        asio::steady_timer ProbeTimer_;
        asio::steady_timer RetransmitTimer_;
        std::mutex WorkerMutex_;
        std::thread Worker_;
        std::mutex ReliableMutex_;
        std::vector<PendingReliableEntry> PendingReliable_;
        std::mutex CursorMutex_;
        CursorCallback CursorCallback_;
        std::atomic<std::uint8_t> RemoteCursorShape_{static_cast<std::uint8_t>(CursorShapeId::Arrow)};
        std::atomic<std::uintptr_t> NativeSock_{0};
        std::atomic<std::uint64_t> ActivePeerPacked_{0};
        std::atomic<std::uint64_t> LastPongMs_{0};
        std::uint64_t Key0_ = 0;
        std::uint64_t Key1_ = 0;
        std::uint16_t LocalPort_ = 0;
        std::chrono::steady_clock::time_point Origin_;
        std::vector<udp::endpoint> Candidates_;
        udp::endpoint ActivePeer_;
        std::atomic_bool Ready_{false};
        std::atomic_bool Stopped_{false};
        std::atomic<std::uint32_t> InputSeq_{0};
        std::atomic<std::uint32_t> ReliableSeq_{0};
        std::atomic<std::uint32_t> PingSeq_{0};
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
        return State_ && State_->Ready_.load(std::memory_order_acquire);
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
        State_->CursorCallback_ = std::move(OnCursor);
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
