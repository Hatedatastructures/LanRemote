#include "SessionPerformance.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <psapi.h>

namespace lr::perf
{
    namespace
    {
        using namespace std::chrono_literals;

        std::uint64_t CpuTime(HANDLE Process)
        {
            FILETIME Creation{}, Exit{}, Kernel{}, User{};
            if (!GetProcessTimes(Process, &Creation, &Exit, &Kernel, &User))
                throw std::runtime_error("process counters unavailable");
            auto Value = [](FILETIME Time)
            { return (std::uint64_t{Time.dwHighDateTime} << 32) | Time.dwLowDateTime; };
            return Value(Kernel) + Value(User);
        }

        void PumpUntil(Clock::time_point Until)
        {
            do
            {
                MSG Message{};
                while (PeekMessageW(&Message, nullptr, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(&Message);
                    DispatchMessageW(&Message);
                }
                const auto Left = std::chrono::ceil<std::chrono::milliseconds>(Until - Clock::now()).count();
                if (Left <= 0)
                    return;
                MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(Left), QS_ALLINPUT,
                    MWMO_INPUTAVAILABLE);
            }
            while (true);
        }

        std::pair<windows::SessionInfo, Clock::time_point> NextSample(windows::DesktopService& Viewer,
            std::uint64_t Previous, std::uint64_t Generation)
        {
            const auto Deadline = Clock::now() + 4s;
            while (Clock::now() < Deadline)
            {
                auto Session = Viewer.Snapshot().Session;
                const auto At = Clock::now();
                if (Session.Phase != Phase::Streaming || Session.Generation != Generation)
                    throw std::runtime_error("interrupted performance sample");
                if (Session.Video.Frames != Previous)
                    return {std::move(Session), At};
                PumpUntil(At + 4ms);
            }
            throw std::runtime_error("no fresh video statistics");
        }

        void Resources(HANDLE Process)
        {
            PROCESS_MEMORY_COUNTERS_EX Memory{};
            DWORD Handles = 0;
            if (!GetProcessMemoryInfo(Process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&Memory),
                    sizeof(Memory)) ||
                !GetProcessHandleCount(Process, &Handles))
                throw std::runtime_error("process resource counters unavailable");
            std::cout << ',' << Memory.PrivateUsage << ',' << Handles;
        }
    } // namespace

    std::int64_t Ticks()
    {
        LARGE_INTEGER Value{};
        QueryPerformanceCounter(&Value);
        return Value.QuadPart;
    }

    void Measure(windows::DesktopService& Viewer, HWND Surface, HANDLE Host,
        const std::filesystem::path& Fixture, const DispatchTimes& Dispatched)
    {
        const auto Initial = Viewer.Snapshot().Session;
        auto [Start, Started] = NextSample(Viewer, Initial.Video.Frames, Initial.Generation);
        const auto InitialCpu = CpuTime(Host) + CpuTime(GetCurrentProcess());
        RECT Area{};
        GetClientRect(Surface, &Area);
        const auto Rect = FitVideo({0, 0, Area.right, Area.bottom}, Start.Video.Width, Start.Video.Height);
        SetFocus(Surface);
        if (GetFocus() != Surface || Rect.Width < 200)
            throw std::runtime_error("test video surface has no local focus");
        DispatchTimes Sent;
        constexpr int Count = 96;
        for (int I = 0; I < Count; ++I)
        {
            const int X = Rect.X + 1 + (Rect.Width - 2) * (I + 1) / (Count + 1);
            const int Y = Rect.Y + Rect.Height / 2;
            const auto Mapped = Rect.Map(X, Y).value();
            Sent[{Mapped[0], Mapped[1]}] = Ticks();
            SendMessageW(Surface, WM_MOUSEMOVE, 0, MAKELPARAM(X, Y));
            PumpUntil(Clock::now() + std::chrono::milliseconds(23 + I % 17));
        }
        const auto LastKnown = Viewer.Snapshot().Session.Video.Frames;
        const auto [Finish, Ended] = NextSample(Viewer, LastKnown, Initial.Generation);
        const auto Cpu = CpuTime(Host) + CpuTime(GetCurrentProcess()) - InitialCpu;
        const auto Seconds = std::chrono::duration<double>(Ended - Started).count();
        DispatchTimes Received;
        std::ifstream Trace(Fixture / "motion.log");
        unsigned X = 0, Y = 0;
        std::int64_t Tick = 0;
        while (Trace >> X >> Y >> Tick)
            Received.try_emplace({X, Y}, Tick);
        LARGE_INTEGER Frequency{};
        QueryPerformanceFrequency(&Frequency);
        int Observed = 0;
        std::cout << "setup_ms," << Initial.SetupMs.Authenticated << ',' << Initial.SetupMs.HostReady << ','
                  << Initial.SetupMs.ReceiverReady << ',' << Initial.SetupMs.AnswerSent << '\n';
        std::cout << std::fixed << std::setprecision(4);
        for (const auto& [Point, SentAt] : Sent)
        {
            const auto Dispatch = Dispatched.find(Point);
            const auto Remote = Received.find(Point);
            if (Dispatch == Dispatched.end() || Remote == Received.end())
                continue;
            std::cout << "motion," << Point.first << ',' << SentAt << ',' << Dispatch->second << ','
                      << Remote->second << ',' << Frequency.QuadPart << '\n';
            ++Observed;
        }
        std::cout << "session," << Initial.FirstVideoMs.value() << ',' << Seconds << ','
                  << (Finish.Video.Frames - Start.Video.Frames) / Seconds << ',' << Cpu / (1e7 * Seconds)
                  << ',' << Finish.Video.Dropped - Start.Video.Dropped << ',' << Observed << ',' << Count
                  << '\n';
        if (Observed < Count * 9 / 10)
            throw std::runtime_error("insufficient matched input samples");
    }

    void Soak(windows::DesktopService& Viewer, HANDLE Host, std::chrono::minutes Duration)
    {
        const auto Start = Viewer.Snapshot().Session;
        const auto Begin = Clock::now();
        auto Previous = Start.Video.Frames;
        std::cout << "elapsed_s,sink_frames,send_fps,sink_fps,sink_drops,rtp_kbps,host_private_B,host_"
                     "handles,viewer_private_B,viewer_handles\n";
        do
        {
            PumpUntil(Clock::now() + 5s);
            const auto Session = Viewer.Snapshot().Session;
            if (Session.Generation != Start.Generation || Session.Phase != Phase::Streaming ||
                Session.Video.Frames <= Previous)
            {
                throw std::runtime_error("video interrupted during soak");
            }
            Previous = Session.Video.Frames;
            std::cout << std::chrono::duration<double>(Clock::now() - Begin).count() << ',' << Previous << ','
                      << Session.SendFps << ',' << Session.ReceiveFps << ',' << Session.Video.Dropped << ','
                      << Session.BitrateKbps;
            Resources(Host);
            Resources(GetCurrentProcess());
            std::cout << std::endl;
        }
        while (Clock::now() - Begin < Duration);
    }

} // namespace lr::perf
