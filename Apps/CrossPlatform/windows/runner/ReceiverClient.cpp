#include "ReceiverClient.hpp"

#include <LanRemote/Platform/Windows/ReceiverPipe.hpp>

#include <sstream>

auto ReadReceiverSnapshot() -> std::optional<ReceiverSnapshot>
{
    const auto Reply = lr::windows::CallReceiverPipe("STATUS");
    if (!Reply)
    {
        return {};
    }
    try
    {
        std::istringstream Reader(*Reply);
        std::string Header, Result, Fingerprint, Address;
        std::getline(Reader, Header);
        std::istringstream Fields(Header);
        ReceiverSnapshot Snapshot;
        auto& State = Snapshot.State;
        unsigned Phase = 0, Seconds = 0;
        if (!(Fields >> Result >> Fingerprint >> State.Accepting >> State.LanListening >>
                State.HubOnline >> State.UnattendedAccessEnabled >> State.SecureDesktopEnabled >>
                Snapshot.CanManage >> Phase >>
                Address >> State.Session.Generation >> State.Session.ClipboardSupported >>
                State.Session.ClipboardAllowed >> Seconds) ||
            Result != "OK" || Phase > static_cast<unsigned>(lr::Phase::Reconnecting))
        {
            return {};
        }
        bool TrustedLan = false;
        if (Fields >> TrustedLan)
        {
            State.TrustedLanDirectEnabled = TrustedLan;
            // 旧接收端的状态行在局域网设置后结束。
            bool WirelessDisplay = false;
            if (Fields >> WirelessDisplay)
            {
                State.Session.WirelessDisplay = WirelessDisplay;
            }
        }
        const auto Digest = lr::Unhex(Fingerprint);
        if (!Digest)
        {
            return {};
        }
        Snapshot.Fingerprint = *Digest;
        State.Session.Phase = static_cast<lr::Phase>(Phase);
        State.Session.Hosting = State.Session.Phase != lr::Phase::Disconnected;
        if (const auto Ip = lr::IPv4::Parse(Address))
        {
            State.Network = lr::windows::Interface{*Ip, 0, 0, {}};
        }
        if (Snapshot.CanManage)
        {
            std::string Code, Pending;
            std::getline(Reader, Code);
            std::getline(Reader, Pending);
            if (!Code.empty() && Code != "-")
            {
                State.ShortPairingCode = std::move(Code);
                State.PairUntil = lr::Clock::now() + std::chrono::seconds(Seconds);
            }
            if (Pending != "-")
            {
                lr::windows::Confirmation Approval{};
                std::istringstream Data(Pending);
                std::string Peer;
                if (!(Data >> Approval.Id >> Approval.Pairing >> Peer))
                {
                    return {};
                }
                const auto PeerId = lr::Unhex(Peer);
                if (!PeerId)
                {
                    return {};
                }
                Approval.Peer.Fingerprint = *PeerId;
                std::getline(Data >> std::ws, Approval.Peer.Name);
                State.Confirmation = std::move(Approval);
            }
            const std::string Peers(std::istreambuf_iterator<char>(Reader), {});
            if (!Peers.empty())
            {
                State.Peers = lr::DecodePeers(lr::ToBytes(Peers));
            }
        }
        return Snapshot;
    }
    catch (const std::exception&)
    {
        return {};
    }
}

auto ReadReceiverIdentity() -> std::optional<lr::Identity>
{
    const auto Reply = lr::windows::CallReceiverPipe("CERTIFICATE");
    if (!Reply || !Reply->starts_with("OK "))
    {
        return {};
    }
    return lr::RestoreDelegatedIdentity(Reply->substr(3),
        [](std::span<const std::uint8_t> Digest) -> lr::Bytes
        {
            const auto Signature = lr::windows::CallReceiverPipe("SIGN " + lr::String(Digest));
            return Signature && Signature->starts_with("OK ")
                ? lr::ToBytes(std::string_view(*Signature).substr(3)) : lr::Bytes{};
        });
}

auto ReadReceiverNetwork() -> std::optional<lr::windows::InternetSettings>
{
    const auto Reply = lr::windows::CallReceiverPipe("NETWORK");
    if (!Reply || !Reply->starts_with("OK "))
    {
        return {};
    }
    return lr::windows::DecodeInternet(lr::ToBytes(std::string_view(*Reply).substr(3)));
}

auto StoreReceiverPeer(const lr::Peer& Peer) -> bool
{
    const auto Reply = lr::windows::CallReceiverPipe("REMEMBER " + lr::String(lr::EncodePeers({&Peer, 1})));
    return Reply && *Reply == "OK";
}

auto SyncReceiverAccount(std::string_view User, std::optional<lr::Digest> Secret) -> bool
{
    if (!Secret || User.empty())
    {
        const auto Reply = lr::windows::CallReceiverPipe("ACCOUNT-CLEAR");
        return Reply && *Reply == "OK";
    }
    const auto Reply =
        lr::windows::CallReceiverPipe("ACCOUNT-SET " + std::string(User) + ' ' + lr::Hex(*Secret));
    return Reply && *Reply == "OK";
}
