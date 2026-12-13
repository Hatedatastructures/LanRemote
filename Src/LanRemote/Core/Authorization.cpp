#include <LanRemote/Core/Authorization.hpp>

#include <algorithm>

namespace lr
{

    TrustRegistry::TrustRegistry(std::vector<Peer> InitialPeers) : TrustedPeers(std::move(InitialPeers))
    {
        std::ranges::sort(TrustedPeers, {}, &Peer::Fingerprint);
        if (std::ranges::adjacent_find(TrustedPeers, {}, &Peer::Fingerprint) != TrustedPeers.end())
        {
            throw ProtocolError("duplicate trusted identity");
        }
    }

    const Peer* TrustRegistry::Find(const Digest& Fingerprint) const
    {
        const auto Result = std::ranges::find(TrustedPeers, Fingerprint, &Peer::Fingerprint);
        return Result == TrustedPeers.end() ? nullptr : &*Result;
    }

    void TrustRegistry::Add(Peer Entry)
    {
        if (Find(Entry.Fingerprint))
            throw ProtocolError("identity already trusted");
        TrustedPeers.push_back(std::move(Entry));
    }

    bool TrustRegistry::Revoke(const Digest& Fingerprint)
    {
        const auto OldSize = TrustedPeers.size();
        std::erase_if(TrustedPeers, [&](const Peer& Entry) { return Entry.Fingerprint == Fingerprint; });
        return TrustedPeers.size() != OldSize;
    }

    void TrustRegistry::SetDirect(const Digest& Fingerprint, bool Enabled)
    {
        auto* Entry = const_cast<Peer*>(Find(Fingerprint));
        if (!Entry)
            throw ProtocolError("unknown trusted identity");
        Entry->Direct = Enabled;
    }

    void PairingAuthority::Open(Digest Token, Clock::time_point Expiry)
    {
        Window.Open(Token, Expiry);
    }

    void PairingAuthority::Close()
    {
        Window.Close();
    }

    bool PairingAuthority::Active(Clock::time_point Now) const
    {
        return Window.Active(Now);
    }

    bool PairingAuthority::Approve(const Digest& PairingToken, const Digest& PeerFingerprint,
        std::string_view Name, Address Address, Clock::time_point Now, TrustRegistry& Registry)
    {
        if (!Window.Consume(PairingToken, Now))
            return false;
        Registry.Add({PeerFingerprint, CleanName(Name), Address, false});
        return true;
    }

    bool SessionAuthorization::Allow(const Digest& PeerFingerprint, const TrustRegistry& Registry) const
    {
        return (!Revoked || *Revoked != PeerFingerprint) && Registry.Find(PeerFingerprint) != nullptr;
    }

    bool SessionStateMachine::Transition(Phase Next)
    {
        if (!CanTransition(State, Next))
            return false;
        State = Next;
        return true;
    }

    void SessionStateMachine::Restart()
    {
        ++ActiveGeneration;
        State = Phase::Reconnecting;
    }

    void SessionStateMachine::Disconnect()
    {
        ++ActiveGeneration;
        State = Phase::Disconnected;
    }

    bool SessionStateMachine::Accepts(std::uint64_t CallbackGeneration) const
    {
        return CallbackGeneration == ActiveGeneration && State != Phase::Disconnected;
    }

} // namespace lr
