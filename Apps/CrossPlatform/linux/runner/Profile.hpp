#pragma once

#include <LanRemote/Controller/Viewer.hpp>

#include <gio/gio.h>

namespace lanremote
{

    struct Profile
    {
        lr::Identity Identity;
        std::vector<lr::Peer> Peers;
        std::function<void(const std::vector<lr::Peer>&)> Persist;
        bool Persistent;
    };

    // May prompt the user's keyring. Only call from a worker.
    Profile LoadProfile(const std::string& Name, GCancellable* Cancel);

} // namespace lanremote
