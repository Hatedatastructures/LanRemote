#pragma once

#include <LanRemote/Signaling/ProxyDial.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/awaitable.hpp>

namespace lr
{

    enum class HubProtocol
    {
        Legacy,
        Workspace
    };

    struct HubPairCode
    {
        std::string Code;
        std::chrono::seconds Ttl;
    };

    struct HubPairTarget
    {
        Digest Fingerprint, Token;
    };

    // A client-authenticated outbound connection to the configured rendezvous service.
    // After OK, the same TLS stream carries an independent device-to-device TLS session.
    class HubLink : public std::enable_shared_from_this<HubLink>
    {
    public:
        using Duration = std::chrono::milliseconds;
        HubLink(asio::any_io_executor Executor, TlsContext& Credentials);
        asio::awaitable<void> Open(IPv4 Local, Address Service, Digest Pin, Duration Timeout,
            ProxySettings Proxy = {}, HubProtocol Protocol = HubProtocol::Legacy,
            bool RequestTurnPort = false);
        asio::awaitable<void> Write(std::string Message, Duration Timeout);
        asio::awaitable<std::string> Read(Duration Timeout);
        // Use a fresh link opened with the existing relay pin and HubProtocol::Legacy for each command.
        // Publishing requires an active LISTEN for this device. Use a fresh pairing token for each window.
        asio::awaitable<HubPairCode> PublishPairCode(Digest Token, std::chrono::seconds Ttl,
            Duration Timeout);
        // Cancels a publication with this token and any redemption still waiting for JOIN.
        asio::awaitable<void> CancelPairCode(Digest Token, Duration Timeout);
        // The listener receives IN <ticket> <viewer fingerprint> pair-code and performs the usual JOIN.
        // Continue inner TLS on this link, verify the returned fingerprint, then use Token for local pairing.
        asio::awaitable<HubPairTarget> RedeemPairCode(std::string Code, Duration Timeout);
        void Close();

        [[nodiscard]] bool ReportsTurnPort() const
        {
            return TurnPortNegotiated;
        }

        [[nodiscard]] bool CertificateRejected() const
        {
            return RejectedCertificate;
        }

        Tcp::socket& Socket()
        {
            return Outer.next_layer();
        }

        asio::ssl::stream<Tcp::socket>& Stream()
        {
            return Outer;
        }

    private:
        struct Deadline
        {
            Deadline(HubLink& Link, Duration Timeout);
            Deadline(HubLink& Link, Clock::time_point Expiry);
            ~Deadline();
            HubLink& Link;
        };

        asio::awaitable<std::string> PairCommand(std::string Command, Duration Timeout);
        asio::ssl::stream<Tcp::socket> Outer;
        ProxyDial Dial{Outer.next_layer()};
        asio::steady_timer Timer;
        std::uint64_t Serial = 0;
        bool Closed = false;
        bool TurnPortNegotiated = false;
        bool RejectedCertificate = false;
        bool PairCommandReady = false;
    };

    bool ValidHubPairCode(std::string_view Code);
    void CheckHubReply(std::string_view Reply, std::string_view Expected);

    class HubUnavailable : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

} // namespace lr
