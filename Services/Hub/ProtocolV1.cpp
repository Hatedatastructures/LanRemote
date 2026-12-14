#include "PeerState.hpp"

#include <algorithm>
#include <charconv>
#include <stdexcept>

namespace hub
{
    namespace
    {
        auto ModeAllowed(std::string_view Mode) noexcept
            -> bool
        {
            return Mode == "pair" || Mode == "control" || Mode == "file";
        }

        auto PairCodeTtl(std::string_view Value)
            -> std::chrono::seconds
        {
            unsigned Seconds = 0;
            const auto [End, ParseError] = std::from_chars(Value.data(), Value.data() + Value.size(), Seconds);
            if (ParseError != std::errc{} || End != Value.data() + Value.size() ||
                Seconds > PairCodeMaxTtl.count())
            {
                return std::chrono::seconds(0);
            }
            return std::chrono::seconds(Seconds);
        }

        auto PairCodeField(std::string_view Value)
            -> bool
        {
            return Value.size() == 8 &&
                std::ranges::all_of(Value, [](char C) { return C >= '0' && C <= '9'; });
        }
    } // namespace

    auto Server::State::Peer::Dial(std::string Destination, std::string_view Mode, const DeviceList& Allowed,
        SteadyClock::time_point Expiry)
        -> void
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
        Run(CopyClient());
    }

    auto Server::State::Peer::ClearPairPublication(std::string_view Reason)
        -> void
    {
        if (!PublishedPair)
        {
            return;
        }
        Hub.PairCodes.Retire(PublishedPair->Code, PublishedPair->Expiry);
        auto Dialer = PublishedPair->Dialer.lock();
        PublishedPair.reset();
        if (Dialer && Dialer->Phase == Waiting)
        {
            Dialer->Reject(Reason);
        }
    }

    auto Server::State::Peer::PublishPairCode(std::string_view Token, std::chrono::seconds Ttl)
        -> void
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

    auto Server::State::Peer::CancelPairCode(std::string_view Token)
        -> void
    {
        const auto Entry = Hub.Online.find(Id);
        if (Entry != Hub.Online.end())
        {
            auto& Listener = *Entry->second;
            if (Listener.PublishedPair && Listener.PublishedPair->Token == Token)
            {
                Listener.ClearPairPublication();
            }
        }
        Finish("OK");
    }

    auto Server::State::Peer::RedeemPairCode(const std::string& Code, const DeviceList& Allowed)
        -> void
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

    auto Server::State::Peer::ShortPairCommand(const std::string& Request, const DeviceList& Allowed)
        -> void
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
            if (Ttl > std::chrono::seconds(0))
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

    auto Server::State::Peer::Join(const std::string& Key)
        -> asio::awaitable<void>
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

    auto Server::State::Peer::CommandV1(const std::string& Request)
        -> asio::awaitable<void>
    {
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
        {
            co_await Listen();
        }
        else if (Request.starts_with("PAIR-"))
        {
            ShortPairCommand(Request, Allowed);
        }
        else if (Request == "CREDS")
        {
            if (!Hub.PublishTurnAdmissions(Allowed))
            {
                Reject("busy");
            }
            else
            {
                FinishTurnCredentials(Id, Hub.Settings.CredentialsTtl);
            }
        }
        else if (Request.starts_with("JOIN "))
        {
            const auto Key = NormalizeId(std::string_view(Request).substr(5));
            if (Key.empty())
            {
                Reject("protocol");
            }
            else
            {
                co_await Join(Key);
            }
        }
        else if (Request.starts_with("DIAL ") && Request.size() > 70 && Request[69] == ' ')
        {
            auto Destination = NormalizeId(std::string_view(Request).substr(5, 64));
            const auto Mode = std::string_view(Request).substr(70);
            if (Destination.empty() || !ModeAllowed(Mode))
            {
                Reject("protocol");
            }
            else
            {
                Dial(std::move(Destination), Mode, Allowed);
            }
        }
        else
        {
            Reject("protocol");
        }
    }
} // namespace hub
