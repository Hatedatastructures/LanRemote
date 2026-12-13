#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>

#include <shlobj.h>

#include <array>
#include <memory>

namespace lr::windows
{

    std::filesystem::path ReceiverInstallDirectory()
    {
        PWSTR Raw = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, 0, nullptr, &Raw)))
            return {};
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> Directory(Raw, CoTaskMemFree);
        return std::filesystem::path(Directory.get()) / L"LanRemote";
    }

    bool IsInstalledReceiverDirectory(const std::filesystem::path& Directory)
    {
        const auto Expected = ReceiverInstallDirectory();
        if (Expected.empty() || Directory.empty())
            return false;
        std::error_code Error;
        return std::filesystem::equivalent(Directory, Expected, Error);
    }

    bool IsLocalSystem()
    {
        HANDLE Token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
            return false;
        const std::unique_ptr<void, decltype(&CloseHandle)> Guard(Token, CloseHandle);
        alignas(TOKEN_USER) std::array<BYTE, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> Storage{};
        DWORD Size = 0;
        return GetTokenInformation(Token, TokenUser, Storage.data(), static_cast<DWORD>(Storage.size()),
                   &Size) &&
            IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(Storage.data())->User.Sid, WinLocalSystemSid);
    }

    bool InstalledReceiverAvailable()
    {
        const auto Manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (!Manager)
            return false;
        const auto Service = OpenServiceW(Manager, ReceiverServiceName, SERVICE_QUERY_STATUS);
        CloseServiceHandle(Manager);
        if (!Service)
            return false;
        CloseServiceHandle(Service);
        return true;
    }

    UINT ShowReceiverMessage()
    {
        static const UINT Message = RegisterWindowMessageW(L"LanRemote.ShowInstalledReceiver.1");
        return Message;
    }

    auto TrackReceiverMessage() -> UINT
    {
        static const UINT Message = RegisterWindowMessageW(L"LanRemote.TrackWorkspace.1");
        return Message;
    }

    auto ReceiverVisibilityMessage() -> UINT
    {
        static const UINT Message = RegisterWindowMessageW(L"LanRemote.ReceiverVisibility.1");
        return Message;
    }

    auto InstalledReceiverWindow() -> HWND
    {
        return FindWindowW(WorkspaceWindowClass, ReceiverWindowTitle);
    }

    auto ShowInstalledReceiver(HWND Receiver, HWND Workspace) -> bool
    {
        const auto Show = ShowReceiverMessage();
        if (!Receiver || !Show)
        {
            return false;
        }
        DWORD Process = 0;
        GetWindowThreadProcessId(Receiver, &Process);
        if (Process)
        {
            AllowSetForegroundWindow(Process);
        }
        return PostMessageW(Receiver, Show, reinterpret_cast<WPARAM>(Workspace), 0) != FALSE;
    }

} // namespace lr::windows
