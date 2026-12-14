#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Credentials.hpp>

#include <openssl/sha.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace lr::windows
{
    auto DesktopService::State::ClosePairing(const std::shared_ptr<ControlChannel>& ConsumedBy)
        -> void
    {
        ++PairGeneration;
        Tokens.Close();
        if (ShortPairJoin && ShortPairJoin != ConsumedBy)
        {
            ShortPairJoin->Close();
        }
        ShortPairJoin.reset();
        Code.reset();
        PairOffer.reset();
        PairOfferSent = false;
        PairOfferChanged.cancel();
        ShortPairingCode.clear();
        PairUntil = {};
        PairTimer.cancel();
        if (PairListener)
        {
            boost::system::error_code Ignored;
            PairListener->close(Ignored);
            PairListener.reset();
        }
    }

    auto DesktopService::State::ArmPairing(const Digest& Token, Clock::time_point Deadline,
        bool Reusable)
        -> void
    {
        PairUntil = Deadline;
        Tokens.Open(Token, Deadline, Reusable);
        if (Deadline == Clock::time_point::max())
        {
            PairTimer.cancel();
            return;
        }
        PairTimer.expires_at(Deadline);
        PairTimer.async_wait(
            [this, Generation = PairGeneration](boost::system::error_code Error)
            {
                if (Error || Closing || Generation != PairGeneration)
                {
                    return;
                }
                ClosePairing();
                Update();
            });
    }

    auto DesktopService::State::WaitForPairOfferChange()
        -> asio::awaitable<void>
    {
        PairOfferChanged.expires_at(Clock::time_point::max());
        boost::system::error_code Ignored;
        co_await PairOfferChanged.async_wait(asio::redirect_error(asio::use_awaitable, Ignored));
    }

    auto DesktopService::State::MaintainPairOffers()
        -> asio::awaitable<void>
    {
        while (!Closing)
        {
            const auto Offer = PairOffer;
            if (!Offer)
            {
                co_await WaitForPairOfferChange();
                continue;
            }
            const auto Local = HubInterface(ListenInterface->Address);
            const auto Proxy = OutboundProxy();
            const auto SameRelay = [&]
            {
                return !Closing && UsingHub() && Offer->Address == HubAddress() &&
                    Offer->HubCertificate == Options.Internet.HubCertificate;
            };
            auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
            PairOfferLink = Link;
            Clock::time_point SentAt{};
            std::optional<HubPairCode> Published;
            std::string Failure;
            bool Legacy = false;
            try
            {
                co_await Link->Open(Local, Offer->Address, *Offer->HubCertificate,
                    runtime::WireWait, Proxy);
                const auto Now = Clock::now();
                if (PairOffer == Offer && Tokens.Active(Now) && !Closing)
                {
                    SentAt = Now;
                    PairOfferSent = true;
                    Published = co_await Link->PublishPairCode(Offer->Token,
                        std::chrono::ceil<std::chrono::seconds>(PairUntil - SentAt),
                        runtime::WireWait);
                }
            }
            catch (const ProtocolError& Error)
            {
                // Older pinned relays reject PAIR-OFFER as an unknown command.
                Legacy = SentAt != Clock::time_point{} &&
                    std::string_view(Error.what()) == "self-hosted service declined the connection";
                Failure = Error.what();
            }
            catch (const std::exception& Error)
            {
                Failure = Error.what();
            }
            Link->Close();
            PairOfferLink.reset();
            if (Closing)
            {
                co_return;
            }
            if (PairOffer == Offer)
            {
                const auto Deadline =
                    Published ? std::min(PairUntil, SentAt + Published->Ttl) : PairUntil;
                if (Deadline <= Clock::now() || (!Published && !Legacy))
                {
                    ClosePairing();
                    if (!Failure.empty())
                    {
                        Status = std::move(Failure);
                    }
                }
                else if (Legacy)
                {
                    Code = *Offer;
                    PairOffer.reset();
                    PairOfferSent = false;
                }
                else
                {
                    if (Deadline < PairUntil)
                    {
                        ArmPairing(Offer->Token, Deadline);
                    }
                    ShortPairingCode = std::move(Published->Code);
                }
                Update();
                if (PairOffer == Offer)
                {
                    co_await WaitForPairOfferChange();
                }
            }
            // Let an in-flight offer finish before cancelling its token or sending the next offer.
            // Switching relays closes the old registration, which also retires its offers.
            if (SameRelay() && SentAt != Clock::time_point{} && !Legacy)
            {
                Link = std::make_shared<HubLink>(Io.get_executor(), Client);
                PairOfferLink = Link;
                try
                {
                    co_await Link->Open(HubInterface({}), Offer->Address, *Offer->HubCertificate,
                        runtime::WireWait, OutboundProxy());
                    if (SameRelay())
                    {
                        co_await Link->CancelPairCode(Offer->Token, runtime::WireWait);
                    }
                }
                catch (const std::exception&)
                {
                }
                Link->Close();
                PairOfferLink.reset();
            }
        }
    }

    auto DesktopService::State::BeginAddPeer(std::variant<PairCode, std::string> Request)
        -> void
    {
        if (PairingClient || Active)
        {
            throw std::runtime_error("another operation is in progress");
        }
        Status.clear();
        PairedDevice.clear();
        PairingClient = std::make_shared<ControlChannel>(Io.get_executor(), Client, false);
        Update();
        asio::co_spawn(Io, AddPeer(PairingClient, std::move(Request)), asio::detached);
    }

    auto DesktopService::State::AddPeer(std::shared_ptr<ControlChannel> Wire,
        std::variant<PairCode, std::string> Request)
        -> asio::awaitable<void>
    {
        PrepareVideo(false);
        std::optional<std::chrono::sys_seconds> Deadline;
        const auto ReceiptsPath = DiagnosticPath.parent_path() / L"pair-receipts.bin";
        Digest Receipt{};
        bool Connected = false;
        const auto CheckCurrent = [&]
        {
            if (PairingCancelled || Closing)
            {
                throw ProtocolError("pairing cancelled");
            }
        };
        try
        {
            CheckCurrent();
            const auto* LongCode = std::get_if<PairCode>(&Request);
            PairCode Adding{};
            if (LongCode)
            {
                Adding = *LongCode;
            }
            else
            {
                if (!UsingHub())
                {
                    throw ProtocolError(
                        "configure a self-hosted service to use an eight-digit pairing code");
                }
                const auto HubTarget = HubAddress();
                const auto Pin = *Options.Internet.HubCertificate;
                auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
                Wire->AttachHub(Link);
                co_await Link->Open(
                    HubInterface({}), HubTarget, Pin, runtime::WireWait, OutboundProxy());
                CheckCurrent();
                const auto Target = co_await Link->RedeemPairCode(
                    std::move(std::get<std::string>(Request)), runtime::SetupWait);
                Adding = PairCode{HubTarget, Target.Fingerprint, Target.Token, Pin};
            }
            CheckCurrent();
            Deadline = PairTokenDeadline(Adding.Token);
            if (Adding.Fingerprint == DeviceIdentity.Fingerprint)
            {
                throw ProtocolError("pairing with the local device is unavailable");
            }
            if (!SHA256(Adding.Token.data(), Adding.Token.size(), Receipt.data()))
            {
                throw ProtocolError("pairing code verification unavailable");
            }
            if (PairReceipts.empty())
            {
                try
                {
                    PairReceipts = LoadUserSettings(ReceiptsPath);
                }
                catch (const std::exception&)
                {
                }
                if (PairReceipts.size() > 32 * Receipt.size() ||
                    PairReceipts.size() % Receipt.size())
                {
                    PairReceipts.clear();
                }
            }
            for (std::size_t I = 0; I < PairReceipts.size(); I += Receipt.size())
            {
                if (std::equal(Receipt.begin(), Receipt.end(), PairReceipts.begin() + I))
                {
                    throw ProtocolError("pairing code already used");
                }
            }
            if (Adding.HubCertificate)
            {
                if (!UsingHub() || Adding.Address != HubAddress() ||
                    Adding.HubCertificate != Options.Internet.HubCertificate)
                {
                    throw ProtocolError(
                        "pairing code does not match the configured self-hosted service");
                }
                if (LongCode)
                {
                    co_await OpenHubTunnel(Wire, {}, "DIAL " + Hex(Adding.Fingerprint) + " pair");
                }
            }
            else
            {
                if (UsingProxy())
                {
                    throw ProtocolError("proxy mode requires a self-hosted pairing code");
                }
                const auto Path = Route(Adding.Address.Ip);
                if ((!Path && !InternetAddress(Adding.Address.Ip)) ||
                    Adding.Address.Port != Options.Pair)
                {
                    throw ProtocolError(
                        "pairing code is outside this local network or Internet mode is disabled");
                }
                co_await Wire->Connect(
                    Path ? Path->Address : IPv4{}, Adding.Address, runtime::WireWait);
            }
            CheckCurrent();
            co_await Wire->Handshake(
                [Expected = Adding.Fingerprint](const Digest& Got) { return Expected == Got; },
                runtime::WireWait);
            CheckCurrent();
            Connected = true;
            co_await Wire->Write(Deadline ? Kind::PairNamed : Kind::Pair,
                MakePairRequest(Name, Adding.Token), runtime::WireWait);
            CheckCurrent();
            Status = "waiting for local confirmation on the other device";
            Update();
            auto Reply = co_await Wire->Read(runtime::SetupWait);
            CheckCurrent();
            if (Reply.Kind == Kind::Pending)
            {
                if (!Reply.Body.empty())
                {
                    const auto PeerName = String(Reply.Body);
                    if (!Deadline || PeerName.size() > 96 || CleanName(PeerName) != PeerName)
                    {
                        throw ProtocolError("invalid pairing device name");
                    }
                    PairedDevice = PeerName;
                    Status = "waiting for local confirmation: " + PeerName;
                    Update();
                }
                if (PairReceipts.size() == 32 * Receipt.size())
                {
                    PairReceipts.erase(PairReceipts.begin(), PairReceipts.begin() + Receipt.size());
                }
                PairReceipts.insert(PairReceipts.end(), Receipt.begin(), Receipt.end());
                try
                {
                    SaveUserSettings(ReceiptsPath, PairReceipts);
                }
                catch (const std::exception&)
                {
                }
                Reply = co_await Wire->Read(runtime::ConfirmWait + runtime::SetupWait);
            }
            runtime::CheckReject(Reply);
            CheckCurrent();
            if (Reply.Kind != Kind::Paired)
            {
                throw ProtocolError("invalid pairing response");
            }
            auto [PeerName, Port] = ReadPaired(Reply.Body);
            if (Port != Options.Control)
            {
                throw ProtocolError("invalid paired device port");
            }
            PairedDevice = PeerName;
            Remember({Adding.Fingerprint, std::move(PeerName), {Adding.Address.Ip, Port}, false,
                Adding.HubCertificate});
            Status = "paired";
        }
        catch (const std::exception& Error)
        {
            Status = PairingCancelled      ? "pairing cancelled"
                : Wire->IdentityRejected() ? "the certificate does not match the pairing code"
                                           : Error.what();
            // The host's monotonic timer is authoritative. Local time only explains a failed attempt.
            if (!PairingCancelled && !Connected && !Wire->IdentityRejected() && Deadline &&
                *Deadline <= std::chrono::system_clock::now() &&
                (dynamic_cast<const boost::system::system_error*>(&Error) ||
                    Status == "self-hosted device is offline"))
            {
                Status = "pairing code passed its advertised deadline";
            }
        }
        Wire->Close();
        PairingClient.reset();
        PairingCancelled = false;
        if (!Closing)
        {
            Update();
        }
    }
} // namespace lr::windows
