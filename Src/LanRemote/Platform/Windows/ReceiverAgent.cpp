#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <shlobj.h>
#include <wtsapi32.h>

#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <LanRemote/Platform/Windows/Detail/ReceiverInterface.hpp>
#include <LanRemote/Platform/Windows/Detail/ReceiverProfile.hpp>
#include <LanRemote/Platform/Windows/Discovery.hpp>
#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>
#include <LanRemote/Platform/Windows/ReceiverPipe.hpp>
#include <LanRemote/Platform/Windows/Runtime.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

namespace
{
    namespace Win = lr::windows;
    using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
    using namespace std::chrono_literals;

    auto AdapterId(unsigned Index) -> std::string
    {
        NET_LUID Luid{};
        GUID Guid{};
        wchar_t Name[39]{};
        if (ConvertInterfaceIndexToLuid(Index, &Luid) != NO_ERROR ||
            ConvertInterfaceLuidToGuid(&Luid, &Guid) != NO_ERROR ||
            !StringFromGUID2(Guid, Name, static_cast<int>(std::size(Name))))
        {
            return {};
        }
        return Win::Utf8(Name);
    }

    auto AutoReceiveDirectory() -> std::filesystem::path
    {
        std::filesystem::path Base;
        HANDLE UserToken = nullptr;
        const DWORD SessionId = WTSGetActiveConsoleSessionId();
        if (SessionId != 0xFFFFFFFFu && WTSQueryUserToken(SessionId, &UserToken))
        {
            PWSTR Known = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, UserToken, &Known)) && Known)
            {
                Base = std::filesystem::path(Known) / L"LanRemote";
                CoTaskMemFree(Known);
            }
            CloseHandle(UserToken);
        }
        if (Base.empty())
        {
            PWSTR PublicDl = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_PublicDownloads, 0, nullptr, &PublicDl)) && PublicDl)
            {
                Base = std::filesystem::path(PublicDl) / L"LanRemote";
                CoTaskMemFree(PublicDl);
            }
            else
            {
                Base = L"C:\\Users\\Public\\Downloads\\LanRemote";
            }
        }
        std::error_code Err;
        std::filesystem::create_directories(Base, Err);
        return Base;
    }

    auto UniqueReceivePath(const std::filesystem::path& Folder, std::string_view Utf8Name) -> std::filesystem::path
    {
        const auto FileName = std::filesystem::path(Win::Wide(Utf8Name)).filename();
        auto Target = Folder / FileName;
        // 若存在断点续传的未完成临时文件，保持原始目标路径以便无缝续传。
        const auto Partial = Folder / (std::wstring(L".lanremote-resume-") + FileName.wstring() + L".partial");
        std::error_code Err;
        if (std::filesystem::exists(Partial, Err))
            return Target;
        if (!std::filesystem::exists(Target, Err))
            return Target;
        const auto Stem = FileName.stem().wstring();
        const auto Ext = FileName.extension().wstring();
        for (int Index = 1; Index < 1000; ++Index)
        {
            auto Candidate = Folder / (Stem + L" (" + std::to_wstring(Index) + L")" + Ext);
            if (!std::filesystem::exists(Candidate, Err))
                return Candidate;
        }
        return Target;
    }

    auto Options(const std::filesystem::path& Profile, HANDLE Sas, HWND Clipboard) -> Win::DesktopOptions
    {
        Win::DesktopOptions Result;
        Result.Internet = Win::LoadInternet(Profile / L"internet.bin");
        Result.ManagedReceiver = true;
        Result.RequireLocalConsent = false;
        Result.AutoApproveDirectSessions = true;
        Result.PreferUnifiedNvenc = true;
        Result.ListDisplays = true;
        Result.FileTransfer = true;
        Result.AllowVirtualDisplay = true;
        Result.AllowScreenModes = true;
        Result.AllowScreenScaling = true;
        Result.ShareAudio = true;
        Result.DefaultClipboardShare = true;
        Result.AdaptiveFallback = true;
        Result.ClipboardOwner = Clipboard;
        // 远控默认始终以管理员/系统服务权限支持控制管理员应用与安全桌面（UAC/锁屏），无需额外开关。
        Result.SecureDesktop = true;
        Result.SendSas = [Sas] { SetEvent(Sas); };
        return Result;
    }

    class Agent
    {
    public:
        Agent(std::filesystem::path Profile, HANDLE Sas, HWND Clipboard)
            : Profile_(std::move(Profile)), Name_(Win::ComputerName()),
              Identity_(lr::IdentityStore(Profile_).LoadOrCreate("LanRemote Device")),
              Service_(Profile_, Name_, Options(Profile_, Sas, Clipboard)), Advertise_()
        {
            const auto SavedInterface = lr::String(lr::LoadUserSettings(Profile_ / L"receiver-interface.bin"));
            ExplicitlyStopped_ = SavedInterface == "stopped";
            if (!ExplicitlyStopped_)
            {
                Preference_ = Win::ReceiverInterfacePreference::Decode(SavedInterface);
            }
            // 远控默认始终直连免审批，避免异地无人值守时被确认弹窗阻断。
            Service_.SetUnattendedAccess(true);
            // 局域网直连默认开启，除非用户显式关闭。
            const auto TrustedLanFlag = lr::String(lr::LoadUserSettings(Profile_ / L"trusted-lan-direct.bin"));
            Service_.SetTrustedLanDirect(TrustedLanFlag != "disabled");
        }

        auto Refresh(bool NetworkChanged) -> void
        {
            std::scoped_lock Lock(Mutex_);
            const auto State = Service_.Snapshot();
            if (!ExplicitlyStopped_ && (NetworkChanged || !State.Accepting))
            {
                const auto Networks = Win::LanInterfaces();
                const Win::Interface* Selected = Preference_ ? Preference_->Find(Networks, AdapterId) : nullptr;
                if (!Selected && !Networks.empty())
                {
                    Selected = &Networks.front();
                }
                if (Selected)
                {
                    const auto& Bound = State.Network;
                    if (!Bound || Bound->Index != Selected->Index || Bound->Address != Selected->Address ||
                        Bound->Prefix != Selected->Prefix)
                    {
                        Service_.Listen(*Selected);
                    }
                    else if (NetworkChanged)
                    {
                        Service_.RefreshHubRegistration();
                    }
                }
                else if (State.Accepting)
                {
                    Service_.Listen(std::nullopt);
                }
            }
            const auto Network = State.LanListening ? State.Network : std::nullopt;
            const auto Address = Network ? std::optional(Network->Address) : std::nullopt;
            if (Address != Advertised_ || State.Account.LanTag != AdvertisedAccountTag_ ||
                State.TrustedLanDirectEnabled != AdvertisedTrustedLanDirect_)
            {
                Advertise_.Advertise(Network, Name_, Service_.Fingerprint(), State.Account.LanTag,
                    State.TrustedLanDirectEnabled);
                Advertised_ = Address;
                AdvertisedAccountTag_ = State.Account.LanTag;
                AdvertisedTrustedLanDirect_ = State.TrustedLanDirectEnabled;
            }

            const bool KeepAwake = !ExplicitlyStopped_ && State.Accepting && State.UnattendedAccessEnabled;
            if (KeepAwake != KeepAwake_)
            {
                const auto Flags = KeepAwake ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS;
                if (SetThreadExecutionState(Flags))
                {
                    KeepAwake_ = KeepAwake;
                }
            }

            // 后台托管接收服务在已授权远控会话中收到拖放/发送的文件时，自动落盘至当前桌面用户的 Downloads\LanRemote（支持断点续传）。
            if (State.Session.Hosting && State.Session.File.Phase == lr::FilePhase::Incoming &&
                State.Session.File.Id != AutoApprovedFileId_)
            {
                AutoApprovedFileId_ = State.Session.File.Id;
                const auto Dest = UniqueReceivePath(AutoReceiveDirectory(), State.Session.File.Name);
                Service_.ApproveFile(Dest, State.Session.Generation, State.Session.File.Id);
            }
            else if (!State.Session.Hosting)
            {
                AutoApprovedFileId_ = 0;
            }
        }

        ~Agent()
        {
            if (KeepAwake_)
            {
                SetThreadExecutionState(ES_CONTINUOUS);
            }
        }

        auto Dispatch(Win::ReceiverCaller Caller, std::string_view Command) -> std::string
        {
            std::scoped_lock Lock(Mutex_);
            const auto State = Service_.Snapshot();
            const bool CanManage = Caller != Win::ReceiverCaller::ConsoleUser;
            if (Command == "STATUS")
            {
                return Status(State, CanManage);
            }
            if (Command == "CERTIFICATE")
            {
                return "OK " + Identity_.CertificatePem;
            }
            if (Command.starts_with("SIGN ") && Command.size() == 37)
            {
                if (!CanManage)
                {
                    return "ERR permission";
                }
                const auto Hash = lr::ToBytes(Command.substr(5));
                return "OK " + lr::String(lr::SignIdentityDigest(Identity_, Hash));
            }
            if (!CanManage || !Win::InputDesktopIsDefault())
            {
                return "ERR permission";
            }
            if (Command == "NETWORK")
            {
                return "OK " + lr::String(Win::EncodeInternet(Win::LoadInternet(Profile_ / L"internet.bin")));
            }
            if (Command.starts_with("NETWORK "))
            {
                const auto Settings = Win::DecodeInternet(lr::ToBytes(Command.substr(8)));
                Win::SaveInternet(Profile_ / L"internet.bin", Settings);
                Service_.ConfigureInternet(Settings);
                return "OK";
            }
            if (Command.starts_with("REMEMBER "))
            {
                auto Peers = lr::DecodePeers(lr::ToBytes(Command.substr(9)));
                if (Peers.size() != 1 || Peers.front().Fingerprint == Identity_.Fingerprint)
                {
                    return "ERR peer";
                }
                Service_.RememberMachinePeer(std::move(Peers.front()));
                return "OK";
            }
            if (Command == "DISCONNECT")
            {
                Service_.Disconnect();
            }
            else if (Command == "CANCEL-CODE")
            {
                Service_.CancelPairing();
            }
            else if (Command == "PAIR LAN" || Command == "PAIR RELAY")
            {
                if (!State.Accepting)
                {
                    return "ERR not-listening";
                }
                Service_.StartPairing(120s, Command == "PAIR RELAY", Win::PairingFormat::NumericPreferred);
            }
            else if (Command == "STOP" || Command.starts_with("LISTEN "))
            {
                return ConfigureListener(Command);
            }
            else if (Command == "CLIPBOARD 0" || Command == "CLIPBOARD 1")
            {
                Service_.AllowClipboard(Command.ends_with('1'), State.Session.Generation);
            }
            else if (Command == "UNATTENDED 0" || Command == "UNATTENDED 1")
            {
                if (State.Session.Phase != lr::Phase::Disconnected)
                {
                    return "ERR busy";
                }
                const bool Enabled = Command.ends_with('1');
                lr::SaveUserSettings(Profile_ / L"unattended.bin",
                    lr::ToBytes(Enabled ? "enabled" : "disabled"));
                Service_.SetUnattendedAccess(Enabled);
            }
            else if (Command == "TRUSTED-LAN 0" || Command == "TRUSTED-LAN 1")
            {
                const bool Enabled = Command.ends_with('1');
                lr::SaveUserSettings(Profile_ / L"trusted-lan-direct.bin",
                    lr::ToBytes(Enabled ? "enabled" : "disabled"));
                Service_.SetTrustedLanDirect(Enabled);
            }
            else if (Command == "SECURE-DESKTOP 0" || Command == "SECURE-DESKTOP 1")
            {
                const bool Enabled = Command.ends_with('1');
                if (Enabled && (!State.UnattendedAccessEnabled || State.Session.Phase != lr::Phase::Disconnected))
                {
                    return "ERR permission";
                }
                lr::SaveUserSettings(Profile_ / L"secure-desktop.bin",
                    lr::ToBytes(Enabled ? "enabled" : "disabled"));
                Service_.AllowSecureDesktop(Enabled);
            }
            else if (Command == "ACCOUNT-CLEAR")
            {
                Service_.SetAccountLanCredentials({}, std::nullopt);
            }
            else if (Command.starts_with("ACCOUNT-SET "))
            {
                std::istringstream Input{std::string(Command.substr(12))};
                std::string User, SecretHex, Extra;
                if (!(Input >> User >> SecretHex) || Input >> Extra || !lr::ValidAccountName(User))
                {
                    return "ERR account";
                }
                const auto Secret = lr::Unhex(SecretHex);
                if (!Secret)
                {
                    return "ERR account";
                }
                Service_.SetAccountLanCredentials(std::move(User), *Secret);
            }
            else if (Command.starts_with("CONFIRM ") || Command.starts_with("DIRECT ") ||
                Command.starts_with("REVOKE "))
            {
                return Authorize(Command, State);
            }
            else
            {
                return "ERR command";
            }
            return "OK";
        }

    private:
        auto Status(const Win::DesktopState& State, bool CanManage) const -> std::string
        {
            std::ostringstream Reply;
            Reply << "OK " << lr::Hex(Service_.Fingerprint()) << ' ' << State.Accepting << ' '
                  << State.LanListening << ' ' << State.HubOnline << ' ' << State.UnattendedAccessEnabled
                  << ' ' << State.SecureDesktopEnabled << ' ' << CanManage << ' '
                  << static_cast<unsigned>(State.Session.Phase) << ' '
                  << (State.Network ? State.Network->Address.Str() : "-") << ' '
                  << State.Session.Generation << ' ' << State.Session.ClipboardSupported << ' '
                  << State.Session.ClipboardAllowed << ' '
                  << std::max<std::int64_t>(0,
                         std::chrono::ceil<std::chrono::seconds>(State.PairUntil - lr::Clock::now()).count())
                  << ' ' << State.TrustedLanDirectEnabled << ' ' << State.Session.WirelessDisplay
                  << '\n';
            if (CanManage)
            {
                const auto Code = State.ShortPairingCode.empty()
                    ? (State.Pairing ? State.Pairing->Str() : "-")
                    : State.ShortPairingCode;
                Reply << Code << '\n';
                if (State.Confirmation)
                {
                    Reply << State.Confirmation->Id << ' ' << State.Confirmation->Pairing << ' '
                          << lr::Hex(State.Confirmation->Peer.Fingerprint) << ' '
                          << State.Confirmation->Peer.Name << '\n';
                }
                else
                {
                    Reply << "-\n";
                }
                const auto Peers = lr::EncodePeers(State.Peers);
                Reply.write(reinterpret_cast<const char*>(Peers.data()), Peers.size());
            }
            return Reply.str();
        }

        auto ConfigureListener(std::string_view Command) -> std::string
        {
            if (Command == "STOP")
            {
                lr::SaveUserSettings(Profile_ / L"receiver-interface.bin", lr::ToBytes("stopped"));
                ExplicitlyStopped_ = true;
                Preference_.reset();
                Service_.Listen(std::nullopt);
                return "OK";
            }
            const auto Address = lr::IPv4::Parse(Command.substr(7));
            const auto Networks = Win::LanInterfaces();
            const auto Selected = std::ranges::find_if(Networks,
                [&](const auto& Network) { return Address && Network.Address == *Address; });
            if (Selected == Networks.end())
            {
                return "ERR interface";
            }
            auto Id = AdapterId(Selected->Index);
            if (Id.empty())
            {
                return "ERR interface";
            }
            Win::ReceiverInterfacePreference Preference{std::move(Id), Selected->Address};
            lr::SaveUserSettings(Profile_ / L"receiver-interface.bin", lr::ToBytes(Preference.Encode()));
            ExplicitlyStopped_ = false;
            Preference_ = std::move(Preference);
            Service_.Listen(*Selected);
            return "OK";
        }

        auto Authorize(std::string_view Command, const Win::DesktopState& State) -> std::string
        {
            std::istringstream Input{std::string(Command)};
            std::string Action, Extra;
            Input >> Action;
            if (Action == "CONFIRM")
            {
                std::uint64_t Id = 0;
                unsigned Allow = 0;
                if (!(Input >> Id >> Allow) || Allow > 1 || Input >> Extra || !State.Confirmation ||
                    State.Confirmation->Id != Id)
                {
                    return "ERR confirmation";
                }
                Service_.Confirm(Id, Allow != 0);
                return "OK";
            }
            std::string Digest;
            if (!(Input >> Digest))
            {
                return "ERR peer";
            }
            const auto Peer = lr::Unhex(Digest);
            if (!Peer || std::ranges::find(State.Peers, *Peer, &lr::Peer::Fingerprint) == State.Peers.end())
            {
                return "ERR peer";
            }
            if (Action == "DIRECT")
            {
                unsigned Allow = 0;
                if (!(Input >> Allow) || Allow > 1 || Input >> Extra)
                {
                    return "ERR permission";
                }
                Service_.SetDirect(*Peer, Allow != 0);
            }
            else if (!(Input >> Extra))
            {
                Service_.Revoke(*Peer);
            }
            else
            {
                return "ERR command";
            }
            return "OK";
        }

        const std::filesystem::path Profile_;
        const std::string Name_;
        const lr::Identity Identity_;
        Win::DesktopService Service_;
        Win::DiscoveryService Advertise_;
        std::mutex Mutex_;
        std::optional<Win::ReceiverInterfacePreference> Preference_;
        std::optional<lr::IPv4> Advertised_;
        std::optional<Win::AccountTagDigest> AdvertisedAccountTag_;
        bool AdvertisedTrustedLanDirect_ = false;
        bool ExplicitlyStopped_ = false;
        bool KeepAwake_ = false;
        std::uint64_t AutoApprovedFileId_ = 0;
    };

    auto Run(const std::filesystem::path& Directory, const std::wstring& Event) -> DWORD
    {
        const Handle Stop(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, Event.c_str()), CloseHandle);
        const auto ChangedName = Event + Win::ReceiverNetworkSuffix;
        const Handle Changed(OpenEventW(SYNCHRONIZE, FALSE, ChangedName.c_str()), CloseHandle);
        const auto SasName = Event + Win::ReceiverSasSuffix;
        const Handle Sas(OpenEventW(EVENT_MODIFY_STATE, FALSE, SasName.c_str()), CloseHandle);
        if (!Stop || !Changed || !Sas || !SetDefaultDllDirectories(
                LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32))
        {
            return ERROR_ACCESS_DENIED;
        }
        const auto Profile = Win::PrepareReceiverProfile(Directory / L"ReceiverData");
        if (!SetEnvironmentVariableW(L"GST_REGISTRY", (Profile / L"gst-registry.bin").c_str()))
        {
            return GetLastError();
        }
        WSADATA Wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &Wsa) != 0)
        {
            return ERROR_GEN_FAILURE;
        }
        struct WinsockCleanup
        {
            ~WinsockCleanup() { WSACleanup(); }
        } WsaGuard;
        const auto GstRoot = Directory / L"gstreamer";
        const auto GstPlugins = GstRoot / L"lib" / L"gstreamer-1.0";
        if (std::filesystem::is_directory(GstPlugins))
        {
            SetEnvironmentVariableW(L"GST_PLUGIN_PATH", nullptr);
            SetEnvironmentVariableW(L"GST_PLUGIN_PATH_1_0", nullptr);
            SetEnvironmentVariableW(L"GST_PLUGIN_SYSTEM_PATH_1_0", GstPlugins.c_str());
            SetEnvironmentVariableW(L"GST_REGISTRY_UPDATE", L"yes");
            SetEnvironmentVariableW(L"GST_REGISTRY_FORK", L"no");
        }
        // 异步预热 GStreamer，避免重启/升级后扫描插件阻塞命名管道就绪（首个远控连接经 std::call_once 自动等待完成）。
        std::jthread MediaWarmup([GstRoot](std::stop_token)
        {
            try
            {
                lr::media::Initialize(GstRoot);
            }
            catch (const std::exception&)
            {
            }
        });
        const std::unique_ptr<HWND__, decltype(&DestroyWindow)> Clipboard(
            CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr),
            DestroyWindow);
        Agent Receiver(Profile, Sas.get(), Clipboard.get());
        DWORD PipeError = ERROR_SUCCESS;
        std::jthread Pipe([&]
            {
                PipeError = Win::ServeReceiverPipe(Stop.get(),
                    [&](Win::ReceiverCaller Caller, std::string_view Request)
                    {
                        return Receiver.Dispatch(Caller, Request);
                    });
                SetEvent(Stop.get());
            });
        const std::array Events{Stop.get(), Changed.get()};
        DWORD EventReady = WAIT_TIMEOUT;
        try
        {
            while (EventReady == WAIT_TIMEOUT || EventReady == WAIT_OBJECT_0 + 1)
            {
                Receiver.Refresh(EventReady == WAIT_OBJECT_0 + 1);
                EventReady = MsgWaitForMultipleObjectsEx(static_cast<DWORD>(Events.size()), Events.data(), 1000,
                    QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (EventReady == WAIT_OBJECT_0 + Events.size())
                {
                    MSG Message{};
                    while (WaitForSingleObject(Stop.get(), 0) == WAIT_TIMEOUT &&
                        PeekMessageW(&Message, nullptr, 0, 0, PM_REMOVE))
                    {
                        DispatchMessageW(&Message);
                    }
                    EventReady = WAIT_TIMEOUT;
                }
            }
        }
        catch (const std::exception&)
        {
            EventReady = WAIT_FAILED;
        }
        SetEvent(Stop.get());
        Pipe.join();
        return EventReady == WAIT_FAILED ? ERROR_GEN_FAILURE : PipeError;
    }
}

int wmain(int Count, wchar_t** Values)
{
    // 必须声明每监视器 DPI 感知 v2：否则 GetMonitorInfoW 在 125%/150%/200% 缩放下返回逻辑像素，
    // 会导致虚拟屏（如 2772×1240 / 2880×1800）的 MatchesMode 永不匹配、6 秒超时并回退到 16:9 物理屏。
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    constexpr std::wstring_view Prefix = L"--receiver-agent=";
    if (Count != 2 || !std::wstring_view(Values[1]).starts_with(Prefix) || !Win::IsLocalSystem())
    {
        return ERROR_ACCESS_DENIED;
    }
    const auto Event = std::wstring_view(Values[1]).substr(Prefix.size());
    DWORD Session = 0;
    wchar_t Path[MAX_PATH]{};
    const auto Length = GetModuleFileNameW(nullptr, Path, MAX_PATH);
    const auto Directory = std::filesystem::path(Path).parent_path();
    if (!Length || Length >= MAX_PATH || !Win::IsInstalledReceiverDirectory(Directory) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &Session) || !Session ||
        Session != WTSGetActiveConsoleSessionId() || !Event.starts_with(Win::ReceiverStopPrefix))
    {
        return ERROR_ACCESS_DENIED;
    }
    const auto Com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(Com))
    {
        return ERROR_GEN_FAILURE;
    }
    DWORD Result = ERROR_GEN_FAILURE;
    try
    {
        Result = Run(Directory, std::wstring(Event));
    }
    catch (const std::exception&)
    {
        OutputDebugStringW(L"LanRemote receiver agent could not initialize its machine profile.");
    }
    CoUninitialize();
    return static_cast<int>(Result);
}
