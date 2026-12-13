#pragma once

#include <LanRemote/Controller/Viewer.hpp>
#include "LanDiscovery.hpp"

#include <flutter_linux/flutter_linux.h>

#include <map>

namespace lanremote
{

    struct WorkspaceData
    {
        std::string Machine, LocalPin, Notice;
        bool Persistent = false;
        std::vector<lr::IPv4> Interfaces;
        std::vector<DiscoveredDevice> Nearby;
        lr::VideoConfig Quality = lr::AutomaticVideo, SessionQuality = lr::AutomaticVideo;
        std::map<lr::Digest, std::int64_t> LastConnected;
    };

    FlValue* WorkspaceValue(const WorkspaceData& Data, const lr::viewer::Snapshot& State,
        GtkWindow* MonitorWindow);
    std::string TextArg(FlValue* Args, const char* Key);
    bool BoolArg(FlValue* Args, const char* Key);
    lr::VideoConfig ReadQuality(FlValue* Args, lr::VideoConfig Value);
    lr::VideoConfig LoadQuality();
    void SaveQuality(const lr::VideoConfig& Quality);

} // namespace lanremote
