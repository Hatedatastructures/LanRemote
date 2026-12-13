#include "Utils.hpp"

#include <flutter_windows.h>
#include <io.h>
#include <stdio.h>
#include <windows.h>
#include <shellapi.h>

#include <iostream>
#include <cstdio>
#include <stdexcept>

std::filesystem::path ExecutableDirectory()
{
    std::wstring Path(32768, L'\0');
    const auto Size = GetModuleFileNameW(nullptr, Path.data(), static_cast<DWORD>(Path.size()));
    if (!Size || Size >= Path.size())
        throw std::runtime_error("无法定位 LanRemote 安装目录。");
    Path.resize(Size);
    return std::filesystem::path(Path).parent_path();
}

void TraceStartup(const char* Step) noexcept
{
    wchar_t Path[4096];
    const auto Length = GetEnvironmentVariableW(L"LANREMOTE_STARTUP_TRACE", Path, 4096);
    if (!Length || Length >= 4096)
        return;
    const auto File = CreateFileW(Path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE)
        return;
    char Line[160];
    const auto Size = std::snprintf(Line, sizeof(Line), "%llu %s\n",
        static_cast<unsigned long long>(GetTickCount64()), Step);
    if (Size > 0 && static_cast<size_t>(Size) < sizeof(Line))
    {
        DWORD Written = 0;
        WriteFile(File, Line, static_cast<DWORD>(Size), &Written, nullptr);
    }
    CloseHandle(File);
}

void CreateAndAttachConsole()
{
    if (::AllocConsole())
    {
        FILE* Unused;
        if (freopen_s(&Unused, "CONOUT$", "w", stdout))
        {
            _dup2(_fileno(stdout), 1);
        }
        if (freopen_s(&Unused, "CONOUT$", "w", stderr))
        {
            _dup2(_fileno(stdout), 2);
        }
        std::ios::sync_with_stdio();
        FlutterDesktopResyncOutputStreams();
    }
}

std::vector<std::string> GetCommandLineArguments()
{
    // Convert the UTF-16 command line arguments to UTF-8 for the Engine to use.
    int Argc;
    wchar_t** Argv = ::CommandLineToArgvW(::GetCommandLineW(), &Argc);
    if (Argv == nullptr)
    {
        return std::vector<std::string>();
    }

    std::vector<std::string> CommandLineArguments;

    // Skip the first argument as it's the binary name.
    for (int I = 1; I < Argc; I++)
    {
        CommandLineArguments.push_back(Utf8FromUtf16(Argv[I]));
    }

    ::LocalFree(Argv);

    return CommandLineArguments;
}

std::string Utf8FromUtf16(const wchar_t* Utf16String)
{
    if (Utf16String == nullptr)
    {
        return std::string();
    }
    // First, find the length of the string with a safe upper bound (CWE-126).
    // UNICODE_STRING_MAX_CHARS (32767) is the maximum length of a UNICODE_STRING.
    int InputLength = static_cast<int>(wcsnlen(Utf16String, UNICODE_STRING_MAX_CHARS));
    // Now use that bounded length to determine the required buffer size.
    // When an explicit length is passed, WideCharToMultiByte does not include
    // the null terminator in its returned size.
    int TargetLength = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Utf16String, InputLength, nullptr,
        0, nullptr, nullptr);
    std::string Utf8String;
    if (TargetLength == 0 || static_cast<size_t>(TargetLength) > Utf8String.max_size())
    {
        return Utf8String;
    }
    Utf8String.resize(TargetLength);
    int ConvertedLength = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Utf16String, InputLength,
        Utf8String.data(), TargetLength, nullptr, nullptr);
    if (ConvertedLength == 0)
    {
        return std::string();
    }
    return Utf8String;
}
