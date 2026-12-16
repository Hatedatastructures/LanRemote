#pragma once

/** @file
 * @brief 声明中继服务端共享状态、连接对端状态与跨协议单元协作接口。
 */

#include "Hub.hpp"
#include "Accounts.hpp"
#include "Bandwidth.hpp"
#include "PairCodes.hpp"
#include "Security.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace hub
{
    using Tcp = asio::ip::tcp;
    using TlsStream = asio::ssl::stream<Tcp::socket>;
    using Error = boost::system::error_code;

    inline constexpr std::chrono::seconds ControlTimeout{8};
    inline constexpr std::chrono::seconds ControlWriteTimeout{5};
    inline constexpr std::chrono::seconds PingInterval{25};
    inline constexpr std::chrono::seconds OfflineAfter{65};
    inline constexpr std::chrono::seconds PairCodeMaxTtl{120};
    inline constexpr std::string_view PairCodeMode = "pair-code";
    inline constexpr std::size_t MaxFrame = 384;
    inline constexpr std::size_t MaxQueued = 32;

    /** @brief 从 TLS 流读取一帧长度前缀 ASCII 控制消息，非法长度或字符返回空串。 */
    [[nodiscard]] auto ReadFrame(TlsStream& Stream)
        -> asio::awaitable<std::string>;

    /** @brief 向 TLS 流写入一帧长度前缀控制消息。 */
    [[nodiscard]] auto WriteFrame(TlsStream& Stream, std::string Body)
        -> asio::awaitable<void>;

    /** @brief 按单空格拆分最多 4 段的控制命令字段，遇到空段或超限返回空列表。 */
    [[nodiscard]] auto Fields(std::string_view Text)
        -> std::vector<std::string_view>;

    /** @brief 检查字段是否为规范化的 64 位小写十六进制标识。 */
    [[nodiscard]] auto KeyField(std::string_view Value)
        -> bool;

    /** @brief Hub 服务端运行期共享状态。 */
    struct Server::State
    {
        struct Peer;

        struct AttemptWindow
        {
            SteadyClock::time_point Expiry{};
            unsigned Count = 0;

            auto Allow(SteadyClock::time_point Now, unsigned Limit)
                -> bool
            {
                if (Now >= Expiry)
                {
                    *this = {Now + std::chrono::minutes(1), 0};
                }
                if (Count >= Limit)
                {
                    return false;
                }
                ++Count;
                return true;
            }
        };

        using AttemptWindows = std::unordered_map<std::string, AttemptWindow>;

        asio::io_context& Io;
        Config Settings;
        asio::ssl::context Tls{asio::ssl::context::tls_server};
        Tcp::acceptor Acceptor;
        asio::steady_timer AcceptDelay;
        asio::steady_timer Refresh;
        Bandwidth Ingress;
        Bandwidth Egress;
        std::unordered_map<Peer*, std::shared_ptr<Peer>> Active;
        std::unordered_map<std::string, Peer*> Online;
        std::unordered_map<std::string, Peer*> Tickets;
        std::unique_ptr<hub::Accounts> Accounts;
        std::unique_ptr<asio::thread_pool> PasswordWorker;
        unsigned PasswordJobs = 0;
        AttemptWindows Attempts;
        AttemptWindows PairAttemptsByDevice;
        AttemptWindows PairAttemptsByAddress;
        AttemptWindows PairPublicationsByDevice;
        AttemptWindow PairAttemptsTotal;
        PairCodeIndex PairCodes;
        std::unordered_map<std::string, Peer*> AccountOnline;
        std::unordered_map<std::string, Peer*> Offers;
        std::unordered_map<std::string, Peer*> Routes;
        std::unordered_map<std::string, Peer*> FileRoutes;
        std::optional<DeviceList> PublishedAdmissions;
        bool Stopping = false;

        State(asio::io_context& IoContext, Config HubConfig);

        auto Start()
            -> void;
        auto Accept()
            -> void;
        auto Revalidate()
            -> void;
        auto RevokeInvalidRoutes()
            -> void;
        auto AllowAttempt(const std::string& ClientAddress)
            -> bool;
        static auto AllowAttempt(AttemptWindows& Windows, const std::string& Key,
            SteadyClock::time_point Now, unsigned Limit)
            -> bool;
        auto AllowPairRedeem(const std::string& Device, const std::string& ClientAddress)
            -> bool;
        [[nodiscard]] auto CurrentDevices() const
            -> DeviceList;
        auto PublishTurnAdmissions(const DeviceList& Allowed)
            -> bool;
        auto Stop()
            -> void;
    };

    /** @brief 单个 TLS 客户端连接的状态机，负责控制命令、配对会合与双向中继转发。 */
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
            Bandwidth::Slot ReadWait;
            Bandwidth::Slot WriteWait;
            SteadyClock::time_point Stall = SteadyClock::time_point::max();
        };

        struct PairPublication
        {
            std::string Code;
            std::string Token;
            SteadyClock::time_point Expiry;
            std::weak_ptr<Peer> Dialer;
        };

        State& Hub;
        TlsStream Tls;
        Tcp::socket Turn;
        asio::steady_timer Deadline;
        asio::steady_timer Ping;
        SteadyClock::time_point ControlWrite = SteadyClock::time_point::max();
        asio::steady_timer Gate;
        Flow FromClient;
        Flow FromTurn;
        ConnectionPhase Phase = Handshake;
        std::string Id;
        std::string Ticket;
        std::string Target;
        std::weak_ptr<Peer> Partner;
        SteadyClock::time_point Cutoff = SteadyClock::time_point::max();
        SteadyClock::time_point TicketExpiry{};
        bool TimerArmed = false;
        bool Writing = false;
        bool V2 = false;
        bool ReportTurnPort = false;
        bool GuestSlot = false;
        bool Approved = false;
        bool FixedOffer = false;
        bool ShortPairDial = false;
        std::optional<PairPublication> PublishedPair;
        unsigned OfferAttempts = 0;
        hub::Login Login;
        std::string Offer;
        std::string RouteTicket;
        std::string FileTicket;
        std::string RelayAlias;
        std::string Address;
        std::weak_ptr<Peer> Receiver;
        std::weak_ptr<Peer> Incoming;
        std::weak_ptr<Peer> ParentRoute;
        std::weak_ptr<Peer> FileRoute;
        SteadyClock::time_point Lifetime = SteadyClock::time_point::max();
        std::uint64_t TimerVersion = 0;
        std::deque<std::string> Output;

        Peer(State& Owner, Tcp::socket Socket);

        // 会话生命周期、控制帧排队、监听心跳与中继转发（PeerRelay.cpp）
        auto Run(asio::awaitable<void> Task)
            -> void;
        /** @brief 控制帧与两个转发方向中最早的未完成写入期限。 */
        [[nodiscard]] auto WriteLimit() const noexcept
            -> SteadyClock::time_point;
        /** @brief 仅在没有等待或需要更早唤醒时提交等待。回调复查当前期限。 */
        auto ArmDeadline()
            -> void;
        auto Until(SteadyClock::time_point At)
            -> void;
        auto Timeout(SteadyClock::duration Duration)
            -> void;
        auto Unlist()
            -> void;
        auto Close()
            -> void;
        auto Drain()
            -> asio::awaitable<void>;
        auto Enqueue(std::string Text, bool Priority = false)
            -> bool;
        auto Finish(std::string Frame)
            -> void;
        auto Reject(std::string_view Reason)
            -> void;
        auto FinishTurnCredentials(std::string_view Principal, std::chrono::seconds Ttl)
            -> void;
        auto Heartbeat()
            -> asio::awaitable<void>;
        auto Listen(std::string Ready = "READY")
            -> asio::awaitable<void>;
        auto TouchRelay(const std::shared_ptr<Peer>& Other)
            -> void;
        template<class SourceStream>
        auto Copy(SourceStream& Source, Flow& StreamFlow)
            -> asio::awaitable<void>;
        auto CopyClient()
            -> asio::awaitable<void>;
        auto CopyTurn()
            -> asio::awaitable<void>;
        auto Establish(std::shared_ptr<Peer> Dialer, std::string DialReply, std::string JoinReply)
            -> asio::awaitable<void>;

        // 连接入口与协议分发（Hub.cpp）
        auto Serve()
            -> asio::awaitable<void>;

        // V1 控制与短码配对命令（ProtocolV1.cpp）
        auto CommandV1(const std::string& Request)
            -> asio::awaitable<void>;
        auto Dial(std::string Destination, std::string_view Mode, const DeviceList& Allowed,
            SteadyClock::time_point Expiry = SteadyClock::time_point::max())
            -> void;
        auto ClearPairPublication(std::string_view Reason = "denied")
            -> void;
        auto PublishPairCode(std::string_view Token, std::chrono::seconds Ttl)
            -> void;
        auto CancelPairCode(std::string_view Token)
            -> void;
        auto RedeemPairCode(const std::string& Code, const DeviceList& Allowed)
            -> void;
        auto ShortPairCommand(const std::string& Request, const DeviceList& Allowed)
            -> void;
        auto Join(const std::string& Key)
            -> asio::awaitable<void>;

        // V2 账户、设备目录、访客协助与文件子路由命令（ProtocolV2.cpp）
        auto UnlistV2()
            -> void;
        auto ReserveGuest()
            -> bool;
        [[nodiscard]] auto AuthorizedRoute() const
            -> bool;
        auto RequestRoute(Peer& Listener)
            -> void;
        auto RequestFile(const std::shared_ptr<Peer>& Route)
            -> void;
        auto JoinFile(std::string_view Key)
            -> asio::awaitable<void>;
        auto Decide(std::string_view Message)
            -> void;
        auto JoinV2(std::string_view Key)
            -> asio::awaitable<void>;
        auto Authenticate(const std::vector<std::string_view>& Args)
            -> asio::awaitable<void>;
        auto CommandV2(const std::string& Request)
            -> asio::awaitable<void>;
    };
} // namespace hub
