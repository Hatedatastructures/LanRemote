#pragma once

#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Signaling/Identity.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace lr::viewer
{

    struct Options
    {
        std::string Name;
        lr::Identity Identity;
        std::vector<lr::Peer> Peers;
        // Atomically replace the saved trust list, throwing on failure.
        std::function<void(const std::vector<Peer>&)> Persist;
        // Return the local interface for an on-link unicast peer, or nullopt.
        // A loopback fixture can explicitly select 127.0.0.1 at both ends.
        std::function<std::optional<IPv4>(IPv4)> LocalAddress;
        // Called on the service thread after publication. Queue GTK work on its main loop.
        std::function<void()> Changed;
        /** @brief 关闭时纯视频统计更新不触发 Changed。ReadSnapshot 仍能读到最新统计。 */
        bool NotifyVideoStats = true;
    };

    struct Snapshot
    {
        bool Adding = false;
        std::string Status;
        std::string PairedDevice;
        std::vector<lr::Peer> Peers;
        lr::Phase Phase = lr::Phase::Disconnected;
        std::uint64_t Generation = 0;
        std::string Peer;
        media::Stats Video;
        /** @brief 同一 Client 的配对列表版本。只有配对记录更新或撤销才推进，画面统计不推进。 */
        std::uint64_t PeerRevision = 0;
    };

    class Client
    {
    public:
        explicit Client(Options Options);
        ~Client();
        Client(const Client&) = delete;
        Client& operator=(const Client&) = delete;

        // Commands are asynchronous. snapshot() is thread-safe, including from changed().
        void Pair(PairCode Code);
        // Address{} uses the saved address and port. Any other address is used verbatim.
        // On Linux retain a reference to the GstElement until the session ends (including
        // reconnects) or the client is destroyed. Pass null for headless use.
        void Connect(Digest Peer, Address Address, VideoConfig Quality, void* VideoWindow = nullptr);
        void SendInputEvent(Input Event, std::uint64_t Generation);
        void Disconnect();
        void Revoke(Digest Peer);
        [[nodiscard]] Snapshot ReadSnapshot() const;

    private:
        struct State;
        std::shared_ptr<State> Implementation;
    };

} // namespace lr::viewer
