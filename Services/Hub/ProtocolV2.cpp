#include "PeerState.hpp"

#include <algorithm>

namespace hub
{
    namespace
    {
        auto HashOnWorker(std::string Password, std::string Salt)
            -> asio::awaitable<std::string>
        {
            co_return PasswordDigest(std::move(Password), std::move(Salt));
        }
    } // namespace

    auto Server::State::Peer::UnlistV2()
        -> void
    {
        const auto Reg = Hub.AccountOnline.find(Id);
        if (Reg != Hub.AccountOnline.end() && Reg->second == this)
        {
            Hub.AccountOnline.erase(Reg);
        }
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
            {
                Control->FileRoute.reset();
            }
        }
        if (!RouteTicket.empty())
        {
            Hub.Routes.erase(RouteTicket);
            RouteTicket.clear();
            if (auto Files = FileRoute.lock())
            {
                Files->Close();
            }
            if (auto Host = Receiver.lock())
            {
                if (Host->Incoming.lock().get() == this)
                {
                    Host->Incoming.reset();
                }
                if (Host->GuestSlot && Host->Offer.empty())
                {
                    Host->Close();
                }
            }
        }
        if (auto Dialer = Incoming.lock())
        {
            Incoming.reset();
            Dialer->Reject("offline");
        }
    }

    auto Server::State::Peer::ReserveGuest()
        -> bool
    {
        unsigned Total = 0;
        unsigned FromAddress = 0;
        for (const auto& [Unused, Client] : Hub.Active)
        {
            if (!Client->GuestSlot)
            {
                continue;
            }
            ++Total;
            if (Client->Address == Address)
            {
                ++FromAddress;
            }
        }
        if (Total >= Hub.Settings.MaxGuests || FromAddress >= Hub.Settings.GuestsPerIp)
        {
            return false;
        }
        GuestSlot = true;
        return true;
    }

    auto Server::State::Peer::AuthorizedRoute() const
        -> bool
    {
        const auto Host = Receiver.lock();
        const auto Now = SteadyClock::now();
        if (!Host || Host->Phase != Listening || Now >= Host->Cutoff || Now >= Cutoff)
        {
            return false;
        }
        if (GuestSlot)
        {
            return Host->GuestSlot;
        }
        return Login && Host->Login.Account == Login.Account && Hub.Accounts->Bound(Host->Login, Host->Id) &&
            Hub.Accounts->Bound(Login, Id);
    }

    auto Server::State::Peer::RequestRoute(Peer& Listener)
        -> void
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
        Run(CopyClient());
    }

    auto Server::State::Peer::RequestFile(const std::shared_ptr<Peer>& Route)
        -> void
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
        Run(CopyClient());
    }

    auto Server::State::Peer::JoinFile(std::string_view Key)
        -> asio::awaitable<void>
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

    auto Server::State::Peer::Decide(std::string_view Message)
        -> void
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
            {
                Reject("busy");
            }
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
            Lifetime = SteadyClock::now() + std::chrono::hours(1);
        }
        if (!Enqueue("APPROVED " + Dialer->RouteTicket))
        {
            Reject("busy");
        }
    }

    auto Server::State::Peer::JoinV2(std::string_view Key)
        -> asio::awaitable<void>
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

    auto Server::State::Peer::Authenticate(const std::vector<std::string_view>& Args)
        -> asio::awaitable<void>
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
        {
            Record.Salt = NewTicket().substr(0, 32);
        }
        ++Hub.PasswordJobs;

        struct Pending
        {
            unsigned& Count;

            ~Pending()
            {
                --Count;
            }
        } PendingGuard{Hub.PasswordJobs};

        Record.Digest = co_await asio::co_spawn(*Hub.PasswordWorker,
            HashOnWorker(std::move(Secret), Record.Salt), asio::use_awaitable);
        if (Phase != Command)
        {
            co_return;
        }
        auto Reply =
            Registering ? Store.RegisterUser(Args[1], Name, Record, Id) : Store.SignIn(Name, Record, Id);
        Finish(std::move(Reply));
        Hub.RevokeInvalidRoutes();
    }

    auto Server::State::Peer::CommandV2(const std::string& Request)
        -> asio::awaitable<void>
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
            const auto OfferTimeout = FixedOffer ? std::chrono::seconds(3600) : Hub.Settings.OfferTtl;
            Lifetime = SteadyClock::now() + OfferTimeout;
            co_await Listen("OFFER " + Offer + " " + std::to_string(OfferTimeout.count()));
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
            {
                Reject("denied");
            }
            else
            {
                RequestFile(Route->second->shared_from_this());
            }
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
            FinishTurnCredentials(
                End->RelayAlias, std::min(Hub.Settings.CredentialsTtl, std::chrono::seconds(120)));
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
            {
                Reject("protocol");
            }
            else
            {
                Finish(Store.Bind(Login, Id, Label) ? "OK" : "ERR denied");
            }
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
                {
                    co_return;
                }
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
        {
            Reject("protocol");
        }
    }
} // namespace hub
