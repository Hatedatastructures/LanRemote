#pragma once

#include <windows.h>

#include <filesystem>
#include <string_view>

namespace lr::windows
{

    inline constexpr wchar_t ReceiverServiceName[] = L"LanRemoteReceiver";
    inline constexpr wchar_t ReceiverRegistryKey[] = L"SOFTWARE\\LanRemote\\Receiver";
    inline constexpr wchar_t ReceiverOwnerValue[] = L"OwnerSid";
    inline constexpr wchar_t ReceiverProvisionValue[] = L"ProvisionConsoleOwner";
    inline constexpr wchar_t ReceiverWindowTitle[] = L"LanRemote · 被控端管理";
    inline constexpr wchar_t WorkspaceWindowTitle[] = L"LanRemote";
    inline constexpr wchar_t WorkspaceWindowClass[] = L"FLUTTER_RUNNER_WIN32_WINDOW";
    inline constexpr std::wstring_view ReceiverStopPrefix = L"Global\\LanRemote.Receiver.Stop.";
    inline constexpr wchar_t ReceiverNetworkSuffix[] = L".Network";
    inline constexpr wchar_t ReceiverSasSuffix[] = L".Sas";
    inline constexpr std::string_view ReceiverWorkerOption = "--receiver-worker=";

    std::filesystem::path ReceiverInstallDirectory();
    bool IsInstalledReceiverDirectory(const std::filesystem::path& Directory);
    bool IsLocalSystem();
    bool InstalledReceiverAvailable();
    UINT ShowReceiverMessage();
    UINT TrackReceiverMessage();
    UINT ReceiverVisibilityMessage();
    HWND InstalledReceiverWindow();
    bool ShowInstalledReceiver(HWND Receiver, HWND Workspace);

} // namespace lr::windows
