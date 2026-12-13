#include "Hub.hpp"
#include "Accounts.hpp"

#include <iostream>
#include <string_view>
#ifdef _WIN32
#include <boost/asio/windows/object_handle.hpp>
#include <windows.h>
#include <fstream>
#include <mutex>
#else
#include <boost/asio/signal_set.hpp>
#include <csignal>
#endif

namespace
{
#ifdef _WIN32
    constexpr wchar_t ServiceName[] = L"LanRemoteHub";
    std::filesystem::path ServiceConfig;
    HANDLE StopEvent = nullptr;
    SERVICE_STATUS_HANDLE Scm = nullptr;
    std::mutex StatusMutex;
    SERVICE_STATUS Status{};

    void ReportLocked(DWORD State, DWORD Error = NO_ERROR)
    {
        Status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
        Status.dwCurrentState = State;
        Status.dwWin32ExitCode = Error;
        Status.dwControlsAccepted =
            State == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
        const bool Pending = State == SERVICE_START_PENDING || State == SERVICE_STOP_PENDING;
        Status.dwCheckPoint = Pending ? Status.dwCheckPoint + 1 : 0;
        Status.dwWaitHint = Pending ? 5000 : 0;
        SetServiceStatus(Scm, &Status);
    }

    DWORD WINAPI ServiceControl(DWORD Control, DWORD, void*, void*)
    {
        std::lock_guard Lock(StatusMutex);
        switch (Control)
        {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            if (Status.dwCurrentState != SERVICE_STOPPED)
            {
                ReportLocked(SERVICE_STOP_PENDING);
                SetEvent(StopEvent);
            }
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE:
            SetServiceStatus(Scm, &Status);
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
        }
    }

    BOOL WINAPI ConsoleControl(DWORD Code)
    {
        switch (Code)
        {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            SetEvent(StopEvent);
            return TRUE;
        default:
            return FALSE;
        }
    }
#endif

    void Run(const std::filesystem::path& Path, std::ostream& Log = std::clog)
    {
        auto Settings = hub::LoadConfig(Path);
        const auto Port = Settings.ListenPort;
        boost::asio::io_context Io(1);
        hub::Server Server(Io, std::move(Settings));
#ifdef _WIN32
        HANDLE Duplicate = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), StopEvent, GetCurrentProcess(), &Duplicate, 0, FALSE,
                DUPLICATE_SAME_ACCESS))
            throw std::runtime_error("cannot initialize Windows stop notification");
        boost::asio::windows::object_handle Stop(Io, Duplicate);
        Stop.async_wait(
            [&](boost::system::error_code Ec)
            {
                if (!Ec)
                    Server.Stop();
            });
#else
        boost::asio::signal_set Stop(Io, SIGTERM, SIGINT);
        Stop.async_wait(
            [&](boost::system::error_code Ec, int)
            {
                if (!Ec)
                    Server.Stop();
            });
#endif
        Server.Start();
#ifdef _WIN32
        if (Scm)
        {
            std::lock_guard Lock(StatusMutex);
            if (Status.dwCurrentState != SERVICE_STOP_PENDING)
                ReportLocked(SERVICE_RUNNING);
        }
#endif
        Log << "lanremote-hub listening on TCP port " << Port << std::endl;
        Io.run();
        Log << "lanremote-hub stopped" << std::endl;
    }

#ifdef _WIN32
    void WINAPI ServiceMain(DWORD Argc, wchar_t** Argv)
    {
        Scm = RegisterServiceCtrlHandlerExW(Argc ? Argv[0] : ServiceName, ServiceControl, nullptr);
        if (!Scm)
            return;
        {
            std::lock_guard Lock(StatusMutex);
            ReportLocked(SERVICE_START_PENDING);
        }
        DWORD Result = NO_ERROR;
        std::ofstream Log(ServiceConfig.parent_path() / L"logs" / L"hub.log", std::ios::app);
        if (!Log)
            Result = ERROR_OPEN_FAILED;
        else
        {
            try
            {
                Run(ServiceConfig, Log);
            }
            catch (const std::exception&)
            {
                Log << "hub configuration or listener failed" << std::endl;
                Result = ERROR_GEN_FAILURE;
            }
        }
        std::lock_guard Lock(StatusMutex);
        ReportLocked(SERVICE_STOPPED, Result);
    }
#endif
} // namespace

#ifdef _WIN32
int wmain(int Count, wchar_t** Args)
{
    if ((Count == 5 || Count == 6) && std::wstring_view(Args[1]) == L"--config" &&
        std::wstring_view(Args[3]) == L"--admin")
    {
        try
        {
            return hub::AccountAdmin(Args[2], std::filesystem::path(Args[4]).string(),
                Count == 6 ? std::filesystem::path(Args[5]).string() : "");
        }
        catch (const std::exception& Ex)
        {
            std::cerr << Ex.what() << '\n';
            return 1;
        }
    }
    const bool Service = Count == 4 && std::wstring_view(Args[1]) == L"--service";
    if ((!Service && Count != 3) || std::wstring_view(Args[Service ? 2 : 1]) != L"--config")
    {
        std::cerr << "usage: lanremote-hub [--service] --config <absolute-path>\n";
        return 2;
    }
    ServiceConfig = Args[Service ? 3 : 2];
    if (!ServiceConfig.is_absolute())
    {
        std::cerr << "--config requires an absolute path\n";
        return 2;
    }
    StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!StopEvent)
        return 1;
    int Result = 0;
    if (Service)
    {
        wchar_t Name[] = L"LanRemoteHub";
        SERVICE_TABLE_ENTRYW Entries[]{{Name, ServiceMain}, {nullptr, nullptr}};
        if (!StartServiceCtrlDispatcherW(Entries))
        {
            std::cerr << "cannot connect to Windows Service Control Manager\n";
            Result = 1;
        }
    }
    else
    {
        if (!SetConsoleCtrlHandler(ConsoleControl, TRUE))
            Result = 1;
        else
        {
            try
            {
                Run(ServiceConfig);
            }
            catch (const std::exception& Ex)
            {
                std::cerr << Ex.what() << '\n';
                Result = 1;
            }
            SetConsoleCtrlHandler(ConsoleControl, FALSE);
        }
    }
    CloseHandle(StopEvent);
    return Result;
}
#else
int main(int Count, char** Args)
{
    if ((Count == 5 || Count == 6) && std::string_view(Args[1]) == "--config" &&
        std::string_view(Args[3]) == "--admin")
    {
        try
        {
            return hub::AccountAdmin(Args[2], Args[4], Count == 6 ? Args[5] : "");
        }
        catch (const std::exception& Error)
        {
            std::cerr << Error.what() << '\n';
            return 1;
        }
    }
    if (Count != 3 || std::string_view(Args[1]) != "--config")
    {
        std::cerr << "usage: lanremote-hub --config <absolute-path>\n";
        return 2;
    }
    try
    {
        Run(Args[2]);
        return 0;
    }
    catch (const std::exception& Error)
    {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
#endif
