#include <LanRemote/Terminal/Terminal.hpp>
#include <LanRemote/Terminal/Detail/OutputHistory.hpp>

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace lr::terminal
{
    namespace
    {
        constexpr std::size_t InputLimit = 64 * 1024;

        class Handle
        {
        public:
            Handle() = default;
            ~Handle() { Reset(); }
            Handle(const Handle&) = delete;
            auto operator=(const Handle&) -> Handle& = delete;
            HANDLE Value = nullptr;

            auto Reset() -> void
            {
                if (Value)
                {
                    CloseHandle(Value);
                    Value = nullptr;
                }
            }
        };

        auto Check(BOOL Success, const char* Operation) -> void
        {
            if (!Success)
            {
                throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), Operation);
            }
        }

        auto Grid(unsigned Columns, unsigned Rows) -> COORD
        {
            if (!Columns || Columns > 600 || !Rows || Rows > 300)
            {
                throw std::invalid_argument("invalid terminal size");
            }
            return {static_cast<SHORT>(Columns), static_cast<SHORT>(Rows)};
        }

        auto ShellPath() -> std::filesystem::path
        {
            PWSTR Root = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &Root)))
            {
                const std::filesystem::path Directory(Root);
                CoTaskMemFree(Root);
                const auto Pwsh = Directory / L"PowerShell" / L"7" / L"pwsh.exe";
                if (std::filesystem::is_regular_file(Pwsh))
                {
                    return Pwsh;
                }
            }
            std::array<wchar_t, MAX_PATH> System{};
            const auto Length = GetSystemDirectoryW(System.data(), static_cast<UINT>(System.size()));
            Check(Length && Length < System.size(), "GetSystemDirectory");
            return std::filesystem::path(System.data()) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
        }

        class Attributes
        {
        public:
            Attributes(HPCON Console, HANDLE& Job)
            {
                SIZE_T Size = 0;
                InitializeProcThreadAttributeList(nullptr, 2, 0, &Size);
                Buffer_.resize(Size);
                List = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(Buffer_.data());
                Check(InitializeProcThreadAttributeList(List, 2, 0, &Size), "initialize process attributes");
                if (!UpdateProcThreadAttribute(List, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, Console,
                        sizeof(Console), nullptr, nullptr) ||
                    !UpdateProcThreadAttribute(List, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &Job,
                        sizeof(Job), nullptr, nullptr))
                {
                    const auto Error = GetLastError();
                    DeleteProcThreadAttributeList(List);
                    throw std::system_error(static_cast<int>(Error), std::system_category(), "set pseudoconsole");
                }
            }
            ~Attributes() { DeleteProcThreadAttributeList(List); }
            LPPROC_THREAD_ATTRIBUTE_LIST List = nullptr;

        private:
            Bytes Buffer_;
        };
    }

    struct Terminal::State
    {
        HPCON Console = nullptr;
        Handle Process, Job, InputPipe, OutputPipe;
        DWORD Id = 0;
        std::string ShellName;
        std::mutex Mutex;
        std::condition_variable Changed;
        std::thread Reader, Writer, Watcher;
        std::mutex ConsoleMutex;
        std::deque<Bytes> Pending;
        OutputHistory History;
        std::size_t Queued = 0;
        bool Stopping = false;
        bool Eof = false;

        ~State()
        {
            {
                std::lock_guard Lock(Mutex);
                Stopping = true;
                Pending.clear();
            }
            Changed.notify_all();
            if (Job.Value)
            {
                TerminateJobObject(Job.Value, 1);
            }
            if (Watcher.joinable()) Watcher.join();
            else CloseConsole();
            if (Writer.joinable())
            {
                Writer.join();
            }
            if (Reader.joinable())
            {
                Reader.join();
            }
        }

        auto CloseConsole() -> void
        {
            std::lock_guard Lock(ConsoleMutex);
            if (Console)
            {
                ClosePseudoConsole(Console);
                Console = nullptr;
            }
        }

        auto Start(COORD Size, const std::filesystem::path& Directory) -> void
        {
            Handle InputRead, OutputWrite;
            Check(CreatePipe(&InputRead.Value, &InputPipe.Value, nullptr, 0), "create terminal input");
            Check(CreatePipe(&OutputPipe.Value, &OutputWrite.Value, nullptr, 0), "create terminal output");
            if (FAILED(CreatePseudoConsole(Size, InputRead.Value, OutputWrite.Value, 0, &Console)))
            {
                throw std::runtime_error("could not create pseudoconsole");
            }
            Reader = std::thread([this] { Drain(); });
            Job.Value = CreateJobObjectW(nullptr, nullptr);
            Check(Job.Value != nullptr, "create terminal job");
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
            Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            Check(SetInformationJobObject(Job.Value, JobObjectExtendedLimitInformation, &Limits,
                sizeof(Limits)), "configure terminal job");
            Attributes ProcessAttributes(Console, Job.Value);
            STARTUPINFOEXW Startup{};
            Startup.StartupInfo.cb = sizeof(Startup);
            // Allow the new console to supply its own standard handles even when the owner has redirected I/O.
            Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            Startup.lpAttributeList = ProcessAttributes.List;
            PROCESS_INFORMATION Created{};
            const auto Shell = ShellPath();
            ShellName = Shell.filename() == L"pwsh.exe" ? "PowerShell" : "Windows PowerShell";
            if (Shell.filename() == L"pwsh.exe")
            {
                DWORD Ignored = 0;
                const auto VersionSize = GetFileVersionInfoSizeW(Shell.c_str(), &Ignored);
                Bytes Version(VersionSize);
                VS_FIXEDFILEINFO* Info = nullptr;
                UINT Length = 0;
                if (VersionSize && GetFileVersionInfoW(Shell.c_str(), 0, VersionSize, Version.data()) &&
                    VerQueryValueW(Version.data(), L"\\", reinterpret_cast<void**>(&Info), &Length) &&
                    Length >= sizeof(*Info) && Info->dwSignature == 0xfeef04bd)
                {
                    ShellName += " " + std::to_string(HIWORD(Info->dwProductVersionMS)) + "." +
                        std::to_string(LOWORD(Info->dwProductVersionMS)) + "." +
                        std::to_string(HIWORD(Info->dwProductVersionLS));
                }
            }
            auto Command = L"\"" + Shell.wstring() + L"\" -NoLogo -NoProfile -NoExit -Command "
                L"\"Set-PSReadLineOption -HistorySavePath ([IO.Path]::Combine([IO.Path]::GetTempPath(), "
                L"('LanRemote-' + $PID + '.history'))) -HistorySaveStyle SaveNothing\"";
            Check(CreateProcessW(Shell.c_str(), Command.data(), nullptr, nullptr, FALSE,
                EXTENDED_STARTUPINFO_PRESENT, nullptr, Directory.empty() ? nullptr : Directory.c_str(),
                &Startup.StartupInfo, &Created), "start user PowerShell");
            Process.Value = Created.hProcess;
            InputRead.Reset();
            OutputWrite.Reset();
            Handle MainThread;
            MainThread.Value = Created.hThread;
            Id = Created.dwProcessId;
            Writer = std::thread([this] { Feed(); });
            Watcher = std::thread([this]
                {
                    WaitForSingleObject(Process.Value, INFINITE);
                    CloseConsole();
                });
        }

        auto Drain() -> void
        {
            std::array<std::uint8_t, 8192> Buffer;
            DWORD Count = 0;
            while (ReadFile(OutputPipe.Value, Buffer.data(), static_cast<DWORD>(Buffer.size()), &Count, nullptr) && Count)
            {
                History.Append(std::span(Buffer).first(Count));
            }
            std::lock_guard Lock(Mutex);
            Eof = true;
        }

        auto Feed() -> void
        {
            for (;;)
            {
                Bytes Batch;
                {
                    std::unique_lock Lock(Mutex);
                    Changed.wait(Lock, [this] { return Stopping || !Pending.empty(); });
                    if (Stopping)
                    {
                        return;
                    }
                    Batch = std::move(Pending.front());
                    Pending.pop_front();
                    Queued -= Batch.size();
                }
                DWORD Written = 0;
                if (!WriteFile(InputPipe.Value, Batch.data(), static_cast<DWORD>(Batch.size()), &Written,
                        nullptr) || Written != Batch.size())
                {
                    std::lock_guard Lock(Mutex);
                    Stopping = true;
                    return;
                }
            }
        }
    };

    auto Terminal::Available() -> bool
    {
        DWORD Session = 0, Size = 0;
        Handle Token;
        TOKEN_ELEVATION Elevation{};
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &Session) || !Session ||
            Session != WTSGetActiveConsoleSessionId() ||
            !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token.Value) ||
            !GetTokenInformation(Token.Value, TokenElevation, &Elevation, sizeof(Elevation), &Size) ||
            Elevation.TokenIsElevated)
        {
            return false;
        }
        alignas(TOKEN_USER) std::array<std::uint8_t, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> User{};
        if (!GetTokenInformation(Token.Value, TokenUser, User.data(), static_cast<DWORD>(User.size()), &Size))
        {
            return false;
        }
        const auto Sid = reinterpret_cast<const TOKEN_USER*>(User.data())->User.Sid;
        return !IsWellKnownSid(Sid, WinLocalSystemSid) && !IsWellKnownSid(Sid, WinLocalServiceSid) &&
            !IsWellKnownSid(Sid, WinNetworkServiceSid);
    }

    Terminal::Terminal(unsigned Columns, unsigned Rows, const std::filesystem::path& Directory)
        : State_(std::make_unique<State>())
    {
        if (!Available())
        {
            throw std::runtime_error("interactive non-elevated user required");
        }
        State_->Start(Grid(Columns, Rows), Directory);
    }

    Terminal::~Terminal() = default;

    auto Terminal::Input(std::span<const std::uint8_t> Data) -> void
    {
        std::lock_guard Lock(State_->Mutex);
        if (State_->Stopping || State_->Eof || Data.size() > InputLimit - State_->Queued)
        {
            throw std::runtime_error("terminal input unavailable");
        }
        if (!Data.empty())
        {
            State_->Pending.emplace_back(Data.begin(), Data.end());
            State_->Queued += Data.size();
            State_->Changed.notify_one();
        }
    }

    auto Terminal::Resize(unsigned Columns, unsigned Rows) -> void
    {
        std::lock_guard Lock(State_->ConsoleMutex);
        if (!State_->Console || FAILED(ResizePseudoConsole(State_->Console, Grid(Columns, Rows))))
        {
            throw std::runtime_error("terminal resize failed");
        }
    }

    auto Terminal::Read(std::uint64_t Offset, std::uint8_t Prefix) const -> TerminalOutput
    {
        std::lock_guard Lock(State_->Mutex);
        return State_->History.Read(Offset, State_->Eof, Prefix);
    }

    auto Terminal::ProcessId() const -> std::uint32_t
    {
        return State_->Id;
    }

    auto Terminal::OutputSize() const -> std::uint64_t
    {
        return State_->History.Size();
    }

    auto Terminal::Name() const -> std::string { return State_->ShellName; }
}
