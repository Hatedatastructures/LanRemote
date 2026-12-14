#include <winsock2.h>
#include <ws2tcpip.h>
#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>

#include <aclapi.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <sddl.h>
#include <wtsapi32.h>

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
    namespace Win = lr::windows;
    using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

    SERVICE_STATUS_HANDLE ServiceHandle = nullptr;

    struct Notifications
    {
        Handle Stop{CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle};
        Handle Session{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
        Handle Network{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
    };

    void Report(DWORD State, DWORD Error = NO_ERROR)
    {
        SERVICE_STATUS Status{};
        Status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
        Status.dwCurrentState = State;
        Status.dwWin32ExitCode = Error;
        if (State == SERVICE_RUNNING)
            Status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN |
                SERVICE_ACCEPT_SESSIONCHANGE | SERVICE_ACCEPT_POWEREVENT;
        if (State == SERVICE_STOP_PENDING || State == SERVICE_START_PENDING)
        {
            Status.dwCheckPoint = 1;
            Status.dwWaitHint = 10000;
        }
        SetServiceStatus(ServiceHandle, &Status);
    }

    DWORD WINAPI Control(DWORD Command, DWORD Event, void*, void* Context)
    {
        auto& Signals = *static_cast<Notifications*>(Context);
        switch (Command)
        {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            SetEvent(Signals.Stop.get());
            return NO_ERROR;
        case SERVICE_CONTROL_SESSIONCHANGE:
            SetEvent(Signals.Session.get());
            return NO_ERROR;
        case SERVICE_CONTROL_POWEREVENT:
            if (Event == PBT_APMRESUMEAUTOMATIC)
            {
                SetEvent(Signals.Network.get());
            }
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE:
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
        }
    }

    void CALLBACK InterfaceChanged(void* Context, MIB_IPINTERFACE_ROW*, MIB_NOTIFICATION_TYPE)
    {
        SetEvent(static_cast<Notifications*>(Context)->Network.get());
    }

    void CALLBACK AddressChanged(void* Context, MIB_UNICASTIPADDRESS_ROW*, MIB_NOTIFICATION_TYPE)
    {
        SetEvent(static_cast<Notifications*>(Context)->Network.get());
    }

    auto ConfigureRecovery() -> DWORD
    {
        const std::unique_ptr<SC_HANDLE__, decltype(&CloseServiceHandle)> Manager(
            OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
        if (!Manager)
        {
            return GetLastError();
        }
        const std::unique_ptr<SC_HANDLE__, decltype(&CloseServiceHandle)> Service(
            OpenServiceW(Manager.get(), Win::ReceiverServiceName, SERVICE_CHANGE_CONFIG | SERVICE_START),
            CloseServiceHandle);
        if (!Service)
        {
            return GetLastError();
        }
        std::array<SC_ACTION, 3> Actions{{
            {SC_ACTION_RESTART, 1000}, {SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 15000}}};
        SERVICE_FAILURE_ACTIONSW Policy{86400, nullptr, nullptr, static_cast<DWORD>(Actions.size()),
            Actions.data()};
        SERVICE_FAILURE_ACTIONS_FLAG IncludeNonCrash{TRUE};
        if (!ChangeServiceConfig2W(Service.get(), SERVICE_CONFIG_FAILURE_ACTIONS, &Policy) ||
            !ChangeServiceConfig2W(Service.get(), SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &IncludeNonCrash))
        {
            return GetLastError();
        }
        return ERROR_SUCCESS;
    }

    bool NormalDirectory(const std::filesystem::path& Path)
    {
        const auto Attributes = GetFileAttributesW(Path.c_str());
        return Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(Attributes & FILE_ATTRIBUTE_REPARSE_POINT);
    }

    bool TrustedOwner(PSID Sid)
    {
        return Sid &&
            (IsWellKnownSid(Sid, WinLocalSystemSid) || IsWellKnownSid(Sid, WinBuiltinAdministratorsSid));
    }

    bool ProtectedPath(const std::filesystem::path& Path)
    {
        const auto Attributes = GetFileAttributesW(Path.c_str());
        if (Attributes == INVALID_FILE_ATTRIBUTES || (Attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return false;
        PSID Owner = nullptr;
        PACL Access = nullptr;
        PSECURITY_DESCRIPTOR Raw = nullptr;
        const auto Result = GetNamedSecurityInfoW(Path.c_str(), SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &Owner, nullptr, &Access, nullptr, &Raw);
        const std::unique_ptr<void, decltype(&LocalFree)> Descriptor(Raw, LocalFree);
        if (Result != ERROR_SUCCESS || !TrustedOwner(Owner) || !Access)
            return false;
        constexpr DWORD ModifiesFile = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |
            FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE |
            GENERIC_ALL;
        for (DWORD Index = 0; Index < Access->AceCount; ++Index)
        {
            void* RawAce = nullptr;
            if (!GetAce(Access, Index, &RawAce))
                return false;
            const auto& Header = *static_cast<ACE_HEADER*>(RawAce);
            if (Header.AceFlags & INHERIT_ONLY_ACE)
                continue;
            if (Header.AceType == ACCESS_DENIED_ACE_TYPE)
                continue;
            if (Header.AceType != ACCESS_ALLOWED_ACE_TYPE)
                return false;
            const auto& Ace = *static_cast<ACCESS_ALLOWED_ACE*>(RawAce);
            if ((Ace.Mask & ModifiesFile) && !TrustedOwner(const_cast<DWORD*>(&Ace.SidStart)))
                return false;
        }
        return true;
    }

    bool ProtectedPayload(const std::filesystem::path& Directory)
    {
        if (!ProtectedPath(Directory))
            return false;
        for (auto Entry = std::filesystem::recursive_directory_iterator(Directory);
            Entry != std::filesystem::recursive_directory_iterator(); ++Entry)
        {
            if (!ProtectedPath(Entry->path()))
                return false;
            if (Entry->path() == Directory / L"ReceiverData")
                Entry.disable_recursion_pending();
        }
        return true;
    }

    bool EnableSessionPrivilege()
    {
        HANDLE Raw = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &Raw))
            return false;
        const Handle Token(Raw, CloseHandle);
        TOKEN_PRIVILEGES Privileges{};
        if (!LookupPrivilegeValueW(nullptr, L"SeTcbPrivilege", &Privileges.Privileges[0].Luid))
            return false;
        Privileges.PrivilegeCount = 1;
        Privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        return AdjustTokenPrivileges(Token.get(), FALSE, &Privileges, 0, nullptr, nullptr) &&
            GetLastError() == ERROR_SUCCESS;
    }

    auto ProvisionConsoleOwner(DWORD Session) -> bool
    {
        wchar_t Existing[192]{};
        DWORD Size = sizeof(Existing);
        const auto Read = RegGetValueW(HKEY_LOCAL_MACHINE, Win::ReceiverRegistryKey, Win::ReceiverOwnerValue,
            RRF_RT_REG_SZ, nullptr, Existing, &Size);
        if (Read != ERROR_FILE_NOT_FOUND && Read != ERROR_PATH_NOT_FOUND)
        {
            return true;
        }
        DWORD Provision = 0;
        Size = sizeof(Provision);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, Win::ReceiverRegistryKey, Win::ReceiverProvisionValue, RRF_RT_REG_DWORD,
                nullptr, &Provision, &Size) != ERROR_SUCCESS || Provision != 1)
        {
            return true;
        }
        HANDLE Raw = nullptr;
        if (!Session || Session == DWORD(-1) || !WTSQueryUserToken(Session, &Raw))
        {
            return false;
        }
        const Handle User(Raw, CloseHandle);
        alignas(TOKEN_USER) std::array<BYTE, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> Bytes{};
        if (!GetTokenInformation(User.get(), TokenUser, Bytes.data(), static_cast<DWORD>(Bytes.size()), &Size))
        {
            return false;
        }
        const auto Sid = reinterpret_cast<const TOKEN_USER*>(Bytes.data())->User.Sid;
        PWSTR RawOwner = nullptr;
        if (!ConvertSidToStringSidW(Sid, &RawOwner))
        {
            return false;
        }
        const std::unique_ptr<wchar_t, decltype(&LocalFree)> Owner(RawOwner, LocalFree);
        Size = static_cast<DWORD>((wcslen(Owner.get()) + 1) * sizeof(wchar_t));
        return RegSetKeyValueW(HKEY_LOCAL_MACHINE, Win::ReceiverRegistryKey, Win::ReceiverOwnerValue,
            REG_SZ, Owner.get(), Size) == ERROR_SUCCESS;
    }

    void EnableTokenPrivilege(HANDLE Token, const wchar_t* PrivilegeName) noexcept
    {
        TOKEN_PRIVILEGES Privileges{};
        if (!LookupPrivilegeValueW(nullptr, PrivilegeName, &Privileges.Privileges[0].Luid))
            return;
        Privileges.PrivilegeCount = 1;
        Privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(Token, FALSE, &Privileges, 0, nullptr, nullptr);
    }

    Handle DesktopToken(DWORD Session)
    {
        HANDLE Raw = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &Raw))
            return Handle(nullptr, CloseHandle);
        const Handle Current(Raw, CloseHandle);
        EnableTokenPrivilege(Current.get(), L"SeTcbPrivilege");
        EnableTokenPrivilege(Current.get(), L"SeAssignPrimaryTokenPrivilege");
        EnableTokenPrivilege(Current.get(), L"SeIncreaseQuotaPrivilege");
        EnableTokenPrivilege(Current.get(), L"SeDebugPrivilege");
        if (!DuplicateTokenEx(Current.get(), MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary,
                &Raw))
            return Handle(nullptr, CloseHandle);
        Handle Token(Raw, CloseHandle);
        if (!SetTokenInformation(Token.get(), TokenSessionId, &Session, sizeof(Session)))
            return Handle(nullptr, CloseHandle);
        // 保留完整 LocalSystem 会话令牌并授予 UIAccess，确保接收代理可无阻塞切入 Winlogon 安全桌面
        // 并直接操控 UAC 弹窗、锁屏与管理员窗口（避免 CreateRestrictedToken 剥离特权导致点不动 UAC）。
        DWORD UiAccess = 1;
        SetTokenInformation(Token.get(), TokenUIAccess, &UiAccess, sizeof(UiAccess));
        return Token;
    }

    auto InvokeSas(HANDLE AgentProcess, DWORD ConsoleSession) -> void
    {
        if (ConsoleSession != WTSGetActiveConsoleSessionId())
        {
            return;
        }
        using Send = void (WINAPI*)(BOOL);
        const auto Library = LoadLibraryExW(L"sas.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> Module(Library, FreeLibrary);
        if (!Module)
        {
            return;
        }
        const auto Function = reinterpret_cast<Send>(GetProcAddress(Module.get(), "SendSAS"));
        HANDLE Raw = nullptr;
        if (!Function || !OpenProcessToken(AgentProcess, TOKEN_QUERY | TOKEN_DUPLICATE, &Raw))
        {
            return;
        }
        const Handle Primary(Raw, CloseHandle);
        DWORD Size = 0, Session = 0;
        if (!GetTokenInformation(Primary.get(), TokenSessionId, &Session, sizeof(Session), &Size) ||
            Session != ConsoleSession || !DuplicateTokenEx(Primary.get(), TOKEN_QUERY | TOKEN_IMPERSONATE,
                nullptr, SecurityImpersonation, TokenImpersonation, &Raw))
        {
            return;
        }
        const Handle Token(Raw, CloseHandle);
        if (ImpersonateLoggedOnUser(Token.get()))
        {
            Function(FALSE);
            if (!RevertToSelf())
            {
                std::terminate();
            }
        }
    }

    std::vector<wchar_t> ReceiverEnvironment(const std::filesystem::path& Profile)
    {
        wchar_t System[MAX_PATH]{};
        const auto Size = GetWindowsDirectoryW(System, MAX_PATH);
        if (!Size || Size >= MAX_PATH)
            throw std::runtime_error("Windows directory unavailable");
        const std::filesystem::path Windows(System);
        const auto Temp = Profile / L"Temp";
        if (!CreateDirectoryW(Temp.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
            throw std::runtime_error("receiver temporary directory unavailable");
        if (!NormalDirectory(Temp))
            throw std::runtime_error("invalid receiver temporary directory");
        const auto ProgramFiles = Win::ReceiverInstallDirectory().parent_path();
        std::vector<std::wstring> Entries{L"APPDATA=" + Profile.native(), L"LOCALAPPDATA=" + Profile.native(),
            L"PATH=" + (Windows / L"System32").native(), L"ProgramFiles=" + ProgramFiles.native(),
            L"SystemDrive=" + Windows.root_name().native(), L"SystemRoot=" + Windows.native(),
            L"TEMP=" + Temp.native(), L"TMP=" + Temp.native(), L"USERPROFILE=" + Profile.native(),
            L"windir=" + Windows.native()};
        std::ranges::sort(Entries,
            [](const auto& Left, const auto& Right) { return _wcsicmp(Left.c_str(), Right.c_str()) < 0; });
        std::vector<wchar_t> Block;
        for (const auto& Entry : Entries)
            Block.insert(Block.end(), Entry.c_str(), Entry.c_str() + Entry.size() + 1);
        Block.push_back(L'\0');
        return Block;
    }

    struct Receiver
    {
        Handle Process{nullptr, CloseHandle}, Stop{nullptr, CloseHandle}, Job{nullptr, CloseHandle};
        Handle NetworkChanged{nullptr, CloseHandle};
        Handle Sas{nullptr, CloseHandle};

        void Close()
        {
            if (!Process)
                return;
            SetEvent(Stop.get());
            if (WaitForSingleObject(Process.get(), 6500) != WAIT_OBJECT_0)
            {
                Job.reset();
                WaitForSingleObject(Process.get(), 1000);
            }
            Process.reset();
            Stop.reset();
            Job.reset();
            NetworkChanged.reset();
            Sas.reset();
        }

        bool Start(const std::filesystem::path& Directory, DWORD Session)
        {
            const auto Profile = Directory / L"ReceiverData";
            if (!NormalDirectory(Profile) || !ProtectedPath(Profile) || !ProtectedPayload(Directory))
                return false;
            const auto App = Directory / L"LanRemoteReceiverAgent.exe";
            const auto Attributes = GetFileAttributesW(App.c_str());
            if (Attributes == INVALID_FILE_ATTRIBUTES ||
                (Attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
                return false;
            const auto Token = DesktopToken(Session);
            if (!Token)
                return false;
            GUID Id{};
            wchar_t IdText[40]{};
            if (FAILED(CoCreateGuid(&Id)) ||
                !StringFromGUID2(Id, IdText, static_cast<int>(std::size(IdText))))
                return false;
            const auto EventName = std::wstring(Win::ReceiverStopPrefix) + IdText;
            PSECURITY_DESCRIPTOR Raw = nullptr;
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)",
                    SDDL_REVISION_1, &Raw, nullptr))
                return false;
            const std::unique_ptr<void, decltype(&LocalFree)> Security(Raw, LocalFree);
            SECURITY_ATTRIBUTES SecurityAttributes{sizeof(SecurityAttributes), Raw, FALSE};
            Handle Event(CreateEventW(&SecurityAttributes, TRUE, FALSE, EventName.c_str()), CloseHandle);
            if (!Event || GetLastError() == ERROR_ALREADY_EXISTS)
                return false;
            const auto ChangedName = EventName + Win::ReceiverNetworkSuffix;
            Handle Changed(CreateEventW(&SecurityAttributes, FALSE, FALSE, ChangedName.c_str()), CloseHandle);
            if (!Changed || GetLastError() == ERROR_ALREADY_EXISTS)
            {
                return false;
            }
            const auto SasName = EventName + Win::ReceiverSasSuffix;
            Handle SasEvent(CreateEventW(&SecurityAttributes, FALSE, FALSE, SasName.c_str()), CloseHandle);
            if (!SasEvent || GetLastError() == ERROR_ALREADY_EXISTS)
            {
                return false;
            }
            Handle NewJob(CreateJobObjectW(nullptr, nullptr), CloseHandle);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
            Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!NewJob ||
                !SetInformationJobObject(NewJob.get(), JobObjectExtendedLimitInformation, &Limits,
                    sizeof(Limits)))
                return false;
            auto Environment = ReceiverEnvironment(Profile);
            std::wstring Command = L"\"" + App.native() + L"\" --receiver-agent=" + EventName;
            wchar_t Desktop[] = L"winsta0\\default";
            STARTUPINFOW Startup{};
            Startup.cb = sizeof(Startup);
            Startup.lpDesktop = Desktop;
            PROCESS_INFORMATION Child{};
            if (!CreateProcessAsUserW(Token.get(), App.c_str(), Command.data(), nullptr, nullptr, FALSE,
                    CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | CREATE_NO_WINDOW, Environment.data(),
                    Directory.c_str(),
                    &Startup, &Child))
                return false;
            Handle NewProcess(Child.hProcess, CloseHandle), Thread(Child.hThread, CloseHandle);
            if (!AssignProcessToJobObject(NewJob.get(), NewProcess.get()) ||
                ResumeThread(Thread.get()) == DWORD(-1))
            {
                TerminateProcess(NewProcess.get(), ERROR_SERVICE_REQUEST_TIMEOUT);
                return false;
            }
            Process = std::move(NewProcess);
            Stop = std::move(Event);
            Job = std::move(NewJob);
            NetworkChanged = std::move(Changed);
            Sas = std::move(SasEvent);
            return true;
        }
    };

    void WINAPI ServiceMain(DWORD, PWSTR*)
    {
        Notifications Signals;
        ServiceHandle = RegisterServiceCtrlHandlerExW(Win::ReceiverServiceName, Control, &Signals);
        if (!ServiceHandle)
            return;
        Report(SERVICE_START_PENDING);
        const auto Directory = Win::ReceiverInstallDirectory();
        if (!Signals.Stop || !Signals.Session || !Signals.Network || Directory.empty() ||
            !Win::IsLocalSystem() || !EnableSessionPrivilege())
        {
            Report(SERVICE_STOPPED, ERROR_SERVICE_NOT_ACTIVE);
            return;
        }
        const auto RecoveryError = ConfigureRecovery();
        if (RecoveryError != ERROR_SUCCESS)
        {
            OutputDebugStringW(L"LanRemote Receiver could not update its SCM recovery policy.");
        }
        HANDLE InterfaceRegistration = nullptr;
        HANDLE AddressRegistration = nullptr;
        NotifyIpInterfaceChange(AF_UNSPEC, InterfaceChanged, &Signals, FALSE, &InterfaceRegistration);
        NotifyUnicastIpAddressChange(AF_INET, AddressChanged, &Signals, FALSE, &AddressRegistration);
        std::array<HANDLE, 4> Events{Signals.Stop.get(), Signals.Session.get(), Signals.Network.get(), nullptr};
        Report(SERVICE_RUNNING);
        Receiver Child;
        DWORD Current = DWORD(-1);
        bool OwnerProvisioned = false;
        DWORD Wake = WAIT_TIMEOUT;
        while (Wake != WAIT_OBJECT_0 && Wake != WAIT_FAILED)
        {
            const auto Session = WTSGetActiveConsoleSessionId();
            if (!OwnerProvisioned)
            {
                OwnerProvisioned = ProvisionConsoleOwner(Session);
            }
            if (Wake == WAIT_OBJECT_0 + 3 && Child.Process && Session == Current &&
                WaitForSingleObject(Child.Process.get(), 0) == WAIT_TIMEOUT)
            {
                InvokeSas(Child.Process.get(), Current);
            }
            if (Session != Current ||
                (Child.Process && WaitForSingleObject(Child.Process.get(), 0) == WAIT_OBJECT_0))
            {
                Child.Close();
                Current = Session;
            }
            if (Session && Session != DWORD(-1) && !Child.Process)
            {
                try
                {
                    Child.Start(Directory, Session);
                }
                catch (const std::exception&)
                {
                }
            }
            if (Wake == WAIT_OBJECT_0 + 2 && Child.NetworkChanged)
            {
                SetEvent(Child.NetworkChanged.get());
            }
            Events.back() = Child.Sas.get();
            Wake = WaitForMultipleObjects(Child.Sas ? 4 : 3, Events.data(), FALSE, 2000);
        }
        const auto StopError = Wake == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
        Report(SERVICE_STOP_PENDING);
        if (InterfaceRegistration)
        {
            CancelMibChangeNotify2(InterfaceRegistration);
        }
        if (AddressRegistration)
        {
            CancelMibChangeNotify2(AddressRegistration);
        }
        Child.Close();
        Report(SERVICE_STOPPED, StopError);
    }
} // namespace

int wmain()
{
    const SERVICE_TABLE_ENTRYW Table[]{{const_cast<PWSTR>(Win::ReceiverServiceName), ServiceMain},
        {nullptr, nullptr}};
    if (StartServiceCtrlDispatcherW(Table))
        return 0;
    return static_cast<int>(GetLastError());
}
