#pragma once

#include <LanRemote/Platform/Windows/Runtime.hpp>

namespace lr::windows
{

    std::wstring PhaseText(Phase Phase);
    const wchar_t* RouteText(MediaRoute Route);
    const wchar_t* SignalingText(const SessionInfo& Session);
    bool CanPairPublicly(const InternetSettings& Settings, const DesktopState& State);
    std::wstring StatusText(std::string_view Message);

} // namespace lr::windows
