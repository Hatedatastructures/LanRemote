#pragma once

#include <LanRemote/Signaling/Control.hpp>

namespace lr
{

    // libnice speaks plain TURN over TCP to this session's loopback listener.
    // The outbound socket carries the same TURN stream over pinned TLS.
    class TurnTlsBridge
    {
    public:
        TurnTlsBridge(asio::any_io_executor Executor, Address Server, Digest Certificate,
            bool SharedPort = false, ProxySettings Proxy = {});
        ~TurnTlsBridge();
        TurnTlsBridge(const TurnTlsBridge&) = delete;
        TurnTlsBridge& operator=(const TurnTlsBridge&) = delete;
        [[nodiscard]] std::uint16_t Port() const;
        [[nodiscard]] bool CertificateRejected() const;
        [[nodiscard]] ProxyFailure DialFailure() const;

    private:
        struct BridgeState;
        std::shared_ptr<BridgeState> State;
    };

} // namespace lr
