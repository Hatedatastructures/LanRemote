#include <LanRemote/PhoneControl/PhoneControl.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace lr::phone
{
    namespace
    {
        auto Trim(std::string Text)
            -> std::string
        {
            while (!Text.empty() && (Text.back() == '\r' || Text.back() == '\n' || Text.back() == ' '))
            {
                Text.pop_back();
            }
            std::size_t Start = 0;
            while (Start < Text.size() && (Text[Start] == ' ' || Text[Start] == '\t'))
            {
                ++Start;
            }
            return Text.substr(Start);
        }

        auto ReadEnvPath(const wchar_t* Name)
            -> std::filesystem::path
        {
            wchar_t Buf[32768]{};
            const DWORD Len = GetEnvironmentVariableW(Name, Buf, static_cast<DWORD>(std::size(Buf)));
            return (Len > 0 && Len < std::size(Buf)) ? std::filesystem::path(Buf, Buf + Len)
                                                     : std::filesystem::path{};
        }

        auto FindAdbExecutable(const std::filesystem::path& AppDir)
            -> std::filesystem::path
        {
            std::vector<std::filesystem::path> Candidates;
            if (!AppDir.empty())
            {
                Candidates.push_back(AppDir / L"adb.exe");
                Candidates.push_back(AppDir / L"platform-tools" / L"adb.exe");
            }
            if (const auto Sdk = ReadEnvPath(L"ANDROID_HOME"); !Sdk.empty())
            {
                Candidates.push_back(Sdk / L"platform-tools" / L"adb.exe");
            }
            if (const auto SdkRoot = ReadEnvPath(L"ANDROID_SDK_ROOT"); !SdkRoot.empty())
            {
                Candidates.push_back(SdkRoot / L"platform-tools" / L"adb.exe");
            }
            if (const auto LocalApp = ReadEnvPath(L"LOCALAPPDATA"); !LocalApp.empty())
            {
                Candidates.push_back(LocalApp / L"Android" / L"Sdk" / L"platform-tools" / L"adb.exe");
            }
            Candidates.push_back(L"I:\\AndroidTool\\platform-tools\\adb.exe");
            for (const auto& Path : Candidates)
            {
                std::error_code Ec;
                if (std::filesystem::is_regular_file(Path, Ec))
                {
                    return Path;
                }
            }
            wchar_t Found[MAX_PATH]{};
            if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, Found, nullptr) > 0)
            {
                return std::filesystem::path(Found);
            }
            return {};
        }

        auto FindDaemonDex(const std::filesystem::path& AppDir)
            -> std::filesystem::path
        {
            std::vector<std::filesystem::path> Candidates;
            if (!AppDir.empty())
            {
                Candidates.push_back(AppDir / L"phone_host_daemon.dex");
                Candidates.push_back(AppDir / L"data" / L"phone_host_daemon.dex");
                Candidates.push_back(AppDir.parent_path() / L"Packaging" / L"Windows" / L"phone_host_daemon.dex");
                Candidates.push_back(
                    AppDir.parent_path().parent_path() / L"Packaging" / L"Windows" / L"phone_host_daemon.dex");
            }
            Candidates.push_back(L"H:\\RemoteControl\\Packaging\\Windows\\phone_host_daemon.dex");
            for (const auto& Path : Candidates)
            {
                std::error_code Ec;
                if (std::filesystem::is_regular_file(Path, Ec))
                {
                    return Path;
                }
            }
            return {};
        }

        auto RunHiddenProcess(const std::filesystem::path& Exe, const std::wstring& Args,
            DWORD TimeoutMs = 12000)
            -> std::pair<int, std::string>
        {
            SECURITY_ATTRIBUTES Sa{};
            Sa.nLength = sizeof(Sa);
            Sa.bInheritHandle = TRUE;
            HANDLE ReadPipe = nullptr;
            HANDLE WritePipe = nullptr;
            if (!CreatePipe(&ReadPipe, &WritePipe, &Sa, 0))
            {
                return {-1, "CreatePipe failed"};
            }
            SetHandleInformation(ReadPipe, HANDLE_FLAG_INHERIT, 0);

            STARTUPINFOW Si{};
            Si.cb = sizeof(Si);
            Si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
            Si.wShowWindow = SW_HIDE;
            Si.hStdOutput = WritePipe;
            Si.hStdError = WritePipe;

            PROCESS_INFORMATION Pi{};
            std::wstring Cmd = L"\"" + Exe.wstring() + L"\" " + Args;
            const BOOL Started = CreateProcessW(nullptr, Cmd.data(), nullptr, nullptr, TRUE,
                CREATE_NO_WINDOW, nullptr, nullptr, &Si, &Pi);
            CloseHandle(WritePipe);
            if (!Started)
            {
                CloseHandle(ReadPipe);
                return {-1, "CreateProcess failed"};
            }

            std::string Output;
            std::array<char, 1024> Buf{};
            DWORD ReadBytes = 0;
            const DWORD WaitRes = WaitForSingleObject(Pi.hProcess, TimeoutMs);
            if (WaitRes == WAIT_TIMEOUT)
            {
                TerminateProcess(Pi.hProcess, 1);
            }
            while (ReadFile(ReadPipe, Buf.data(), static_cast<DWORD>(Buf.size()), &ReadBytes, nullptr) &&
                ReadBytes > 0)
            {
                Output.append(Buf.data(), ReadBytes);
            }
            DWORD ExitCode = 1;
            GetExitCodeProcess(Pi.hProcess, &ExitCode);
            CloseHandle(Pi.hThread);
            CloseHandle(Pi.hProcess);
            CloseHandle(ReadPipe);
            return {static_cast<int>(ExitCode), Output};
        }

        auto LaunchDetachedDaemon(const std::filesystem::path& Adb, const std::wstring& Serial)
            -> void
        {
            // 分两条 adb shell 执行 pkill 与 setsid，避免单条命令行中 pkill 匹配到后续 setsid 参数而自杀。
            (void)RunHiddenProcess(Adb, L"-s " + Serial + L" shell pkill -f PhoneDaemonMain", 3000);
            Sleep(200);
            const std::wstring StartArgs = L"-s " + Serial +
                L" shell \"setsid sh -c 'CLASSPATH=/data/local/tmp/lanremote-phone-daemon.dex app_process / "
                L"org.lanremote.phonehost.daemon.PhoneDaemonMain 45866' "
                L"</dev/null >/dev/null 2>&1 &\"";
            (void)RunHiddenProcess(Adb, StartArgs, 4000);
        }
    } // namespace

    auto ActivateUsbPhoneHost(const std::filesystem::path& AppDirectory)
        -> AdbActivationResult
    {
        const auto Adb = FindAdbExecutable(AppDirectory);
        if (Adb.empty())
        {
            return {false, {}, "未找到 adb.exe，请安装 Android Platform-Tools 或将 adb.exe 放入程序目录。"};
        }
        const auto Dex = FindDaemonDex(AppDirectory);
        if (Dex.empty())
        {
            return {false, {}, "未找到 phone_host_daemon.dex 真息屏引擎文件。"};
        }

        const auto [DevCode, DevOut] = RunHiddenProcess(Adb, L"devices", 8000);
        if (DevCode != 0)
        {
            return {false, {}, "无法启动 ADB 服务，请检查驱动或 USB 连接。"};
        }

        std::string Serial;
        std::istringstream Lines(DevOut);
        std::string Line;
        while (std::getline(Lines, Line))
        {
            Line = Trim(Line);
            if (Line.empty() || Line.starts_with("List of") || Line.starts_with("*"))
            {
                continue;
            }
            const auto Tab = Line.find('\t');
            if (Tab != std::string::npos && Line.substr(Tab + 1) == "device")
            {
                Serial = Line.substr(0, Tab);
                break;
            }
        }
        if (Serial.empty())
        {
            return {false, {}, "未检测到已授权的 USB 调试手机，请连接数据线并在手机端点击「允许 USB 调试」。"};
        }

        const std::wstring WSerial(Serial.begin(), Serial.end());
        const auto [ModelCode, ModelOut] =
            RunHiddenProcess(Adb, L"-s " + WSerial + L" shell getprop ro.product.model", 4000);
        const std::string Model = (ModelCode == 0 && !Trim(ModelOut).empty()) ? Trim(ModelOut) : Serial;

        // 1) 授予正式版与开发版 WRITE_SECURE_SETTINGS（激活后 App 自己即可自动开关无线调试）
        (void)RunHiddenProcess(Adb,
            L"-s " + WSerial + L" shell pm grant org.lanremote.lanremote android.permission.WRITE_SECURE_SETTINGS",
            4000);
        (void)RunHiddenProcess(Adb,
            L"-s " + WSerial + L" shell pm grant org.lanremote.lanremote.dev android.permission.WRITE_SECURE_SETTINGS",
            4000);
        (void)RunHiddenProcess(Adb,
            L"-s " + WSerial + L" shell settings put global adb_wifi_enabled 1", 4000);

        // 2) 推送 19KB 真息屏守护进程 DEX
        const auto [PushCode, PushOut] = RunHiddenProcess(Adb,
            L"-s " + WSerial + L" push \"" + Dex.wstring() + L"\" /data/local/tmp/lanremote-phone-daemon.dex",
            8000);
        if (PushCode != 0)
        {
            return {false, Model, "推送真息屏引擎失败：" + Trim(PushOut)};
        }

        // 3) 后台拉起常驻真息屏引擎
        LaunchDetachedDaemon(Adb, WSerial);

        return {true, Model,
            "已激活 " + Model + " 真息屏引擎并授予自动无线调试权限，现在可以拔掉数据线，直接在手机开启「允许电脑远控」即可局域网连接！"};
    }
} // namespace lr::phone
