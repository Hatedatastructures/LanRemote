#pragma once

#include <LanRemote/Controller/Viewer.hpp>
#include "LanDiscovery.hpp"

#include <flutter_linux/flutter_linux.h>

#include <map>
#include <memory>

namespace lanremote
{

    struct WorkspaceData
    {
        std::string Machine, LocalPin, Notice;
        bool Persistent = false;
        std::vector<lr::IPv4> Interfaces;
        lr::VideoConfig Quality = lr::AutomaticVideo, SessionQuality = lr::AutomaticVideo;

        /** @brief GTK 主线程更新附近设备或上次连接时间，旧快照仍持有原来的列表。 */
        auto Discover(std::vector<DiscoveredDevice> Found) -> void;
        auto Connected(const lr::Digest& Peer, std::int64_t At) -> void;
        /** @brief 返回一份列表引用，交由 Flutter 消息接管。一个工作区只观察一个主控。 */
        [[nodiscard]] auto Devices(const lr::viewer::Snapshot& State) -> FlValue*;

    private:
        std::vector<DiscoveredDevice> Nearby_;
        std::map<lr::Digest, std::int64_t> LastConnected_;
        std::uint64_t PeerRevision_ = 0;
        std::unique_ptr<FlValue, decltype(&fl_value_unref)> Rows_{nullptr, fl_value_unref};
    };

    FlValue* WorkspaceValue(WorkspaceData& Data, const lr::viewer::Snapshot& State,
        GtkWindow* MonitorWindow);
    /** @brief 比较两份不可变的工作区消息。只借用顶层映射，键顺序不同时按 Flutter 的映射规则比较。 */
    [[nodiscard]] auto SameWorkspace(FlValue* Previous, FlValue* Next) -> bool;
    std::string TextArg(FlValue* Args, const char* Key);
    bool BoolArg(FlValue* Args, const char* Key);
    lr::VideoConfig ReadQuality(FlValue* Args, lr::VideoConfig Value);
    lr::VideoConfig LoadQuality();
    void SaveQuality(const lr::VideoConfig& Quality);

} // namespace lanremote
