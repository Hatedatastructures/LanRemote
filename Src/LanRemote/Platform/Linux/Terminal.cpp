#include <LanRemote/Terminal/Terminal.hpp>
#include <LanRemote/Terminal/Detail/OutputHistory.hpp>

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <limits>
#include <mutex>
#include <poll.h>
#include <pty.h>
#include <pwd.h>
#include <system_error>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace lr::terminal
{
    namespace
    {
        auto Check(int Result, const char* Operation) -> int
        {
            if (Result < 0)
            {
                throw std::system_error(errno, std::generic_category(), Operation);
            }
            return Result;
        }

        auto Grid(unsigned Columns, unsigned Rows) -> winsize
        {
            if (!Columns || Columns > 600 || !Rows || Rows > 300)
            {
                throw std::invalid_argument("invalid terminal size");
            }
            winsize Size{};
            Size.ws_col = static_cast<unsigned short>(Columns);
            Size.ws_row = static_cast<unsigned short>(Rows);
            return Size;
        }

        struct UserShell
        {
            std::string Program;
            std::vector<std::string> Environment;
            std::vector<char*> Pointers;
            std::filesystem::path Directory;

            explicit UserShell(const std::filesystem::path& Start)
            {
                std::array<char, 16384> Storage{};
                passwd User{};
                passwd* Result = nullptr;
                if (getpwuid_r(getuid(), &User, Storage.data(), Storage.size(), &Result) || !Result)
                {
                    throw std::runtime_error("login user unavailable");
                }
                const std::string LoginShell = User.pw_shell ? User.pw_shell : "";
                if ((LoginShell == "/bin/zsh" || LoginShell == "/usr/bin/zsh") &&
                    access(LoginShell.c_str(), X_OK) == 0)
                {
                    Program = LoginShell;
                }
                else
                {
                    Program = access("/bin/bash", X_OK) == 0 ? "/bin/bash" : "/bin/sh";
                }
                Directory = Start.empty() ? std::filesystem::path(User.pw_dir) : Start;
                if (!Directory.is_absolute() || !std::filesystem::is_directory(Directory))
                {
                    throw std::invalid_argument("project directory unavailable");
                }
                const auto* Path = std::getenv("PATH");
                const auto* Language = std::getenv("LANG");
                Environment = {std::string("HOME=") + User.pw_dir, std::string("USER=") + User.pw_name,
                    std::string("LOGNAME=") + User.pw_name, "SHELL=" + Program, "TERM=xterm-256color",
                    "COLORTERM=truecolor", "HISTFILE=/dev/null", std::string("PATH=") + (Path ? Path : "/usr/bin:/bin"),
                    std::string("LANG=") + (Language ? Language : "C.UTF-8")};
                for (auto& Value : Environment)
                {
                    Pointers.push_back(Value.data());
                }
                Pointers.push_back(nullptr);
            }
        };
    }

    struct Terminal::State
    {
        int Master = -1;
        int Wake = -1;
        pid_t Child = -1;
        std::string ShellName;
        std::thread Worker;
        std::atomic_bool Stopping{false}, Eof{false};
        std::mutex InputMutex;
        Bytes Queued;
        std::size_t Consumed = 0;
        OutputHistory History;

        auto Notify() -> void
        {
            const std::uint64_t One = 1;
            if (Wake >= 0)
            {
                const auto Ignored = write(Wake, &One, sizeof(One));
                static_cast<void>(Ignored);
            }
        }

        ~State()
        {
            Stopping = true;
            Notify();
            if (Worker.joinable())
            {
                Worker.join();
            }
            if (Child > 0)
            {
                const auto Foreground = tcgetpgrp(Master);
                if (Foreground > 0 && getsid(Foreground) == Child)
                {
                    kill(-Foreground, SIGHUP);
                    kill(-Foreground, SIGKILL);
                }
                kill(-Child, SIGKILL);
                kill(Child, SIGKILL);
                while (waitpid(Child, nullptr, 0) == -1 && errno == EINTR) {}
            }
            if (Master >= 0) close(Master);
            if (Wake >= 0) close(Wake);
        }

        auto Start(unsigned Columns, unsigned Rows, const std::filesystem::path& Directory) -> void
        {
            auto Size = Grid(Columns, Rows);
            UserShell Shell(Directory);
            ShellName = std::filesystem::path(Shell.Program).filename().string();
            const auto Parent = getpid();
            char* BashArgs[]{Shell.Program.data(), const_cast<char*>("--noprofile"), const_cast<char*>("--norc"),
                const_cast<char*>("-i"), nullptr};
            char* ZshArgs[]{Shell.Program.data(), const_cast<char*>("--no-rcs"), const_cast<char*>("-i"), nullptr};
            char* ShArgs[]{Shell.Program.data(), const_cast<char*>("-i"), nullptr};
            auto** Args = Shell.Program == "/bin/bash"
                ? BashArgs
                : (ShellName == "zsh" ? ZshArgs : ShArgs);
            const auto* Program = Shell.Program.c_str();
            const auto* Cwd = Shell.Directory.c_str();
            auto** Env = Shell.Pointers.data();
            const auto MaxFd = sysconf(_SC_OPEN_MAX);
            Wake = Check(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), "create PTY wake event");
            Child = Check(forkpty(&Master, nullptr, nullptr, &Size), "create user PTY");
            if (!Child)
            {
                if (prctl(PR_SET_PDEATHSIG, SIGHUP) || getppid() != Parent ||
                    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || chdir(Cwd))
                {
                    _exit(126);
                }
                if (syscall(SYS_close_range, 3u, std::numeric_limits<unsigned>::max(), 0u) < 0)
                {
                    for (int Fd = 3; Fd < MaxFd; ++Fd) close(Fd);
                }
                execve(Program, Args, Env);
                _exit(127);
            }
            Check(fcntl(Master, F_SETFD, FD_CLOEXEC), "protect PTY descriptor");
            Check(fcntl(Master, F_SETFL, O_NONBLOCK), "set PTY nonblocking");
            Worker = std::thread([this] { Transfer(); });
        }

        auto Transfer() -> void
        {
            std::array<std::uint8_t, 8192> Data{};
            while (!Stopping)
            {
                pollfd Polls[]{{Master, POLLIN, 0}, {Wake, POLLIN, 0}};
                {
                    std::lock_guard Lock(InputMutex);
                    if (!Queued.empty()) Polls[0].events |= POLLOUT;
                }
                const auto Poll = poll(Polls, 2, -1);
                if (Poll < 0 && errno == EINTR) continue;
                if (Poll < 0 || Stopping) break;
                if (Polls[1].revents & POLLIN)
                {
                    std::uint64_t Count;
                    const auto Ignored = read(Wake, &Count, sizeof(Count));
                    static_cast<void>(Ignored);
                }
                if (Polls[0].revents & (POLLIN | POLLHUP | POLLERR))
                {
                    const auto Size = read(Master, Data.data(), Data.size());
                    if (Size > 0)
                    {
                        History.Append(std::span(Data).first(static_cast<std::size_t>(Size)));
                    }
                    else if (!Size || (errno != EAGAIN && errno != EINTR)) break;
                }
                if (Polls[0].revents & POLLOUT)
                {
                    std::lock_guard Lock(InputMutex);
                    const auto Size = write(Master, Queued.data() + Consumed, Queued.size() - Consumed);
                    if (Size > 0)
                    {
                        Consumed += static_cast<std::size_t>(Size);
                        if (Consumed == Queued.size())
                        {
                            Queued.clear();
                            Consumed = 0;
                        }
                    }
                    else if (Size < 0 && errno != EAGAIN && errno != EINTR) break;
                }
            }
            Eof = true;
        }
    };

    auto Terminal::Available() -> bool
    {
        return getuid() != 0 && geteuid() == getuid() && getegid() == getgid();
    }

    Terminal::Terminal(unsigned Columns, unsigned Rows, const std::filesystem::path& Directory)
        : State_(std::make_unique<State>())
    {
        if (!Available()) throw std::runtime_error("non-root login user required");
        State_->Start(Columns, Rows, Directory);
    }

    Terminal::~Terminal() = default;

    auto Terminal::Input(std::span<const std::uint8_t> Data) -> void
    {
        std::lock_guard Lock(State_->InputMutex);
        auto& Queue = State_->Queued;
        const auto Pending = Queue.size() - State_->Consumed;
        if (State_->Eof || Data.size() > 65536 - Pending)
        {
            throw std::runtime_error("terminal input unavailable");
        }
        if (!Data.empty())
        {
            // 只在新数据需要复用已消费的前缀时压实，不在每次 PTY 短写时移动整个尾部。
            if (State_->Consumed && Queue.size() + Data.size() > Queue.capacity())
            {
                Queue.erase(Queue.begin(), Queue.begin() + State_->Consumed);
                State_->Consumed = 0;
            }
            Queue.insert(Queue.end(), Data.begin(), Data.end());
            if (!Pending) State_->Notify();
        }
    }

    auto Terminal::Resize(unsigned Columns, unsigned Rows) -> void
    {
        auto Size = Grid(Columns, Rows);
        Check(ioctl(State_->Master, TIOCSWINSZ, &Size), "resize PTY");
    }

    auto Terminal::Read(std::uint64_t Offset, std::uint8_t Prefix) const -> TerminalOutput
    {
        return State_->History.Read(Offset, State_->Eof, Prefix);
    }

    auto Terminal::ProcessId() const -> std::uint32_t { return static_cast<std::uint32_t>(State_->Child); }
    auto Terminal::Name() const -> std::string { return State_->ShellName; }
    auto Terminal::OutputSize() const -> std::uint64_t { return State_->History.Size(); }
}
