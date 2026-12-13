#pragma once

#include <LanRemote/Core/Protocol.hpp>

namespace lr
{

    class TrustRegistry
    {
    public:
        explicit TrustRegistry(std::vector<Peer> InitialPeers = {});

        [[nodiscard]] const std::vector<Peer>& Peers() const
        {
            return TrustedPeers;
        }

        [[nodiscard]] const Peer* Find(const Digest& Fingerprint) const;
        void Add(Peer Entry);
        bool Revoke(const Digest& Fingerprint);
        void SetDirect(const Digest& Fingerprint, bool Enabled);

    private:
        std::vector<Peer> TrustedPeers;
    };

    class PairingAuthority
    {
    public:
        void Open(Digest Token, Clock::time_point Expiry);
        void Close();
        [[nodiscard]] bool Active(Clock::time_point Now) const;
        bool Approve(const Digest& PairingToken, const Digest& PeerFingerprint, std::string_view Name,
            Address Address, Clock::time_point Now, TrustRegistry& Registry);

    private:
        PairingWindow Window;
    };

    class SessionAuthorization
    {
    public:
        bool Allow(const Digest& PeerFingerprint, const TrustRegistry& Registry) const;

        void Revoke(const Digest& PeerFingerprint)
        {
            Revoked = PeerFingerprint;
        }

        void Clear()
        {
            Revoked.reset();
        }

    private:
        std::optional<Digest> Revoked;
    };

    class SessionStateMachine
    {
    public:
        [[nodiscard]] Phase CurrentPhase() const
        {
            return State;
        }

        [[nodiscard]] std::uint64_t Generation() const
        {
            return ActiveGeneration;
        }

        bool Transition(Phase Next);
        void Restart();
        void Disconnect();
        [[nodiscard]] bool Accepts(std::uint64_t CallbackGeneration) const;

    private:
        Phase State = Phase::Disconnected;
        std::uint64_t ActiveGeneration = 1;
    };

} // namespace lr
