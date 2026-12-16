#include <LanRemote/Media/FastInputChannel.hpp>
#include "FastInputCodec.hpp"
#include "FastInputWorker.hpp"
#include "Sequence.hpp"
#include <LanRemote/Signaling/P2pPunch.hpp>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace lr::media
{
    namespace
    {
        namespace asio = boost::asio;
        using asio::ip::udp;
    } // namespace

    struct FastInputReceiver::Impl : detail::FastInputWorker, std::enable_shared_from_this<Impl>
    {
        Impl(asio::io_context& /*ExternalIo*/, IPv4 BindIp, InputCallback Callback)
            : CursorTimer_(Io_),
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

        void Start(bool DiscoverStun)
        {
            asio::co_spawn(Io_, RecvLoop(DiscoverStun), asio::detached);
            Launch(shared_from_this(), true);
        }

        auto CursorLoop() -> asio::awaitable<void>
        {
            while (!Stopped())
            {
                CursorTimer_.expires_after(std::chrono::milliseconds(4));
                auto [Ec] = co_await CursorTimer_.async_wait(asio::as_tuple(asio::use_awaitable));
                if (Ec || Stopped())
                    break;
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
        }

        auto RecvLoop(bool DiscoverStun) -> asio::awaitable<void>
        {
            if (DiscoverStun)
            {
                if (auto Mapped = co_await DiscoverPublicEndpoint(Socket_, {}, std::chrono::milliseconds(450)))
                {
                    std::scoped_lock Guard(MetaMutex_);
                    Offer_.PublicIp = Mapped->PublicIp;
                    Offer_.PublicPort = Mapped->PublicPort;
                }
            }
            std::array<std::uint8_t, 128> Buf{};
            udp::endpoint Sender;
            detail::SequenceWindow Motion, Reliable;
            std::optional<std::uint32_t> LastMove;

            auto ProcessOne = [&](std::size_t Bytes, const udp::endpoint& From)
            {
                if (!detail::VerifyFastPacket(std::span<const std::uint8_t>(Buf.data(), Bytes),
                        Offer_.Key0, Offer_.Key1))
                {
                    return;
                }
                // 在同一执行器上接收和更新地址。未收到有效数据之前没有光标观察者。
                if (!std::exchange(LastClient_, From))
                    asio::co_spawn(Io_, CursorLoop(), asio::detached);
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
                    if (!Reliable.Accept(Seq))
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
                                if (Stopped())
                                    return;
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
                // 普通移动兼容早期未编号的位置。离散输入则始终按序号确认。
                if (Seq != 0 && !Motion.Accept(Seq))
                {
                    return;
                }
                if (const auto Event =
                        DecodeInput(std::span<const std::uint8_t>(Buf.data() + 14, InputPacket{}.size())))
                {
                    if (Event->Kind == InputKind::Move && Seq > 0)
                    {
                        if (LastMove && !detail::NewerSequence(Seq, *LastMove))
                        {
                            return;
                        }
                        LastMove = Seq;
                    }
                    PacketsAccepted_.fetch_add(1, std::memory_order_relaxed);
                    if (OnInput_)
                    {
                        OnInput_(*Event, DisplayId);
                    }
                }
            };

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
                ProcessOne(Bytes, Sender);
                for (int Batch = 0; Batch < 64 && !Stopped(); ++Batch)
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
            if (Stopped())
                return;
            asio::post(Io_,
                [Weak = weak_from_this(), Candidates = std::move(Candidates)]()
                {
                    const auto Self = Weak.lock();
                    if (!Self || Self->Stopped() || !Self->Socket_.is_open())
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
                Stop(CursorTimer_);
            }
            Join();
        }

        asio::steady_timer CursorTimer_;
        InputCallback OnInput_;
        std::optional<udp::endpoint> LastClient_;
        CursorShapeId LastCursorShape_ = CursorShapeId::Arrow;
        std::uint32_t CursorSeq_ = 0;
        mutable std::mutex MetaMutex_;
        FastInputOfferInfo Offer_{};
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
