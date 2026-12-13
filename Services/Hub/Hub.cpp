#include "Hub.hpp"
#include "Accounts.hpp"
#include "Bandwidth.hpp"
#include "PairCodes.hpp"
#include "Security.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <deque>
#include <fstream>
#include <optional>
#include <unordered_map>
#include <vector>

namespace hub
{
    using namespace std::chrono_literals;
    using Tcp = asio::ip::tcp;
    using TlsStream = asio::ssl::stream<Tcp::socket>;
    using Error = boost::system::error_code;
    using asio::use_awaitable;
    constexpr auto ControlTimeout = 8s, ControlWriteTimeout = 5s, PingInterval = 25s, OfflineAfter = 65s;
    constexpr auto PairCodeMaxTtl = 120s;
    constexpr std::string_view PairCodeMode = "pair-code";
    constexpr std::size_t MaxFrame = 384, MaxQueued = 32;

    namespace
    {
        asio::awaitable<std::string> ReadFrame(TlsStream& Stream)
        {
            std::array<unsigned char, 2> Header{};
            co_await asio::async_read(Stream, asio::buffer(Header), use_awaitable);
            const auto Size = static_cast<std::size_t>(Header[0]) * 256 + Header[1];
            if (Size == 0 || Size > MaxFrame)
                co_return std::string{};
            std::string Body(Size, ' ');
            co_await asio::async_read(Stream, asio::buffer(Body), use_awaitable);
            if (!std::ranges::all_of(Body, [](unsigned char C) { return C >= 32 && C <= 126; }))
                Body.clear();
            co_return Body;
        }

        asio::awaitable<void> WriteFrame(TlsStream& Stream, std::string Body)
        {
            const std::array<unsigned char, 2> Header{static_cast<unsigned char>(Body.size() >> 8),
                static_cast<unsigned char>(Body.size())};
            const std::array<asio::const_buffer, 2> Packet{asio::buffer(Header), asio::buffer(Body)};
            co_await asio::async_write(Stream, Packet, use_awaitable);
        }

        bool ModeAllowed(std::string_view S)
        {
            return S == "pair" || S == "control" || S == "file";
        }

        std::vector<std::string_view> Fields(std::string_view Text)
        {
            std::vector<std::string_view> Result;
            while (!Text.empty())
            {
                const auto Pos = Text.find(' ');
                if (!Pos || Result.size() == 4)
                    return {};
                Result.push_back(Text.substr(0, Pos));
                if (Pos == Text.npos)
                    return Result;
                Text.remove_prefix(Pos + 1);
            }
            return {};
        }

        bool KeyField(std::string_view Value)
        {
            return Value.size() == 64 && NormalizeId(Value) == Value;
        }

        std::chrono::seconds PairCodeTtl(std::string_view Value)
        {
            unsigned Seconds = 0;
            const auto [End, Error] = std::from_chars(Value.data(), Value.data() + Value.size(), Seconds);
            if (Error != std::errc{} || End != Value.data() + Value.size() ||
                Seconds > PairCodeMaxTtl.count())
                return 0s;
            return std::chrono::seconds(Seconds);
        }

        bool PairCodeField(std::string_view Value)
        {
            return Value.size() == 8 &&
                std::ranges::all_of(Value, [](char C) { return C >= '0' && C <= '9'; });
        }

        asio::awaitable<std::string> HashOnWorker(std::string Password, std::string Salt)
        {
            co_return PasswordDigest(std::move(Password), std::move(Salt));
        }

        std::size_t Buffered(TlsStream& Stream)
        {
            return static_cast<std::size_t>(SSL_pending(Stream.native_handle()));
        }

        std::size_t Buffered(Tcp::socket& Socket)
        {
            return Socket.available();
        }
    } // namespace

    struct Server::State
    {
        struct Peer;
        asio::io_context& Io;
        Config Settings;
        asio::ssl::context Tls{asio::ssl::context::tls_server};
        Tcp::acceptor Acceptor;
        asio::steady_timer AcceptDelay, Refresh;
        Bandwidth Ingress, Egress;
        std::unordered_map<Peer*, std::shared_ptr<Peer>> Active;
        std::unordered_map<std::string, Peer*> Online, Tickets;
        std::unique_ptr<hub::Accounts> Accounts;
        std::unique_ptr<asio::thread_pool> PasswordWorker;
        unsigned PasswordJobs = 0;

        struct AttemptWindow
        {
            SteadyClock::time_point Expiry{};
            unsigned Count = 0;

            bool Allow(SteadyClock::time_point Now, unsigned Limit)
            {
                if (Now >= Expiry)
                    *this = {Now + 1min, 0};
                if (Count >= Limit)
                    return false;
                ++Count;
                return true;
            }
        };

        using AttemptWindows = std::unordered_map<std::string, AttemptWindow>;
        AttemptWindows Attempts, PairAttemptsByDevice, PairAttemptsByAddress, PairPublicationsByDevice;
        AttemptWindow PairAttemptsTotal;
        PairCodeIndex PairCodes;
        std::unordered_map<std::string, Peer*> AccountOnline, Offers, Routes, FileRoutes;
        std::optional<DeviceList> PublishedAdmissions;
        bool Stopping = false;

        State(asio::io_context& Io, Config Config)
            : Io(Io), Settings(std::move(Config)), Acceptor(Io), AcceptDelay(Io), Refresh(Io),
              Ingress(Io, Settings.MaxMbps), Egress(Io, Settings.MaxMbps)
        {
            ConfigureTls(Tls, Settings);
            if (!Settings.AccountDb.empty())
            {
                Accounts = std::make_unique<hub::Accounts>(Settings.AccountDb);
                PasswordWorker = std::make_unique<asio::thread_pool>(1);
            }
        }

        void Start();
        void Accept();
        void Revalidate();
        void RevokeInvalidRoutes();
        bool AllowAttempt(const std::string& Address);
        static bool AllowAttempt(AttemptWindows& Windows, const std::string& Key, SteadyClock::time_point Now,
            unsigned Limit);
        bool AllowPairRedeem(const std::string& Device, const std::string& Address);
        DeviceList CurrentDevices() const;
        bool PublishTurnAdmissions(const DeviceList& Allowed);
        void Stop();
    };

    struct Server::State::Peer : std::enable_shared_from_this<Peer>
    {
        enum ConnectionPhase
        {
            Handshake,
            Command,
            Listening,
            Waiting,
            Joining,
            Relay,
            Finishing,
            Closed
        };

        struct Flow
        {
            explicit Flow(asio::io_context& Io) : Stall(Io)
            {
            }

            Bandwidth::Slot ReadWait, WriteWait;
            asio::steady_timer Stall;
        };

        struct PairPublication
        {
            std::string Code, Token;
            SteadyClock::time_point Expiry;
            std::weak_ptr<Peer> Dialer;
        };

        State& Hub;
        TlsStream Tls;
        Tcp::socket Turn;
        asio::steady_timer Deadline, Ping, ControlWrite, Gate;
        Flow FromClient, FromTurn;
        ConnectionPhase Phase = Handshake;
        std::string Id, Ticket, Target;
        std::weak_ptr<Peer> Partner;
        SteadyClock::time_point Cutoff{}, TicketExpiry{};
        bool TimerArmed = false, Writing = false;
        bool V2 = false, ReportTurnPort = false, GuestSlot = false, Approved = false, FixedOffer = false;
        bool ShortPairDial = false;
        std::optional<PairPublication> PublishedPair;
        unsigned OfferAttempts = 0;
        hub::Login Login;
        std::string Offer, RouteTicket, FileTicket, RelayAlias, Address;
        std::weak_ptr<Peer> Receiver, Incoming, ParentRoute, FileRoute;
        SteadyClock::time_point Lifetime = SteadyClock::time_point::max();
        std::uint64_t TimerVersion = 0;
        std::deque<std::string> Output;

        Peer(State& Owner, Tcp::socket Socket)
            : Hub(Owner), Tls(std::move(Socket), Hub.Tls), Turn(Hub.Io), Deadline(Hub.Io), Ping(Hub.Io),
              ControlWrite(Hub.Io), Gate(Hub.Io, SteadyClock::time_point::max()), FromClient(Hub.Io),
              FromTurn(Hub.Io)
        {
        }

        void Run(asio::awaitable<void> Task)
        {
            asio::co_spawn(Hub.Io, std::move(Task),
                [Self = shared_from_this()](std::exception_ptr Error)
                {
                    if (Error)
                        Self->Close();
                });
        }

        void ArmDeadline()
        {
            TimerArmed = true;
            const auto Version = ++TimerVersion;
            Deadline.expires_at(Cutoff);
            Deadline.async_wait(
                [Self = shared_from_this(), Version](Error Ec)
                {
                    if (Ec || Self->Phase == Closed || Self->TimerVersion != Version)
                        return;
                    Self->TimerArmed = false;
                    if (SteadyClock::now() < Self->Cutoff)
                        Self->ArmDeadline();
                    else if (Self->Phase == Waiting)
                        Self->Reject("timeout");
                    else if (Self->Phase == Listening)
                        Self->Reject("offline");
                    else
                        Self->Close();
                });
        }

        void Until(SteadyClock::time_point At)
        {
            Cutoff = std::min(At, Lifetime);
            if (!TimerArmed || Cutoff < Deadline.expiry())
                ArmDeadline();
        }

        void Timeout(SteadyClock::duration D)
        {
            Until(SteadyClock::now() + D);
        }

        void Unlist()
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
                return;
            Hub.Online.erase(Reg);
            ClearPairPublication("offline");
            std::vector<std::shared_ptr<Peer>> Abandoned;
            for (const auto& [Unused, Dial] : Hub.Tickets)
                if (Dial->Target == Id)
                    Abandoned.push_back(Dial->shared_from_this());
            for (const auto& Dial : Abandoned)
                Dial->Reject("offline");
        }

        void Close()
        {
            if (Phase == Closed)
                return;
            auto Keep = shared_from_this();
            Phase = Closed;
            Unlist();
            for (auto* Timer : {&Deadline, &Ping, &ControlWrite, &Gate, &FromClient.Stall, &FromTurn.Stall})
                Timer->cancel();
            for (auto* Flow : {&FromClient, &FromTurn})
            {
                Hub.Ingress.Cancel(Flow->ReadWait);
                Hub.Egress.Cancel(Flow->WriteWait);
            }
            Error Ignored;
            Tls.next_layer().close(Ignored);
            Turn.close(Ignored);
            if (auto Other = Partner.lock())
                Other->Close();
            Hub.Active.erase(this);
        }

        void WatchWrite(asio::steady_timer& Timer, SteadyClock::duration Limit)
        {
            Timer.expires_after(Limit);
            const auto At = Timer.expiry();
            Timer.async_wait(
                [Weak = weak_from_this(), &Timer, At](Error Ec)
                {
                    if (!Ec)
                        if (auto Self = Weak.lock(); Self && Timer.expiry() == At)
                            Self->Close();
                });
        }

        asio::awaitable<void> Drain()
        {
            while (Phase != Closed && !Output.empty())
            {
                auto Next = std::move(Output.front());
                Output.pop_front();
                WatchWrite(ControlWrite, ControlWriteTimeout);
                co_await WriteFrame(Tls, std::move(Next));
                ControlWrite.cancel();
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

        bool Enqueue(std::string Text, bool Priority = false)
        {
            if (Phase == Closed || Output.size() >= MaxQueued)
                return false;
            if (Priority)
                Output.push_front(std::move(Text));
            else
                Output.push_back(std::move(Text));
            if (!Writing)
            {
                Writing = true;
                Run(Drain());
            }
            return true;
        }

        void Finish(std::string Frame)
        {
            if (Phase == Finishing || Phase == Closed)
                return;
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

        void Reject(std::string_view Reason)
        {
            Finish("ERR " + std::string(Reason));
        }

        void FinishTurnCredentials(std::string_view Principal, std::chrono::seconds Ttl)
        {
            auto Reply = TurnCredentials(Hub.Settings, Principal, Ttl);
            if (ReportTurnPort)
                Reply += ' ' + std::to_string(Hub.Settings.TurnUdpPort);
            Finish(std::move(Reply));
        }

        asio::awaitable<void> Heartbeat()
        {
            while (Phase == Listening)
            {
                Ping.expires_after(PingInterval);
                Error Ec;
                co_await Ping.async_wait(asio::redirect_error(use_awaitable, Ec));
                if (Ec)
                    co_return;
                if (Phase == Listening && !Enqueue("PING", true))
                {
                    Reject("busy");
                    co_return;
                }
            }
        }

        asio::awaitable<void> Listen(std::string Ready = "READY")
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
                    co_return;
                const auto Now = SteadyClock::now();
                if (Now >= Cutoff)
                {
                    Reject("offline");
                    co_return;
                }
                if (Now - Interval >= 1s)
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
                        Pending->second->Reject("denied");
                }
                else if (Message != "PONG")
                {
                    Reject("protocol");
                    co_return;
                }
                Until(Now + OfflineAfter);
            }
        }

        void TouchRelay(const std::shared_ptr<Peer>& Other)
        {
            const auto At = SteadyClock::now() + Hub.Settings.RelayIdle;
            Until(At);
            if (Other)
                Other->Until(At);
        }

        template <class SourceStream>
        asio::awaitable<void> Copy(SourceStream& Source, Flow& Flow)
        {
            std::array<char, BlockSize> Buf;
            while (Phase != Closed && Phase != Finishing)
            {
                // One byte detects EOF on a pending DIAL and avoids reserving rate credit for idle sockets.
                co_await asio::async_read(Source, asio::buffer(Buf.data(), 1), use_awaitable);
                if (Phase == Waiting)
                {
                    Reject("protocol");
                    co_return;
                }
                if (Phase == Joining)
                {
                    Error Ec;
                    co_await Gate.async_wait(asio::redirect_error(use_awaitable, Ec));
                }
                if (Phase != Relay)
                    co_return;
                auto Other = Partner.lock();
                const auto N = 1 + std::min(BlockSize - 1, Buffered(Source));
                if (!co_await Hub.Ingress.Acquire(Flow.ReadWait, N) || Phase != Relay)
                    co_return;
                if (N > 1)
                    co_await asio::async_read(Source, asio::buffer(Buf.data() + 1, N - 1), use_awaitable);
                if (Phase != Relay)
                    co_return;
                if (!co_await Hub.Egress.Acquire(Flow.WriteWait, N) || Phase != Relay)
                    co_return;
                const auto Data = asio::buffer(Buf.data(), N);
                WatchWrite(Flow.Stall, 15s);
                if constexpr (std::is_same_v<SourceStream, Tcp::socket>)
                    co_await asio::async_write(Tls, Data, use_awaitable);
                else if (Other)
                    co_await asio::async_write(Other->Tls, Data, use_awaitable);
                else
                    co_await asio::async_write(Turn, Data, use_awaitable);
                Flow.Stall.cancel();
                if (Phase == Relay)
                    TouchRelay(Other);
            }
        }

        void Dial(std::string Destination, std::string_view Mode, const DeviceList& Allowed,
            SteadyClock::time_point Expiry = SteadyClock::time_point::max())
        {
            if (!Allowed.contains(Destination))
            {
                Reject("denied");
                return;
            }
            const auto Reg = Hub.Online.find(Destination);
            if (Reg == Hub.Online.end())
            {
                Reject("offline");
                return;
            }
            auto* Listener = Reg->second;
            if (SteadyClock::now() >= Listener->Cutoff)
            {
                Listener->Reject("offline");
                Reject("offline");
                return;
            }
            Target = std::move(Destination);
            do
            {
                Ticket = NewTicket();
            }
            while (!Hub.Tickets.emplace(Ticket, this).second);
            Phase = Waiting;
            ShortPairDial = Mode == PairCodeMode;
            TicketExpiry = std::min(SteadyClock::now() + Hub.Settings.TicketTtl, Expiry);
            Until(TicketExpiry);
            if (!Listener->Enqueue("IN " + Ticket + " " + Id + " " + std::string(Mode)))
            {
                Reject("busy");
                return;
            }
            Run(Copy(Tls, FromClient));
        }

        void ClearPairPublication(std::string_view Reason = "denied")
        {
            if (!PublishedPair)
                return;
            Hub.PairCodes.Retire(PublishedPair->Code, PublishedPair->Expiry);
            auto Dialer = PublishedPair->Dialer.lock();
            PublishedPair.reset();
            if (Dialer && Dialer->Phase == Waiting)
                Dialer->Reject(Reason);
        }

        void PublishPairCode(std::string_view Token, std::chrono::seconds Ttl)
        {
            const auto Entry = Hub.Online.find(Id);
            const auto Now = SteadyClock::now();
            if (Entry == Hub.Online.end() || Now >= Entry->second->Cutoff)
            {
                Reject("offline");
                return;
            }
            auto& Listener = *Entry->second;
            if (Listener.PublishedPair)
            {
                if (Now < Listener.PublishedPair->Expiry)
                {
                    Reject("busy");
                    return;
                }
                Listener.ClearPairPublication("timeout");
            }
            if (!Hub.AllowAttempt(Hub.PairPublicationsByDevice, Id, Now, 8))
            {
                Reject("quota");
                return;
            }
            const auto Expiry = Now + Ttl;
            auto Code = Hub.PairCodes.Reserve(Id, Now, Expiry, NewPairCode);
            if (Code.empty())
            {
                Reject("busy");
                return;
            }
            Listener.PublishedPair = PairPublication{Code, std::string(Token), Expiry, {}};
            Finish("PAIR-CODE " + Code + ' ' + std::to_string(Ttl.count()));
        }

        void CancelPairCode(std::string_view Token)
        {
            const auto Entry = Hub.Online.find(Id);
            if (Entry != Hub.Online.end())
            {
                auto& Listener = *Entry->second;
                if (Listener.PublishedPair && Listener.PublishedPair->Token == Token)
                    Listener.ClearPairPublication();
            }
            Finish("OK");
        }

        void RedeemPairCode(const std::string& Code, const DeviceList& Allowed)
        {
            const auto Now = SteadyClock::now();
            const auto* Issuer = Hub.PairCodes.Find(Code, Now);
            if (!Issuer || *Issuer == Id || !Allowed.contains(*Issuer))
            {
                Reject("denied");
                return;
            }
            const auto Entry = Hub.Online.find(*Issuer);
            if (Entry == Hub.Online.end() || Now >= Entry->second->Cutoff)
            {
                Reject("denied");
                return;
            }
            auto& Publication = Entry->second->PublishedPair;
            if (!Publication || Publication->Code != Code || Now >= Publication->Expiry)
            {
                Reject("denied");
                return;
            }
            Hub.PairCodes.Retire(Code, Publication->Expiry);
            Publication->Dialer = weak_from_this();
            Dial(Entry->first, PairCodeMode, Allowed, Publication->Expiry);
        }

        void ShortPairCommand(const std::string& Request, const DeviceList& Allowed)
        {
            const auto Op = std::string_view(Request).substr(0, Request.find(' '));
            if (Op == "PAIR-REDEEM" &&
                !Hub.AllowPairRedeem(Id, Tls.next_layer().remote_endpoint().address().to_string()))
            {
                Reject("quota");
                return;
            }
            const auto Args = Fields(Request);
            if (Op == "PAIR-OFFER" && Args.size() == 3 && KeyField(Args[1]))
            {
                const auto Ttl = PairCodeTtl(Args[2]);
                if (Ttl > 0s)
                {
                    PublishPairCode(Args[1], Ttl);
                    return;
                }
            }
            else if (Op == "PAIR-CANCEL" && Args.size() == 2 && KeyField(Args[1]))
            {
                CancelPairCode(Args[1]);
                return;
            }
            else if (Op == "PAIR-REDEEM" && Args.size() == 2 && PairCodeField(Args[1]))
            {
                RedeemPairCode(std::string(Args[1]), Allowed);
                return;
            }
            Reject("protocol");
        }

        asio::awaitable<void> Join(const std::string& Key)
        {
            const auto Found = Hub.Tickets.find(Key);
            if (Found == Hub.Tickets.end() || Found->second->Target != Id)
            {
                Reject("denied");
                co_return;
            }
            auto Dialer = Found->second->shared_from_this();
            if (SteadyClock::now() >= Dialer->TicketExpiry)
            {
                Dialer->Reject("timeout");
                Reject("denied");
                co_return;
            }
            const bool Admitted = [&]
            {
                const auto Allowed = Hub.CurrentDevices();
                return Allowed.contains(Id) && Allowed.contains(Dialer->Id);
            }();
            if (!Admitted)
            {
                Dialer->Reject("denied");
                Reject("denied");
                co_return;
            }
            const auto Reg = Hub.Online.find(Id);
            if (Reg == Hub.Online.end() || SteadyClock::now() >= Reg->second->Cutoff)
            {
                Dialer->Reject("offline");
                Reject("offline");
                co_return;
            }
            std::string DialReply = "OK";
            if (Dialer->ShortPairDial)
            {
                auto& Publication = Reg->second->PublishedPair;
                if (!Publication || Publication->Dialer.lock() != Dialer ||
                    SteadyClock::now() >= Dialer->TicketExpiry)
                {
                    Dialer->Reject("denied");
                    Reject("denied");
                    co_return;
                }
                DialReply += ' ' + Id + ' ' + Publication->Token;
                Publication.reset();
            }
            Hub.Tickets.erase(Found);
            Dialer->Ticket.clear();
            co_await Establish(Dialer, std::move(DialReply), "OK");
        }

        asio::awaitable<void> Establish(std::shared_ptr<Peer> Dialer, std::string DialReply,
            std::string JoinReply)
        {
            Partner = Dialer;
            Dialer->Partner = shared_from_this();
            Phase = Dialer->Phase = Joining;
            Timeout(ControlTimeout);
            Dialer->Timeout(ControlTimeout);
            co_await WriteFrame(Dialer->Tls, std::move(DialReply));
            if (Phase != Joining)
                co_return;
            co_await WriteFrame(Tls, std::move(JoinReply));
            if (Phase != Joining)
                co_return;
            Phase = Dialer->Phase = Relay;
            TouchRelay(Dialer);
            Dialer->Gate.cancel();
            co_await Copy(Tls, FromClient);
        }

        void UnlistV2();
        bool ReserveGuest();
        bool AuthorizedRoute() const;
        void RequestRoute(Peer& Listener);
        void RequestFile(const std::shared_ptr<Peer>& Route);
        asio::awaitable<void> JoinFile(std::string_view Key);
        void Decide(std::string_view Message);
        asio::awaitable<void> JoinV2(std::string_view Key);
        asio::awaitable<void> Authenticate(const std::vector<std::string_view>& Args);
        asio::awaitable<void> CommandV2(const std::string& Request);

        asio::awaitable<void> Serve()
        {
            if (Phase == Closed)
                co_return;
            Timeout(ControlTimeout);
            Tls.next_layer().set_option(Tcp::no_delay(true));
            co_await Tls.async_handshake(asio::ssl::stream_base::server, use_awaitable);
            if (Phase == Closed)
                co_return;
            const auto Alpn = NegotiatedAlpn(Tls.native_handle());
            if (Alpn == TurnAlpn)
            {
                Timeout(ControlTimeout);
                co_await Turn.async_connect({asio::ip::address_v4::loopback(), Hub.Settings.TurnTcpPort},
                    use_awaitable);
                if (Phase == Closed)
                    co_return;
                Turn.set_option(Tcp::no_delay(true));
                Phase = Relay;
                Timeout(Hub.Settings.RelayIdle);
                Run(Copy(Turn, FromTurn));
                co_await Copy(Tls, FromClient);
                co_return;
            }
            V2 = Alpn == HubV2Alpn || Alpn == HubV2TurnPortAlpn;
            ReportTurnPort = Alpn == HubTurnPortAlpn || Alpn == HubV2TurnPortAlpn;
            if (!V2 && Alpn != HubAlpn && Alpn != HubTurnPortAlpn)
            {
                Close();
                co_return;
            }
            Phase = Command;
            Id = DeviceId(Tls.native_handle());
            if (Id.empty())
            {
                Reject("denied");
                co_return;
            }
            Timeout(ControlTimeout);
            const auto Request = co_await ReadFrame(Tls);
            if (Phase != Command)
                co_return;
            if (V2)
            {
                Address = Tls.next_layer().remote_endpoint().address().to_string();
                co_await CommandV2(Request);
                co_return;
            }
            if (Request.starts_with("ENROLL "))
            {
                const auto Token = std::string_view(Request).substr(7);
                if (!Hub.Settings.DeviceEnrollment)
                {
                    Reject("enrollment-off");
                    co_return;
                }
                if (!KeyField(Token))
                {
                    Reject("protocol");
                    co_return;
                }
                if (!Hub.AllowAttempt(Tls.next_layer().remote_endpoint().address().to_string()))
                {
                    Reject("busy");
                    co_return;
                }
                try
                {
                    if (!Hub.Accounts->EnrollRelayDevice(Token, Id))
                    {
                        Reject("invite");
                        co_return;
                    }
                    const auto Allowed = Hub.CurrentDevices();
                    if (!Allowed.contains(Id) || !Hub.PublishTurnAdmissions(Allowed))
                    {
                        Reject("busy");
                        co_return;
                    }
                }
                catch (const std::runtime_error&)
                {
                    Reject("busy");
                    co_return;
                }
                Finish("ENROLLED");
                co_return;
            }
            const auto Allowed = Hub.CurrentDevices();
            if (!Allowed.contains(Id))
            {
                Reject("denied");
                co_return;
            }
            if (Request == "LISTEN")
                co_await Listen();
            else if (Request.starts_with("PAIR-"))
                ShortPairCommand(Request, Allowed);
            else if (Request == "CREDS")
            {
                if (!Hub.PublishTurnAdmissions(Allowed))
                    Reject("busy");
                else
                    FinishTurnCredentials(Id, Hub.Settings.CredentialsTtl);
            }
            else if (Request.starts_with("JOIN "))
            {
                const auto Key = NormalizeId(std::string_view(Request).substr(5));
                if (Key.empty())
                    Reject("protocol");
                else
                    co_await Join(Key);
            }
            else if (Request.starts_with("DIAL ") && Request.size() > 70 && Request[69] == ' ')
            {
                auto Destination = NormalizeId(std::string_view(Request).substr(5, 64));
                const auto Mode = std::string_view(Request).substr(70);
                if (Destination.empty() || !ModeAllowed(Mode))
                    Reject("protocol");
                else
                    Dial(std::move(Destination), Mode, Allowed);
            }
            else
                Reject("protocol");
        }
    };

    void Server::State::Peer::UnlistV2()
    {
        const auto Reg = Hub.AccountOnline.find(Id);
        if (Reg != Hub.AccountOnline.end() && Reg->second == this)
            Hub.AccountOnline.erase(Reg);
        if (!Offer.empty())
        {
            Hub.Offers.erase(Offer);
            Offer.clear();
        }
        if (!FileTicket.empty())
        {
            Hub.FileRoutes.erase(FileTicket);
            FileTicket.clear();
            if (auto Control = ParentRoute.lock(); Control && Control->FileRoute.lock().get() == this)
                Control->FileRoute.reset();
        }
        if (!RouteTicket.empty())
        {
            Hub.Routes.erase(RouteTicket);
            RouteTicket.clear();
            if (auto Files = FileRoute.lock())
                Files->Close();
            if (auto Host = Receiver.lock())
            {
                if (Host->Incoming.lock().get() == this)
                    Host->Incoming.reset();
                if (Host->GuestSlot && Host->Offer.empty())
                    Host->Close();
            }
        }
        if (auto Dialer = Incoming.lock())
        {
            Incoming.reset();
            Dialer->Reject("offline");
        }
    }

    bool Server::State::AllowAttempt(const std::string& Address)
    {
        return AllowAttempt(Attempts, Address, SteadyClock::now(), Settings.AttemptsPerMinute);
    }

    bool Server::State::AllowAttempt(AttemptWindows& Windows, const std::string& Key,
        SteadyClock::time_point Now, unsigned Limit)
    {
        auto Entry = Windows.find(Key);
        if (Entry == Windows.end())
        {
            if (Windows.size() >= 4096)
                return false;
            Entry = Windows.try_emplace(Key).first;
        }
        return Entry->second.Allow(Now, Limit);
    }

    bool Server::State::AllowPairRedeem(const std::string& Device, const std::string& Address)
    {
        const auto Now = SteadyClock::now();
        return AllowAttempt(PairAttemptsByDevice, Device, Now, 5) &&
            AllowAttempt(PairAttemptsByAddress, Address, Now, 20) && PairAttemptsTotal.Allow(Now, 60);
    }

    bool Server::State::Peer::ReserveGuest()
    {
        unsigned Total = 0, FromAddress = 0;
        for (const auto& [Unused, Client] : Hub.Active)
        {
            if (!Client->GuestSlot)
                continue;
            ++Total;
            if (Client->Address == Address)
                ++FromAddress;
        }
        if (Total >= Hub.Settings.MaxGuests || FromAddress >= Hub.Settings.GuestsPerIp)
            return false;
        GuestSlot = true;
        return true;
    }

    bool Server::State::Peer::AuthorizedRoute() const
    {
        const auto Host = Receiver.lock();
        const auto Now = SteadyClock::now();
        if (!Host || Host->Phase != Listening || Now >= Host->Cutoff || Now >= Cutoff)
            return false;
        if (GuestSlot)
            return Host->GuestSlot;
        return Login && Host->Login.Account == Login.Account && Hub.Accounts->Bound(Host->Login, Host->Id) &&
            Hub.Accounts->Bound(Login, Id);
    }

    void Server::State::Peer::RequestRoute(Peer& Listener)
    {
        if (Id == Listener.Id || Listener.Phase != Listening || SteadyClock::now() >= Listener.Cutoff)
        {
            Reject("denied");
            return;
        }
        if (Listener.Incoming.lock())
        {
            Reject("busy");
            return;
        }
        if (Listener.GuestSlot && ++Listener.OfferAttempts > 5)
        {
            Listener.Reject("quota");
            Reject("quota");
            return;
        }
        Receiver = Listener.shared_from_this();
        Listener.Incoming = shared_from_this();
        do
        {
            RouteTicket = NewTicket();
        }
        while (!Hub.Routes.emplace(RouteTicket, this).second);
        Phase = Waiting;
        TicketExpiry = std::min(SteadyClock::now() + Hub.Settings.TicketTtl, Listener.Lifetime);
        Until(TicketExpiry);
        if (!Listener.Enqueue("IN " + RouteTicket + " " + Id + (GuestSlot ? " support" : " account")))
        {
            Reject("busy");
            return;
        }
        Run(Copy(Tls, FromClient));
    }

    void Server::State::Peer::RequestFile(const std::shared_ptr<Peer>& Route)
    {
        auto Host = Route->Receiver.lock();
        if (!Host || Id != Route->Id || Route->Phase != Relay || Route->GuestSlot ||
            !Route->AuthorizedRoute())
        {
            Reject("denied");
            return;
        }
        if (!Route->FileRoute.expired())
        {
            Reject("busy");
            return;
        }
        ParentRoute = Route;
        Route->FileRoute = shared_from_this();
        do
        {
            FileTicket = NewTicket();
        }
        while (!Hub.FileRoutes.emplace(FileTicket, this).second);
        Phase = Waiting;
        TicketExpiry = std::min(SteadyClock::now() + Hub.Settings.TicketTtl, Route->Lifetime);
        Until(TicketExpiry);
        if (!Host->Enqueue("FILE " + Route->RouteTicket + " " + FileTicket + " " + Id))
        {
            Reject("busy");
            return;
        }
        Run(Copy(Tls, FromClient));
    }

    asio::awaitable<void> Server::State::Peer::JoinFile(std::string_view Key)
    {
        const auto Found = Hub.FileRoutes.find(std::string(Key));
        if (Found == Hub.FileRoutes.end())
        {
            Reject("denied");
            co_return;
        }
        auto Dialer = Found->second->shared_from_this();
        auto Control = Dialer->ParentRoute.lock();
        const auto Host = Control ? Control->Receiver.lock() : nullptr;
        if (!Host || Host->Id != Id || Control->Phase != Relay || Dialer->Phase != Waiting ||
            !Control->AuthorizedRoute() || SteadyClock::now() >= Dialer->TicketExpiry)
        {
            Reject("denied");
            co_return;
        }
        Lifetime = Dialer->Lifetime = Control->Lifetime;
        co_await Establish(Dialer, "OK " + std::string(Key) + " " + Id,
            "OK " + std::string(Key) + " " + Dialer->Id);
    }

    void Server::State::Peer::Decide(std::string_view Message)
    {
        const auto Args = Fields(Message);
        if (Args.size() != 2 || !KeyField(Args[1]))
        {
            Reject("protocol");
            return;
        }
        auto Dialer = Incoming.lock();
        if (!Dialer || Dialer->RouteTicket != Args[1] || Dialer->Phase != Waiting ||
            SteadyClock::now() >= Dialer->TicketExpiry || !Dialer->AuthorizedRoute() || Dialer->Approved)
        {
            if (!Enqueue("ERR denied"))
                Reject("busy");
            return;
        }
        if (Args[0] == "SKIP")
        {
            if (!Enqueue("SKIPPED " + Dialer->RouteTicket))
            {
                Reject("busy");
                return;
            }
            Dialer->Reject("denied");
            return;
        }
        Dialer->Approved = true;
        if (GuestSlot)
        {
            if (!FixedOffer)
            {
                Hub.Offers.erase(Offer);
                Offer.clear();
            }
            Lifetime = SteadyClock::now() + 1h;
        }
        if (!Enqueue("APPROVED " + Dialer->RouteTicket))
            Reject("busy");
    }

    asio::awaitable<void> Server::State::Peer::JoinV2(std::string_view Key)
    {
        const auto Found = Hub.Routes.find(std::string(Key));
        if (Found == Hub.Routes.end())
        {
            Reject("denied");
            co_return;
        }
        auto Dialer = Found->second->shared_from_this();
        auto Host = Dialer->Receiver.lock();
        if (!Host || Id != Host->Id || !Dialer->Approved || Dialer->Phase != Waiting ||
            SteadyClock::now() >= Dialer->TicketExpiry || !Dialer->AuthorizedRoute())
        {
            Reject("denied");
            co_return;
        }
        Lifetime = Dialer->Lifetime = Host->Lifetime;
        // The native TURN daemon admits 64 hex digits. These random route-side principals
        // never enter the v1 certificate registry and have no corresponding private key.
        RelayAlias = NewTicket();
        Dialer->RelayAlias = NewTicket();
        co_await Establish(Dialer, "OK " + std::string(Key) + " " + Id,
            "OK " + std::string(Key) + " " + Dialer->Id);
    }

    asio::awaitable<void> Server::State::Peer::Authenticate(const std::vector<std::string_view>& Args)
    {
        const bool Registering = Args.front() == "REGISTER";
        if (Args.size() != (Registering ? 4u : 3u))
        {
            Reject("protocol");
            co_return;
        }
        const auto Name = Args[Args.size() - 2];
        auto Secret = DecodeText(Args.back(), 12, 96);
        if (!ValidName(Name) || Secret.empty())
        {
            Reject("protocol");
            co_return;
        }
        auto& Store = *Hub.Accounts;
        if (Registering && !Store.HasInvite(Args[1], "account"))
        {
            Reject("denied");
            co_return;
        }
        if (Hub.PasswordJobs >= 2)
        {
            Reject("busy");
            co_return;
        }
        auto Record = Registering ? PasswordRecord{} : Store.Password(Name);
        if (Record.Salt.empty())
            Record.Salt = NewTicket().substr(0, 32);
        ++Hub.PasswordJobs;

        struct Pending
        {
            unsigned& Count;

            ~Pending()
            {
                --Count;
            }
        } Pending{Hub.PasswordJobs};

        Record.Digest = co_await asio::co_spawn(*Hub.PasswordWorker,
            HashOnWorker(std::move(Secret), Record.Salt), use_awaitable);
        if (Phase != Command)
            co_return;
        auto Reply =
            Registering ? Store.RegisterUser(Args[1], Name, Record, Id) : Store.SignIn(Name, Record, Id);
        Finish(std::move(Reply));
        Hub.RevokeInvalidRoutes();
    }

    asio::awaitable<void> Server::State::Peer::CommandV2(const std::string& Request)
    {
        const auto Args = Fields(Request);
        if (Args.empty())
        {
            Reject("protocol");
            co_return;
        }
        const auto Op = Args[0];
        auto& Store = *Hub.Accounts;
        if ((Op == "LOGIN" || Op == "REGISTER" || Op == "RECEIVE" || Op == "REQUEST") &&
            !Hub.AllowAttempt(Address))
        {
            Reject("quota");
            co_return;
        }
        if (Op == "LOGIN" || Op == "REGISTER")
        {
            co_await Authenticate(Args);
            co_return;
        }
        if (Args.size() < 2)
        {
            Reject("protocol");
            co_return;
        }
        const auto Token = Args[1];
        if (Op == "RECEIVE" && (Args.size() == 2 || Args.size() == 3))
        {
            const auto Policy = Hub.Settings.GuestPolicy;
            if (Policy == GuestAdmission::Disabled || (Policy == GuestAdmission::Open && Token != "-") ||
                (Args.size() == 3 && !KeyField(Args[2])))
            {
                Reject("denied");
                co_return;
            }
            if (!ReserveGuest())
            {
                Reject("quota");
                co_return;
            }
            if (Args.size() == 3 && Hub.Offers.contains(std::string(Args[2])))
            {
                Reject("busy");
                co_return;
            }
            if (Policy == GuestAdmission::Invite && !Store.ConsumeInvite(Token, "guest"))
            {
                Reject("denied");
                co_return;
            }
            FixedOffer = Args.size() == 3;
            if (FixedOffer)
            {
                Offer = Args[2];
                Hub.Offers.emplace(Offer, this);
            }
            else
            {
                do
                {
                    Offer = NewTicket();
                }
                while (!Hub.Offers.emplace(Offer, this).second);
            }
            const auto Timeout = FixedOffer ? 3600s : Hub.Settings.OfferTtl;
            Lifetime = SteadyClock::now() + Timeout;
            co_await Listen("OFFER " + Offer + " " + std::to_string(Timeout.count()));
            co_return;
        }
        if (!KeyField(Token))
        {
            Reject("protocol");
            co_return;
        }
        if (Op == "REQUEST" && (Args.size() == 2 || Args.size() == 3))
        {
            const auto Host = Hub.Offers.find(std::string(Token));
            if (Host == Hub.Offers.end() || (Args.size() == 3 && Args[2] != Host->second->Id))
            {
                Reject("denied");
                co_return;
            }
            if (!ReserveGuest())
            {
                Reject("quota");
                co_return;
            }
            RequestRoute(*Host->second);
            co_return;
        }
        if (Op == "JOIN" && Args.size() == 2)
        {
            co_await JoinV2(Token);
            co_return;
        }
        if (Op == "JOINFILE" && Args.size() == 2)
        {
            co_await JoinFile(Token);
            co_return;
        }
        if (Op == "FILE" && Args.size() == 2)
        {
            const auto Route = Hub.Routes.find(std::string(Token));
            if (Route == Hub.Routes.end())
                Reject("denied");
            else
                RequestFile(Route->second->shared_from_this());
            co_return;
        }
        if (Op == "CREDS" && Args.size() == 2)
        {
            const auto Route = Hub.Routes.find(std::string(Token));
            if (Route == Hub.Routes.end() || Route->second->Phase != Relay ||
                !Route->second->AuthorizedRoute())
            {
                Reject("denied");
                co_return;
            }
            auto Dialer = Route->second->shared_from_this();
            auto End = Dialer->Id == Id ? Dialer : Dialer->Partner.lock();
            if (!End || End->Id != Id || End->Phase != Relay)
            {
                Reject("denied");
                co_return;
            }
            if (!Hub.PublishTurnAdmissions(Hub.CurrentDevices()))
            {
                Reject("busy");
                co_return;
            }
            FinishTurnCredentials(End->RelayAlias, std::min(Hub.Settings.CredentialsTtl, 120s));
            co_return;
        }
        if (Op == "REFRESH" && Args.size() == 2)
        {
            Finish(Store.Refresh(Token, Id));
            co_return;
        }
        if (Op == "REFRESH-RETRY" && Args.size() == 2)
        {
            Finish(Store.RefreshRetry(Token, Id, Hub.Settings.TurnSecret));
            co_return;
        }
        Login = Store.Authorize(Token, Id);
        if (!Login)
        {
            Reject("denied");
            co_return;
        }
        if (Op == "LOGOUT" && Args.size() == 2)
        {
            Finish(Store.Logout(Login) ? "OK" : "ERR denied");
            Hub.RevokeInvalidRoutes();
        }
        else if (Op == "BIND" && Args.size() == 3)
        {
            auto Label = DecodeText(Args[2], 1, 48);
            if (Label.empty())
                Reject("protocol");
            else
                Finish(Store.Bind(Login, Id, Label) ? "OK" : "ERR denied");
        }
        else if (Op == "UNBIND" && Args.size() == 3 && KeyField(Args[2]))
        {
            Finish(Store.Unbind(Login, Args[2]) ? "OK" : "ERR denied");
            Hub.RevokeInvalidRoutes();
        }
        else if (Op == "DIR" && Args.size() == 2)
        {
            for (const auto& Device : Store.Directory(Login))
            {
                const auto Entry = Hub.AccountOnline.find(Device.Fingerprint);
                const bool Present = Entry != Hub.AccountOnline.end() &&
                    Entry->second->Login.Account == Login.Account && Entry->second->Phase == Listening &&
                    SteadyClock::now() < Entry->second->Cutoff;
                co_await WriteFrame(Tls,
                    "DEVICE " + Device.Fingerprint + " " + EncodeHex(Device.Label) +
                        (Present ? " online" : " offline"));
                if (Phase != Command)
                    co_return;
            }
            Finish("END");
        }
        else if (Op == "LISTEN" && Args.size() == 2)
        {
            if (!Store.Bound(Login, Id))
            {
                Reject("denied");
                co_return;
            }
            if (!Hub.AccountOnline.emplace(Id, this).second)
            {
                Reject("busy");
                co_return;
            }
            co_await Listen();
        }
        else if (Op == "DIAL" && Args.size() == 3 && KeyField(Args[2]))
        {
            if (!Store.Bound(Login, Id))
            {
                Reject("denied");
                co_return;
            }
            const auto Host = Hub.AccountOnline.find(std::string(Args[2]));
            if (Host == Hub.AccountOnline.end() || Host->second->Login.Account != Login.Account)
            {
                const auto Owned = Store.Directory(Login);
                Reject(std::ranges::any_of(Owned, [&](const Device& D) { return D.Fingerprint == Args[2]; })
                        ? "offline"
                        : "denied");
                co_return;
            }
            if (!Store.Bound(Host->second->Login, Host->second->Id))
            {
                Reject("denied");
                co_return;
            }
            RequestRoute(*Host->second);
        }
        else
            Reject("protocol");
    }

    void Server::State::RevokeInvalidRoutes()
    {
        std::vector<std::shared_ptr<Peer>> Removed;
        for (const auto& [Unused, Client] : AccountOnline)
            if (!Accounts->Bound(Client->Login, Client->Id))
                Removed.push_back(Client->shared_from_this());
        for (const auto& [Unused, Client] : Routes)
            if (!Client->GuestSlot && !Client->AuthorizedRoute())
                Removed.push_back(Client->shared_from_this());
        for (const auto& Peer : Removed)
            Peer->Reject("denied");
    }

    DeviceList Server::State::CurrentDevices() const
    {
        DeviceList Allowed;
        try
        {
            Allowed = ReadDevices(Settings.DeviceFile);
        }
        catch (const std::runtime_error&)
        {
        }
        if (Settings.DeviceEnrollment)
        {
            try
            {
                Allowed.merge(Accounts->RelayDevices());
            }
            catch (const std::runtime_error&)
            {
            }
        }
        return Allowed;
    }

    bool Server::State::PublishTurnAdmissions(const DeviceList& Allowed)
    {
        if (Settings.TurnAdmissionFile.empty())
            return true;
        auto Ids = Allowed;
        for (const auto& [Unused, Client] : Routes)
        {
            if (Client->Phase != Peer::Relay)
                continue;
            if (auto Host = Client->Partner.lock(); Host && Host->Phase == Peer::Relay)
            {
                Ids.insert(Host->RelayAlias);
                Ids.insert(Client->RelayAlias);
            }
        }
        if (PublishedAdmissions && *PublishedAdmissions == Ids)
            return true;
        if (Ids.size() * 65 > 1024 * 1024)
            return false;
        auto Temporary = Settings.TurnAdmissionFile;
        Temporary += "." + NewTicket() + ".tmp";
        try
        {
            std::ofstream File;
            File.exceptions(std::ios::badbit | std::ios::failbit);
            File.open(Temporary, std::ios::binary | std::ios::trunc);
            for (const auto& Principal : Ids)
                File << Principal << '\n';
            File.close();
            std::filesystem::rename(Temporary, Settings.TurnAdmissionFile);
            PublishedAdmissions = std::move(Ids);
            return true;
        }
        catch (const std::exception&)
        {
            std::error_code Ignored;
            std::filesystem::remove(Temporary, Ignored);
            return false;
        }
    }

    void Server::State::Accept()
    {
        Acceptor.async_accept(
            [this](Error Ec, Tcp::socket Socket)
            {
                if (Stopping)
                    return;
                if (Ec)
                {
                    AcceptDelay.expires_after(200ms);
                    AcceptDelay.async_wait(
                        [this](Error E)
                        {
                            if (!E && !Stopping)
                                Accept();
                        });
                    return;
                }
                if (Active.size() < Settings.MaxConnections)
                {
                    auto Client = std::make_shared<Peer>(*this, std::move(Socket));
                    Active.emplace(Client.get(), Client);
                    Client->Run(Client->Serve());
                }
                Accept();
            });
    }

    void Server::State::Revalidate()
    {
        Refresh.expires_after(Accounts ? 1s : PingInterval);
        Refresh.async_wait(
            [this](Error Ec)
            {
                if (Ec || Stopping)
                    return;
                const auto Now = SteadyClock::now();
                for (const auto& [Unused, Listener] : Online)
                    if (Listener->PublishedPair && Now >= Listener->PublishedPair->Expiry)
                        Listener->ClearPairPublication("timeout");
                PairCodes.Prune(Now);
                const auto Expired = [Now](const auto& Entry) { return Now >= Entry.second.Expiry; };
                std::erase_if(PairAttemptsByDevice, Expired);
                std::erase_if(PairAttemptsByAddress, Expired);
                std::erase_if(PairPublicationsByDevice, Expired);
                const auto Allowed = CurrentDevices();
                std::vector<std::shared_ptr<Peer>> Removed;
                for (const auto& [Unused, Client] : Active)
                    if (!Client->V2 && !Client->Id.empty() && !Allowed.contains(Client->Id))
                        Removed.push_back(Client);
                for (const auto& Client : Removed)
                    Client->Reject("denied");
                if (Accounts)
                {
                    std::erase_if(Attempts,
                        [](const auto& Kv) { return Kv.second.Expiry <= SteadyClock::now(); });
                    try
                    {
                        RevokeInvalidRoutes();
                    }
                    catch (const std::exception&)
                    {
                        // A temporarily inaccessible account database fails closed only for account routes.
                        std::vector<std::shared_ptr<Peer>> Listeners;
                        for (const auto& [Unused, Client] : AccountOnline)
                            Listeners.push_back(Client->shared_from_this());
                        for (const auto& Peer : Listeners)
                            Peer->Reject("denied");
                    }
                    PublishTurnAdmissions(Allowed);
                }
                Revalidate();
            });
    }

    void Server::State::Start()
    {
        if (!Settings.TurnAdmissionFile.empty() && !PublishTurnAdmissions(CurrentDevices()))
            throw std::runtime_error("cannot initialize TURN admission file");
        const Tcp::endpoint Endpoint(asio::ip::make_address(Settings.ListenAddress), Settings.ListenPort);
        Acceptor.open(Endpoint.protocol());
#ifndef _WIN32
        Acceptor.set_option(Tcp::acceptor::reuse_address(true));
#else
        const BOOL Exclusive = TRUE;
        if (setsockopt(Acceptor.native_handle(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                reinterpret_cast<const char*>(&Exclusive), sizeof(Exclusive)) != 0)
            throw std::runtime_error("cannot configure exclusive TCP listener");
#endif
        Acceptor.bind(Endpoint);
        Acceptor.listen(128);
        Accept();
        Revalidate();
    }

    void Server::State::Stop()
    {
        if (Stopping)
            return;
        Stopping = true;
        Error Ignored;
        Acceptor.close(Ignored);
        AcceptDelay.cancel();
        Refresh.cancel();
        while (!Active.empty())
            Active.begin()->second->Close();
    }

    Server::Server(asio::io_context& Io, Config Settings)
        : Implementation(std::make_unique<State>(Io, std::move(Settings)))
    {
    }

    Server::~Server() = default;

    void Server::Start()
    {
        Implementation->Start();
    }

    void Server::Stop()
    {
        Implementation->Stop();
    }
} // namespace hub
