#include <LanRemote/Media/FastInputChannel.hpp>
#include "FastInputCodec.hpp"
#include <LanRemote/Signaling/P2pPunch.hpp>
#include "WinThreadPolicy.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace lr::media
{
    namespace
    {
        namespace asio = boost::asio;
        using asio::ip::udp;
    } // namespace

    struct FastInputReceiver::Impl : std::enable_shared_from_this<Impl>
    {
        Impl(asio::io_context& /*ExternalIo*/, IPv4 BindIp, InputCallback Callback)
            : WorkGuard_(asio::make_work_guard(PrivateIo_)),
              Strand_(asio::make_strand(PrivateIo_)),
              Socket_(Strand_),
              CursorTimer_(Strand_),
              OnInput_(std::move(Callback))
        {
            std::array<std::uint8_t, 16> KeyBytes{};
            if (RAND_bytes(KeyBytes.data(), static_cast<int>(KeyBytes.size())) != 1)
            {
                throw std::runtime_error("fast input key generation failed");
            }
            std::memcpy(&Offer_.Key0, KeyBytes.data(), 8);
            std::memcpy(&Offer_.Key1, KeyBytes.data() + 8, 8);

            boost::system::error_code Ec;
            Socket_.open(udp::v4(), Ec);
            if (Ec)
            {
                throw std::runtime_error("fast input socket open failed");
            }
            const auto Addr = BindIp.Value == 0 ? asio::ip::address_v4::any()
                                                : asio::ip::address_v4(BindIp.Value);
            Socket_.bind(udp::endpoint(Addr, 0), Ec);
            if (Ec)
            {
                Socket_.bind(udp::endpoint(asio::ip::address_v4::any(), 0), Ec);
                if (Ec)
                {
                    throw std::runtime_error("fast input socket bind failed");
                }
            }
            detail::ApplyLowLatencyUdpOptions(Socket_);
            Offer_.LocalPort = Socket_.local_endpoint().port();
        }

        ~Impl()
        {
            Close();
        }

        void Start(bool DiscoverStun)
        {
            auto Self = shared_from_this();
            asio::co_spawn(Strand_,
                [Self, DiscoverStun]() -> asio::awaitable<void>
                {
                    if (DiscoverStun)
                    {
                        if (auto Mapped = co_await DiscoverPublicEndpoint(Self->Socket_, {},
                                std::chrono::milliseconds(450)))
                        {
                            std::scoped_lock Guard(Self->MetaMutex_);
                            Self->Offer_.PublicIp = Mapped->PublicIp;
                            Self->Offer_.PublicPort = Mapped->PublicPort;
                        }
                    }
                    co_await Self->RecvLoop();
                },
                asio::detached);
            asio::co_spawn(Strand_, [Self]() -> asio::awaitable<void> { co_await Self->CursorLoop(); },
                asio::detached);
            Worker_ = std::thread(
                [this]()
                {
#ifdef _WIN32
                    const detail::ScopedMmcssPriority PriorityGuard(
                        L"Games", nullptr, false, THREAD_PRIORITY_HIGHEST);
#endif
                    PrivateIo_.run();
                });
        }

        auto CursorLoop() -> asio::awaitable<void>
        {
            while (!Stopped_.load(std::memory_order_acquire))
            {
                if (LastClient_ && Socket_.is_open())
                {
                    const auto Shape = detail::QueryHostCursorShape();
                    if (Shape != LastCursorShape_)
                    {
                        LastCursorShape_ = Shape;
                        std::array<std::uint8_t, 10> Payload{};
                        Payload[0] = static_cast<std::uint8_t>(Shape);
                        Payload[1] = 1;
                        const auto Pkt = detail::BuildFastPacket(detail::FastKindCursor, ++CursorSeq_, 0, 0,
                            Payload, Offer_.Key0, Offer_.Key1);
                        boost::system::error_code SendEc;
                        Socket_.send_to(asio::buffer(Pkt), *LastClient_, 0, SendEc);
                    }
                }
                CursorTimer_.expires_after(std::chrono::milliseconds(16));
                auto [Ec] = co_await CursorTimer_.async_wait(asio::as_tuple(asio::use_awaitable));
                if (Ec)
                {
                    break;
                }
            }
        }

        auto RecvLoop() -> asio::awaitable<void>
        {
            std::array<std::uint8_t, 128> Buf{};
            udp::endpoint Sender;
            std::uint32_t HighestSeq = 0;
            std::uint32_t HighestMoveSeq = 0;
            std::uint64_t ReplayMask = 0;
            std::uint32_t ReliableHighestSeq = 0;
            std::uint64_t ReliableMask = 0;

            auto ProcessOne = [&](std::size_t Bytes, const udp::endpoint& From)
            {
                if (!detail::VerifyFastPacket(std::span<const std::uint8_t>(Buf.data(), Bytes),
                        Offer_.Key0, Offer_.Key1))
                {
                    return;
                }
                LastClient_ = From;
                const std::uint8_t Kind = Buf[2];
                const std::uint32_t Seq = lr::detail::ReadBe32(Buf.data() + 4);
                const std::uint32_t TsUs = lr::detail::ReadBe32(Buf.data() + 8);
                const std::uint16_t DisplayId = lr::detail::ReadBe16(Buf.data() + 12);

                if (Kind == detail::FastKindPing)
                {
                    std::array<std::uint8_t, 10> Echo{};
                    std::copy_n(Buf.data() + 14, 10, Echo.begin());
                    LastCursorShape_ = detail::QueryHostCursorShape();
                    Echo[0] = static_cast<std::uint8_t>(LastCursorShape_);
                    Echo[1] = 1;
                    const auto Pong = detail::BuildFastPacket(detail::FastKindPong, Seq, TsUs, DisplayId,
                        Echo, Offer_.Key0, Offer_.Key1);
                    boost::system::error_code SendEc;
                    Socket_.send_to(asio::buffer(Pong), From, 0, SendEc);
                    return;
                }
                if (Kind == detail::FastKindReliableInput)
                {
                    std::array<std::uint8_t, 10> AckPayload{};
                    AckPayload[0] = static_cast<std::uint8_t>(LastCursorShape_);
                    AckPayload[1] = 1;
                    const auto Ack = detail::BuildFastPacket(detail::FastKindReliableAck, Seq, TsUs,
                        DisplayId, AckPayload, Offer_.Key0, Offer_.Key1);
                    boost::system::error_code SendEc;
                    Socket_.send_to(asio::buffer(Ack), From, 0, SendEc);
                    if (!detail::CheckReplayWindow(Seq, ReliableHighestSeq, ReliableMask))
                    {
                        return;
                    }
                    if (Buf[19] == static_cast<std::uint8_t>(InputKind::Move))
                    {
                        if (const auto MoveEvt =
                                DecodeInput(std::span<const std::uint8_t>(Buf.data() + 19, 5)))
                        {
                            if (OnInput_)
                            {
                                OnInput_(*MoveEvt, DisplayId);
                            }
                        }
                    }
                    if (const auto Event = DecodeInput(std::span<const std::uint8_t>(Buf.data() + 14, 5)))
                    {
                        PacketsAccepted_.fetch_add(1, std::memory_order_relaxed);
                        if (OnInput_)
                        {
                            OnInput_(*Event, DisplayId);
                        }
                    }
                    return;
                }
                if (Kind != detail::FastKindInput)
                {
                    return;
                }
                if (!detail::CheckReplayWindow(Seq, HighestSeq, ReplayMask))
                {
                    return;
                }
                if (const auto Event =
                        DecodeInput(std::span<const std::uint8_t>(Buf.data() + 14, InputPacket{}.size())))
                {
                    if (Event->Kind == InputKind::Move && Seq > 0)
                    {
                        if (Seq <= HighestMoveSeq)
                        {
                            return;
                        }
                        HighestMoveSeq = Seq;
                    }
                    PacketsAccepted_.fetch_add(1, std::memory_order_relaxed);
                    if (OnInput_)
                    {
                        OnInput_(*Event, DisplayId);
                    }
                }
            };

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
                ProcessOne(Bytes, Sender);
                for (int Batch = 0; Batch < 64 && !Stopped_.load(std::memory_order_acquire); ++Batch)
                {
                    boost::system::error_code PollEc;
                    udp::endpoint ExtraSender;
                    const std::size_t ExtraBytes =
                        Socket_.receive_from(asio::buffer(Buf), ExtraSender, 0, PollEc);
                    if (PollEc || ExtraBytes == 0)
                    {
                        break;
                    }
                    ProcessOne(ExtraBytes, ExtraSender);
                }
            }
        }

        void PunchToClient(std::vector<Address> Candidates)
        {
            auto Self = shared_from_this();
            asio::post(Strand_,
                [Self, Candidates = std::move(Candidates)]()
                {
                    if (Self->Stopped_.load(std::memory_order_acquire) || !Self->Socket_.is_open())
                    {
                        return;
                    }
                    std::array<std::uint8_t, 10> Zero{};
                    const auto Pong = detail::BuildFastPacket(detail::FastKindPong, 0, 0, 0, Zero,
                        Self->Offer_.Key0, Self->Offer_.Key1);
                    boost::system::error_code Ec;
                    for (const auto& Addr : Candidates)
                    {
                        if (Addr.Port == 0 || Addr.Ip.Value == 0)
                        {
                            continue;
                        }
                        Self->Socket_.send_to(asio::buffer(Pong),
                            udp::endpoint(asio::ip::address_v4(Addr.Ip.Value), Addr.Port), 0, Ec);
                    }
                });
        }

        void Close()
        {
            if (!Stopped_.exchange(true, std::memory_order_acq_rel))
            {
                asio::post(Strand_,
                    [this]()
                    {
                        CursorTimer_.cancel();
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
        asio::steady_timer CursorTimer_;
        InputCallback OnInput_;
        std::optional<udp::endpoint> LastClient_;
        CursorShapeId LastCursorShape_ = CursorShapeId::Arrow;
        std::uint32_t CursorSeq_ = 0;
        std::mutex WorkerMutex_;
        std::thread Worker_;
        mutable std::mutex MetaMutex_;
        FastInputOfferInfo Offer_{};
        std::atomic_bool Stopped_{false};
        std::atomic<std::uint64_t> PacketsAccepted_{0};
    };

    FastInputReceiver::FastInputReceiver(asio::io_context& Io, IPv4 BindIp, InputCallback OnInput,
        bool DiscoverStun)
        : State_(std::make_shared<Impl>(Io, BindIp, std::move(OnInput)))
    {
        State_->Start(DiscoverStun);
    }

    FastInputReceiver::~FastInputReceiver()
    {
        Close();
    }

    auto FastInputReceiver::OfferInfo() const noexcept -> FastInputOfferInfo
    {
        std::scoped_lock Guard(State_->MetaMutex_);
        return State_->Offer_;
    }

    void FastInputReceiver::PunchToClient(std::vector<Address> ClientCandidates)
    {
        if (State_)
        {
            State_->PunchToClient(std::move(ClientCandidates));
        }
    }

    auto FastInputReceiver::PacketsAccepted() const noexcept -> std::uint64_t
    {
        return State_ ? State_->PacketsAccepted_.load(std::memory_order_relaxed) : 0;
    }

    void FastInputReceiver::Close()
    {
        if (State_)
        {
            State_->Close();
        }
    }
} // namespace lr::media
