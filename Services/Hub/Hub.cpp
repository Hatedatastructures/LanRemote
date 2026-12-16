#include "Hub.hpp"
#include "PeerState.hpp"

#include <fstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace hub
{
    Server::State::State(asio::io_context& IoContext, Config HubConfig)
        : Io(IoContext), Settings(std::move(HubConfig)), Acceptor(IoContext), AcceptDelay(IoContext),
          Refresh(IoContext), Ingress(IoContext, Settings.MaxMbps), Egress(IoContext, Settings.MaxMbps)
    {
        ConfigureTls(Tls, Settings);
        if (!Settings.AccountDb.empty())
        {
            Accounts = std::make_unique<hub::Accounts>(Settings.AccountDb);
            PasswordWorker = std::make_unique<asio::thread_pool>(1);
        }
    }

    auto Server::State::Peer::Serve()
        -> asio::awaitable<void>
    {
        if (Phase == Closed)
        {
            co_return;
        }
        Timeout(ControlTimeout);
        Tls.next_layer().set_option(Tcp::no_delay(true));
        co_await Tls.async_handshake(asio::ssl::stream_base::server, asio::use_awaitable);
        if (Phase == Closed)
        {
            co_return;
        }
        const auto Alpn = NegotiatedAlpn(Tls.native_handle());
        if (Alpn == TurnAlpn)
        {
            Timeout(ControlTimeout);
            co_await Turn.async_connect({asio::ip::address_v4::loopback(), Hub.Settings.TurnTcpPort},
                asio::use_awaitable);
            if (Phase == Closed)
            {
                co_return;
            }
            Turn.set_option(Tcp::no_delay(true));
            Phase = Relay;
            Timeout(Hub.Settings.RelayIdle);
            Run(CopyTurn());
            co_await CopyClient();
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
        auto PeerId = DeviceId(Tls.native_handle());
        if (PeerId.empty())
        {
            Reject("denied");
            co_return;
        }
        Timeout(ControlTimeout);
        const auto Request = co_await ReadFrame(Tls);
        if (Phase != Command)
        {
            co_return;
        }
        // 首条命令可能是新设备登记。在收齐该帧之前，尚无已登记会话需要周期复核。
        Id = std::move(PeerId);
        if (V2)
        {
            Address = Tls.next_layer().remote_endpoint().address().to_string();
            co_await CommandV2(Request);
            co_return;
        }
        co_await CommandV1(Request);
    }

    auto Server::State::AllowAttempt(const std::string& ClientAddress)
        -> bool
    {
        return AllowAttempt(Attempts, ClientAddress, SteadyClock::now(), Settings.AttemptsPerMinute);
    }

    auto Server::State::AllowAttempt(AttemptWindows& Windows, const std::string& Key,
        SteadyClock::time_point Now, unsigned Limit)
        -> bool
    {
        auto Entry = Windows.find(Key);
        if (Entry == Windows.end())
        {
            if (Windows.size() >= 4096)
            {
                return false;
            }
            Entry = Windows.try_emplace(Key).first;
        }
        return Entry->second.Allow(Now, Limit);
    }

    auto Server::State::AllowPairRedeem(const std::string& Device, const std::string& ClientAddress)
        -> bool
    {
        const auto Now = SteadyClock::now();
        return AllowAttempt(PairAttemptsByDevice, Device, Now, 5) &&
            AllowAttempt(PairAttemptsByAddress, ClientAddress, Now, 20) && PairAttemptsTotal.Allow(Now, 60);
    }

    auto Server::State::RevokeInvalidRoutes()
        -> void
    {
        std::vector<std::shared_ptr<Peer>> Removed;
        for (const auto& [Unused, Client] : AccountOnline)
        {
            if (!Accounts->Bound(Client->Login, Client->Id))
            {
                Removed.push_back(Client->shared_from_this());
            }
        }
        for (const auto& [Unused, Client] : Routes)
        {
            if (!Client->GuestSlot && !Client->AuthorizedRoute())
            {
                Removed.push_back(Client->shared_from_this());
            }
        }
        for (const auto& Client : Removed)
        {
            Client->Reject("denied");
        }
    }

    auto Server::State::CurrentDevices() const
        -> DeviceList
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

    auto Server::State::PublishTurnAdmissions(const DeviceList& Allowed)
        -> bool
    {
        if (Settings.TurnAdmissionFile.empty())
        {
            return true;
        }
        auto Ids = Allowed;
        for (const auto& [Unused, Client] : Routes)
        {
            if (Client->Phase != Peer::Relay)
            {
                continue;
            }
            if (auto Host = Client->Partner.lock(); Host && Host->Phase == Peer::Relay)
            {
                Ids.insert(Host->RelayAlias);
                Ids.insert(Client->RelayAlias);
            }
        }
        if (PublishedAdmissions && *PublishedAdmissions == Ids)
        {
            return true;
        }
        if (Ids.size() * 65 > 1024 * 1024)
        {
            return false;
        }
        auto Temporary = Settings.TurnAdmissionFile;
        Temporary += "." + NewTicket() + ".tmp";
        try
        {
            std::ofstream File;
            File.exceptions(std::ios::badbit | std::ios::failbit);
            File.open(Temporary, std::ios::binary | std::ios::trunc);
            for (const auto& Principal : Ids)
            {
                File << Principal << '\n';
            }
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

    auto Server::State::Accept()
        -> void
    {
        Acceptor.async_accept(
            [this](Error Ec, Tcp::socket Socket)
            {
                if (Stopping)
                {
                    return;
                }
                if (Ec)
                {
                    AcceptDelay.expires_after(std::chrono::milliseconds(200));
                    AcceptDelay.async_wait(
                        [this](Error DelayError)
                        {
                            if (!DelayError && !Stopping)
                            {
                                Accept();
                            }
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

    auto Server::State::Revalidate()
        -> void
    {
        Refresh.expires_after(Accounts ? std::chrono::seconds(1) : PingInterval);
        Refresh.async_wait(
            [this](Error Ec)
            {
                if (Ec || Stopping)
                {
                    return;
                }
                const auto Now = SteadyClock::now();
                for (const auto& [Unused, Listener] : Online)
                {
                    if (Listener->PublishedPair && Now >= Listener->PublishedPair->Expiry)
                    {
                        Listener->ClearPairPublication("timeout");
                    }
                }
                PairCodes.Prune(Now);
                const auto Expired = [Now](const auto& Entry) { return Now >= Entry.second.Expiry; };
                std::erase_if(PairAttemptsByDevice, Expired);
                std::erase_if(PairAttemptsByAddress, Expired);
                std::erase_if(PairPublicationsByDevice, Expired);
                const auto Allowed = CurrentDevices();
                std::vector<std::shared_ptr<Peer>> Removed;
                for (const auto& [Unused, Client] : Active)
                {
                    if (!Client->V2 && !Client->Id.empty() && !Allowed.contains(Client->Id))
                    {
                        Removed.push_back(Client);
                    }
                }
                for (const auto& Client : Removed)
                {
                    Client->Reject("denied");
                }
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
                        {
                            Listeners.push_back(Client->shared_from_this());
                        }
                        for (const auto& Client : Listeners)
                        {
                            Client->Reject("denied");
                        }
                    }
                    PublishTurnAdmissions(Allowed);
                }
                Revalidate();
            });
    }

    auto Server::State::Start()
        -> void
    {
        if (!Settings.TurnAdmissionFile.empty() && !PublishTurnAdmissions(CurrentDevices()))
        {
            throw std::runtime_error("cannot initialize TURN admission file");
        }
        const Tcp::endpoint Endpoint(asio::ip::make_address(Settings.ListenAddress), Settings.ListenPort);
        Acceptor.open(Endpoint.protocol());
#ifndef _WIN32
        Acceptor.set_option(Tcp::acceptor::reuse_address(true));
#else
        const BOOL Exclusive = TRUE;
        if (setsockopt(Acceptor.native_handle(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                reinterpret_cast<const char*>(&Exclusive), sizeof(Exclusive)) != 0)
        {
            throw std::runtime_error("cannot configure exclusive TCP listener");
        }
#endif
        Acceptor.bind(Endpoint);
        Acceptor.listen(128);
        Accept();
        Revalidate();
    }

    auto Server::State::Stop()
        -> void
    {
        if (Stopping)
        {
            return;
        }
        Stopping = true;
        Error Ignored;
        Acceptor.close(Ignored);
        AcceptDelay.cancel();
        Refresh.cancel();
        while (!Active.empty())
        {
            Active.begin()->second->Close();
        }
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
