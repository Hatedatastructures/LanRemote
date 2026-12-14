#include <LanRemote/PhoneControl/PhoneControl.hpp>
#include "PhoneWire.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace lr::phone
{
    namespace
    {
        auto Trim(std::string Text)
            -> std::string
        {
            while (!Text.empty() && (Text.back() == '\r' || Text.back() == '\n' || Text.back() == ' ' ||
                Text.back() == '\t'))
            {
                Text.pop_back();
            }
            std::size_t Start = 0;
            while (Start < Text.size() && (Text[Start] == ' ' || Text[Start] == '\t' ||
                Text[Start] == '\r' || Text[Start] == '\n'))
            {
                ++Start;
            }
            return Text.substr(Start);
        }

        auto LowerAscii(std::string_view Text)
            -> std::string
        {
            std::string Out;
            Out.reserve(Text.size());
            for (unsigned char Ch : Text)
            {
                Out.push_back(static_cast<char>(std::tolower(Ch)));
            }
            return Out;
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

        auto DrainPipeAvailable(HANDLE ReadPipe, std::string& Output)
            -> void
        {
            std::array<char, 1024> Buf{};
            while (true)
            {
                DWORD Available = 0;
                if (!PeekNamedPipe(ReadPipe, nullptr, 0, nullptr, &Available, nullptr) || Available == 0)
                {
                    break;
                }
                DWORD ReadBytes = 0;
                const DWORD ToRead = (std::min)(Available, static_cast<DWORD>(Buf.size()));
                if (!ReadFile(ReadPipe, Buf.data(), ToRead, &ReadBytes, nullptr) || ReadBytes == 0)
                {
                    break;
                }
                Output.append(Buf.data(), ReadBytes);
            }
        }

        auto RunHiddenProcess(const std::filesystem::path& Exe, const std::wstring& Args,
            DWORD TimeoutMs = 10000)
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
            const ULONGLONG Deadline = GetTickCount64() + TimeoutMs;
            bool Exited = false;
            while (true)
            {
                DrainPipeAvailable(ReadPipe, Output);
                const DWORD WaitRes = WaitForSingleObject(Pi.hProcess, 25);
                if (WaitRes == WAIT_OBJECT_0)
                {
                    Exited = true;
                    break;
                }
                if (GetTickCount64() >= Deadline)
                {
                    TerminateProcess(Pi.hProcess, 1);
                    WaitForSingleObject(Pi.hProcess, 500);
                    break;
                }
            }
            DrainPipeAvailable(ReadPipe, Output);
            DWORD ExitCode = 1;
            if (Exited)
            {
                GetExitCodeProcess(Pi.hProcess, &ExitCode);
            }
            CloseHandle(Pi.hThread);
            CloseHandle(Pi.hProcess);
            CloseHandle(ReadPipe);
            return {static_cast<int>(ExitCode), Output};
        }

        struct UsbPhoneCandidate
        {
            std::string Serial;
            std::string Model;
            std::string Brand;
            std::string WlanIp;
        };

        auto ParseIpv4FromIpAddr(std::string_view Output)
            -> std::string
        {
            std::istringstream Stream{std::string(Output)};
            std::string Line;
            while (std::getline(Stream, Line))
            {
                const auto Pos = Line.find("inet ");
                if (Pos == std::string::npos) continue;
                const auto Start = Pos + 5;
                const auto Slash = Line.find('/', Start);
                if (Slash == std::string::npos || Slash <= Start) continue;
                const std::string Ip = Trim(Line.substr(Start, Slash - Start));
                if (!Ip.empty() && !Ip.starts_with("127."))
                {
                    return Ip;
                }
            }
            return {};
        }

        auto ProbeUsbCandidate(const std::filesystem::path& Adb, std::string Serial)
            -> UsbPhoneCandidate
        {
            UsbPhoneCandidate Item;
            Item.Serial = std::move(Serial);
            const std::wstring WSerial(Item.Serial.begin(), Item.Serial.end());
            const auto [InfoCode, InfoOut] = RunHiddenProcess(Adb,
                L"-s " + WSerial +
                    L" shell \"echo M=$(getprop ro.product.model); echo B=$(getprop ro.product.brand); ip -4 addr show wlan0 2>/dev/null\"",
                4000);
            if (InfoCode == 0)
            {
                std::istringstream Stream(InfoOut);
                std::string Line;
                while (std::getline(Stream, Line))
                {
                    Line = Trim(Line);
                    if (Line.starts_with("M=")) Item.Model = Trim(Line.substr(2));
                    else if (Line.starts_with("B=")) Item.Brand = Trim(Line.substr(2));
                }
                Item.WlanIp = ParseIpv4FromIpAddr(InfoOut);
            }
            if (Item.Model.empty())
            {
                Item.Model = Item.Serial;
            }
            return Item;
        }

        auto FormatCandidateLabel(const UsbPhoneCandidate& Item)
            -> std::string
        {
            std::string Label = Item.Model;
            if (!Item.WlanIp.empty())
            {
                Label += " (" + Item.WlanIp + ")";
            }
            else
            {
                Label += " (" + Item.Serial + ")";
            }
            return Label;
        }

        auto SelectTargetCandidate(const std::vector<UsbPhoneCandidate>& Candidates,
            std::string_view TargetAddress, std::string_view TargetName)
            -> std::optional<UsbPhoneCandidate>
        {
            const std::string CleanAddr = Trim(std::string(TargetAddress));
            const std::string LowerTargetName = LowerAscii(Trim(std::string(TargetName)));

            // 1) 优先按当前局域网 IP 精确匹配目标手机（多台手机同时插 USB 时 100% 精准）
            if (!CleanAddr.empty())
            {
                for (const auto& Item : Candidates)
                {
                    if (!Item.WlanIp.empty() && Item.WlanIp == CleanAddr)
                    {
                        return Item;
                    }
                }
            }
            // 2) 次选按型号/序列号匹配
            if (!LowerTargetName.empty())
            {
                for (const auto& Item : Candidates)
                {
                    const std::string LowerModel = LowerAscii(Item.Model);
                    const std::string LowerSerial = LowerAscii(Item.Serial);
                    if ((!LowerModel.empty() && LowerTargetName.find(LowerModel) != std::string::npos) ||
                        (!LowerSerial.empty() && LowerTargetName.find(LowerSerial) != std::string::npos))
                    {
                        return Item;
                    }
                }
            }
            // 3) 若未指定目标或仅插了一台且目标未上报 IP，则默认激活唯一设备
            if (CleanAddr.empty() && LowerTargetName.empty() && !Candidates.empty())
            {
                return Candidates.front();
            }
            if (Candidates.size() == 1 && CleanAddr.empty())
            {
                return Candidates.front();
            }
            return {};
        }

        auto LaunchAndVerifyDaemon(const std::filesystem::path& Adb, const std::wstring& Serial)
            -> std::pair<bool, std::string>
        {
            // 分两条 adb shell 执行 pkill 与 setsid，避免单条命令行中 pkill 匹配到后续 setsid 参数而自杀。
            (void)RunHiddenProcess(Adb, L"-s " + Serial + L" shell pkill -f PhoneDaemonMain", 3000);
            Sleep(250);
            const std::wstring StartArgs = L"-s " + Serial +
                L" shell \"setsid sh -c 'CLASSPATH=/data/local/tmp/lanremote-phone-daemon.dex app_process / "
                L"org.lanremote.phonehost.daemon.PhoneDaemonMain 45866' "
                L"</dev/null >/data/local/tmp/lanremote-phone-daemon.log 2>&1 &\"";
            (void)RunHiddenProcess(Adb, StartArgs, 4000);

            for (int Attempt = 0; Attempt < 6; ++Attempt)
            {
                Sleep(300);
                const auto [PsCode, PsOut] = RunHiddenProcess(
                    Adb, L"-s " + Serial + L" shell \"ps -ef | grep PhoneDaemonMain | grep -v grep\"", 3000);
                if (PsCode == 0 && PsOut.find("PhoneDaemonMain") != std::string::npos)
                {
                    return {true, {}};
                }
            }
            const auto [LogCode, LogOut] = RunHiddenProcess(
                Adb, L"-s " + Serial + L" shell cat /data/local/tmp/lanremote-phone-daemon.log", 2000);
            return {false, LogCode == 0 ? Trim(LogOut) : "真息屏引擎启动后未能保持常驻"};
        }
    } // namespace

    auto ActivateUsbPhoneHost(const std::filesystem::path& AppDirectory,
        std::string_view TargetAddress, std::string_view TargetName)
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

        std::vector<std::string> AuthorizedSerials;
        bool HasUnauthorized = false;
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
            if (Tab == std::string::npos) continue;
            const std::string Serial = Trim(Line.substr(0, Tab));
            const std::string State = Trim(Line.substr(Tab + 1));
            if (State == "device" && !Serial.empty())
            {
                AuthorizedSerials.push_back(Serial);
            }
            else if (State == "unauthorized")
            {
                HasUnauthorized = true;
            }
        }
        if (AuthorizedSerials.empty())
        {
            if (HasUnauthorized)
            {
                return {false, {}, "已检测到 USB 手机，请在手机屏幕上点击「允许 USB 调试」后再试。"};
            }
            return {false, {}, "未检测到已授权的 USB 调试手机，请用数据线连接该手机并开启 USB 调试。"};
        }

        std::vector<UsbPhoneCandidate> Candidates;
        Candidates.reserve(AuthorizedSerials.size());
        for (const auto& Serial : AuthorizedSerials)
        {
            Candidates.push_back(ProbeUsbCandidate(Adb, Serial));
        }

        const auto Chosen = SelectTargetCandidate(Candidates, TargetAddress, TargetName);
        if (!Chosen)
        {
            std::string ConnectedList;
            for (std::size_t i = 0; i < Candidates.size(); ++i)
            {
                if (i > 0) ConnectedList += "、";
                ConnectedList += FormatCandidateLabel(Candidates[i]);
            }
            const std::string TargetDesc = !TargetName.empty() ? std::string(TargetName)
                : (!TargetAddress.empty() ? std::string(TargetAddress) : std::string("目标手机"));
            return {false, {},
                "未通过 USB 检测到「" + TargetDesc + "」。当前已连接 USB 的设备：" + ConnectedList +
                    "，请将目标手机接入数据线并允许 USB 调试。"};
        }

        const std::wstring WSerial(Chosen->Serial.begin(), Chosen->Serial.end());

        // 1) 授予正式版与开发版 WRITE_SECURE_SETTINGS、电池白名单与 Wi-Fi 防休眠（杜绝息屏降频与断流）
        (void)RunHiddenProcess(Adb,
            L"-s " + WSerial + L" shell pm grant org.lanremote.lanremote android.permission.WRITE_SECURE_SETTINGS",
            4000);
        (void)RunHiddenProcess(Adb,
            L"-s " + WSerial + L" shell pm grant org.lanremote.lanremote.dev android.permission.WRITE_SECURE_SETTINGS",
            4000);
        (void)RunHiddenProcess(Adb,
            L"-s " + WSerial + L" shell \"settings put global adb_wifi_enabled 1; "
            L"settings put global wifi_sleep_policy 2; "
            L"dumpsys deviceidle whitelist +org.lanremote.lanremote; "
            L"dumpsys deviceidle whitelist +org.lanremote.lanremote.dev; "
            L"am set-standby-bucket org.lanremote.lanremote exempted; "
            L"am set-standby-bucket org.lanremote.lanremote.dev exempted; "
            L"cmd appops set org.lanremote.lanremote RUN_IN_BACKGROUND allow; "
            L"cmd appops set org.lanremote.lanremote RUN_ANY_IN_BACKGROUND allow; "
            L"cmd appops set org.lanremote.lanremote WAKE_LOCK allow; "
            L"cmd appops set org.lanremote.lanremote START_FOREGROUND allow; "
            L"cmd appops set org.lanremote.lanremote.dev RUN_IN_BACKGROUND allow; "
            L"cmd appops set org.lanremote.lanremote.dev RUN_ANY_IN_BACKGROUND allow; "
            L"cmd appops set org.lanremote.lanremote.dev WAKE_LOCK allow; "
            L"cmd appops set org.lanremote.lanremote.dev START_FOREGROUND allow\"",
            5000);

        // 2) 推送真息屏守护进程 DEX
        const auto [PushCode, PushOut] = RunHiddenProcess(Adb,
            L"-s " + WSerial + L" push \"" + Dex.wstring() + L"\" /data/local/tmp/lanremote-phone-daemon.dex",
            8000);
        if (PushCode != 0)
        {
            return {false, Chosen->Model, "推送真息屏引擎失败：" + Trim(PushOut)};
        }

        // 3) 后台拉起常驻真息屏引擎并校验真实存活
        const auto [DaemonOk, DaemonErr] = LaunchAndVerifyDaemon(Adb, WSerial);
        if (!DaemonOk)
        {
            return {false, Chosen->Model,
                "已推送至 " + Chosen->Model + "，但守护进程未能拉起：" + DaemonErr};
        }

        return {true, Chosen->Model,
            "已激活「" + FormatCandidateLabel(*Chosen) + "」真息屏引擎，现在可以直接拔线并点击「连接手机」！"};
    }

    namespace detail
    {
        auto TryForwardUsbDirectPort(std::string_view TargetAddress, std::string_view TargetName,
            std::uint16_t RemotePort)
            -> UsbForwardTunnel
        {
            UsbForwardTunnel Out;
            if (RemotePort == 0)
            {
                return Out;
            }
            wchar_t ExeBuf[MAX_PATH]{};
            std::filesystem::path AppDir;
            if (GetModuleFileNameW(nullptr, ExeBuf, MAX_PATH) > 0)
            {
                AppDir = std::filesystem::path(ExeBuf).parent_path();
            }
            const auto Adb = FindAdbExecutable(AppDir);
            if (Adb.empty())
            {
                return Out;
            }
            const auto [DevCode, DevOut] = RunHiddenProcess(Adb, L"devices", 1200);
            if (DevCode != 0)
            {
                return Out;
            }
            std::vector<UsbPhoneCandidate> Candidates;
            std::istringstream Lines(DevOut);
            std::string Line;
            while (std::getline(Lines, Line))
            {
                Line = Trim(Line);
                if (Line.empty() || Line.starts_with("List of devices")) continue;
                const auto Tab = Line.find_first_of("\t ");
                if (Tab == std::string::npos) continue;
                const std::string Serial = Line.substr(0, Tab);
                const std::string State = Trim(Line.substr(Tab + 1));
                // 仅选就绪的物理 USB 设备（排除 ip:port 无线 ADB），确保真正走 0.3ms USB 物理总线！
                if (State == "device" && Serial.find(':') == std::string::npos)
                {
                    Candidates.push_back(ProbeUsbCandidate(Adb, Serial));
                }
            }
            if (Candidates.empty())
            {
                return Out;
            }
            const auto Selected = SelectTargetCandidate(Candidates, TargetAddress, TargetName);
            if (!Selected)
            {
                return Out;
            }
            const std::wstring WSerial(Selected->Serial.begin(), Selected->Serial.end());
            const std::wstring Args = L"-s " + WSerial + L" forward tcp:0 tcp:" + std::to_wstring(RemotePort);
            const auto [Code, OutText] = RunHiddenProcess(Adb, Args, 1500);
            if (Code != 0)
            {
                return Out;
            }
            const std::string Trimmed = Trim(OutText);
            unsigned long ParsedPort = 0;
            try
            {
                ParsedPort = std::stoul(Trimmed);
            }
            catch (...)
            {
                return Out;
            }
            if (ParsedPort < 1024 || ParsedPort > 65535)
            {
                return Out;
            }
            Out.AdbPath = Adb.wstring();
            Out.Serial = WSerial;
            Out.LocalPort = static_cast<std::uint16_t>(ParsedPort);
            return Out;
        }

        auto RemoveUsbDirectForward(const UsbForwardTunnel& Tunnel) noexcept
            -> void
        {
            if (Tunnel.AdbPath.empty() || Tunnel.Serial.empty() || Tunnel.LocalPort == 0)
            {
                return;
            }
            try
            {
                const std::wstring Args = L"-s " + Tunnel.Serial + L" forward --remove tcp:" +
                    std::to_wstring(Tunnel.LocalPort);
                (void)RunHiddenProcess(std::filesystem::path(Tunnel.AdbPath), Args, 1000);
            }
            catch (...)
            {
            }
        }
    } // namespace detail
} // namespace lr::phone
