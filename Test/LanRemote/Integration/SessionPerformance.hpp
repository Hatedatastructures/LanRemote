#pragma once

#include <LanRemote/Platform/Windows/Runtime.hpp>
#include <windows.h>
#include <map>

namespace lr::perf
{

    using DispatchTimes = std::map<std::pair<unsigned, unsigned>, std::int64_t>;
    std::int64_t Ticks();
    void Measure(windows::DesktopService& Viewer, HWND Surface, HANDLE Host,
        const std::filesystem::path& Fixture, const DispatchTimes& Dispatched);
    void Soak(windows::DesktopService& Viewer, HANDLE Host, std::chrono::minutes Duration);

} // namespace lr::perf
