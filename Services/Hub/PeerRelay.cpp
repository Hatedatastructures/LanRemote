#include "PeerState.hpp"

#include <algorithm>
#include <array>
#include <type_traits>

namespace hub
{
    namespace
    {
        auto Buffered(TlsStream& Stream)
            -> std::size_t
        {
            return static_cast<std::size_t>(SSL_pending(Stream.native_handle()));
        }

        auto Buffered(Tcp::socket& Socket)
            -> std::size_t
        {
            return Socket.available();
        }
    } // namespace

    template<class SourceStream>
    auto Server::State::Peer::Copy(SourceStream& Source, Flow& StreamFlow)
        -> asio::awaitable<void>
    {
        std::array<char, BlockSize> Buf;
        const bool Metered = Hub.Settings.MaxMbps != 0;
        while (Phase != Closed && Phase != Finishing)
        {
            // 等待会合或需要限速时先取一个字节。已建立的不限速流一次读取当前可用数据。
            const auto Capacity = !Metered && Phase == Relay ? BlockSize : 1;
            auto N = co_await Source.async_read_some(asio::buffer(Buf.data(), Capacity), asio::use_awaitable);
            if (N == 0)
            {
                continue;
            }
            if (Phase == Waiting)
            {
                Reject("protocol");
                co_return;
            }
            if (Phase == Joining)
            {
                Error Ec;
                co_await Gate.async_wait(asio::redirect_error(asio::use_awaitable, Ec));
            }
            if (Phase != Relay)
            {
                co_return;
            }
            auto Other = Partner.lock();
            if (Metered)
            {
                N += std::min(BlockSize - N, Buffered(Source));
                if (!co_await Hub.Ingress.Acquire(StreamFlow.ReadWait, N) || Phase != Relay)
                {
                    co_return;
                }
                if (N > 1)
                {
                    co_await asio::async_read(Source, asio::buffer(Buf.data() + 1, N - 1), asio::use_awaitable);
                    if (Phase != Relay)
                    {
                        co_return;
                    }
                }
                if (!co_await Hub.Egress.Acquire(StreamFlow.WriteWait, N) || Phase != Relay)
                {
                    co_return;
                }
            }
            const auto Data = asio::buffer(Buf.data(), N);
            StreamFlow.Stall = SteadyClock::now() + std::chrono::seconds(15);
            ArmDeadline();
            if constexpr (std::is_same_v<SourceStream, Tcp::socket>)
            {
                co_await asio::async_write(Tls, Data, asio::use_awaitable);
            }
            else if (Other)
            {
                co_await asio::async_write(Other->Tls, Data, asio::use_awaitable);
            }
            else
            {
                co_await asio::async_write(Turn, Data, asio::use_awaitable);
            }
            StreamFlow.Stall = SteadyClock::time_point::max();
            if (Phase == Relay)
            {
                TouchRelay(Other);
            }
        }
    }

    auto ReadFrame(TlsStream& Stream)
        -> asio::awaitable<std::string>
    {
        std::array<unsigned char, 2> Header{};
        co_await asio::async_read(Stream, asio::buffer(Header), asio::use_awaitable);
        const auto Size = static_cast<std::size_t>(Header[0]) * 256 + Header[1];
        if (Size == 0 || Size > MaxFrame)
        {
            co_return std::string{};
        }
        std::string Body(Size, ' ');
        co_await asio::async_read(Stream, asio::buffer(Body), asio::use_awaitable);
        if (!std::ranges::all_of(Body, [](unsigned char C) { return C >= 32 && C <= 126; }))
        {
            Body.clear();
        }
        co_return Body;
    }

    auto WriteFrame(TlsStream& Stream, std::string Body)
        -> asio::awaitable<void>
    {
        const std::array<unsigned char, 2> Header{static_cast<unsigned char>(Body.size() >> 8),
            static_cast<unsigned char>(Body.size())};
        const std::array<asio::const_buffer, 2> Packet{asio::buffer(Header), asio::buffer(Body)};
        co_await asio::async_write(Stream, Packet, asio::use_awaitable);
    }

    auto Fields(std::string_view Text)
        -> std::vector<std::string_view>
    {
        std::vector<std::string_view> Result;
        while (!Text.empty())
        {
            const auto Pos = Text.find(' ');
            if (!Pos || Result.size() == 4)
            {
                return {};
            }
            Result.push_back(Text.substr(0, Pos));
            if (Pos == Text.npos)
            {
                return Result;
            }
            Text.remove_prefix(Pos + 1);
        }
        return {};
    }

    auto KeyField(std::string_view Value)
        -> bool
    {
        return Value.size() == 64 && NormalizeId(Value) == Value;
    }

    Server::State::Peer::Peer(State& Owner, Tcp::socket Socket)
        : Hub(Owner), Tls(std::move(Socket), Hub.Tls), Turn(Hub.Io), Deadline(Hub.Io), Ping(Hub.Io),
          Gate(Hub.Io, SteadyClock::time_point::max())
    {
    }

    auto Server::State::Peer::Run(asio::awaitable<void> Task)
        -> void
    {
        asio::co_spawn(Hub.Io, std::move(Task),
            [Self = shared_from_this()](std::exception_ptr Failure)
            {
                if (Failure)
                {
                    Self->Close();
                }
            });
    }

    auto Server::State::Peer::WriteLimit() const noexcept
        -> SteadyClock::time_point
    {
        return std::min({ControlWrite, FromClient.Stall, FromTurn.Stall});
    }

    auto Server::State::Peer::ArmDeadline()
        -> void
    {
        const auto Next = std::min(Cutoff, WriteLimit());
        if (Phase == Closed || (TimerArmed && Deadline.expiry() <= Next))
        {
            return;
        }
        TimerArmed = true;
        const auto Version = ++TimerVersion;
        Deadline.expires_at(Next);
        Deadline.async_wait(
            [Self = shared_from_this(), Version](Error Ec)
            {
                if (Ec || Self->Phase == Closed || Self->TimerVersion != Version)
                {
                    return;
                }
                Self->TimerArmed = false;
                const auto Now = SteadyClock::now();
                if (Now >= Self->WriteLimit())
                {
                    Self->Close();
                }
                else if (Now < Self->Cutoff)
                {
                    Self->ArmDeadline();
                }
                else if (Self->Phase == Waiting)
                {
                    Self->Reject("timeout");
                }
                else if (Self->Phase == Listening)
                {
                    Self->Reject("offline");
                }
                else
                {
                    Self->Close();
                }
            });
    }

    auto Server::State::Peer::Until(SteadyClock::time_point At)
        -> void
    {
        Cutoff = std::min(At, Lifetime);
        ArmDeadline();
    }

    auto Server::State::Peer::Timeout(SteadyClock::duration Duration)
        -> void
    {
        Until(SteadyClock::now() + Duration);
    }

    auto Server::State::Peer::Unlist()
        -> void
    {
        if (V2)
        {
            UnlistV2();
            return;
        }
        if (!Ticket.empty())
        {
            Hub.Tickets.erase(Ticket);
            Ticket.clear();
        }
        const auto Reg = Hub.Online.find(Id);
        if (Reg == Hub.Online.end() || Reg->second != this)
        {
            return;
        }
        Hub.Online.erase(Reg);
        ClearPairPublication("offline");
        std::vector<std::shared_ptr<Peer>> Abandoned;
        for (const auto& [Unused, DialPeer] : Hub.Tickets)
        {
            if (DialPeer->Target == Id)
            {
                Abandoned.push_back(DialPeer->shared_from_this());
            }
        }
        for (const auto& DialPeer : Abandoned)
        {
            DialPeer->Reject("offline");
        }
    }

    auto Server::State::Peer::Close()
        -> void
    {
        if (Phase == Closed)
        {
            return;
        }
        auto Keep = shared_from_this();
        Phase = Closed;
        Unlist();
        for (auto* Timer : {&Deadline, &Ping, &Gate})
        {
            Timer->cancel();
        }
        for (auto* StreamFlow : {&FromClient, &FromTurn})
        {
            Hub.Ingress.Cancel(StreamFlow->ReadWait);
            Hub.Egress.Cancel(StreamFlow->WriteWait);
        }
        Error Ignored;
        Tls.next_layer().close(Ignored);
        Turn.close(Ignored);
        if (auto Other = Partner.lock())
        {
            Other->Close();
        }
        Hub.Active.erase(this);
    }

    auto Server::State::Peer::Drain()
        -> asio::awaitable<void>
    {
        while (Phase != Closed && !Output.empty())
        {
            auto Next = std::move(Output.front());
            Output.pop_front();
            ControlWrite = SteadyClock::now() + ControlWriteTimeout;
            ArmDeadline();
            co_await WriteFrame(Tls, std::move(Next));
            ControlWrite = SteadyClock::time_point::max();
        }
        Writing = false;
        if (Phase == Finishing)
        {
            Error Ignored;
            // Send the terminal reply before closing a socket that may still have a pending read.
            Tls.next_layer().shutdown(Tcp::socket::shutdown_send, Ignored);
            Close();
        }
    }

    auto Server::State::Peer::Enqueue(std::string Text, bool Priority)
        -> bool
    {
        if (Phase == Closed || Output.size() >= MaxQueued)
        {
            return false;
        }
        if (Priority)
        {
            Output.push_front(std::move(Text));
        }
        else
        {
            Output.push_back(std::move(Text));
        }
        if (!Writing)
        {
            Writing = true;
            Run(Drain());
        }
        return true;
    }

    auto Server::State::Peer::Finish(std::string Frame)
        -> void
    {
        if (Phase == Finishing || Phase == Closed)
        {
            return;
        }
        if (Phase == Joining || Phase == Relay)
        {
            Close();
            return;
        }
        Phase = Finishing;
        Unlist();
        Ping.cancel();
        Output.clear();
        Timeout(ControlWriteTimeout);
        Enqueue(std::move(Frame));
    }

    auto Server::State::Peer::Reject(std::string_view Reason)
        -> void
    {
        Finish("ERR " + std::string(Reason));
    }

    auto Server::State::Peer::FinishTurnCredentials(std::string_view Principal, std::chrono::seconds Ttl)
        -> void
    {
        auto Reply = TurnCredentials(Hub.Settings, Principal, Ttl);
        if (ReportTurnPort)
        {
            Reply += ' ' + std::to_string(Hub.Settings.TurnUdpPort);
        }
        Finish(std::move(Reply));
    }

    auto Server::State::Peer::Heartbeat()
        -> asio::awaitable<void>
    {
        while (Phase == Listening)
        {
            Ping.expires_after(PingInterval);
            Error Ec;
            co_await Ping.async_wait(asio::redirect_error(asio::use_awaitable, Ec));
            if (Ec)
            {
                co_return;
            }
            if (Phase == Listening && !Enqueue("PING", true))
            {
                Reject("busy");
                co_return;
            }
        }
    }

    auto Server::State::Peer::Listen(std::string Ready)
        -> asio::awaitable<void>
    {
        if (!V2 && !Hub.Online.emplace(Id, this).second)
        {
            Reject("busy");
            co_return;
        }
        Phase = Listening;
        Timeout(OfflineAfter);
        Enqueue(std::move(Ready));
        Run(Heartbeat());
        auto Interval = SteadyClock::now();
        unsigned Received = 0;
        while (Phase == Listening)
        {
            auto Message = co_await ReadFrame(Tls);
            if (Phase != Listening)
            {
                co_return;
            }
            const auto Now = SteadyClock::now();
            if (Now >= Cutoff)
            {
                Reject("offline");
                co_return;
            }
            if (Now - Interval >= std::chrono::seconds(1))
            {
                Interval = Now;
                Received = 0;
            }
            if (++Received > 32)
            {
                Reject("busy");
                co_return;
            }
            if (Message == "PING")
            {
                if (!Enqueue("PONG"))
                {
                    Reject("busy");
                    co_return;
                }
            }
            else if (V2 && (Message.starts_with("APPROVE ") || Message.starts_with("SKIP ")))
            {
                Decide(Message);
            }
            else if (!V2 && Message.starts_with("SKIP "))
            {
                const auto Key = NormalizeId(std::string_view(Message).substr(5));
                if (Key.empty())
                {
                    Reject("protocol");
                    co_return;
                }
                auto Pending = Hub.Tickets.find(Key);
                if (Pending != Hub.Tickets.end() && Pending->second->Target == Id)
                {
                    Pending->second->Reject("denied");
                }
            }
            else if (Message != "PONG")
            {
                Reject("protocol");
                co_return;
            }
            Until(Now + OfflineAfter);
        }
    }

    auto Server::State::Peer::TouchRelay(const std::shared_ptr<Peer>& Other)
        -> void
    {
        const auto At = SteadyClock::now() + Hub.Settings.RelayIdle;
        Until(At);
        if (Other)
        {
            Other->Until(At);
        }
    }

    auto Server::State::Peer::CopyClient()
        -> asio::awaitable<void>
    {
        return Copy(Tls, FromClient);
    }

    auto Server::State::Peer::CopyTurn()
        -> asio::awaitable<void>
    {
        return Copy(Turn, FromTurn);
    }

    auto Server::State::Peer::Establish(std::shared_ptr<Peer> Dialer, std::string DialReply,
        std::string JoinReply)
        -> asio::awaitable<void>
    {
        Partner = Dialer;
        Dialer->Partner = shared_from_this();
        Phase = Dialer->Phase = Joining;
        Timeout(ControlTimeout);
        Dialer->Timeout(ControlTimeout);
        co_await WriteFrame(Dialer->Tls, std::move(DialReply));
        if (Phase != Joining)
        {
            co_return;
        }
        co_await WriteFrame(Tls, std::move(JoinReply));
        if (Phase != Joining)
        {
            co_return;
        }
        Phase = Dialer->Phase = Relay;
        TouchRelay(Dialer);
        Dialer->Gate.cancel();
        co_await CopyClient();
    }
} // namespace hub
