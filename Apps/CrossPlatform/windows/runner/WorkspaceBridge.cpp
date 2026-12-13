#include "WorkspaceBridge.hpp"
#include "ReceiverClient.hpp"
#include "ReceiverView.hpp"
#include "SessionQualityWindow.hpp"
#include "Utils.hpp"

#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/ReceiverInterface.hpp>
#include <LanRemote/Platform/Windows/DevicePreferences.hpp>
#include <LanRemote/Platform/Windows/Discovery.hpp>
#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>
#include <LanRemote/Platform/Windows/ReceiverPipe.hpp>
#include "PairEntry.hpp"
#include "WorkspaceText.hpp"
#include <LanRemote/Signaling/Hub.hpp>

#include <flutter/event_channel.h>
#include <flutter/event_stream_handler_functions.h>
#include <flutter/method_channel.h>
#include <flutter/standard_method_codec.h>
#include <dwmapi.h>
#include <iphlpapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wtsapi32.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <map>
#include <sstream>
#include <thread>
#include <tuple>
#include <utility>

namespace
{

    namespace win = lr::windows;

    std::filesystem::path MediaOutputDirectory(REFKNOWNFOLDERID FolderId)
    {
        std::filesystem::path Base;
        PWSTR Known = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FolderId, 0, nullptr, &Known)) && Known)
        {
            Base = std::filesystem::path(Known) / L"LanRemote";
            CoTaskMemFree(Known);
        }
        else
        {
            Base = win::AppDataDirectory() / L"Captures";
        }
        std::error_code Err;
        std::filesystem::create_directories(Base, Err);
        return Base;
    }

    std::wstring TimestampTag()
    {
        const auto Now = std::chrono::system_clock::now();
        const auto Time = std::chrono::system_clock::to_time_t(Now);
        std::tm Local{};
        localtime_s(&Local, &Time);
        wchar_t Buf[32]{};
        swprintf_s(Buf, L"%04d%02d%02d_%02d%02d%02d", Local.tm_year + 1900, Local.tm_mon + 1, Local.tm_mday,
            Local.tm_hour, Local.tm_min, Local.tm_sec);
        return Buf;
    }

    bool SaveVideoStillPng(const lr::media::VideoStill& Still, const std::filesystem::path& Path)
    {
        if (!Still.Width || !Still.Height || Still.Pixels.size() < Still.Width * Still.Height * 4)
            return false;
        using Microsoft::WRL::ComPtr;
        ComPtr<IWICImagingFactory> Factory;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&Factory))))
            return false;
        ComPtr<IWICStream> Stream;
        if (FAILED(Factory->CreateStream(&Stream)) ||
            FAILED(Stream->InitializeFromFilename(Path.c_str(), GENERIC_WRITE)))
            return false;
        ComPtr<IWICBitmapEncoder> Encoder;
        if (FAILED(Factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &Encoder)) ||
            FAILED(Encoder->Initialize(Stream.Get(), WICBitmapEncoderNoCache)))
            return false;
        ComPtr<IWICBitmapFrameEncode> Frame;
        if (FAILED(Encoder->CreateNewFrame(&Frame, nullptr)) || FAILED(Frame->Initialize(nullptr)) ||
            FAILED(Frame->SetSize(Still.Width, Still.Height)))
            return false;
        WICPixelFormatGUID Format = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(Frame->SetPixelFormat(&Format)))
            return false;
        const UINT Stride = Still.Width * 4u;
        const UINT Size = Stride * Still.Height;
        if (FAILED(Frame->WritePixels(Still.Height, Stride, Size,
                const_cast<BYTE*>(reinterpret_cast<const BYTE*>(Still.Pixels.data())))))
            return false;
        return SUCCEEDED(Frame->Commit()) && SUCCEEDED(Encoder->Commit());
    }

    std::wstring_view RemoteInputNotice(const win::SessionInfo& Info)
    {
        if (Info.InputCovered)
            return L"被控端 Windows 安全提示挡住了操作";
        if (Info.InputPaused)
            return L"被控端已暂停输入，请完成本地确认或关闭接收管理窗口";
        if (Info.InputIntegrityBlocked)
        {
            if (Info.ManagedReceiverInput.value_or(false))
                return L"Windows 拒绝操作完整性级别更高的窗口";
            return L"此窗口需要更高权限，请连接被控机的安装版接收端";
        }
        if (Info.InputBlocked)
            return L"Windows 暂时拒绝输入。操作管理员窗口时，请使用被控机的安装版接收端";
        return {};
    }

    using namespace std::chrono_literals;
    using Value = flutter::EncodableValue;
    using Map = flutter::EncodableMap;
    using List = flutter::EncodableList;
    constexpr UINT WorkspaceChanged = WM_APP + 0x152;
    constexpr UINT OpenFilePicker = WM_APP + 0x153;
    constexpr UINT_PTR DiscoveryTimer = 0x4c52;
    constexpr UINT_PTR PairingCountdown = 0x4c53;
    constexpr UINT_PTR ConnectionDeadline = 0x4c54;
    constexpr UINT_PTR ReceptionRetry = 0x4c55;
    constexpr UINT_PTR ReceiverNetworkRefresh = 0x4c56;
    constexpr UINT_PTR ReceiverStatusPoll = 0x4c57;

    auto AdapterGuid(unsigned Index) -> std::string
    {
        NET_LUID Luid{};
        GUID Guid{};
        if (ConvertInterfaceIndexToLuid(Index, &Luid) != NO_ERROR ||
            ConvertInterfaceLuidToGuid(&Luid, &Guid) != NO_ERROR)
        {
            return {};
        }
        wchar_t Text[39]{};
        if (!StringFromGUID2(Guid, Text, static_cast<int>(std::size(Text))))
        {
            return {};
        }
        return win::Utf8(Text);
    }

    class WorkspaceWake
    {
    public:
        explicit WorkspaceWake(HWND Window) : Window(Window)
        {
        }

        void Post() noexcept
        {
            const auto Target = Window.load();
            if (Target && !Pending.exchange(true) && !PostMessageW(Target, WorkspaceChanged, 0, 0))
                Pending = false;
        }

        void AllowNext() noexcept
        {
            Pending = false;
        }

        void Stop() noexcept
        {
            Window = nullptr;
        }

    private:
        std::atomic<HWND> Window;
        std::atomic_bool Pending{false};
    };

    const Value& Field(const Map& Values, const char* Key)
    {
        static const Value Empty;
        const auto Found = Values.find(Value(Key));
        return Found == Values.end() ? Empty : Found->second;
    }

    std::string Text(const Map& Values, const char* Key)
    {
        if (auto Value = std::get_if<std::string>(&Field(Values, Key)))
            return *Value;
        return {};
    }

    bool Toggle(const Map& Values, const char* Key)
    {
        if (auto Value = std::get_if<bool>(&Field(Values, Key)))
            return *Value;
        throw std::runtime_error("请求缺少开关状态。");
    }

    std::int64_t Integer(const Map& Values, const char* Key)
    {
        const auto& Value = Field(Values, Key);
        if (auto Number = std::get_if<std::int32_t>(&Value))
            return *Number;
        if (auto Number = std::get_if<std::int64_t>(&Value))
            return *Number;
        throw std::runtime_error("请求缺少数值。");
    }

    bool Provided(const Map& Values, const char* Key)
    {
        return !std::holds_alternative<std::monostate>(Field(Values, Key));
    }

    unsigned Limit(const Map& Values, const char* Key, unsigned Old, unsigned Min, unsigned Max)
    {
        if (!Provided(Values, Key))
            return Old;
        const auto Number = Integer(Values, Key);
        if (Number < Min || Number > Max)
            throw std::runtime_error("画质设置超出了可用范围。");
        return static_cast<unsigned>(Number);
    }

    Value EncodeQuality(const lr::VideoConfig& Quality, const lr::QualityPolicy& Policy)
    {
        return Value(Map{
            {Value("width"), Value(static_cast<int>(Quality.MaxWidth))},
            {Value("height"), Value(static_cast<int>(Quality.MaxHeight))},
            {Value("fps"), Value(static_cast<int>(Quality.Fps))},
            {Value("maxKbps"), Value(static_cast<int>(Quality.NetworkKbps))},
            {Value("bitrateKbps"), Value(static_cast<int>(Quality.Kbps))},
            {Value("jitterMs"), Value(static_cast<int>(Quality.JitterMs))},
            {Value("codec"),
                Value(Quality.Codec == lr::VideoCodec::Av1       ? "av1"
                        : Quality.Codec == lr::VideoCodec::Hevc ? "hevc"
                                                                : "h264")},
            {Value("color"),
                Value(Quality.Color == lr::VideoColor::Hdr10         ? "hdr10"
                        : Quality.Color == lr::VideoColor::Automatic ? "automatic"
                                                                     : "sdr")},
            {Value("virtualDisplay"), Value(Quality.VirtualDisplay)},
            {Value("software"), Value(Quality.Software)},
            {Value("sizeMode"),
                Value(Policy.SizeMode == lr::VideoSizeMode::Viewport   ? "viewport"
                        : Policy.SizeMode == lr::VideoSizeMode::Source ? "source"
                                                                       : "fixed")},
            {Value("adaptFps"), Value(Policy.AdaptFps)},
            {Value("adaptSize"), Value(Policy.AdaptSize)},
            {Value("adaptBitrate"), Value(Policy.AdaptBitrate)},
            {Value("mode"),
                Value(Policy.Mode == lr::QualityMode::Performance       ? "performance"
                        : Policy.Mode == lr::QualityMode::Compatibility ? "compatibility"
                                                                        : "custom")},
        });
    }

    lr::VideoConfig ReadQuality(const Map& Args, lr::VideoConfig Value)
    {
        Value.MaxWidth = Limit(Args, "width", Value.MaxWidth, 320, 7680);
        Value.MaxHeight = Limit(Args, "height", Value.MaxHeight, 180, 7680);
        Value.Fps = Limit(Args, "fps", Value.Fps, 15, 240);
        Value.NetworkKbps = Limit(Args, "maxKbps", Value.NetworkKbps, 0, lr::MaxNetworkKbps);
        if (Value.NetworkKbps && Value.NetworkKbps < 1000)
            throw std::runtime_error("网络限速最低为 1 Mbps。");
        const auto Codec = Text(Args, "codec");
        if (!Codec.empty())
        {
            if (Codec == "h264")
                Value.Codec = lr::VideoCodec::H264;
            else if (Codec == "hevc")
                Value.Codec = lr::VideoCodec::Hevc;
            else if (Codec == "av1")
                Value.Codec = lr::VideoCodec::Av1;
            else
                throw std::runtime_error("请选择 H.264、H.265 或 AV1。");
        }
        Value.Kbps = Limit(Args, "bitrateKbps", Value.Kbps, 500, lr::MaxRequestedVideoKbps);
        Value.JitterMs = Limit(Args, "jitterMs", Value.JitterMs, 10, 300);
        if (Provided(Args, "software"))
            Value.Software = Toggle(Args, "software");
        if (Provided(Args, "virtualDisplay"))
            Value.VirtualDisplay = Toggle(Args, "virtualDisplay");
        const auto Color = Text(Args, "color");
        if (!Color.empty())
        {
            if (Color == "automatic" || Color == "auto")
                Value.Color = lr::VideoColor::Automatic;
            else if (Color == "sdr")
                Value.Color = lr::VideoColor::Sdr;
            else if (Color == "hdr10")
                Value.Color = lr::VideoColor::Hdr10;
            else
                throw std::runtime_error("请选择自动、SDR 或 HDR10。");
        }
        if (Value.Codec == lr::VideoCodec::H264 && Value.Color != lr::VideoColor::Sdr)
            throw std::runtime_error("HDR 和自动色彩需要 AV1。H.264 可使用 SDR。");
        if (Value.Software &&
            (Value.Codec != lr::VideoCodec::H264 || Value.MaxWidth > 1280 || Value.MaxHeight > 720 ||
                Value.Fps > 30))
            throw std::runtime_error("软件兼容模式使用 H.264 SDR，最高 1280×720、30 帧。");
        try
        {
            lr::MakeAdvancedConnect({lr::VideoForWire(Value), {}});
        }
        catch (const lr::ProtocolError&)
        {
            throw std::runtime_error("该分辨率和帧率组合不可用。请选择偶数尺寸或降低画质。");
        }
        return Value;
    }

    lr::QualityPolicy ReadPolicy(const Map& Args, lr::QualityPolicy Policy)
    {
        if (Provided(Args, "sizeMode"))
        {
            const auto Mode = Text(Args, "sizeMode");
            if (Mode == "fixed")
                Policy.SizeMode = lr::VideoSizeMode::Fixed;
            else if (Mode == "viewport")
                Policy.SizeMode = lr::VideoSizeMode::Viewport;
            else if (Mode == "source")
                Policy.SizeMode = lr::VideoSizeMode::Source;
            else
                throw std::runtime_error("请选择有效的分辨率来源。");
        }
        if (Provided(Args, "adaptFps"))
            Policy.AdaptFps = Toggle(Args, "adaptFps");
        if (Provided(Args, "adaptSize"))
            Policy.AdaptSize = Toggle(Args, "adaptSize");
        if (Provided(Args, "adaptBitrate"))
            Policy.AdaptBitrate = Toggle(Args, "adaptBitrate");
        return Policy;
    }

    const char* PhaseName(lr::Phase Phase)
    {
        switch (Phase)
        {
        case lr::Phase::Authenticating:
            return "authenticating";
        case lr::Phase::Confirmation:
            return "confirmation";
        case lr::Phase::Negotiating:
            return "negotiating";
        case lr::Phase::Streaming:
            return "streaming";
        case lr::Phase::Reconnecting:
            return "reconnecting";
        default:
            return "disconnected";
        }
    }

    Value EncodeFile(const lr::FileProgress& File)
    {
        constexpr std::array Names{"idle", "queued", "awaitingPeer", "incoming", "sending", "receiving",
            "complete", "declined", "cancelled", "failed"};
        return Value(Map{
            {Value("id"), Value(static_cast<std::int64_t>(File.Id))},
            {Value("stage"), Value(Names.at(static_cast<unsigned>(File.Phase)))},
            {Value("name"), Value(File.Name)},
            {Value("size"), Value(static_cast<std::int64_t>(File.Total))},
            {Value("completed"), Value(static_cast<std::int64_t>(File.Transferred))},
            {Value("kbps"), Value(static_cast<int>(File.Kbps))},
            {Value("incoming"),
                Value(File.Phase == lr::FilePhase::Incoming || File.Phase == lr::FilePhase::Receiving)},
        });
    }

    std::optional<std::filesystem::path> SelectFile(HWND Owner, const std::optional<std::wstring>& Suggested,
        Microsoft::WRL::ComPtr<IFileDialog>& Dialog, const bool& Closing)
    {
        using Microsoft::WRL::ComPtr;
        auto Check = [](HRESULT Result)
        {
            if (FAILED(Result))
                throw std::runtime_error("无法打开文件选择器。");
        };
        Check(CoCreateInstance(Suggested ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(Dialog.GetAddressOf())));
        FILEOPENDIALOGOPTIONS Options{};
        Check(Dialog->GetOptions(&Options));
        Check(Dialog->SetOptions(Options | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR |
            (Suggested ? FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST : FOS_FILEMUSTEXIST)));
        if (Suggested)
            Check(Dialog->SetFileName(Suggested->c_str()));
        if (Closing)
            return {};
        const auto Result = Dialog->Show(Owner);
        TraceStartup("file.picker.show.return");
        if (Result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
            return {};
        Check(Result);
        ComPtr<IShellItem> Item;
        Check(Dialog->GetResult(Item.GetAddressOf()));
        PWSTR Path = nullptr;
        Check(Item->GetDisplayName(SIGDN_FILESYSPATH, &Path));
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> Owned(Path, CoTaskMemFree);
        return std::filesystem::path(Owned.get());
    }

    struct DeviceRow
    {
        std::string Id;
        std::string Name;
        std::string System;
        lr::Address Address;
        bool Trusted = false;
        bool Nearby = false;
        bool Hub = false;
        bool Pinned = false;
        bool Direct = false;
        std::int64_t LastConnected = 0;
        bool Account = false;
        bool AccountOnline = false;
        bool TrustedLanDirect = false;

        Value Encode() const
        {
            return Value(Map{
                {Value("id"), Value(Id)},
                {Value("name"), Value(Name)},
                {Value("system"), Value(System)},
                {Value("address"), Value(Address.Ip.Value ? Address.Ip.Str() : std::string{})},
                {Value("trusted"), Value(Trusted)},
                {Value("nearby"), Value(Nearby)},
                {Value("hub"), Value(Hub)},
                {Value("pinned"), Value(Pinned)},
                {Value("direct"), Value(Direct)},
                {Value("lastConnected"), Value(LastConnected)},
                {Value("account"), Value(Account)},
                {Value("accountOnline"), Value(AccountOnline)},
                {Value("trustedLanDirect"), Value(TrustedLanDirect)},
            });
        }
    };

    struct ViewerTarget
    {
        lr::Digest Peer;
        lr::Address Address;
        win::ConnectionOrigin Origin;
        std::optional<lr::Digest> AssistanceKey;
        std::string Name;
        bool LanAccount = false;
        bool TrustedLan = false;
    };

    struct FilePickerRequest
    {
        std::uint64_t Generation;
        std::uint64_t Id;
        bool Receiving;
    };

} // namespace

struct WorkspaceBridge::State
{
    explicit State(flutter::BinaryMessenger* Messenger, HWND Hwnd, bool InstalledWorker)
        : Window(Hwnd), Receiver(InstalledWorker),
          HasInstalledReceiver(!Receiver && win::InstalledReceiverAvailable()),
          InstalledReception(
              HasInstalledReceiver && win::IsInstalledReceiverDirectory(ExecutableDirectory())),
          MachineAgent(InstalledReception &&
              std::filesystem::is_regular_file(ExecutableDirectory() / L"LanRemoteReceiverAgent.exe")),
          ReceiverPage(Hwnd), Wake(std::make_shared<WorkspaceWake>(Hwnd)),
          Channel(Messenger, "lanremote/workspace", &flutter::StandardMethodCodec::GetInstance()),
          Appearance(Messenger, "lanremote/appearance", &flutter::StandardMethodCodec::GetInstance()),
          Events(Messenger, "lanremote/workspace/events", &flutter::StandardMethodCodec::GetInstance())
    {
        Appearance.SetMethodCallHandler(
            [this](const auto& Call, auto Result)
            {
                try
                {
                    if (Call.method_name() == "read")
                    {
                        const auto Mode =
                            lr::String(lr::LoadUserSettings(win::AppDataDirectory() / L"appearance.bin"));
                        Result->Success(Mode == "light" || Mode == "dark" || Mode == "system" ? Value(Mode) : Value());
                    }
                    else if (Call.method_name() == "write")
                    {
                        const auto* Mode =
                            Call.arguments() ? std::get_if<std::string>(Call.arguments()) : nullptr;
                        if (!Mode || (*Mode != "light" && *Mode != "dark" && *Mode != "system"))
                            throw std::runtime_error("请选择有效的主题。");
                        lr::SaveUserSettings(win::AppDataDirectory() / L"appearance.bin", lr::ToBytes(*Mode));
                        Result->Success();
                    }
                    else if (Call.method_name() == "accent")
                    {
                        DWORD Abgr = 0;
                        DWORD Size = sizeof(Abgr);
                        int32_t Argb = static_cast<int32_t>(0xFF0078D4u);
                        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
                                L"AccentColor", RRF_RT_REG_DWORD, nullptr, &Abgr, &Size) == ERROR_SUCCESS)
                        {
                            const uint32_t R = Abgr & 0xFFu;
                            const uint32_t G = (Abgr >> 8) & 0xFFu;
                            const uint32_t B = (Abgr >> 16) & 0xFFu;
                            Argb = static_cast<int32_t>(0xFF000000u | (R << 16) | (G << 8) | B);
                        }
                        Result->Success(Value(Argb));
                    }
                    else if (Call.method_name() == "transparency")
                    {
                        HIGHCONTRASTW Contrast{sizeof(Contrast)};
                        bool Enabled = true;
                        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(Contrast), &Contrast, 0) &&
                            (Contrast.dwFlags & HCF_HIGHCONTRASTON))
                        {
                            Enabled = false;
                        }
                        else
                        {
                            DWORD Value = 1;
                            DWORD Size = sizeof(Value);
                            if (RegGetValueW(HKEY_CURRENT_USER,
                                    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                    L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &Value, &Size) ==
                                ERROR_SUCCESS)
                            {
                                Enabled = Value != 0;
                            }
                        }
                        Result->Success(Value(Enabled));
                    }
                    else if (Call.method_name() == "apply")
                    {
                        const auto* Dark = Call.arguments() ? std::get_if<bool>(Call.arguments()) : nullptr;
                        if (!Dark)
                            throw std::runtime_error("无法识别窗口主题。");
                        DarkMode = *Dark;
                        const BOOL Immersive = DarkMode;
                        DwmSetWindowAttribute(Window, DWMWA_USE_IMMERSIVE_DARK_MODE, &Immersive,
                            sizeof(Immersive));
                        if (Viewer)
                            Viewer->SetDarkTheme(DarkMode);
                        for (auto& [Id, Sub] : DetachedWindows)
                        {
                            if (Sub)
                                Sub->SetDarkTheme(DarkMode);
                        }
                        Result->Success();
                    }
                    else
                    {
                        Result->NotImplemented();
                    }
                }
                catch (const std::exception&)
                {
                    Result->Error("appearanceUnavailable", "无法读取或保存窗口主题。请重试。");
                }
            });
        Channel.SetMethodCallHandler(
            [this](const auto& Call, auto Result)
            {
                try
                {
                    if (Call.method_name() == "openInstalledReceiver")
                    {
                        if (!HasInstalledReceiver || !ReceiverPage.Open())
                            throw std::runtime_error("被控服务还未就绪。请确认本机已登录，稍后重试。");
                        Result->Success();
                        return;
                    }
                    if (Receiver && Call.method_name() == "closeInstalledReceiver")
                    {
                        ShowReceiver(false);
                        Result->Success();
                        return;
                    }
                    Initialize();
                    if (Call.method_name() == "snapshot")
                    {
                        const auto Current = Service->Snapshot();
                        RefreshDiscovery(Current);
                        Result->Success(Snapshot(Current));
                    }
                    else if (Call.method_name() == "joinRelay")
                    {
                        JoinRelay(Call.arguments(), Result);
                    }
                    else if (Call.method_name() == "installVirtualDisplay")
                    {
                        InstallVirtualDisplay(Result);
                    }
                    else if (Command(Call.method_name(), Call.arguments()))
                    {
                        Result->Success();
                        Wake->Post();
                    }
                    else
                    {
                        Result->NotImplemented();
                    }
                }
                catch (const std::exception& Error)
                {
                    Result->Error("invalidOperation", win::Utf8(win::StatusText(Error.what())),
                        Value(Map{{Value("installedReceiverAvailable"), Value(HasInstalledReceiver)}}));
                }
            });
        using StreamError = std::unique_ptr<flutter::StreamHandlerError<Value>>;
        Events.SetStreamHandler(std::make_unique<flutter::StreamHandlerFunctions<Value>>(
            [this](const Value*, std::unique_ptr<flutter::EventSink<Value>>&& Subscriber) -> StreamError
            {
                try
                {
                    Initialize();
                    Sink = std::move(Subscriber);
                    LastSnapshot.reset();
                    Wake->Post();
                    return {};
                }
                catch (const std::exception& Error)
                {
                    return std::make_unique<flutter::StreamHandlerError<Value>>("workspaceUnavailable",
                        win::Utf8(win::StatusText(Error.what())), nullptr);
                }
            },
            [this](const Value*) -> StreamError
            {
                Sink.reset();
                LastSnapshot.reset();
                return {};
            }));
    }

    ~State()
    {
        Closing = true;
        QualityWindow.reset();
        Wake->Stop();
        Events.SetStreamHandler(nullptr);
        Channel.SetMethodCallHandler(nullptr);
        Appearance.SetMethodCallHandler(nullptr);
        Sink.reset();
        KillTimer(Window, DiscoveryTimer);
        KillTimer(Window, PairingCountdown);
        KillTimer(Window, ConnectionDeadline);
        KillTimer(Window, ReceptionRetry);
        KillTimer(Window, ReceiverNetworkRefresh);
        KillTimer(Window, ReceiverStatusPoll);
        if (KeepAwake_)
        {
            SetThreadExecutionState(ES_CONTINUOUS);
        }
        WTSUnRegisterSessionNotification(Window);
        if (LanInterfacesPoll_.valid())
        {
            try
            {
                LanInterfacesPoll_.wait();
            }
            catch (...)
            {
            }
        }
        MediaWarmup_ = {};
        Discovery.reset();
        Service.reset();
        DetachedWindows.clear();
        Viewer.reset();
    }

    void Initialize()
    {
        if (Service)
            return;
        TraceStartup("workspace.initialize.begin");
        Profile = win::AppDataDirectory();
        Machine = win::ComputerName();
        Internet = win::LoadInternet(Profile / L"internet.bin");
        Preferences = win::LoadDevicePreferences(Profile / L"device-preferences.bin");
        DefaultQuality = win::LoadQuality(Profile / L"video-settings.txt", &DefaultPolicy);
        try
        {
            const auto Saved = lr::LoadUserSettings(Profile / L"session-ui.bin");
            if (Saved.size() == 6 && Saved[0] == 1 &&
                Saved[1] <= static_cast<unsigned>(win::SessionLaunch::Remember) &&
                std::ranges::all_of(std::span(Saved).subspan(2), [](auto Value) { return Value < 2; }))
            {
                SessionUi = {static_cast<win::SessionLaunch>(Saved[1]), Saved[2] != 0, Saved[3] != 0,
                    Saved[4] != 0, Saved[5] != 0};
            }
        }
        catch (const std::exception&)
        {
            SessionUi = {};
        }
        std::ifstream(Profile / L"file-speed.txt") >> FileLimitKbps;
        if (FileLimitKbps && (FileLimitKbps < 32 || FileLimitKbps > lr::MaxNetworkKbps))
            FileLimitKbps = 0;
        // 被控端默认始终共享系统声音，由主控端决定是否收听或静音。
        HostAudio = true;
        VirtualAllowed = true;
        ScreenModesAllowed = true;
        ScreenScalingAllowed = true;
        VirtualStatus = win::ProbeVirtualDisplay();
        const auto Registry = Profile / L"gst-registry-flutter-1.28.9-x64.bin";
        const auto GstRoot = ExecutableDirectory() / L"gstreamer";
        const auto GstPlugins = GstRoot / L"lib" / L"gstreamer-1.0";
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        SetEnvironmentVariableW(L"GST_REGISTRY", Registry.c_str());
        if (std::filesystem::is_directory(GstPlugins))
        {
            SetEnvironmentVariableW(L"GST_PLUGIN_PATH", nullptr);
            SetEnvironmentVariableW(L"GST_PLUGIN_PATH_1_0", nullptr);
            SetEnvironmentVariableW(L"GST_PLUGIN_SYSTEM_PATH_1_0", GstPlugins.c_str());
            SetEnvironmentVariableW(L"GST_REGISTRY_UPDATE", L"yes");
            SetEnvironmentVariableW(L"GST_REGISTRY_FORK", L"no");
        }
        TraceStartup("workspace.gstreamer.async");
        // 异步预热 GStreamer，消除主窗口冷启动卡顿（首次连接通过 std::call_once 自动同步等待就绪）。
        MediaWarmup_ = std::jthread([GstRoot](std::stop_token)
        {
            try
            {
                lr::media::Initialize(GstRoot);
            }
            catch (const std::exception&)
            {
            }
        });
        win::DesktopOptions Options;
        Options.ClipboardOwner = Window;
        Options.Internet = Internet;
        Options.ReceiveAudio = true;
        Options.ShareAudio = true;
        Options.PreferUnifiedNvenc = true;
        Options.ListDisplays = true;
        Options.FileTransfer = !Receiver;
        Options.AdaptiveFallback = true;
        Options.FileLimitKbps = FileLimitKbps;
        Options.AllowVirtualDisplay = !Receiver && VirtualAllowed;
        Options.AllowScreenModes = !Receiver && ScreenModesAllowed;
        Options.AllowScreenScaling = !Receiver && ScreenScalingAllowed;
        Options.RequireLocalConsent = Receiver;
        Options.ManagedReceiver = Receiver;
        Options.DefaultClipboardShare = true;
        Options.AutoDirectNewPeers = true;
        Options.AutoApproveDirectSessions = !Receiver;
        if (MachineAgent)
        {
            // 安装/升级/开机后后台接收代理可能正在拉起命名管道，短退避重试避免冷启动偶发失败。
            for (int Attempt = 0; Attempt < 45; ++Attempt)
            {
                Options.MachineIdentity = ReadReceiverIdentity();
                if (Options.MachineIdentity)
                {
                    break;
                }
                if (Attempt + 1 < 45)
                {
                    Sleep(100);
                }
            }
            if (!Options.MachineIdentity)
            {
                // 若后台服务已停止或管道暂不可用，降级为本进程身份以保证客户端可正常打开与发起远控。
                MachineAgent = false;
                LocalStatus = "未能连接到本机后台接收服务，请确认 LanRemoteReceiver 服务已启动。";
            }
            else
            {
                Managed_ = ReadReceiverSnapshot();
                if (Managed_)
                {
                    Options.MachinePeers = Managed_->State.Peers;
                    if (Managed_->CanManage)
                    {
                        if (auto Shared = ReadReceiverNetwork())
                        {
                            Internet = std::move(*Shared);
                            Options.Internet = Internet;
                        }
                    }
                }
                Options.StoreMachinePeer = StoreReceiverPeer;
            }
        }
        const auto Notify = [Signal = std::weak_ptr(Wake)]() noexcept
        {
            if (const auto Alive = Signal.lock())
                Alive->Post();
        };
        Options.StateChanged = Notify;
        auto DiscoveryService = std::make_unique<win::DiscoveryService>(Notify);
        auto DesktopService = std::make_unique<win::DesktopService>(Profile, Machine, Options);
        Discovery = std::move(DiscoveryService);
        Service = std::move(DesktopService);
        WTSRegisterSessionNotification(Window, NOTIFY_FOR_THIS_SESSION);
        RefreshDiscovery(Service->Snapshot(), true);
        try
        {
            const auto SavedTrustedLan = lr::String(lr::LoadUserSettings(Profile / L"trusted-lan-direct.bin"));
            Service->SetTrustedLanDirect(SavedTrustedLan != "disabled");
        }
        catch (const std::exception&)
        {
            Service->SetTrustedLanDirect(true);
        }
        Service->SetUnattendedAccess(true);
        if (Receiver)
        {
            RestoreReception();
        }
        else if (!InstalledReception && !MachineAgent)
        {
            bool AutoReceive = true;
            try
            {
                const auto Saved = lr::String(lr::LoadUserSettings(Profile / L"receiving-enabled.bin"));
                if (Saved == "disabled")
                    AutoReceive = false;
            }
            catch (const std::exception&)
            {
            }
            if (AutoReceive && !Networks.empty())
            {
                std::optional<lr::IPv4> PreferredIp;
                try
                {
                    PreferredIp = lr::IPv4::Parse(
                        lr::String(lr::LoadUserSettings(Profile / L"preferred-interface.bin")));
                }
                catch (const std::exception&)
                {
                }
                auto Chosen = PreferredIp
                    ? std::ranges::find(Networks, *PreferredIp, &win::Interface::Address)
                    : Networks.end();
                if (Chosen == Networks.end())
                    Chosen = Networks.begin();
                Service->Listen(*Chosen);
            }
        }
        SetTimer(Window, DiscoveryTimer, 20000, nullptr);
        if (MachineAgent)
        {
            const auto [CachedUser, CachedSecret] = Service->AccountLanCredentials();
            if (CachedSecret && !CachedUser.empty())
            {
                (void)SyncReceiverAccount(CachedUser, CachedSecret);
                SyncedAccountUser_ = CachedUser;
                SyncedAccountSecret_ = CachedSecret;
            }
            PollMachineReceiver();
            SetTimer(Window, ReceiverStatusPoll, 750, nullptr);
        }
        TraceStartup("workspace.initialize.done");
    }

    bool PollMachineReceiver()
    {
        bool Updated = false;
        if (ReceiverPoll_.valid())
        {
            if (ReceiverPoll_.wait_for(0s) != std::future_status::ready)
            {
                return false;
            }
            Managed_ = ReceiverPoll_.get();
            Updated = true;
            if (Managed_ && Managed_->Fingerprint == Service->Fingerprint())
            {
                Service->RefreshMachinePeers(Managed_->State.Peers);
            }
        }
        ReceiverPoll_ = std::async(std::launch::async, ReadReceiverSnapshot);
        return Updated;
    }

    auto WithMachineReceiver(win::DesktopState State) const -> win::DesktopState
    {
        if (!MachineAgent)
        {
            return State;
        }
        if (!Managed_)
        {
            if (State.Status.empty() && LocalStatus.empty())
            {
                State.Status = "本机接收服务暂不可用。";
            }
            return State;
        }
        const auto& Reception = Managed_->State;
        State.Accepting = Reception.Accepting;
        State.LanListening = Reception.LanListening;
        State.HubOnline = State.HubOnline || Reception.HubOnline;
        State.Network = Reception.Network;
        State.UnattendedAccessEnabled = Reception.UnattendedAccessEnabled;
        State.SecureDesktopEnabled = Reception.SecureDesktopEnabled;
        State.TrustedLanDirectEnabled = Reception.TrustedLanDirectEnabled;
        State.ShortPairingCode = Reception.ShortPairingCode;
        State.PairUntil = Reception.PairUntil;
        State.PairingPermanent = Reception.PairingPermanent;
        State.PairingReusable = Reception.PairingReusable;
        if (!State.Confirmation)
        {
            State.Confirmation = Reception.Confirmation;
        }
        if (State.Session.Phase == lr::Phase::Disconnected && Reception.Session.Hosting)
        {
            State.Session = Reception.Session;
        }
        for (const auto& Peer : Reception.Peers)
        {
            if (const auto Local = std::ranges::find(State.Peers, Peer.Fingerprint, &lr::Peer::Fingerprint);
                Local == State.Peers.end())
            {
                State.Peers.push_back(Peer);
            }
            else
            {
                Local->Direct = Peer.Direct;
            }
        }
        if (!Managed_->CanManage && State.Status.empty() && LocalStatus.empty())
        {
            State.Status = "当前 Windows 帐户未获本机接收管理授权。";
        }
        return State;
    }

    void RestoreReception(bool Refresh = false, bool NetworkChanged = false)
    {
        const auto Path = Profile / L"receiver-interface.bin";
        if (!ReceptionPreferenceRead_)
        {
            try
            {
                ReceptionPreference_ = win::ReceiverInterfacePreference::Decode(
                    lr::String(lr::LoadUserSettings(Path)));
                ReceptionPreferenceRead_ = true;
            }
            catch (const std::system_error&)
            {
                LocalStatus = "暂时无法读取接收网卡设置。";
                SetTimer(Window, ReceptionRetry, 2000, nullptr);
                return;
            }
            catch (const std::exception&)
            {
                LocalStatus = "接收网卡设置无效，请重新选择。";
                KillTimer(Window, ReceptionRetry);
                return;
            }
        }
        const auto Current = Service->Snapshot();
        if (!ReceptionPreference_ || (Current.Accepting && !NetworkChanged))
        {
            KillTimer(Window, ReceptionRetry);
            return;
        }
        SetTimer(Window, ReceptionRetry, 2000, nullptr);
        if (Refresh)
        {
            RefreshDiscovery(Current, true, NetworkChanged);
        }
        if (const auto* Network = ReceptionPreference_->Find(Networks, AdapterGuid))
        {
            const auto& Bound = Current.Network;
            const bool SameInterface = Bound && Bound->Index == Network->Index &&
                Bound->Address == Network->Address && Bound->Prefix == Network->Prefix;
            if (SameInterface)
            {
                Service->RefreshHubRegistration();
            }
            else
            {
                Service->Listen(*Network);
            }
            if (ReceptionPreference_->Adapter.empty())
            {
                auto Guid = AdapterGuid(Network->Index);
                if (!Guid.empty())
                {
                    ReceptionPreference_->Adapter = std::move(Guid);
                    try
                    {
                        lr::SaveUserSettings(Path, lr::ToBytes(ReceptionPreference_->Encode()));
                    }
                    catch (const std::exception&)
                    {
                        LocalStatus = "已开启接收，但无法保存网卡标识。";
                    }
                }
            }
        }
        else if (Current.Accepting)
        {
            Service->Listen(std::nullopt);
        }
    }

    void UpdateKeepAwake(const win::DesktopState& Current)
    {
        const bool ShouldKeepAwake =
            Receiver && ReceptionPreference_.has_value() && Current.UnattendedAccessEnabled;
        if (ShouldKeepAwake != KeepAwake_)
        {
            const auto Flags = ShouldKeepAwake ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS;
            if (SetThreadExecutionState(Flags))
            {
                KeepAwake_ = ShouldKeepAwake;
            }
        }
    }

    void UpdateInputPause()
    {
        // 仅在本地弹出系统文件选择框时暂停输入，避免主窗口/管理窗口可见导致误触发"无法输入"提示。
        if (Service)
            Service->SetLocalInteraction(FileDialog);
    }

    void ShowReceiver(bool Visible, HWND Workspace = nullptr)
    {
        if (!Receiver)
            return;
        ReceiverPage.Bind(Workspace);
        if (Visible)
        {
            ShowWindow(Window, IsIconic(Window) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(Window);
        }
        else
        {
            ShowWindow(Window, SW_HIDE);
            UpdateInputPause();
        }
        ReceiverPage.Publish(Visible);
    }

    void RefreshDiscovery(const win::DesktopState& State, bool Force = false, bool Sync = false)
    {
        if (LanInterfacesPoll_.valid() &&
            LanInterfacesPoll_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            try
            {
                Networks = LanInterfacesPoll_.get();
                Discovery->Browse(Networks);
            }
            catch (...)
            {
            }
            NextDiscovery = lr::Clock::now() + 20s;
        }
        if (Force || lr::Clock::now() >= NextDiscovery)
        {
            if (Sync || Networks.empty())
            {
                Networks = win::LanInterfaces(Receiver);
                Discovery->Browse(Networks);
                NextDiscovery = lr::Clock::now() + 20s;
            }
            else if (!LanInterfacesPoll_.valid())
            {
                // 将耗时的 COM 网卡/防火墙探测移至后台异步执行，彻底消除 UI 线程每 20s 的 50~300ms 冻结。
                LanInterfacesPoll_ = std::async(std::launch::async,
                    [IsReceiver = Receiver, WakeRef = Wake]()
                    {
                        auto List = win::LanInterfaces(IsReceiver);
                        if (WakeRef)
                            WakeRef->Post();
                        return List;
                    });
                NextDiscovery = lr::Clock::now() + 20s;
            }
        }
        const auto Network = State.LanListening ? State.Network : std::nullopt;
        const auto Address = Network ? std::optional(Network->Address) : std::nullopt;
        if (Address != Advertised || State.Account.LanTag != AdvertisedAccountTag_ ||
            State.TrustedLanDirectEnabled != AdvertisedTrustedLanDirect_)
        {
            Discovery->Advertise(Network, Machine, Service->Fingerprint(), State.Account.LanTag,
                State.TrustedLanDirectEnabled);
            Advertised = Address;
            AdvertisedAccountTag_ = State.Account.LanTag;
            AdvertisedTrustedLanDirect_ = State.TrustedLanDirectEnabled;
        }
    }

    bool LanPairingRestricted(const win::DesktopState& State) const
    {
        if (!Receiver)
            return false;
        const auto Selected = State.Network
            ? std::ranges::find(Networks, State.Network->Address, &win::Interface::Address)
            : Networks.begin();
        return Selected != Networks.end() && Selected->InboundFirewallBlocked;
    }

    List Devices(const win::DesktopState& State) const
    {
        std::vector<DeviceRow> Rows;
        const auto Discovered = Discovery->Devices();
        for (const auto& Peer : State.Peers)
        {
            const auto Known = FindNearby(Discovered, Peer.Fingerprint,
                Peer.HubCertificate ? std::nullopt : std::optional(Peer.Address));
            const auto Saved = Preferences.find(Peer.Fingerprint);
            const auto Prefs = Saved == Preferences.end() ? win::DevicePreference{} : Saved->second;
            const auto FallbackSystem =
                Peer.Name == "LanRemote Mobile" ? "Mobile" : "Windows";
            Rows.push_back({lr::Hex(Peer.Fingerprint), Prefs.Alias.empty() ? Peer.Name : Prefs.Alias,
                Known == Discovered.end() ? FallbackSystem : Known->System,
                Known == Discovered.end() ? Peer.Address : Known->Address, true, Known != Discovered.end(),
                Peer.HubCertificate.has_value(), Prefs.Pinned, Peer.Direct, Prefs.LastConnected});
        }
        for (const auto& Device : State.Account.Devices)
        {
            if (Device.Fingerprint == Service->Fingerprint())
                continue;
            const auto Id = lr::Hex(Device.Fingerprint);
            const auto Nearby = FindNearby(Discovered, Device.Fingerprint);
            const auto Row = std::ranges::find(Rows, Id, &DeviceRow::Id);
            if (Row != Rows.end())
            {
                Row->Account = true;
                Row->AccountOnline = Device.Online;
                if (Nearby != Discovered.end())
                {
                    Row->Nearby = true;
                    Row->Address = Nearby->Address;
                }
            }
            else
            {
                const auto Saved = Preferences.find(Device.Fingerprint);
                const auto Prefs = Saved == Preferences.end() ? win::DevicePreference{} : Saved->second;
                Rows.push_back({Id, Prefs.Alias.empty() ? Device.Name : Prefs.Alias, "Windows",
                    Nearby == Discovered.end() ? lr::Address{} : Nearby->Address, false,
                    Nearby != Discovered.end(), false, Prefs.Pinned, false, Prefs.LastConnected, true,
                    Device.Online});
            }
        }
        for (const auto& Device : Discovered)
        {
            if (Device.Fingerprint == Service->Fingerprint() ||
                std::ranges::any_of(Networks,
                    [&](const auto& Item) { return Item.Address == Device.Address.Ip; }))
                continue;
            const bool SameAccountLan = Device.Fingerprint.has_value() &&
                State.Account.LanTag.has_value() && Device.AccountTag == State.Account.LanTag;
            const auto Existing = std::ranges::find_if(Rows,
                [&](const auto& Item)
                {
                    return (Device.Fingerprint && Item.Id == lr::Hex(*Device.Fingerprint)) ||
                        Item.Address == Device.Address;
                });
            if (Existing != Rows.end())
            {
                Existing->Nearby = true;
                Existing->Address = Device.Address;
                Existing->TrustedLanDirect = Existing->TrustedLanDirect || Device.TrustedLanDirect;
                if (SameAccountLan)
                {
                    Existing->Account = true;
                    Existing->AccountOnline = true;
                }
                continue;
            }
            if (SameAccountLan || (Device.TrustedLanDirect && Device.Fingerprint.has_value()))
            {
                const auto Saved = Preferences.find(*Device.Fingerprint);
                const auto Prefs = Saved == Preferences.end() ? win::DevicePreference{} : Saved->second;
                Rows.push_back({lr::Hex(*Device.Fingerprint), Prefs.Alias.empty() ? Device.Name : Prefs.Alias,
                    Device.System, Device.Address, false, true, false, Prefs.Pinned, false,
                    Prefs.LastConnected, SameAccountLan, SameAccountLan, Device.TrustedLanDirect});
            }
            else
            {
                Rows.push_back(
                    {Device.Address.Ip.Str(), Device.Name, Device.System, Device.Address, false, true});
            }
        }
        std::ranges::stable_sort(Rows,
            [](const auto& A, const auto& B)
            {
                return std::tuple{A.Pinned, A.Trusted || A.Account, A.LastConnected, A.Nearby} >
                    std::tuple{B.Pinned, B.Trusted || B.Account, B.LastConnected, B.Nearby};
            });
        List Result;
        for (const auto& Row : Rows)
            Result.emplace_back(Row.Encode());
        return Result;
    }

    static std::vector<win::DiscoveredDevice>::const_iterator FindNearby(
        const std::vector<win::DiscoveredDevice>& Devices, lr::Digest Id,
        std::optional<lr::Address> LegacyAddress = {})
    {
        const auto Known = std::ranges::find(Devices, std::optional(Id), &win::DiscoveredDevice::Fingerprint);
        if (Known != Devices.end() || !LegacyAddress)
            return Known;
        return std::ranges::find_if(Devices,
            [&](const auto& Device) { return !Device.Fingerprint && Device.Address == *LegacyAddress; });
    }

    Value Snapshot(const win::DesktopState& State) const
    {
        const auto& Session = State.Session;
        List Interfaces;
        for (const auto& Network : Networks)
            Interfaces.emplace_back(Network.Address.Str());
        const auto Selected = State.Network ? State.Network->Address.Str()
            : Networks.empty()              ? std::string{}
                                            : Networks.front().Address.Str();
        auto Code = State.ShortPairingCode;
        if (Code.empty() && State.Pairing && !State.PublishingShortPairingCode)
        {
            Code = State.Pairing->Str();
        }
        std::int64_t Seconds = 0;
        if (!Code.empty())
        {
            Seconds = State.PairingPermanent
                ? -1
                : std::max<std::int64_t>(0,
                      std::chrono::ceil<std::chrono::seconds>(State.PairUntil - lr::Clock::now()).count());
        }
        List Terminals;
        for (const auto& Item : State.Terminals)
        {
            Terminals.emplace_back(Map{{Value("id"), Value(static_cast<std::int64_t>(Item.Id))},
                {Value("pid"), Value(static_cast<std::int64_t>(Item.Pid))}, {Value("peer"), Value(Item.Peer)},
                {Value("attached"), Value(Item.Attached)}});
        }
        Value Approval;
        if (State.Confirmation)
        {
            const auto& Request = *State.Confirmation;
            Approval = Value(Map{{Value("id"), Value(static_cast<std::int64_t>(Request.Id))},
                {Value("name"), Value(Request.Peer.Name)}, {Value("pairing"), Value(Request.Pairing)},
                {Value("filesOnly"), Value(Request.Tool == win::SessionTool::Files)},
                {Value("terminalOnly"), Value(Request.Tool == win::SessionTool::Terminal)},
                {Value("directory"), Value(Request.Directory)},
                {Value("viewOnly"), Value(Request.Tool == win::SessionTool::View)},
                {Value("clipboardRead"), Value(Request.Tool == win::SessionTool::ClipboardRead)},
                {Value("clipboardWrite"), Value(Request.Tool == win::SessionTool::ClipboardWrite)},
                {Value("assistance"), Value(Request.Origin == win::ConnectionOrigin::Assistance)},
                {Value("fingerprint"), Value(lr::Hex(Request.Peer.Fingerprint))}});
        }
        const auto Phase = Session.Phase;
        const auto Monitor = MonitorFromWindow(
            Viewer && Viewer->VideoHandle() ? static_cast<HWND>(Viewer->VideoHandle()) : Window,
            MONITOR_DEFAULTTONEAREST);
        MONITORINFO Display{};
        Display.cbSize = sizeof(Display);
        GetMonitorInfoW(Monitor, &Display);
        return Value(Map{
            {Value("machine"), Value(Machine)},
            {Value("devices"), Value(Devices(State))},
            {Value("interfaces"), Value(Interfaces)},
            {Value("interface"), Value(Selected)},
            {Value("accepting"), Value(State.Accepting)},
            {Value("installedReception"), Value(InstalledReception && !MachineAgent)},
            {Value("installedReceiverAvailable"), Value(HasInstalledReceiver && !MachineAgent)},
            {Value("supportsUnattendedAccess"), Value(Receiver || (Managed_ && Managed_->CanManage))},
            {Value("unattendedAccessEnabled"), Value(State.UnattendedAccessEnabled)},
            {Value("trustedLanDirectEnabled"), Value(State.TrustedLanDirectEnabled)},
            {Value("accessPasswordEnabled"), Value(State.AccessPasswordEnabled)},
            {Value("accessLocked"), Value(State.AccessLocked)},
            {Value("supportsSecureDesktop"), Value(Managed_ && Managed_->CanManage)},
            {Value("secureDesktopEnabled"), Value(State.SecureDesktopEnabled)},
            {Value("lanPairingRestricted"), Value(LanPairingRestricted(State))},
            // 安装版代理的 PAIR LAN 使用固定的短期码，便携版可指定有效期。
            {Value("canChooseLanCodeDuration"), Value(!MachineAgent)},
            {Value("autoApprovesPairing"), Value(!Receiver && !InstalledReception)},
            {Value("pairingCode"), Value(Code)},
            {Value("pairingCodePending"), Value(State.PublishingShortPairingCode)},
            {Value("pairingSeconds"), Value(Seconds)},
            {Value("pairingPermanent"), Value(State.PairingPermanent)},
            {Value("pairingReusable"), Value(State.PairingReusable)},
            {Value("approval"), Approval},
            {Value("terminals"), Value(std::move(Terminals))},
            {Value("active"), Value(Session.Phase != lr::Phase::Disconnected)},
            {Value("hosting"), Value(Session.Hosting)},
            {Value("filesOnly"), Value(Session.Tool == win::SessionTool::Files)},
            {Value("viewOnly"), Value(Session.Tool == win::SessionTool::View)},
            {Value("session"), Value(win::Utf8(win::PhaseText(Session.Phase)) + " · " + Session.Peer)},
            {Value("phase"), Value(PhaseName(Phase))},
            {Value("generation"), Value(static_cast<std::int64_t>(Session.Generation))},
            {Value("adding"), Value(State.Adding)},
            {Value("pairedDevice"), Value(State.PairedDevice)},
            {Value("errorCode"), Value(State.StatusCode)},
            {Value("clipboardSupported"), Value(Session.ClipboardSupported)},
            {Value("clipSupported"), Value(Session.ClipboardSupported)},
            {Value("clipAllowed"), Value(Session.ClipboardAllowed)},
            {Value("inputBlocked"), Value(Session.InputBlocked)},
            {Value("fileEnabled"), Value(Session.File.Available)},
            {Value("file"), EncodeFile(Session.File)},
            {Value("hostAudio"), Value(HostAudio)},
            {Value("virtualDisplay"), Value(VirtualAllowed)},
            {Value("screenModes"), Value(ScreenModesAllowed && ScreenScalingAllowed)},
            {Value("virtualAvailable"), Value(VirtualStatus == lr::DisplayStatus::Available)},
            {Value("virtualStatus"), Value(static_cast<int>(VirtualStatus))},
            {Value("virtualInstallerAvailable"), Value(VirtualInstallerAvailable_)},
            {Value("sessionPreferences"),
                Value(Map{
                    {Value("launch"), Value(static_cast<int>(SessionUi.Launch))},
                    {Value("panelF8"), Value(SessionUi.PanelWithF8)},
                    {Value("closeF9"), Value(SessionUi.CloseWithF9)},
                    {Value("exitF10"), Value(SessionUi.ExitWithF10)},
                })},
            {Value("quality"), EncodeQuality(DefaultQuality, DefaultPolicy)},
            {Value("sessionQuality"), EncodeQuality(Session.ConfiguredVideo, Session.ConfiguredPolicy)},
            {Value("localQualityPath"), Value(Session.LocalQualityPath)},
            {Value("fileLimitKbps"), Value(static_cast<int>(FileLimitKbps))},
            {Value("clipboardItem"),
                Value(ClipboardPreviewGeneration == Session.Generation ? ClipboardPreview : std::string{})},
            {Value("automaticAdjustment"), Value(Session.AutomaticAdjustment)},
            {Value("account"),
                Value(Map{
                    {Value("user"), Value(State.Account.User)},
                    {Value("busy"), Value(State.Account.Busy)},
                    {Value("online"), Value(State.Account.Online)},
                    {Value("lanTagActive"), Value(State.Account.LanTag.has_value())},
                    {Value("status"), Value(win::Utf8(win::StatusText(State.Account.Status)))},
                })},
            {Value("assistance"),
                Value(Map{
                    {Value("busy"), Value(State.Assistance.Busy)},
                    {Value("enabled"), Value(State.Assistance.Enabled)},
                    {Value("fixed"), Value(State.Assistance.Fixed)},
                    {Value("device"), Value(lr::Hex(Service->Fingerprint()))},
                    {Value("key"),
                        Value(State.Assistance.Key ? lr::Hex(*State.Assistance.Key) : std::string{})},
                    {Value("status"), Value(win::Utf8(win::StatusText(State.Assistance.Status)))},
                    {Value("seconds"),
                        Value(State.Assistance.Key ? std::max<std::int64_t>(0,
                                                         std::chrono::ceil<std::chrono::seconds>(
                                                             State.Assistance.Until - lr::Clock::now())
                                                             .count())
                                                   : 0)},
                })},
            {Value("sourceWidth"), Value(static_cast<int>(Session.SourceWidth))},
            {Value("sourceHeight"), Value(static_cast<int>(Session.SourceHeight))},
            {Value("viewerWidth"), Value(static_cast<int>(Display.rcMonitor.right - Display.rcMonitor.left))},
            {Value("viewerHeight"),
                Value(static_cast<int>(Display.rcMonitor.bottom - Display.rcMonitor.top))},
            {Value("openPanel"), Value(OpenPanel)},
            {Value("openPanelRevision"), Value(PanelRevision)},
            {Value("status"),
                Value(State.Status.empty() ? LocalStatus : win::Utf8(win::StatusText(State.Status)))},
            {Value("network"),
                Value(Map{
                    {Value("routeMode"), Value(std::string(win::RouteModeName(Internet.RouteMode)))},
                    {Value("proxyKind"), Value(std::string(lr::ProxyTypeName(Internet.Proxy.Type)))},
                    {Value("proxyHost"), Value(Internet.Proxy.Host)},
                    {Value("proxyPort"), Value(static_cast<int>(Internet.Proxy.Port))},
                    {Value("proxyUser"), Value(Internet.Proxy.User)},
                    {Value("proxyHasPassword"), Value(!Internet.Proxy.Password.empty())},
                    {Value("portMapping"), Value(std::string(win::PortMappingName(Internet.PortMapping)))},
                    {Value("mappedAddress"),
                        Value(Internet.MappedAddress.Value ? Internet.MappedAddress.Str() : std::string{})},
                })},
            {Value("hub"),
                Value(Map{
                    {Value("enabled"), Value(Internet.Enabled && Internet.UseHub)},
                    {Value("online"), Value(State.HubOnline)},
                    {Value("status"), Value(win::Utf8(win::StatusText(State.HubStatus)))},
                    {Value("address"),
                        Value(Internet.HubAddress.Value ? Internet.HubAddress.Str() : std::string{})},
                    {Value("port"), Value(static_cast<std::int32_t>(Internet.HubPort))},
                    {Value("pin"),
                        Value(Internet.HubCertificate ? lr::Hex(*Internet.HubCertificate) : std::string{})},
                    {Value("localPin"), Value(lr::Hex(Service->Fingerprint()))},
                })},
        });
    }

    void ConfigureHub(const Map& Args)
    {
        if (RelayJoin)
            throw std::runtime_error("请等待当前中转登记完成。");
        auto Updated = Internet;
        const bool EditingServer = Provided(Args, "enabled");
        if (EditingServer)
        {
            Updated.Enabled = Toggle(Args, "enabled");
            Updated.UseHub = true;
        }
        if (Provided(Args, "routeMode"))
            Updated.RouteMode = win::ParseRouteMode(Text(Args, "routeMode"));
        if (Provided(Args, "portMapping"))
            Updated.PortMapping = win::ParsePortMapping(Text(Args, "portMapping"));
        if (Provided(Args, "mappedAddress"))
        {
            const auto Mapped = lr::IPv4::Parse(Text(Args, "mappedAddress"));
            if (!Mapped || !Mapped->IsPublicUnicast())
                throw std::runtime_error("请输入路由器的公网 IPv4。");
            Updated.MappedAddress = *Mapped;
        }
        auto Proxy = Updated.Proxy;
        if (Provided(Args, "proxyKind"))
        {
            Proxy.Type = lr::ParseProxyType(Text(Args, "proxyKind"));
            if (Proxy.Type == lr::ProxyType::None)
                Proxy = {};
        }
        if (Proxy.Type != lr::ProxyType::None)
        {
            if (Provided(Args, "proxyHost"))
                Proxy.Host = Text(Args, "proxyHost");
            if (Provided(Args, "proxyPort"))
                Proxy.Port = Limit(Args, "proxyPort", Proxy.Port, 1, 65535);
            if (Provided(Args, "proxyUser"))
                Proxy.User = Text(Args, "proxyUser");
            if (Proxy.Type != Updated.Proxy.Type || Proxy.Host != Updated.Proxy.Host ||
                Proxy.Port != Updated.Proxy.Port || Proxy.User != Updated.Proxy.User)
                Proxy.Password.clear();
            if (Provided(Args, "proxyPassword"))
                Proxy.Password = Text(Args, "proxyPassword");
        }
        Updated.Proxy = std::move(Proxy);
        if (EditingServer && Updated.Enabled)
        {
            const auto Address = lr::IPv4::Parse(Text(Args, "address"));
            const auto Port = Integer(Args, "port");
            const auto Pin = lr::Unhex(Text(Args, "pin"));
            if (!Address || !win::ValidHubAddress(*Address) || Port <= 0 || Port > 65535 || !Pin)
                throw std::runtime_error("请检查服务器 IPv4、TCP 端口与 64 位十六进制证书指纹。");
            Updated.HubAddress = *Address;
            Updated.HubPort = static_cast<unsigned>(Port);
            Updated.HubCertificate = Pin;
        }
        if (EditingServer && !Updated.Enabled && Updated.RouteMode == win::RouteMode::Proxy)
            Updated.RouteMode = win::RouteMode::Automatic;
        if (Updated.RouteMode == win::RouteMode::Proxy && (!Updated.Enabled || !Updated.UseHub))
            throw std::runtime_error("代理模式需要启用已核验证书的自建服务。");
        SaveNetwork(std::move(Updated));
    }

    void SaveNetwork(win::InternetSettings Updated)
    {
        win::ValidateInternet(Updated);
        if (MachineAgent)
        {
            const auto Reply = win::CallReceiverPipe("NETWORK " + lr::String(win::EncodeInternet(Updated)));
            if (!Reply || *Reply != "OK")
            {
                throw std::runtime_error("当前 Windows 帐户无法修改机器级网络设置。");
            }
        }
        else
        {
            win::SaveInternet(Profile / L"internet.bin", Updated);
        }
        Service->ConfigureInternet(Updated);
        Internet = std::move(Updated);
    }

    void JoinRelay(const Value* Payload, std::unique_ptr<flutter::MethodResult<Value>>& Result)
    {
        if (RelayJoin)
            throw std::runtime_error("请等待当前中转登记完成。");
        const auto* Args = Payload ? std::get_if<Map>(Payload) : nullptr;
        const auto Code = Args ? lr::RelayConnectionCode::Parse(Text(*Args, "connectionCode")) : std::nullopt;
        if (!Code || !win::ValidHubAddress(Code->Service.Ip))
            throw std::runtime_error("连接码不完整或格式有误，请重新复制。");
        const auto Current = Service->Snapshot();
        if (Current.HubOnline && Internet.Enabled && Internet.UseHub &&
            Internet.HubAddress == Code->Service.Ip && Internet.HubPort == Code->Service.Port &&
            Internet.HubCertificate == Code->Certificate)
        {
            Result->Success();
            return;
        }
        if (Current.Session.Phase != lr::Phase::Disconnected)
            throw std::runtime_error("请先结束当前远控，再更换中转服务。");
        auto Updated = Internet;
        Updated.Enabled = Updated.UseHub = true;
        Updated.HubAddress = Code->Service.Ip;
        Updated.HubPort = Code->Service.Port;
        Updated.HubCertificate = Code->Certificate;
        if (Updated.RouteMode == win::RouteMode::Lan)
            Updated.RouteMode = win::RouteMode::Automatic;
        auto Task = std::make_shared<std::promise<std::string>>();
        auto Completion = Task->get_future();
        Service->VerifyRelayEnrollment(Updated, Code->Invitation,
            [Task, Wake = Wake](std::string Error)
            {
                Task->set_value(std::move(Error));
                Wake->Post();
            });
        RelayJoin.emplace(RelayJoinRequest{std::move(Updated), std::move(Completion), std::move(Result)});
    }

    void FinishRelayJoin()
    {
        if (!RelayJoin || RelayJoin->Completion.wait_for(0s) != std::future_status::ready)
            return;
        auto Request = std::move(*RelayJoin);
        RelayJoin.reset();
        try
        {
            auto Error = Request.Completion.get();
            if (!Error.empty())
            {
                Request.Result->Error("relayEnrollment", Error);
                return;
            }
            if (Service->Snapshot().Session.Phase != lr::Phase::Disconnected)
            {
                Request.Result->Error("relayEnrollment",
                    "设备已通过中转验证。请结束当前远控，再用同一连接码保存设置。");
                return;
            }
            SaveNetwork(std::move(Request.Settings));
            LocalStatus = "本机已登记到中转服务。";
            Request.Result->Success();
        }
        catch (const std::exception&)
        {
            Request.Result->Error("relayEnrollment",
                "无法保存中转设置。请检查本机配置目录，并用同一连接码重试。");
        }
    }

    struct VirtualDriverFiles
    {
        std::filesystem::path Script;
        std::filesystem::path DriverDir;
    };

    std::optional<VirtualDriverFiles> FindVirtualDriverFiles() const
    {
        try
        {
            const auto Root = ExecutableDirectory();
            const auto Script = Root / L"Install-VirtualDisplayDriver.ps1";
            if (!std::filesystem::is_regular_file(Script))
                return std::nullopt;
            for (const auto& Sub : {Root / L"drivers" / L"SudoVDA", Root / L"drivers" / L"sudovda"})
            {
                if (std::filesystem::is_regular_file(Sub / L"SudoVDA.inf"))
                    return VirtualDriverFiles{Script, Sub};
            }
        }
        catch (const std::exception&)
        {
        }
        return std::nullopt;
    }

    void InstallVirtualDisplay(std::unique_ptr<flutter::MethodResult<Value>>& Result)
    {
        if (VirtualInstall_)
            throw std::runtime_error("正在安装虚拟屏幕驱动，请完成管理员授权并稍候。");
        VirtualStatus = win::ProbeVirtualDisplay();
        if (VirtualStatus == lr::DisplayStatus::Available)
        {
            AllowVirtual(true);
            LocalStatus = "SudoVDA 虚拟屏幕驱动已就绪。";
            Result->Success();
            Wake->Post();
            return;
        }
        const auto Files = FindVirtualDriverFiles();
        if (!Files)
            throw std::runtime_error("当前目录缺少虚拟屏幕驱动安装包（drivers\\SudoVDA）。");
        auto Task = std::make_shared<std::promise<std::string>>();
        auto Completion = Task->get_future();
        const auto Owner = Window;
        std::thread(
            [Task, Wake = Wake, Owner, Script = Files->Script, DriverDir = Files->DriverDir]()
            {
                std::string Error;
                try
                {
                    const std::wstring Params =
                        L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" +
                        Script.wstring() + L"\" -DriverDir \"" + DriverDir.wstring() + L"\"";
                    SHELLEXECUTEINFOW Info{};
                    Info.cbSize = sizeof(Info);
                    Info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
                    Info.hwnd = Owner;
                    Info.lpVerb = L"runas";
                    Info.lpFile = L"powershell.exe";
                    Info.lpParameters = Params.c_str();
                    Info.nShow = SW_HIDE;
                    if (!ShellExecuteExW(&Info))
                    {
                        const auto Code = GetLastError();
                        Error = Code == ERROR_CANCELLED
                            ? "已取消管理员授权，未安装虚拟屏幕驱动。"
                            : "无法启动虚拟屏幕驱动安装程序（错误码 " + std::to_string(Code) + "）。";
                    }
                    else if (Info.hProcess)
                    {
                        WaitForSingleObject(Info.hProcess, 120000);
                        DWORD ExitCode = 1;
                        if (!GetExitCodeProcess(Info.hProcess, &ExitCode) || ExitCode != 0)
                        {
                            Error = "虚拟屏幕驱动安装失败（退出码 " + std::to_string(ExitCode) + "）。";
                        }
                        CloseHandle(Info.hProcess);
                    }
                }
                catch (const std::exception&)
                {
                    Error = "安装虚拟屏幕驱动时发生异常。";
                }
                Task->set_value(std::move(Error));
                Wake->Post();
            })
            .detach();
        VirtualInstall_.emplace(VirtualInstallRequest{std::move(Completion), std::move(Result)});
    }

    void FinishVirtualInstall()
    {
        if (!VirtualInstall_ || VirtualInstall_->Completion.wait_for(0s) != std::future_status::ready)
            return;
        auto Request = std::move(*VirtualInstall_);
        VirtualInstall_.reset();
        const auto Error = Request.Completion.get();
        VirtualStatus = win::ProbeVirtualDisplay();
        if (!Error.empty())
        {
            Request.Result->Error("virtualInstall", Error);
            return;
        }
        if (VirtualStatus == lr::DisplayStatus::Available)
        {
            try
            {
                AllowVirtual(true);
            }
            catch (const std::exception&)
            {
            }
            LocalStatus = "SudoVDA 虚拟屏幕驱动已安装并就绪。";
            Request.Result->Success();
            return;
        }
        Request.Result->Error("virtualInstall",
            "驱动安装已完成但尚未检测到可用虚拟显示适配器，如系统提示请重启电脑后再试。");
    }

    void ConfigureQuality(const Map& Args)
    {
        const auto Mode = Text(Args, "mode");
        const auto Settings = [&](const lr::VideoConfig& Base, lr::QualityPolicy Policy)
        {
            if (Mode == "performance")
                return std::pair{lr::AutomaticVideo, lr::AutomaticQuality};
            if (Mode == "compatibility")
                return std::pair{lr::AutomaticVideo, lr::CompatibilityQuality};
            if (!Mode.empty())
                throw std::runtime_error("请选择有效的画质模式。");
            Policy.Mode = lr::QualityMode::Custom;
            return std::pair{ReadQuality(Args, Base), ReadPolicy(Args, Policy)};
        };
        const bool InSession = Provided(Args, "session") && Toggle(Args, "session");
        if (InSession)
        {
            if (!Viewer || ViewerEnded || Closing)
                throw std::runtime_error("请先连接可用的设备。");
            const auto Selected = Provided(Args, "generation")
                ? static_cast<std::uint64_t>(Integer(Args, "generation"))
                : Generation;
            RequireStreaming(Selected);
            const auto Info = Service->Snapshot().Session;
            if (!Info.VideoTransition.empty())
                throw std::runtime_error("请等当前画面切换完成。");
            const auto [Replacement, Policy] = Settings(Info.ConfiguredVideo, Info.ConfiguredPolicy);
            Service->ChangeQuality(Replacement, Selected, Policy);
        }
        else
        {
            const auto [Replacement, Policy] = Settings(DefaultQuality, DefaultPolicy);
            win::SaveQuality(Profile / L"video-settings.txt", Replacement, &Policy);
            DefaultQuality = Replacement;
            DefaultPolicy = Policy;
            LocalStatus = "默认画质已保存，将用于下次连接。";
        }
    }

    void SaveSessionUi(const win::SessionPreferences& Preferences) const
    {
        const lr::Bytes Settings{1, static_cast<std::uint8_t>(Preferences.Launch),
            static_cast<std::uint8_t>(Preferences.LastFullscreen),
            static_cast<std::uint8_t>(Preferences.PanelWithF8),
            static_cast<std::uint8_t>(Preferences.CloseWithF9),
            static_cast<std::uint8_t>(Preferences.ExitWithF10)};
        lr::SaveUserSettings(Profile / L"session-ui.bin", Settings);
    }

    void AllowVirtual(bool Enabled)
    {
        VirtualStatus = win::ProbeVirtualDisplay();
        const auto Path = Profile / L"virtual-display.txt";
        const auto Temporary = Profile / L"virtual-display.tmp";
        std::ofstream File(Temporary, std::ios::trunc);
        File << Enabled << '\n';
        File.close();
        if (!File || !MoveFileExW(Temporary.c_str(), Path.c_str(), MOVEFILE_REPLACE_EXISTING))
            throw std::runtime_error("无法保存虚拟屏权限。");
        VirtualAllowed = Enabled;
        Service->AllowVirtualDisplay(Enabled);
    }

    win::SessionInfo RequireStreaming(std::uint64_t Requested) const
    {
        const auto Info = Service->Snapshot().Session;
        if (!Requested || Info.Phase != lr::Phase::Streaming || Info.Generation != Requested)
            throw std::runtime_error("会话已变化，请重试。");
        return Info;
    }

    void ShowWorkspace()
    {
        if (IsIconic(Window))
            ShowWindow(Window, SW_RESTORE);
        SetForegroundWindow(Window);
    }

    void DismissFilePicker() noexcept
    {
        if (!FilePicker || PickerDismissRequested)
            return;
        PickerDismissRequested = true;
        const auto Popup = GetLastActivePopup(Window);
        wchar_t Class[32]{};
        if (Popup != Window && GetWindow(Popup, GW_OWNER) == Window &&
            GetWindowThreadProcessId(Popup, nullptr) == GetCurrentThreadId() &&
            GetClassNameW(Popup, Class, static_cast<int>(std::size(Class))) &&
            std::wstring_view(Class) == L"#32770" && PostMessageW(Popup, WM_CLOSE, 0, 0))
        {
            TraceStartup("file.picker.cancel.posted");
            return;
        }
        const auto Dialog = FilePicker;
        TraceStartup("file.picker.cancel");
        if (FAILED(Dialog->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED))))
        {
            PickerDismissRequested = false;
            TraceStartup("file.picker.cancel.failed");
        }
        else
            TraceStartup("file.picker.cancel.returned");
    }

    bool DeferCloseForFilePicker() noexcept
    {
        if (!FileDialog)
            return false;
        // The shell pumps window messages while showing the picker. Finish the
        // dialog callback before destroying the workspace and its messenger.
        CloseAfterFilePicker = true;
        TraceStartup("file.picker.owner.close");
        DismissFilePicker();
        return true;
    }

    void ChooseTransfer(const win::SessionInfo& Info, bool Receiving)
    {
        if (FileDialog)
            return;
        if (!Info.File.Available || Info.Phase != lr::Phase::Streaming)
            throw std::runtime_error("文件通道正在准备，请稍后再试。");
        if (Receiving && Info.File.Phase != lr::FilePhase::Incoming)
            throw std::runtime_error("文件请求已结束。");
        FileDialog = true;
        PickerGeneration = Info.Generation;
        UpdateInputPause();

        struct Resume
        {
            State& Owner;

            ~Resume()
            {
                Owner.FilePicker.Reset();
                Owner.PickerGeneration = 0;
                Owner.PickerDismissRequested = false;
                Owner.FileDialog = false;
                Owner.UpdateInputPause();
                if (Owner.CloseAfterFilePicker)
                    PostMessageW(Owner.Window, WorkspaceBridge::FinishClosing, 0, 0);
            }
        } Resume{*this};

        ShowWorkspace();
        TraceStartup("file.picker.show.begin");
        const auto Path =
            SelectFile(Window, Receiving ? std::optional(win::Wide(Info.File.Name)) : std::nullopt,
                FilePicker, CloseAfterFilePicker);
        if (!Path || CloseAfterFilePicker)
            return;
        const auto Current = Service->Snapshot().Session;
        if (Current.Phase != lr::Phase::Streaming || Current.Generation != Info.Generation)
            throw std::runtime_error("会话在选择文件时重新连接，请打开本次会话的文件面板后重试。");
        if (Receiving && (Current.File.Phase != lr::FilePhase::Incoming || Current.File.Id != Info.File.Id))
            throw std::runtime_error("这次文件请求已结束，请让对方重新发送。");
        if (Receiving)
            Service->ApproveFile(Path, Info.Generation, Info.File.Id);
        else
            Service->OfferFile(*Path, Info.Generation);
    }

    void QueueFilePicker(const win::SessionInfo& Info, bool Receiving)
    {
        if (CloseAfterFilePicker || FileDialog || PendingFilePicker)
            return;
        PendingFilePicker = FilePickerRequest{Info.Generation, Info.File.Id, Receiving};
        if (!PostMessageW(Window, OpenFilePicker, 0, 0))
        {
            PendingFilePicker.reset();
            throw std::runtime_error("无法打开文件选择器。");
        }
        TraceStartup(Receiving ? "file.picker.queued.save" : "file.picker.queued.open");
    }

    void OpenPendingFilePicker()
    {
        const auto Request = std::exchange(PendingFilePicker, std::nullopt);
        if (!Request)
            return;
        try
        {
            const auto Info = RequireStreaming(Request->Generation);
            if (Request->Receiving && Info.File.Id != Request->Id)
                throw std::runtime_error("文件请求已结束。");
            ChooseTransfer(Info, Request->Receiving);
        }
        catch (const std::exception& Error)
        {
            LocalStatus = win::Utf8(win::StatusText(Error.what()));
        }
        Wake->Post();
    }

    bool Command(std::string_view Action, const Value* Payload)
    {
        static const Map NoArgs;
        const auto* Arguments = Payload ? std::get_if<Map>(Payload) : nullptr;
        const auto& Args = Arguments ? *Arguments : NoArgs;
        LocalStatus.clear();
        if (MachineAgent && MachineCommand(Action, Args))
        {
            return true;
        }
        if (Receiver)
        {
            constexpr std::string_view Actions[]{"discover", "localDialog", "accept", "makeCode",
                "cancelCode", "confirm", "disconnect", "hub", "network", "clipboardAllow", "hostAudio",
                "revoke", "direct", "unattendedAccess", "trustedLanDirect",
                "setAccessPassword", "setAccessLocked"};
            if (std::ranges::find(Actions, Action) == std::end(Actions))
                throw std::runtime_error("此窗口只管理本机接收。");
        }
        if (Action == "discover")
        {
            RefreshDiscovery(Service->Snapshot(), true);
            Service->RefreshAccountDirectory();
            VirtualStatus = win::ProbeVirtualDisplay();
            VirtualInstallerAvailable_ = FindVirtualDriverFiles().has_value();
        }
        else if (Action == "localDialog")
        {
            FlutterDialog = Toggle(Args, "engaged");
            UpdateInputPause();
        }
        else if (Action == "unattendedAccess")
        {
            if (!Receiver || !IsWindowVisible(Window))
                throw std::runtime_error("请在被控机上打开安装版接收管理。");
            const bool Enabled = Toggle(Args, "enabled");
            if (Enabled && Service->Snapshot().Session.Phase != lr::Phase::Disconnected)
                throw std::runtime_error("请先结束当前远控，再启用免确认。");
            const auto Setting = Enabled ? lr::ToBytes("enabled") : lr::ToBytes("disabled");
            lr::SaveUserSettings(Profile / L"unattended.bin", Setting);
            Service->SetUnattendedAccess(Enabled);
        }
        else if (Action == "trustedLanDirect")
        {
            const bool Enabled = Toggle(Args, "enabled");
            const auto Setting = Enabled ? lr::ToBytes("enabled") : lr::ToBytes("disabled");
            lr::SaveUserSettings(Profile / L"trusted-lan-direct.bin", Setting);
            Service->SetTrustedLanDirect(Enabled);
            auto Snap = Service->Snapshot();
            Snap.TrustedLanDirectEnabled = Enabled;
            RefreshDiscovery(Snap);
        }
        else if (Action == "setAccessPassword")
        {
            const auto Password = Text(Args, "password");
            Service->SetAccessPassword(Password);
        }
        else if (Action == "setAccessLocked")
        {
            const bool Locked = Toggle(Args, "enabled");
            Service->SetAccessLocked(Locked);
        }
        else if (Action == "setClientAccessPassword")
        {
            const auto Password = Text(Args, "password");
            Service->SetClientAccessPassword(Password);
        }
        else if (Action == "accept")
        {
            if (InstalledReception)
                throw std::runtime_error("请打开本机接收管理。");
            if (!Toggle(Args, "enabled"))
            {
                Service->Listen(std::nullopt);
                try
                {
                    lr::SaveUserSettings(Profile / L"receiving-enabled.bin", lr::ToBytes("disabled"));
                }
                catch (const std::exception&)
                {
                }
                if (Receiver)
                {
                    ReceptionPreferenceRead_ = true;
                    ReceptionPreference_.reset();
                    KillTimer(Window, ReceptionRetry);
                    lr::SaveUserSettings(Profile / L"receiver-interface.bin", {});
                }
            }
            else
            {
                Networks = win::LanInterfaces();
                const auto Address = lr::IPv4::Parse(Text(Args, "interface"));
                auto Network = std::ranges::find_if(Networks,
                    [&](const auto& Item) { return Address && Item.Address == *Address; });
                if (Network == Networks.end() && !Networks.empty())
                    Network = Networks.begin();
                if (Network == Networks.end())
                    throw std::runtime_error("请选择可用的局域网 IPv4 接口。");
                try
                {
                    lr::SaveUserSettings(Profile / L"receiving-enabled.bin", lr::ToBytes("enabled"));
                    lr::SaveUserSettings(Profile / L"preferred-interface.bin",
                        lr::ToBytes(Network->Address.Str()));
                }
                catch (const std::exception&)
                {
                }
                if (Receiver)
                {
                    auto Guid = AdapterGuid(Network->Index);
                    if (Guid.empty())
                    {
                        throw std::runtime_error("暂时无法识别所选网卡，请重试。");
                    }
                    win::ReceiverInterfacePreference Preference{std::move(Guid), Network->Address};
                    lr::SaveUserSettings(Profile / L"receiver-interface.bin",
                        lr::ToBytes(Preference.Encode()));
                    ReceptionPreference_ = std::move(Preference);
                    ReceptionPreferenceRead_ = true;
                    SetTimer(Window, ReceptionRetry, 2000, nullptr);
                }
                Service->Listen(*Network);
            }
        }
        else if (Action == "makeCode")
        {
            const bool PublicCode = Toggle(Args, "public");
            const bool Permanent = Provided(Args, "permanent") && Toggle(Args, "permanent");
            const std::int64_t DurationSeconds =
                Permanent ? 0 : (Provided(Args, "durationSeconds") ? Integer(Args, "durationSeconds") : 0);
            if (DurationSeconds < 0)
                throw std::runtime_error("添加码有效期必须大于或等于 0。");
            const bool Reusable = Provided(Args, "reusable") ? Toggle(Args, "reusable") : true;
            auto Current = Service->Snapshot();
            Current.Pairing.reset();
            if (PublicCode && !win::CanPairPublicly(Internet, Current))
                throw std::runtime_error("请先开启接收并等待自建服务注册。");
            if (Receiver && !PublicCode && Internet.RouteMode != win::RouteMode::Lan)
            {
                RefreshDiscovery(Current, true);
                if (LanPairingRestricted(Current))
                    throw std::runtime_error(
                        "当前网络的防火墙阻止所有入站连接。请通过中继配对。");
            }
            Service->StartPairing(std::chrono::seconds(DurationSeconds), PublicCode,
                win::PairingFormat::NumericPreferred, Reusable || DurationSeconds == 0);
        }
        else if (Action == "cancelCode")
            Service->CancelPairing();
        else if (Action == "pair")
        {
            auto Code = Text(Args, "code");
            if (lr::ValidHubPairCode(Code))
            {
                if (!Internet.Enabled || !Internet.UseHub || Internet.RouteMode == win::RouteMode::Lan ||
                    !Internet.HubCertificate)
                    throw std::runtime_error("请先连接对方使用的自建中继，再输入数字添加码。");
                Service->Pair(std::move(Code));
                return true;
            }
            const auto Checked = win::CheckPairEntry(Code, Service->Fingerprint(), std::nullopt, Internet);
            if (!Checked.Code)
                throw std::runtime_error(Checked.Feedback);
            Service->Pair(*Checked.Code);
        }
        else if (Action == "endTerminal")
        {
            const auto Id = Integer(Args, "id");
            if (Id > 0)
            {
                Service->EndTerminal(static_cast<std::uint64_t>(Id));
            }
        }
        else if (Action == "confirm")
        {
            const auto Active = Service->Snapshot().Confirmation;
            const auto Id = Integer(Args, "id");
            if (Id <= 0 || !Active || Active->Id != static_cast<std::uint64_t>(Id))
                throw std::runtime_error("请求已失效。");
            const bool Allow = Toggle(Args, "allow");
            if (Receiver && !IsWindowVisible(Window))
                throw std::runtime_error("请在被控机上打开本机接收确认。");
            if (Receiver && !Active->Pairing && Allow)
                ShowReceiver(false);
            Service->Confirm(Active->Id, Allow);
        }
        else if (Action == "disconnect" || Action == "cancelConnect")
        {
            if (Action == "cancelConnect")
                Service->CancelPairRequest();
            if (Viewer)
            {
                Closing = true;
                Viewer->Close();
            }
            Service->Disconnect();
        }
        else if (Action == "hub" || Action == "network")
            ConfigureHub(Args);
        else if (Action == "accountLogin")
        {
            const auto User = Text(Args, "user"), Invite = Text(Args, "invite");
            const auto Token = lr::Unhex(Invite);
            if (!Invite.empty() && !Token)
                throw std::runtime_error("请检查管理员发放的 64 位注册邀请码。");
            const auto Current = Service->Snapshot();
            if (Current.Account.Busy || !Current.Account.User.empty())
                throw std::runtime_error("先结束当前账号操作或退出已登录账号。");
            Service->LoginAccount(User, Text(Args, "password"), Token);
        }
        else if (Action == "accountLogout")
        {
            Service->LogoutAccount();
            if (MachineAgent)
            {
                (void)SyncReceiverAccount({}, std::nullopt);
                SyncedAccountUser_.clear();
                SyncedAccountSecret_.reset();
            }
        }
        else if (Action == "accountRemove")
        {
            const auto Id = lr::Unhex(Text(Args, "id"));
            if (!Id)
                throw std::runtime_error("设备 ID 无效。");
            Service->RemoveAccountDevice(*Id);
        }
        else if (Action == "assistanceStart")
        {
            const auto Invite = Text(Args, "invite");
            const auto Token = lr::Unhex(Invite);
            if (!Invite.empty() && !Token)
                throw std::runtime_error("请检查管理员发放的 64 位协助邀请码。");
            if (!Service->Snapshot().Accepting)
                throw std::runtime_error("请先在本机接收页开启接收。");
            Service->StartAssistance(Token, Toggle(Args, "fixed"), Toggle(Args, "rotate"));
        }
        else if (Action == "assistanceStop")
            Service->StopAssistance();
        else if (Action == "assistanceConnect")
        {
            const auto Id = lr::Unhex(Text(Args, "id")), Key = lr::Unhex(Text(Args, "key"));
            if (!Id || !Key)
                throw std::runtime_error("请检查对方提供的设备 ID 和协助密钥。");
            if (*Id == Service->Fingerprint())
                throw std::runtime_error("请输入另一台设备的 ID。");
            if (!Internet.Enabled || Internet.RouteMode == win::RouteMode::Lan)
                throw std::runtime_error("先配置与对方相同的自建服务和证书指纹。");
            StartViewer({*Id, "协助连接 " + lr::Hex(*Id).substr(0, 12), {}}, {},
                win::ConnectionOrigin::Assistance, Key);
        }
        else if (Action == "quality")
            ConfigureQuality(Args);
        else if (Action == "sessionPreferences")
        {
            auto Updated = SessionUi;
            if (Provided(Args, "launch"))
            {
                const auto Mode = Integer(Args, "launch");
                if (Mode < 0 || Mode > static_cast<int>(win::SessionLaunch::Remember))
                    throw std::runtime_error("启动模式无效。");
                Updated.Launch = static_cast<win::SessionLaunch>(Mode);
            }
            if (Provided(Args, "panelF8"))
                Updated.PanelWithF8 = Toggle(Args, "panelF8");
            if (Provided(Args, "closeF9"))
                Updated.CloseWithF9 = Toggle(Args, "closeF9");
            if (Provided(Args, "exitF10"))
                Updated.ExitWithF10 = Toggle(Args, "exitF10");
            SaveSessionUi(Updated);
            SessionUi = Updated;
            if (Viewer)
                Viewer->SetPreferences(SessionUi);
        }
        else if (Action == "fileLimit")
        {
            const auto Requested = Integer(Args, "kbps");
            if (Requested < 0 || (Requested && Requested < 32) || Requested > lr::MaxNetworkKbps)
                throw std::runtime_error("文件限速应为自动或 32 至 1,000,000 Kbps。");
            const auto Next = static_cast<unsigned>(Requested);
            const auto File = Profile / L"file-speed.txt", Temporary = Profile / L"file-speed.tmp";
            std::ofstream Output(Temporary, std::ios::trunc);
            Output << Next << '\n';
            Output.close();
            if (!Output || !MoveFileExW(Temporary.c_str(), File.c_str(), MOVEFILE_REPLACE_EXISTING))
                throw std::runtime_error("无法保存文件限速。");
            Service->SetFileLimit(Next);
            FileLimitKbps = Next;
        }
        else if (Action == "hostAudio")
        {
            const bool Enabled = Toggle(Args, "enabled");
            lr::SaveUserSettings(Profile / L"audio.bin", lr::ToBytes(Enabled ? "enabled" : "disabled"));
            HostAudio = Enabled;
            Service->AllowSystemAudio(Enabled);
        }
        else if (Action == "virtualDisplay")
        {
            AllowVirtual(true);
        }
        else if (Action == "refreshVirtualDisplay")
        {
            VirtualStatus = win::ProbeVirtualDisplay();
            if (VirtualStatus == lr::DisplayStatus::Available)
                AllowVirtual(true);
        }
        else if (Action == "screenModes")
        {
            ScreenModesAllowed = true;
            ScreenScalingAllowed = true;
            Service->AllowScreenModes(true);
        }
        else if (Action == "clipboardInspect" || Action == "clipboardSendItem")
        {
            const auto Info = RequireStreaming(static_cast<std::uint64_t>(Integer(Args, "generation")));
            if (!Info.File.Available)
                throw std::runtime_error("文件通道尚未就绪。");
            if (Action == "clipboardInspect")
            {
                const auto Sequence = GetClipboardSequenceNumber();
                constexpr std::array Names{"empty", "text", "link", "image", "file"};
                ClipboardPreview = Names.at(static_cast<unsigned>(win::ClassifyClipboard(Window)));
                if (!Sequence || Sequence != GetClipboardSequenceNumber())
                    throw std::runtime_error("剪贴板刚刚变化，请重新检查。");
                ClipboardSequence = Sequence;
                ClipboardPreviewGeneration = Info.Generation;
            }
            else
            {
                if (ClipboardPreviewGeneration != Info.Generation ||
                    ClipboardSequence != GetClipboardSequenceNumber())
                    throw std::runtime_error("剪贴板内容已变化，请重新检查。");
                if (ClipboardPreview == "file")
                {
                    const auto Path = win::ClipboardFile(Window);
                    if (!Path || ClipboardSequence != GetClipboardSequenceNumber())
                        throw std::runtime_error("请在资源管理器复制一个本地文件后重试。");
                    Service->OfferFile(*Path, Info.Generation);
                }
                else if (ClipboardPreview == "image")
                {
                    auto Image = win::ClipboardBitmap(Window);
                    if (Image.empty() || ClipboardSequence != GetClipboardSequenceNumber())
                        throw std::runtime_error(
                            "无法读取该图片。请保存为文件后发送，或复制小于 16 MiB 的位图。");
                    Service->OfferClipboardBitmap(std::move(Image), Info.Generation);
                }
                else
                    throw std::runtime_error("没有可发送的文件或图片。");
                ClipboardPreview.clear();
            }
        }
        else if (Action == "clipboardAllow" || Action == "sendFile" || Action == "receiveFile" ||
            Action == "cancelFile")
        {
            const auto Info = RequireStreaming(static_cast<std::uint64_t>(Integer(Args, "generation")));
            if (Action == "clipboardAllow")
            {
                if (!Info.Hosting || !Info.ClipboardSupported)
                    throw std::runtime_error("剪贴板权限由被控端管理。");
                Service->AllowClipboard(Toggle(Args, "enabled"), Info.Generation);
            }
            else if (Action == "sendFile")
            {
                QueueFilePicker(Info, false);
            }
            else
            {
                const auto Id = static_cast<std::uint64_t>(Integer(Args, "id"));
                if (!Id || Id != Info.File.Id)
                    throw std::runtime_error("该文件请求已失效。");
                if (Action == "cancelFile")
                    Service->CancelFile(Info.Generation, Id);
                else if (Toggle(Args, "allow"))
                    QueueFilePicker(Info, true);
                else
                    Service->ApproveFile(std::nullopt, Info.Generation, Id);
            }
        }
        else if (Action == "connect" || Action == "direct" || Action == "revoke" || Action == "rename" ||
            Action == "pin")
        {
            const auto Id = lr::Unhex(Text(Args, "id"));
            const auto State = Service->Snapshot();
            const auto Peer = std::ranges::find_if(State.Peers,
                [&](const auto& Item) { return Id && Item.Fingerprint == *Id; });
            const auto Account = std::ranges::find_if(State.Account.Devices,
                [&](const auto& Item) { return Id && Item.Fingerprint == *Id; });
            const auto Nearby = Discovery->Devices();
            const auto DiscoveredHint = Id ? FindNearby(Nearby, *Id,
                                                 Peer != State.Peers.end() && !Peer->HubCertificate
                                                     ? std::optional(Peer->Address)
                                                     : std::nullopt)
                                           : Nearby.end();
            const bool SameAccountLan = DiscoveredHint != Nearby.end() &&
                State.Account.LanTag.has_value() && DiscoveredHint->AccountTag == State.Account.LanTag;
            const bool TrustedLanDirect =
                DiscoveredHint != Nearby.end() && DiscoveredHint->TrustedLanDirect;
            if (!Id || (Peer == State.Peers.end() && Account == State.Account.Devices.end() &&
                           !SameAccountLan && !TrustedLanDirect))
                throw std::runtime_error("此设备需要重新配对或重新登录账号。");
            if (Action == "connect")
            {
                const auto Manual = Text(Args, "address");
                const bool AllowLanDirect =
                    Internet.RouteMode == win::RouteMode::Automatic || Internet.RouteMode == win::RouteMode::Lan;
                const bool KnownLan = DiscoveredHint != Nearby.end() && AllowLanDirect && Manual.empty();
                const bool IsSameAccount = SameAccountLan || Account != State.Account.Devices.end();
                if (KnownLan && IsSameAccount)
                {
                    const auto DisplayName = Account != State.Account.Devices.end() ? Account->Name
                        : Peer != State.Peers.end()                                 ? Peer->Name
                                                                                    : DiscoveredHint->Name;
                    StartViewer({*Id, DisplayName, DiscoveredHint->Address}, DiscoveredHint->Address,
                        win::ConnectionOrigin::Account, std::nullopt, true);
                    return true;
                }
                if (KnownLan && TrustedLanDirect && Peer == State.Peers.end())
                {
                    StartViewer({*Id, DiscoveredHint->Name, DiscoveredHint->Address}, DiscoveredHint->Address,
                        win::ConnectionOrigin::Paired, std::nullopt, false, true);
                    return true;
                }
                const bool UseAccountHub =
                    Account != State.Account.Devices.end() && Account->Online && Manual.empty() && !KnownLan;
                if (UseAccountHub)
                {
                    StartViewer({*Id, Account->Name, {}}, {}, win::ConnectionOrigin::Account);
                    return true;
                }
                if (Peer == State.Peers.end())
                    throw std::runtime_error("请在对方电脑登录同一账号并开启接收。设备上线后会自动显示。");
                auto Address = KnownLan ? DiscoveredHint->Address : Peer->Address;
                if (!Manual.empty())
                {
                    const auto Ip = lr::IPv4::Parse(Manual);
                    if (!Ip || !Ip->IsLocalRange() || Peer->HubCertificate)
                        throw std::runtime_error("请输入可达的局域网 IPv4。");
                    Address.Ip = *Ip;
                }
                StartViewer(*Peer, Address);
            }
            else if (Action == "direct")
            {
                const bool Enabled = Toggle(Args, "enabled");
                if (Receiver && Enabled &&
                    (!IsWindowVisible(Window) || State.Session.Phase != lr::Phase::Disconnected))
                    throw std::runtime_error("请结束当前远控，并在被控机上为此设备启用免确认。");
                Service->SetDirect(*Id, Enabled);
            }
            else if (Action == "revoke")
                Service->Revoke(*Id);
            else
            {
                auto Copy = Preferences;
                auto& Item = Copy[*Id];
                if (Action == "pin")
                    Item.Pinned = Toggle(Args, "enabled");
                else
                {
                    const auto Name = Text(Args, "name");
                    if (win::Wide(Name).size() > 32)
                        throw std::runtime_error("设备备注最多 32 个字符。");
                    Item.Alias = Name.empty() ? std::string{} : lr::CleanName(Name);
                }
                win::SaveDevicePreferences(Profile / L"device-preferences.bin", Copy);
                Preferences = std::move(Copy);
            }
        }
        else
            return false;
        return true;
    }

    bool MachineCommand(std::string_view Action, const Map& Args)
    {
        std::string Request;
        if (Action == "accept")
        {
            if (Toggle(Args, "enabled"))
            {
                auto Interface = Text(Args, "interface");
                if (Interface.empty())
                {
                    const auto Networks = win::LanInterfaces();
                    if (!Networks.empty())
                        Interface = Networks.front().Address.Str();
                }
                Request = Interface.empty() ? "STOP" : "LISTEN " + Interface;
            }
            else
            {
                Request = "STOP";
            }
        }
        else if (Action == "makeCode")
        {
            Request = Toggle(Args, "public") ? "PAIR RELAY" : "PAIR LAN";
        }
        else if (Action == "cancelCode")
        {
            Request = "CANCEL-CODE";
        }
        else if (Action == "unattendedAccess")
        {
            Request = Toggle(Args, "enabled") ? "UNATTENDED 1" : "UNATTENDED 0";
        }
        else if (Action == "trustedLanDirect")
        {
            Request = Toggle(Args, "enabled") ? "TRUSTED-LAN 1" : "TRUSTED-LAN 0";
        }
        else if (Action == "secureDesktop")
        {
            Request = Toggle(Args, "enabled") ? "SECURE-DESKTOP 1" : "SECURE-DESKTOP 0";
        }
        else if (Action == "confirm" && Managed_ && Managed_->State.Confirmation &&
            !Service->Snapshot().Confirmation)
        {
            const auto Id = Integer(Args, "id");
            if (Id <= 0 || Managed_->State.Confirmation->Id != static_cast<std::uint64_t>(Id))
            {
                throw std::runtime_error("请求已失效。");
            }
            Request = "CONFIRM " + std::to_string(Id) + (Toggle(Args, "allow") ? " 1" : " 0");
        }
        else if (Action == "disconnect" && Managed_ && Managed_->State.Session.Hosting &&
            Service->Snapshot().Session.Phase == lr::Phase::Disconnected)
        {
            Request = "DISCONNECT";
        }
        else if (Action == "clipboardAllow" && Managed_ && Managed_->State.Session.Hosting)
        {
            if (static_cast<std::uint64_t>(Integer(Args, "generation")) != Managed_->State.Session.Generation)
            {
                throw std::runtime_error("请求已失效。");
            }
            Request = Toggle(Args, "enabled") ? "CLIPBOARD 1" : "CLIPBOARD 0";
        }
        else if (Action == "direct" || Action == "revoke")
        {
            const auto Fingerprint = lr::Unhex(Text(Args, "id"));
            if (!Fingerprint)
            {
                throw std::runtime_error("无效的设备标识。");
            }
            if (Action == "direct")
            {
                Request = "DIRECT " + lr::Hex(*Fingerprint) + (Toggle(Args, "enabled") ? " 1" : " 0");
            }
            else
            {
                Request = "REVOKE " + lr::Hex(*Fingerprint);
            }
        }
        else
        {
            return false;
        }
        const auto Reply = win::CallReceiverPipe(Request);
        if (!Reply)
        {
            throw std::runtime_error("本机接收服务暂不可用，请重试。");
        }
        if (*Reply == "ERR permission")
        {
            throw std::runtime_error("请在本机桌面使用已获接收管理授权的 Windows 帐户操作。");
        }
        if (*Reply != "OK")
        {
            throw std::runtime_error("本机接收服务未接受此操作。");
        }
        if (Action == "revoke")
        {
            if (const auto Fingerprint = lr::Unhex(Text(Args, "id")))
                Service->Revoke(*Fingerprint);
        }
        PollMachineReceiver();
        return true;
    }

    Value QualitySnapshot() const
    {
        const auto Info = Service->Snapshot().Session;
        const auto Parent = Viewer ? GetParent(static_cast<HWND>(Viewer->VideoHandle())) : Window;
        MONITORINFO Monitor{sizeof(Monitor)};
        const auto LocalMonitor = MonitorFromWindow(Parent, MONITOR_DEFAULTTONEAREST);
        GetMonitorInfoW(LocalMonitor, &Monitor);
        const auto LocalDisplay = win::ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(LocalMonitor));
        List Codecs{Value("h264")};
        if (lr::media::SupportsHevcVideo(false, 1280, 720, false))
            Codecs.emplace_back("hevc");
        if (LocalAv1)
            Codecs.emplace_back("av1");
        List Displays;
        for (const auto& Mode : Info.Displays)
        {
            Displays.emplace_back(Map{
                {Value("id"), Value(static_cast<int>(Mode.Id))},
                {Value("width"), Value(static_cast<int>(Mode.Width))},
                {Value("height"), Value(static_cast<int>(Mode.Height))},
                {Value("refresh"), Value(static_cast<int>(Mode.Refresh))},
                {Value("primary"), Value(Mode.Primary)},
                {Value("virtual"), Value(Mode.IsVirtual)},
            });
        }
        List Attempts;
        for (const auto& Attempt : Info.ExtensionAttempts)
        {
            Attempts.emplace_back(Map{
                {Value("width"), Value(static_cast<int>(Attempt.Mode.Width))},
                {Value("height"), Value(static_cast<int>(Attempt.Mode.Height))},
                {Value("refresh"), Value(static_cast<int>(Attempt.Mode.Refresh))},
                {Value("confirmed"), Value(Attempt.Confirmed)},
            });
        }
        return Value(Map{
            {Value("machine"), Value(Info.Peer)},
            {Value("devices"), Value(List{})},
            {Value("interfaces"), Value(List{})},
            {Value("interface"), Value("")},
            {Value("accepting"), Value(false)},
            {Value("pairingCode"), Value("")},
            {Value("pairingSeconds"), Value(0)},
            {Value("active"), Value(Info.Phase != lr::Phase::Disconnected)},
            {Value("hosting"), Value(Info.Hosting)},
            {Value("session"), Value(Info.Peer)},
            {Value("status"), Value("")},
            {Value("hub"), Value(Map{})},
            {Value("phase"), Value(PhaseName(Info.Phase))},
            {Value("generation"), Value(static_cast<std::int64_t>(Info.Generation))},
            {Value("sessionQuality"), EncodeQuality(Info.ConfiguredVideo, Info.ConfiguredPolicy)},
            {Value("localQualityPath"), Value(Info.LocalQualityPath)},
            {Value("sourceWidth"), Value(static_cast<int>(Info.SourceWidth))},
            {Value("sourceHeight"), Value(static_cast<int>(Info.SourceHeight))},
            {Value("sourceRefresh"), Value(static_cast<int>(Info.SourceRefresh))},
            {Value("sourceHdr"), Info.SourceRefresh ? Value(Info.SourceHdr) : Value()},
            {Value("viewerHdr"), Value(LocalDisplay.Hdr)},
            {Value("hostAv1"), Info.HostAv1 ? Value(*Info.HostAv1) : Value()},
            {Value("qualityCodecs"), Value(std::move(Codecs))},
            {Value("videoTransition"), Value(Info.VideoTransition)},
            {Value("displayModes"), Value(std::move(Displays))},
            {Value("activeDisplay"), Value(static_cast<int>(Info.Display))},
            {Value("managedDisplays"), Value(Info.ManagedDisplays)},
            {Value("displayPending"), Value(Info.DisplayCommandPending)},
            {Value("displayStatus"),
                Info.DisplayDevices ? Value(static_cast<int>(Info.DisplayDevices->Status)) : Value()},
            {Value("ownedDisplay"),
                Value(Info.DisplayDevices ? static_cast<int>(Info.DisplayDevices->OwnedId) : 0)},
            {Value("extensionAttempts"), Value(std::move(Attempts))},
            {Value("panelCloseF9"), Value(SessionUi.CloseWithF9)},
            {Value("viewerWidth"), Value(static_cast<int>(Monitor.rcMonitor.right - Monitor.rcMonitor.left))},
            {Value("viewerHeight"),
                Value(static_cast<int>(Monitor.rcMonitor.bottom - Monitor.rcMonitor.top))},
            {Value("qualityFallback"), Value(Info.QualityFallback)},
            {Value("automaticAdjustment"), Value(Info.AutomaticAdjustment)},
        });
    }

    void ShowSessionTool(bool Displays)
    {
        if (!Viewer || !Generation || ViewerEnded || Closing)
            return;
        const auto Owner = GetParent(static_cast<HWND>(Viewer->VideoHandle()));
        if (!Owner)
            return;
        if (QualityWindow && QualityWindow->GetHandle())
        {
            if (ToolShowsDisplays == Displays)
            {
                QualityWindow->Focus();
                return;
            }
            QualityWindow.reset();
        }
        if (!Displays)
            LocalAv1 = lr::media::SupportsAv1Video(false, 1280, 720);
        const auto OpenedGeneration = Generation;
        auto Tool = std::make_unique<SessionQualityWindow>(
            Owner, ExecutableDirectory() / L"data", OpenedGeneration, DarkMode, Displays,
            [this] { return QualitySnapshot(); },
            [this, OpenedGeneration, Displays](std::string_view Action, const Value* Payload)
            {
                auto Fields = Payload ? std::get_if<Map>(Payload) : nullptr;
                if (!Fields || !Provided(*Fields, "generation"))
                    throw std::runtime_error("会话已变化。");
                const auto Generation = static_cast<std::uint64_t>(Integer(*Fields, "generation"));
                if (Displays)
                {
                    RequireStreaming(Generation);
                    const auto Info = Service->Snapshot().Session;
                    if (!Info.VideoTransition.empty() || Info.DisplayCommandPending)
                        throw std::runtime_error("请等待当前显示器操作完成。");
                    if (Action == "displaySelect")
                    {
                        const auto Id = Integer(*Fields, "id");
                        if (Id < 1 || Id > 65535)
                            throw std::runtime_error("所选显示器不可用。");
                        Service->SelectDisplay(static_cast<unsigned>(Id), Generation);
                    }
                    else
                    {
                        if (!Info.ManagedDisplays)
                            throw std::runtime_error("请升级被控端以使用虚拟屏。");
                        lr::DisplayCommand Command;
                        if (Action == "displayCreate")
                        {
                            Command = {lr::DisplayAction::Create,
                                static_cast<unsigned>(Integer(*Fields, "width")),
                                static_cast<unsigned>(Integer(*Fields, "height")),
                                static_cast<unsigned>(Integer(*Fields, "refresh"))};
                        }
                        else if (Action == "displayRemove")
                        {
                            Command.Action = lr::DisplayAction::Remove;
                        }
                        Service->ManageDisplay(Command, Generation);
                    }
                    return;
                }
                if (Generation != OpenedGeneration)
                    throw std::runtime_error("会话已变化，请重新打开画质设置。");
                auto Args = *Fields;
                Args[Value("session")] = Value(true);
                ConfigureQuality(Args);
            },
            [this, Displays](HWND Pane, bool Restore)
            {
                if (!Viewer)
                    return;
                int Height = 492;
                if (Pane && Displays)
                {
                    const auto State = Service->Snapshot().Session;
                    const auto Inventory = State.DisplayDevices;
                    const bool CanCreate = Inventory && !Inventory->OwnedId &&
                        (Inventory->Status == lr::DisplayStatus::Available ||
                            Inventory->Status == lr::DisplayStatus::ModeRejected);
                    Height = CanCreate ? 440 : 285;
                }
                Viewer->SetToolPane(Pane, Restore && !Closing, Height);
            });
        if (Tool->Open())
        {
            ToolShowsDisplays = Displays;
            QualityWindow = std::move(Tool);
        }
        else
        {
            MessageBoxW(Owner, Displays ? L"未能打开显示器面板。" : L"未能打开画质设置。", L"LanRemote",
                MB_OK | MB_ICONWARNING);
        }
    }

    void StartViewer(const lr::Peer& Peer, lr::Address Address,
        win::ConnectionOrigin Origin = win::ConnectionOrigin::Paired,
        std::optional<lr::Digest> AssistanceKey = {}, bool LanAccount = false, bool TrustedLan = false)
    {
        const auto RequestedAt = lr::Clock::now();
        if (Service->Snapshot().Session.Phase != lr::Phase::Disconnected || (Viewer && !ViewerEnded))
            throw std::runtime_error("请先结束当前会话。");
        QualityWindow.reset();
        Viewer.reset();
        ViewerEnded = false;
        Closing = false;
        Target = ViewerTarget{Peer.Fingerprint, Address, Origin, AssistanceKey, Peer.Name, LanAccount,
            TrustedLan};
        Quality = DefaultQuality;
        QualityPolicy = DefaultPolicy;
        win::SessionCallbacks Callbacks;
        Callbacks.Input = [this](lr::Input Input)
        {
            if (Service)
                Service->SendInputEvent(Input, Generation);
        };
        Callbacks.Closed = [this]
        {
            Closing = true;
            if (Service)
                Service->Disconnect();
        };
        Callbacks.QualityProfile = [this](lr::QualityPolicy Policy)
        {
            if (!Generation)
                return;
            Service->ChangeQuality(lr::AutomaticVideo, Generation, Policy);
        };
        Callbacks.QuickQuality = [this](std::optional<unsigned> FrameRate, std::optional<unsigned> Bitrate)
        {
            if (!Generation)
                return;
            const auto Info = Service->Snapshot().Session;
            if (Info.Generation != Generation || Info.Phase != lr::Phase::Streaming ||
                !Info.VideoTransition.empty())
                return;
            auto Video = Info.ConfiguredVideo;
            auto Policy = Info.ConfiguredPolicy;
            if (FrameRate)
            {
                Policy.FollowRefresh = *FrameRate == 0;
                if (*FrameRate)
                    Video.Fps = *FrameRate;
                Policy.AdaptFps = Policy.FollowRefresh;
            }
            if (Bitrate)
            {
                Policy.AdaptBitrate = *Bitrate == 0;
                Video.Kbps = *Bitrate ? *Bitrate : lr::AutomaticVideo.Kbps;
            }
            Service->ChangeQuality(Video, Generation, Policy);
        };
        Callbacks.ScreenResolution = [this](lr::ScreenSize Size)
        {
            if (!Generation)
                return;
            const auto Info = Service->Snapshot().Session;
            if (Info.Generation != Generation || Info.Phase != lr::Phase::Streaming ||
                !Info.VideoTransition.empty())
                return;
            // 按当前窗口正在显示的桌面独立切换分辨率（主桌面与并行虚拟桌面互不干扰）
            const unsigned TargetDisp = (Viewer && Viewer->ActiveEmbeddedDisplay() != 0)
                ? Viewer->ActiveEmbeddedDisplay()
                : Info.Display;
            Service->SetScreenSize(Size, Generation, TargetDisp);
        };
        Callbacks.ScreenScale = [this](unsigned Percent)
        {
            if (!Generation)
                return;
            const auto Info = Service->Snapshot().Session;
            const unsigned TargetDisp = (Viewer && Viewer->ActiveEmbeddedDisplay() != 0)
                ? Viewer->ActiveEmbeddedDisplay()
                : Info.Display;
            Service->SetScreenScale(Percent, Generation, TargetDisp);
        };
        Callbacks.Details = [this]
        {
            const auto Info = Service->Snapshot().Session;
            const auto& Requested = Info.ConfiguredVideo;
            const auto Selection = [&]() -> std::wstring
            {
                if (Info.ConfiguredPolicy.SizeMode == lr::VideoSizeMode::Viewport)
                    return L"跟随本机屏幕";
                if (Info.ConfiguredPolicy.SizeMode == lr::VideoSizeMode::Source)
                    return L"跟随远端屏幕";
                if (Requested.MaxWidth == 1280 && Requested.MaxHeight == 720)
                    return L"720p";
                if (Requested.MaxWidth == 1920 && Requested.MaxHeight == 1080)
                    return L"1080p";
                if (Requested.MaxWidth == 2560 && Requested.MaxHeight == 1440)
                    return L"2K QHD";
                if (Requested.MaxWidth == 3840 && Requested.MaxHeight == 2160)
                    return L"4K";
                if (Requested.MaxWidth == 7680 && Requested.MaxHeight == 4320)
                    return L"8K";
                return L"自定义";
            };
            std::wostringstream Detail;
            Detail << std::fixed << std::setprecision(1) << L"所选档位   " << Selection();
            if (Info.ConfiguredPolicy.SizeMode == lr::VideoSizeMode::Fixed)
                Detail << L" · " << Requested.MaxWidth << L" × " << Requested.MaxHeight;
            Detail << L"\r\n实际采集   ";
            if (Info.Capture.Width && Info.Capture.Height)
                Detail << Info.Capture.Width << L" × " << Info.Capture.Height;
            else
                Detail << L"—";
            Detail << L"\r\n实际解码   " << Info.Video.Width << L" × " << Info.Video.Height;
            RECT Surface{};
            if (Viewer && Info.Video.Width && Info.Video.Height &&
                GetClientRect(static_cast<HWND>(Viewer->VideoHandle()), &Surface))
            {
                const auto Presented =
                    lr::FitVideo({0, 0, static_cast<int>(Surface.right), static_cast<int>(Surface.bottom)},
                        Info.Video.Width, Info.Video.Height);
                if (Presented.Width && Presented.Height)
                {
                    Detail << L"\r\n本地显示   " << Presented.Width << L" × " << Presented.Height;
                    const auto Scale = static_cast<double>(Presented.Width) / Info.Video.Width;
                    if (Scale > 1.01)
                        Detail << L" · 放大 " << std::setprecision(2) << Scale << L" 倍"
                               << std::setprecision(1);
                }
            }
            Detail << L"\r\n帧率上限   所选 " << Requested.Fps << L" / 串流 " << Info.TargetFps << L" fps"
                   << L"\r\n采集帧率   ";
            if (Info.Capture.Frames)
                Detail << Info.Capture.Fps << L" fps";
            else
                Detail << L"—";
            Detail << L"\r\n发送 / 接收帧率   " << Info.SendFps << L" / " << Info.ReceiveFps << L" fps"
                   << L"\r\n接收 RTP   " << Info.BitrateKbps / 1000.0 << L" Mbps" << L"\r\n视频缓冲目标   "
                   << Info.MediaBufferMs << L" ms" << L"\r\n呈现队列丢帧   " << Info.Video.Dropped
                   << L"\r\n\r\n显示与编解码\r\n显示源   " << Info.SourceWidth << L" × " << Info.SourceHeight;
            if (Info.SourceRefresh)
                Detail << L" · " << Info.SourceRefresh << L" Hz";
            Detail << L"\r\n编码   " << win::Wide(Info.Encoder) << L"\r\n解码与呈现   "
                   << win::Wide(Info.Video.Backend) << L"\r\n色彩   "
                   << (Info.Color == lr::VideoColor::Hdr10 ? L"HDR10"
                              : Info.ToneMapped            ? L"SDR 色调映射"
                                                           : L"SDR")
                   << L"\r\n所选码率目标   " << Requested.Kbps / 1000.0 << L" Mbps" << L"\r\n当前编码目标   "
                   << Info.TargetKbps / 1000.0 << L" Mbps";
            if (Info.EncoderLimitKbps)
                Detail << L"\r\n本次编码上限   " << Info.EncoderLimitKbps / 1000.0 << L" Mbps";
            Detail << L"\r\n用户网络上限   ";
            if (Requested.NetworkKbps)
                Detail << Requested.NetworkKbps / 1000.0 << L" Mbps";
            else
                Detail << L"不限速";
            Detail << L"\r\n\r\n连接\r\n设备   " << win::Wide(Info.Peer) << L" · "
                   << win::PhaseText(Info.Phase) << L"\r\n信令   " << win::SignalingText(Info)
                   << L"\r\n媒体   " << win::RouteText(Info.Route) << L"\r\n媒体 RTT   ";
            if (Info.Video.MediaRttMs >= 0)
                Detail << Info.Video.MediaRttMs << L" ms";
            else
                Detail << L"—";
            if (Info.FirstVideoMs)
                Detail << L"\r\n首帧送显入口   " << *Info.FirstVideoMs << L" ms";
            if (!Info.AutomaticAdjustment.empty())
                Detail << L"\r\n\r\n自动画质\r\n" << win::Wide(Info.AutomaticAdjustment);
            if (const auto Notice = RemoteInputNotice(Info); !Notice.empty())
                Detail << L"\r\n" << Notice;
            if (Info.ManagedReceiverInput)
                Detail << L"\r\n被控接收进程   "
                       << (*Info.ManagedReceiverInput ? L"安装版接收服务" : L"普通客户端");
            if (Info.File.Kbps)
                Detail << L"\r\n文件速率   " << Info.File.Kbps / 1000.0 << L" Mbps";
            if (!Info.MappingStatus.empty())
                Detail << L"\r\n端口映射   " << win::Wide(Info.MappingStatus);
            if (Info.FastInputActive && Info.InputRttMs >= 0)
            {
                Detail << L"\r\n输入快通道  " << std::fixed << std::setprecision(2) << Info.InputRttMs
                       << L" ms (UDP直连)";
            }
            if (Info.VoiceUplinkActive)
            {
                Detail << L"\r\n双向语音   麦克风上行中";
                if (!Info.VoiceOutputDevice.empty())
                    Detail << L" → " << win::Wide(Info.VoiceOutputDevice);
            }
            if (!Info.QualityFallback.empty())
                Detail << L"\r\n\r\n画质调整\r\n" << win::StatusText(Info.QualityFallback);
            return Detail.str();
        };
        Callbacks.Configure = [this] { ShowSessionTool(false); };
        Callbacks.OpenDisplays = [this] { ShowSessionTool(true); };
        Callbacks.CreateExtendedDisplay = [this]
        {
            if (!Generation || !Viewer)
                return;
            const auto Info = Service->Snapshot().Session;
            if (Info.Generation != Generation || Info.Phase != lr::Phase::Streaming ||
                !Info.VideoTransition.empty() || Info.DisplayCommandPending)
                return;
            // 新建并行桌面默认跟随被控端原物理主屏分辨率与刷新率，用户随后可在该独立窗口/标签内单独切换分辨率
            unsigned W = 1920u, H = 1080u, TargetRefresh = 60u;
            const auto PrimaryIt = std::ranges::find_if(Info.Displays,
                [](const lr::DisplayMode& D) { return D.Primary && !D.IsVirtual; });
            const auto FallbackIt = PrimaryIt != Info.Displays.end()
                ? PrimaryIt
                : std::ranges::find(Info.Displays, Info.Display, &lr::DisplayMode::Id);
            if (FallbackIt != Info.Displays.end() && FallbackIt->Width >= 640 && FallbackIt->Height >= 480)
            {
                W = FallbackIt->Width & ~1u;
                H = FallbackIt->Height & ~1u;
                if (FallbackIt->Refresh >= 15)
                    TargetRefresh = std::clamp(FallbackIt->Refresh, 30u, 240u);
            }
            else if (Info.SourceWidth >= 640 && Info.SourceHeight >= 480)
            {
                W = Info.SourceWidth & ~1u;
                H = Info.SourceHeight & ~1u;
                if (Info.SourceRefresh >= 15)
                    TargetRefresh = std::clamp(Info.SourceRefresh, 30u, 240u);
            }
            Service->ManageDisplay({lr::DisplayAction::Create, W, H, TargetRefresh}, Generation);
        };
        Callbacks.RemoveExtendedDisplay = [this]
        {
            if (!Generation)
                return;
            const auto Info = Service->Snapshot().Session;
            if (Info.Generation != Generation || Info.Phase != lr::Phase::Streaming ||
                !Info.VideoTransition.empty() || Info.DisplayCommandPending)
                return;
            Service->ManageDisplay({lr::DisplayAction::Remove, 0, 0, 0}, Generation);
        };
        Callbacks.FullscreenChanged = [this](bool Fullscreen)
        {
            if (SessionUi.LastFullscreen == Fullscreen)
                return;
            auto Updated = SessionUi;
            Updated.LastFullscreen = Fullscreen;
            try
            {
                SaveSessionUi(Updated);
                SessionUi = Updated;
            }
            catch (const std::exception&)
            {
                LocalStatus = "无法保存上次会话的全屏状态。";
            }
        };
        Callbacks.Clipboard = [this](bool ReadRemote) { Service->RequestClipboard(ReadRemote, Generation); };
        Callbacks.ClipboardSync = [this](bool Enabled) { Service->SyncClipboard(Enabled, Generation); };
        Callbacks.MuteAudio = [this](bool Muted) { Service->MuteSystemAudio(Muted, Generation); };
        Callbacks.ToggleVoiceMic = [this](bool Enabled)
        {
            if (Generation)
                Service->SetVoiceUplinkEnabled(Enabled, Generation);
        };
        Callbacks.InputForDisplay = [this](lr::Input Input, unsigned Display)
        {
            if (Generation)
                Service->SendInputEvent(Input, Generation, Display);
        };
        Callbacks.SelectDisplay = [this](unsigned Display)
        {
            if (!Generation || !Viewer)
                return;
            const auto Info = Service->Snapshot().Session;
            // 0.1ms 无感秒切并行桌面：优先直接切换已预热的同窗口内嵌双流渲染面，零等待零重建，
            // 先立刻唤醒前台桌面至全速（0），再将后台桌面降频至 5fps，杜绝唤醒排队额外 RTT。
            if (Display == Info.Display)
            {
                PendingEmbeddedDisplay = 0;
                const unsigned Prev = Viewer->ActiveEmbeddedDisplay();
                if (Prev != 0)
                {
                    Viewer->ShowEmbeddedRender(0);
                    Service->SetDisplayStreamFps(Prev, 5, Generation);
                }
                // 无论先前是否处于副屏，切回主屏时无条件确保主桌面恢复全速，彻底杜绝残留 5fps 锁帧
                Service->SetDisplayStreamFps(0, 0, Generation);
                return;
            }
            else if (EmbeddedDisplays.contains(Display))
            {
                const auto StreamIt = std::ranges::find(Info.DisplayStreams, Display, &win::DisplayStreamInfo::Id);
                if (StreamIt != Info.DisplayStreams.end() && StreamIt->Error.empty())
                {
                    if (!Info.DisplayScreenModes.contains(Display))
                        Service->RequestDisplayScreenOptions(Display, Generation);
                    if (StreamIt->Video.Frames > 0)
                    {
                        PendingEmbeddedDisplay = 0;
                        const unsigned Prev = Viewer->ActiveEmbeddedDisplay();
                        Viewer->ShowEmbeddedRender(Display);
                        Service->SetDisplayStreamFps(Display, 0, Generation);
                        // 仅当真正发生切换时才降频旧桌面，杜绝重复点击当前标签时把自己降频到 5fps！
                        if (Prev != Display)
                            Service->SetDisplayStreamFps(Prev, 5, Generation);
                        return;
                    }
                    // 副屏仍在预热首帧时记录目标并先唤醒全速，首帧一到自动无感切入，避免回退 SelectDisplay 拆流重建
                    PendingEmbeddedDisplay = Display;
                    Service->SetDisplayStreamFps(Display, 0, Generation);
                    return;
                }
            }
            PendingEmbeddedDisplay = 0;
            if (const unsigned Prev = Viewer->ActiveEmbeddedDisplay(); Prev != 0)
            {
                Viewer->ShowEmbeddedRender(0);
                Service->SetDisplayStreamFps(0, 0, Generation);
                Service->SetDisplayStreamFps(Prev, 5, Generation);
            }
            Service->SelectDisplay(Display, Generation);
        };
        Callbacks.DetachDisplay = [this](unsigned Display) { OpenDetachedDisplay(Display); };
        Callbacks.PrivacyBlank = [this](bool Enabled)
        {
            if (Generation)
                Service->SetPrivacyScreen(Enabled, Generation);
        };
        Callbacks.DropFile = [this](std::filesystem::path Path) { EnqueueDroppedFile(std::move(Path)); };
        Callbacks.Screenshot = [this]
        {
            if (!Generation || !Service)
                return;
            const auto Still = Service->CaptureScreenshot();
            if (!Still)
            {
                ClipboardNotice = L"截屏失败：当前画面尚未就绪";
                ClipboardNoticeUntil = lr::Clock::now() + 3s;
                Publish();
                return;
            }
            const auto Dest = MediaOutputDirectory(FOLDERID_Pictures) /
                (L"LanRemote_" + TimestampTag() + L".png");
            ClipboardNotice = L"正在后台保存截屏至 图片\\LanRemote…";
            ClipboardNoticeUntil = lr::Clock::now() + 4s;
            Publish();
            // 卸载 WIC PNG 编码与落盘至后台线程，零阻塞 Win32 UI 消息泵
            std::thread(
                [Still, Dest]
                {
                    (void)SaveVideoStillPng(*Still, Dest);
                })
                .detach();
        };
        Callbacks.ToggleRecording = [this]
        {
            if (!Generation || !Service)
                return;
            const auto Info = Service->Snapshot().Session;
            if (Info.Recording)
            {
                Service->StopRecording();
                ClipboardNotice = L"已保存录屏至 视频\\LanRemote";
                ClipboardNoticeUntil = lr::Clock::now() + 4s;
            }
            else
            {
                const auto Dest = MediaOutputDirectory(FOLDERID_Videos) /
                    (L"LanRemote_" + TimestampTag() + L".mp4");
                if (Service->StartRecording(Dest, Generation))
                    ClipboardNotice = L"开始本地录屏 (MP4)…";
                else
                    ClipboardNotice = L"无法启动录屏（MP4 封装器未就绪）";
                ClipboardNoticeUntil = lr::Clock::now() + 4s;
            }
            Publish();
        };
        Callbacks.TrueColor = [this](bool Enabled)
        {
            if (!Generation)
                return;
            const auto Info = Service->Snapshot().Session;
            if (Info.Generation != Generation || Info.Phase != lr::Phase::Streaming ||
                !Info.VideoTransition.empty())
                return;
            auto Video = Info.ConfiguredVideo;
            auto Policy = Info.ConfiguredPolicy;
            Video.Chroma = Enabled ? lr::VideoChroma::Yuv444 : lr::VideoChroma::Yuv420;
            if (Enabled && Video.Codec == lr::VideoCodec::Av1)
                Video.Codec = lr::VideoCodec::Hevc;
            Service->ChangeQuality(Video, Generation, Policy);
        };
        Callbacks.SendSas = [this]
        {
            if (!Generation || !Service->Snapshot().Session.SasAvailable)
            {
                return false;
            }
            Service->SendSas(Generation);
            return true;
        };
        Callbacks.Retry = [this]
        {
            if (Target && ViewerEnded && !Closing)
                ConnectViewer();
        };
        Callbacks.Files = [this]
        {
            ShowWorkspace();
            OpenPanel = "files";
            ++PanelRevision;
            Wake->Post();
        };
        auto Session = std::make_unique<win::SessionWindow>(std::move(Callbacks));
        Session->SetPreferences(SessionUi);
        Session->SetDarkTheme(DarkMode);
        Session->Create(L"LanRemote · " + win::Wide(Peer.Name),
            reinterpret_cast<void*>(GetClassLongPtrW(Window, GCLP_HICON)));
        Viewer = std::move(Session);
        ConnectViewer(RequestedAt);
    }

    void EnqueueDroppedFile(std::filesystem::path Path)
    {
        if (!Generation || !Service || Path.empty())
            return;
        DroppedFiles.push_back(std::move(Path));
        PumpDroppedFiles(Service->Snapshot().Session);
    }

    void PumpDroppedFiles(const win::SessionInfo& Info)
    {
        const auto Phase = Info.File.Phase;
        const bool Idle = Phase == lr::FilePhase::Idle || Phase == lr::FilePhase::Complete ||
            Phase == lr::FilePhase::Failed || Phase == lr::FilePhase::Declined ||
            Phase == lr::FilePhase::Cancelled;
        if (!Idle)
        {
            DropOfferInFlight = false;
            return;
        }
        if (DropOfferInFlight)
        {
            if (lr::Clock::now() - DropOfferSentAt < 3s)
                return;
            DropOfferInFlight = false;
        }
        if (DroppedFiles.empty() || !Generation || !Service || Info.Hosting || Info.Phase != lr::Phase::Streaming ||
            !Info.File.Available)
            return;
        auto Next = std::move(DroppedFiles.front());
        DroppedFiles.pop_front();
        DropOfferInFlight = true;
        DropOfferSentAt = lr::Clock::now();
        ClipboardNotice = L"正在发送拖入文件：" + Next.filename().wstring();
        ClipboardNoticeUntil = lr::Clock::now() + 4s;
        Service->OfferFile(std::move(Next), Generation);
    }

    void OpenDetachedDisplay(unsigned DisplayId)
    {
        if (!Generation || !Service || !Target || !DisplayId)
            return;
        if (auto It = DetachedWindows.find(DisplayId); It != DetachedWindows.end() && It->second)
        {
            It->second->Activate();
            return;
        }
        // 若该并行桌面之前以同窗内嵌方式预热，先隐藏内嵌面并恢复主屏全速，延迟至新流就绪后再销毁旧 HWND（防 D3D11 UAF）
        if (EmbeddedDisplays.erase(DisplayId) > 0)
        {
            if (Viewer)
            {
                if (Viewer->ActiveEmbeddedDisplay() == DisplayId)
                {
                    Viewer->ShowEmbeddedRender(0);
                    Service->SetDisplayStreamFps(0, 0, Generation);
                }
                Viewer->HideEmbeddedRender(DisplayId);
            }
            ClosingEmbeddedDisplays.insert(DisplayId);
        }
        const auto Info = Service->Snapshot().Session;
        if (Info.Generation != Generation || Info.Phase != lr::Phase::Streaming ||
            !Info.DisplayStreamsSupported || DisplayId == Info.Display)
            return;
        win::SessionCallbacks SubCb;
        SubCb.Input = [this, DisplayId](lr::Input Input)
        {
            if (Generation)
                Service->SendInputEvent(Input, Generation, DisplayId);
        };
        SubCb.ScreenResolution = [this, DisplayId](lr::ScreenSize Size)
        {
            if (!Generation)
                return;
            const auto Cur = Service->Snapshot().Session;
            if (Cur.Generation != Generation || Cur.Phase != lr::Phase::Streaming ||
                !Cur.VideoTransition.empty())
                return;
            Service->SetScreenSize(Size, Generation, DisplayId);
        };
        SubCb.ScreenScale = [this, DisplayId](unsigned Percent)
        {
            if (Generation)
                Service->SetScreenScale(Percent, Generation, DisplayId);
        };
        SubCb.QuickQuality = [this](std::optional<unsigned> FrameRate, std::optional<unsigned> Bitrate)
        {
            if (!Generation)
                return;
            const auto Cur = Service->Snapshot().Session;
            if (Cur.Generation != Generation || Cur.Phase != lr::Phase::Streaming ||
                !Cur.VideoTransition.empty())
                return;
            auto Video = Cur.ConfiguredVideo;
            auto Policy = Cur.ConfiguredPolicy;
            if (FrameRate)
            {
                Policy.FollowRefresh = *FrameRate == 0;
                if (*FrameRate)
                    Video.Fps = *FrameRate;
                Policy.AdaptFps = Policy.FollowRefresh;
            }
            if (Bitrate)
            {
                Policy.AdaptBitrate = *Bitrate == 0;
                Video.Kbps = *Bitrate ? *Bitrate : lr::AutomaticVideo.Kbps;
            }
            Service->ChangeQuality(Video, Generation, Policy);
        };
        SubCb.MuteAudio = [this](bool Muted) { Service->MuteSystemAudio(Muted, Generation); };
        SubCb.Clipboard = [this](bool ReadRemote) { Service->RequestClipboard(ReadRemote, Generation); };
        SubCb.ClipboardSync = [this](bool Enabled) { Service->SyncClipboard(Enabled, Generation); };
        SubCb.PrivacyBlank = [this](bool Enabled)
        {
            if (Generation)
                Service->SetPrivacyScreen(Enabled, Generation);
        };
        SubCb.RemoveExtendedDisplay = [this]
        {
            if (!Generation)
                return;
            const auto Cur = Service->Snapshot().Session;
            if (Cur.Generation != Generation || Cur.Phase != lr::Phase::Streaming ||
                !Cur.VideoTransition.empty() || Cur.DisplayCommandPending)
                return;
            Service->ManageDisplay({lr::DisplayAction::Remove, 0, 0, 0}, Generation);
        };
        SubCb.Closed = [this, DisplayId]
        {
            if (Service)
                Service->CloseDisplayStream(DisplayId);
            if (auto It = DetachedWindows.find(DisplayId); It != DetachedWindows.end())
            {
                if (It->second)
                    It->second->Hide();
                ClosingDetachedWindows[DisplayId] = std::move(It->second);
                DetachedWindows.erase(It);
            }
            Wake->Post();
        };
        SubCb.DropFile = [this](std::filesystem::path Path) { EnqueueDroppedFile(std::move(Path)); };
        auto Sub = std::make_unique<win::SessionWindow>(std::move(SubCb));
        Sub->SetPreferences(SessionUi);
        Sub->SetDarkTheme(DarkMode);
        Sub->Create(L"LanRemote · " + win::Wide(Target->Name) + L" · 独立屏幕 " + std::to_wstring(DisplayId),
            reinterpret_cast<void*>(GetClassLongPtrW(Window, GCLP_HICON)));
        Sub->Update(L"正在打开独立屏幕…", 0, 0, false);
        void* Render = Sub->RenderHandle();
        DetachedWindows.emplace(DisplayId, std::move(Sub));
        Service->OpenDisplayStream(DisplayId, Render, Generation);
        Service->SetDisplayStreamFps(DisplayId, 0, Generation);
        Service->RequestDisplayScreenOptions(DisplayId, Generation);
    }

    void CloseAllDetachedWindows()
    {
        for (const auto Id : EmbeddedDisplays)
        {
            if (Viewer)
                Viewer->RemoveEmbeddedRender(Id);
            if (Service)
                Service->CloseDisplayStream(Id);
        }
        EmbeddedDisplays.clear();
        for (const auto Id : ClosingEmbeddedDisplays)
        {
            if (Viewer)
                Viewer->RemoveEmbeddedRender(Id);
        }
        ClosingEmbeddedDisplays.clear();
        FailedEmbeddedDisplays.clear();
        FailedEmbeddedGeneration = 0;
        PendingEmbeddedDisplay = 0;
        SecondaryFpsDisplay_ = 0;
        SecondaryFpsPrevFrames_ = 0;
        SecondaryFpsEstimate_ = -1;
        DropOfferInFlight = false;
        for (auto& [Id, Sub] : DetachedWindows)
        {
            if (Service)
                Service->CloseDisplayStream(Id);
            if (Sub)
                Sub->Close();
        }
        DetachedWindows.clear();
        for (auto& [Id, Sub] : ClosingDetachedWindows)
        {
            if (Sub)
                Sub->Close();
        }
        ClosingDetachedWindows.clear();
    }

    void SyncEmbeddedParallelDesktops(const win::SessionInfo& Info)
    {
        if (!Viewer || !Service || !Generation || Info.Phase != lr::Phase::Streaming ||
            !Info.DisplayStreamsSupported)
        {
            return;
        }
        if (FailedEmbeddedGeneration != Generation)
        {
            FailedEmbeddedGeneration = Generation;
            FailedEmbeddedDisplays.clear();
        }
        // 回收已确认流停止的延迟销毁内嵌 HWND（绝不在 GStreamer 渲染中提前 DestroyWindow）
        std::vector<unsigned> ReadyToDestroy;
        for (const auto Id : ClosingEmbeddedDisplays)
        {
            const bool Closed = std::ranges::find(Info.ClosedDisplayStreams, Id) != Info.ClosedDisplayStreams.end();
            const bool DetachedReady = DetachedWindows.contains(Id) &&
                std::ranges::any_of(Info.DisplayStreams, [Id](const win::DisplayStreamInfo& S)
                    { return S.Id == Id && S.Error.empty() && S.Video.Frames > 0; });
            if (Closed || DetachedReady)
                ReadyToDestroy.push_back(Id);
        }
        for (const auto Id : ReadyToDestroy)
        {
            Viewer->RemoveEmbeddedRender(Id);
            ClosingEmbeddedDisplays.erase(Id);
        }
        // 清理已消失、已切为主屏、已出错、或已拖出独立窗口的内嵌预热流
        std::vector<unsigned> ToRemove;
        for (const auto Id : EmbeddedDisplays)
        {
            const bool Missing = std::ranges::find(Info.Displays, Id, &lr::DisplayMode::Id) == Info.Displays.end();
            const bool Closed = std::ranges::find(Info.ClosedDisplayStreams, Id) != Info.ClosedDisplayStreams.end();
            const auto StreamIt = std::ranges::find(Info.DisplayStreams, Id, &win::DisplayStreamInfo::Id);
            const bool Errored = StreamIt != Info.DisplayStreams.end() && !StreamIt->Error.empty();
            if (StreamIt != Info.DisplayStreams.end() && StreamIt->Video.Width >= 64 && StreamIt->Video.Height >= 64)
                Viewer->SetEmbeddedDisplaySize(Id, StreamIt->Video.Width, StreamIt->Video.Height);
            if (Missing || Closed || Errored || Id == Info.Display || DetachedWindows.contains(Id))
            {
                // 仅真正出错才拉黑；若是原地切换副屏分辨率触发的正常关流（Closed && !Errored && !Missing），允许自动重建新分辨率流
                if (Errored)
                    FailedEmbeddedDisplays.insert(Id);
                ToRemove.push_back(Id);
            }
        }
        for (const auto Id : ToRemove)
        {
            if (Viewer->ActiveEmbeddedDisplay() == Id)
            {
                Viewer->ShowEmbeddedRender(0);
                Service->SetDisplayStreamFps(0, 0, Generation);
            }
            Viewer->HideEmbeddedRender(Id);
            ClosingEmbeddedDisplays.insert(Id);
            if (!DetachedWindows.contains(Id))
                Service->CloseDisplayStream(Id);
            EmbeddedDisplays.erase(Id);
        }
        // 若存在待切入的预热并行桌面且首帧已到达，立即 0.1ms 无感切入并降频旧前台
        if (PendingEmbeddedDisplay != 0 && EmbeddedDisplays.contains(PendingEmbeddedDisplay))
        {
            const auto StreamIt = std::ranges::find(Info.DisplayStreams, PendingEmbeddedDisplay,
                &win::DisplayStreamInfo::Id);
            if (StreamIt != Info.DisplayStreams.end() && StreamIt->Error.empty() && StreamIt->Video.Frames > 0)
            {
                const unsigned TargetDisp = std::exchange(PendingEmbeddedDisplay, 0u);
                const unsigned Prev = Viewer->ActiveEmbeddedDisplay();
                Viewer->ShowEmbeddedRender(TargetDisp);
                Service->SetDisplayStreamFps(TargetDisp, 0, Generation);
                if (Prev != TargetDisp)
                    Service->SetDisplayStreamFps(Prev, 5, Generation);
            }
        }
        // 自动为其余物理副屏 / 新建「+」并行虚拟桌面预热内嵌渲染面（后台 5fps 保活，点击标签 0.1ms 无感秒切）
        for (const auto& Disp : Info.Displays)
        {
            if (Disp.Id == Info.Display || DetachedWindows.contains(Disp.Id) ||
                EmbeddedDisplays.contains(Disp.Id) || ClosingEmbeddedDisplays.contains(Disp.Id) ||
                FailedEmbeddedDisplays.contains(Disp.Id))
                continue;
            if (void* Render = Viewer->EnsureEmbeddedRender(Disp.Id))
            {
                EmbeddedDisplays.insert(Disp.Id);
                Service->OpenDisplayStream(Disp.Id, Render, Generation);
                Service->SetDisplayStreamFps(Disp.Id, 5, Generation);
            }
        }
    }

    void SyncDetachedWindows(const win::SessionInfo& Info)
    {
        for (auto It = ClosingDetachedWindows.begin(); It != ClosingDetachedWindows.end();)
        {
            const bool ClosedByService = std::ranges::find(Info.ClosedDisplayStreams, It->first) !=
                Info.ClosedDisplayStreams.end();
            if (ClosedByService || Info.Phase != lr::Phase::Streaming)
            {
                if (It->second)
                    It->second->Close();
                It = ClosingDetachedWindows.erase(It);
            }
            else
            {
                ++It;
            }
        }
        if (DetachedWindows.empty())
            return;
        const unsigned LocalRefresh = CachedLocalRefresh_ ? CachedLocalRefresh_ : 60u;
        const unsigned MaxFps = std::min(LocalRefresh, Info.ConfiguredVideo.Software ? 30u : 240u);
        const bool Is444 = Info.Requested.Chroma == lr::VideoChroma::Yuv444;
        const std::wstring CodecName = std::wstring(Info.Requested.Codec == lr::VideoCodec::Av1 ? L"AV1"
            : Info.Requested.Codec == lr::VideoCodec::Hevc                                      ? L"H.265"
                                                                                                : L"H.264") +
            (Is444 ? L" 4:4:4" : L"");
        std::vector<unsigned> ToClose;
        for (auto& [Id, Sub] : DetachedWindows)
        {
            const bool ClosedByService = std::ranges::find(Info.ClosedDisplayStreams, Id) !=
                Info.ClosedDisplayStreams.end();
            const bool MissingDisplay = std::ranges::find(Info.Displays, Id, &lr::DisplayMode::Id) ==
                Info.Displays.end();
            if (MissingDisplay || Id == Info.Display || Info.Phase != lr::Phase::Streaming)
            {
                ToClose.push_back(Id);
                continue;
            }
            const auto StreamIt = std::ranges::find(Info.DisplayStreams, Id, &win::DisplayStreamInfo::Id);
            if (ClosedByService && StreamIt == Info.DisplayStreams.end() && Sub && Service)
            {
                // 独立窗口原地切换分辨率后流被重建：保留该独立窗口并自动按新分辨率无缝重开
                Service->OpenDisplayStream(Id, Sub->RenderHandle(), Generation);
                Service->SetDisplayStreamFps(Id, 0, Generation);
                Service->RequestDisplayScreenOptions(Id, Generation);
                continue;
            }
            if (StreamIt == Info.DisplayStreams.end() || !Sub)
                continue;
            const bool SubReady = StreamIt->Error.empty() && StreamIt->Video.Frames > 0;
            const std::wstring SubStatus = !StreamIt->Error.empty()
                ? win::Wide(StreamIt->Error)
                : SubReady
                ? (L"独立屏幕 · " + std::to_wstring(StreamIt->Video.Width) + L"×" +
                      std::to_wstring(StreamIt->Video.Height))
                : L"正在连接独立屏幕…";
            const lr::ScreenModes* SubModes = nullptr;
            if (const auto It = Info.DisplayScreenModes.find(Id); It != Info.DisplayScreenModes.end())
                SubModes = &It->second;
            else if (Info.ScreenModeOptions)
                SubModes = &*Info.ScreenModeOptions;
            const lr::ScreenScales* SubScales = nullptr;
            if (const auto It = Info.DisplayScreenScales.find(Id); It != Info.DisplayScreenScales.end())
                SubScales = &It->second;
            else if (Info.ScreenScaleOptions)
                SubScales = &*Info.ScreenScaleOptions;
            const auto DispIt = std::ranges::find(Info.Displays, Id, &lr::DisplayMode::Id);
            const unsigned SrcW = DispIt != Info.Displays.end() && DispIt->Width ? DispIt->Width : StreamIt->Video.Width;
            const unsigned SrcH = DispIt != Info.Displays.end() && DispIt->Height ? DispIt->Height : StreamIt->Video.Height;
            Sub->Update(SubStatus, StreamIt->Video.Width, StreamIt->Video.Height, SubReady, false,
                {Info.ClipboardSupported && !Info.ClipboardPending, Info.AudioShared, Info.AudioMuted,
                    Id, {}, Info.Generation, Info.File.Available,
                    {StreamIt->Video.ActiveFps, StreamIt->Video.ActiveFps, Info.BitrateKbps / 1000.,
                        StreamIt->Video.MediaRttMs, StreamIt->Video.Dropped,
                        StreamIt->Video.Frames, Info.SignalingRttMs, Info.InputRttMs, Info.FastInputActive, CodecName},
                    Info.ClipboardSync, Info.RelativePointer, SrcW, SrcH,
                    {}, false, Info.InputPaused, Info.ConfiguredPolicy.Mode,
                    false, {},
                    Info.ConfiguredPolicy.FollowRefresh ? 0u : Info.ConfiguredVideo.Fps,
                    Info.ConfiguredPolicy.AdaptBitrate ? 0u : Info.ConfiguredVideo.Kbps, MaxFps,
                    SubModes, SubScales, LocalRefresh,
                    std::max(1u, lr::VideoBitrateLimit(Info.Requested) / 1000),
                    Info.PrivacyBlank, false, Is444, Info.VoiceUplinkActive});
        }
        for (const auto Id : ToClose)
        {
            if (auto It = DetachedWindows.find(Id); It != DetachedWindows.end())
            {
                const bool ClosedByService = std::ranges::find(Info.ClosedDisplayStreams, Id) !=
                    Info.ClosedDisplayStreams.end();
                if (ClosedByService || Info.Phase != lr::Phase::Streaming)
                {
                    if (It->second)
                        It->second->Close();
                }
                else
                {
                    if (Service)
                        Service->CloseDisplayStream(Id);
                    if (It->second)
                        It->second->Hide();
                    ClosingDetachedWindows[Id] = std::move(It->second);
                }
                DetachedWindows.erase(It);
            }
        }
    }

    void ConnectViewer(lr::Clock::time_point RequestedAt = lr::Clock::now())
    {
        ViewerStarted = RequestedAt;
        Generation = 0;
        SeenViewer = false;
        ViewerEnded = false;
        ClipboardRevision = 0;
        ClipboardNotice.clear();
        Viewer->Update(L"正在验证设备…", 0, 0, false);
        SetTimer(Window, ConnectionDeadline, 1000, nullptr);
        if (Target->LanAccount)
            Service->ConnectLanAccount(Target->Peer, Target->Address, Target->Name, Quality,
                Viewer->RenderHandle(), ViewerStarted, QualityPolicy);
        else if (Target->TrustedLan)
            Service->ConnectTrustedLan(Target->Peer, Target->Address, Target->Name, Quality,
                Viewer->RenderHandle(), ViewerStarted, QualityPolicy);
        else if (Target->Origin == win::ConnectionOrigin::Paired)
            Service->Connect(Target->Peer, Target->Address, Quality, Viewer->RenderHandle(), ViewerStarted,
                QualityPolicy);
        else
            Service->ConnectWorkspace(Target->Peer, Quality, Viewer->RenderHandle(), ViewerStarted,
                QualityPolicy, Target->AssistanceKey);
    }

    void UpdateViewer(const win::DesktopState& State, bool Deadline)
    {
        if (!Viewer)
            return;
        const auto& Info = State.Session;
        if (!Info.Hosting && Info.Phase != lr::Phase::Disconnected)
        {
            SeenViewer = true;
            KillTimer(Window, ConnectionDeadline);
            const bool Streaming = Info.Phase == lr::Phase::Streaming;
            const bool Ready = Streaming && !Info.MediaRecovering && !Info.TransitionStill;
            const auto InputNotice =
                Ready && Info.VideoTransition.empty() ? RemoteInputNotice(Info) : std::wstring_view{};
            auto Status = Ready ? std::wstring(win::RouteText(Info.Route)) + L" · " +
                    std::to_wstring(Info.Video.Width) + L"×" + std::to_wstring(Info.Video.Height)
                                : win::PhaseText(Info.Phase);
            if (Ready)
            {
                Quality = Info.ConfiguredVideo;
                QualityPolicy = Info.ConfiguredPolicy;
                if (!Info.QualityFallback.empty())
                    Status = win::StatusText(Info.QualityFallback);
            }
            if (Ready && Info.Generation != Generation && Target &&
                Target->Origin != win::ConnectionOrigin::Assistance)
            {
                auto& Saved = Preferences[Target->Peer];
                Saved.LastConnected = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                                          .count();
                try
                {
                    win::SaveDevicePreferences(Profile / L"device-preferences.bin", Preferences);
                }
                catch (const std::exception&)
                {
                    LocalStatus = "无法保存最近连接时间。";
                }
            }
            if (Info.ClipboardResult && Info.ClipboardRevision != ClipboardRevision)
            {
                ClipboardRevision = Info.ClipboardRevision;
                switch (*Info.ClipboardResult)
                {
                case lr::ClipboardResult::Success:
                    ClipboardNotice = L"已同步剪贴板文本";
                    break;
                case lr::ClipboardResult::Denied:
                    ClipboardNotice = L"请在被控端允许本次会话的剪贴板";
                    break;
                case lr::ClipboardResult::Empty:
                    ClipboardNotice = L"剪贴板中没有文本";
                    break;
                case lr::ClipboardResult::TooLarge:
                    ClipboardNotice = L"剪贴板文本超过 16 KiB";
                    break;
                default:
                    ClipboardNotice = L"暂时无法访问剪贴板";
                    break;
                }
                ClipboardNoticeUntil = lr::Clock::now() + 4s;
            }
            if (Ready && lr::Clock::now() < ClipboardNoticeUntil)
                Status = ClipboardNotice;
            if (Ready && Info.File.Phase == lr::FilePhase::Incoming)
                Status = L"收到文件 · 在主窗口确认";
            if (!Info.VideoTransition.empty())
                Status = win::Wide(Info.VideoTransition);
            else if (Info.MediaRecovering && !State.Status.empty())
                Status = win::StatusText(State.Status);
            else if (Info.Phase == lr::Phase::Reconnecting && !State.Status.empty())
                Status = win::PhaseText(Info.Phase) + std::wstring(L" ") + win::StatusText(State.Status);
            else if (!InputNotice.empty())
                Status = InputNotice;
            // 帧率上限以主控端显示器刷新率为准（按 HMONITOR 缓存，避免每次 Publish 调用 QueryDisplayConfig 内核查询）。
            unsigned LocalRefresh = CachedLocalRefresh_;
            if (const auto Owner = Viewer ? GetParent(static_cast<HWND>(Viewer->VideoHandle())) : Window; Owner)
            {
                const auto Monitor = MonitorFromWindow(Owner, MONITOR_DEFAULTTONEAREST);
                if (Monitor && Monitor != CachedLocalMonitor_)
                {
                    CachedLocalMonitor_ = Monitor;
                    const auto LocalDisplay = win::ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(Monitor));
                    CachedLocalRefresh_ = LocalDisplay.Refresh >= 15
                        ? std::clamp(LocalDisplay.Refresh, 30u, 240u)
                        : 60u;
                }
                LocalRefresh = CachedLocalRefresh_;
            }
            const unsigned MaxFps = std::min(LocalRefresh, Info.ConfiguredVideo.Software ? 30u : 240u);
            const bool Is444 = Info.Requested.Chroma == lr::VideoChroma::Yuv444;
            const std::wstring CodecName = std::wstring(Info.Requested.Codec == lr::VideoCodec::Av1 ? L"AV1"
                : Info.Requested.Codec == lr::VideoCodec::Hevc                                      ? L"H.265"
                                                                                                    : L"H.264") +
                (Is444 ? L" 4:4:4" : L"");
            SyncEmbeddedParallelDesktops(Info);
            SyncDetachedWindows(Info);
            PumpDroppedFiles(Info);
            std::vector<unsigned> DetachedIds;
            DetachedIds.reserve(DetachedWindows.size());
            for (const auto& [Id, Sub] : DetachedWindows)
                DetachedIds.push_back(Id);
            // 当处于内嵌并行副屏视图时，使用当前可见副屏的实时帧率/RTT/帧计数，避免顶栏误显后台 5fps 主屏指标
            double HudSendFps = Info.SendFps;
            double HudRecvFps = Info.ReceiveFps;
            double HudRttMs = Info.Video.MediaRttMs;
            std::uint64_t HudDropped = Info.Video.Dropped;
            std::uint64_t HudFrames = Info.Video.Frames;
            if (const unsigned ActiveSec = Viewer->ActiveEmbeddedDisplay(); ActiveSec != 0)
            {
                if (const auto StreamIt = std::ranges::find(Info.DisplayStreams, ActiveSec,
                        &win::DisplayStreamInfo::Id);
                    StreamIt != Info.DisplayStreams.end() && StreamIt->Error.empty())
                {
                    HudSendFps = StreamIt->Video.ActiveFps;
                    HudRecvFps = StreamIt->Video.ActiveFps;
                    if (StreamIt->Video.MediaRttMs >= 0)
                        HudRttMs = StreamIt->Video.MediaRttMs;
                    HudDropped = StreamIt->Video.Dropped;
                    HudFrames = StreamIt->Video.Frames;
                }
            }
            const unsigned ActiveDispForMenu = Viewer->ActiveEmbeddedDisplay() != 0
                ? Viewer->ActiveEmbeddedDisplay()
                : Info.Display;
            const lr::ScreenModes* ActiveModes = nullptr;
            if (const auto It = Info.DisplayScreenModes.find(ActiveDispForMenu); It != Info.DisplayScreenModes.end())
                ActiveModes = &It->second;
            else if (Info.ScreenModeOptions)
                ActiveModes = &*Info.ScreenModeOptions;
            const lr::ScreenScales* ActiveScales = nullptr;
            if (const auto It = Info.DisplayScreenScales.find(ActiveDispForMenu); It != Info.DisplayScreenScales.end())
                ActiveScales = &It->second;
            else if (Info.ScreenScaleOptions)
                ActiveScales = &*Info.ScreenScaleOptions;
            Viewer->Update(Status, Info.Video.Width, Info.Video.Height, Ready, false,
                {Info.ClipboardSupported && !Info.ClipboardPending, Info.AudioShared, Info.AudioMuted,
                    Info.Display, Info.Displays, Info.Generation, Info.File.Available,
                    {HudSendFps, HudRecvFps, Info.BitrateKbps / 1000., HudRttMs,
                        HudDropped, HudFrames, Info.SignalingRttMs,
                        Info.InputRttMs, Info.FastInputActive, CodecName},
                    Info.ClipboardSync, Info.RelativePointer, Info.SourceWidth, Info.SourceHeight,
                    Info.TransitionStill, !InputNotice.empty(), Info.InputPaused, Info.ConfiguredPolicy.Mode,
                    Info.DisplayStreamsSupported, DetachedIds,
                    Info.ConfiguredPolicy.FollowRefresh ? 0u : Info.ConfiguredVideo.Fps,
                    Info.ConfiguredPolicy.AdaptBitrate ? 0u : Info.ConfiguredVideo.Kbps, MaxFps,
                    ActiveModes, ActiveScales, LocalRefresh,
                    std::max(1u, lr::VideoBitrateLimit(Info.Requested) / 1000),
                    Info.PrivacyBlank, Info.Recording, Is444, Info.VoiceUplinkActive});
            Generation = Streaming ? Info.Generation : 0;
        }
        else if (Closing)
        {
            KillTimer(Window, ConnectionDeadline);
            DroppedFiles.clear();
            CloseAllDetachedWindows();
            QualityWindow.reset();
            Viewer.reset();
            Target.reset();
            Generation = 0;
        }
        else if ((SeenViewer || Deadline) && !ViewerEnded)
        {
            KillTimer(Window, ConnectionDeadline);
            DroppedFiles.clear();
            CloseAllDetachedWindows();
            ViewerEnded = true;
            Viewer->Update(State.Status.empty() ? L"连接已结束" : win::StatusText(State.Status), 0, 0, false,
                true);
            Generation = 0;
        }
    }

    void Publish(bool Deadline = false)
    {
        FinishRelayJoin();
        FinishVirtualInstall();
        const auto Current = Service->Snapshot();
        if (MachineAgent)
        {
            const auto [AcctUser, AcctSecret] = Service->AccountLanCredentials();
            if (AcctUser != SyncedAccountUser_ || AcctSecret != SyncedAccountSecret_)
            {
                if (SyncReceiverAccount(AcctUser, AcctSecret))
                {
                    SyncedAccountUser_ = AcctUser;
                    SyncedAccountSecret_ = AcctSecret;
                }
            }
        }
        UpdateKeepAwake(Current);
        if (Receiver && Current.Confirmation && Current.Confirmation->Id != ShownConfirmation)
        {
            ShownConfirmation = Current.Confirmation->Id;
            ShowReceiver(true);
        }
        if (FilePicker &&
            (Current.Session.Phase != lr::Phase::Streaming || Current.Session.Generation != PickerGeneration))
            DismissFilePicker();
        RefreshDiscovery(Current);
        UpdateViewer(Current, Deadline);
        if (QualityWindow)
            QualityWindow->Publish();
        const auto Effective = WithMachineReceiver(Current);
        const bool NeedsCountdown =
            ((Effective.Pairing.has_value() || !Effective.ShortPairingCode.empty()) &&
                !Effective.PairingPermanent) ||
            Effective.Assistance.Key.has_value();
        if (NeedsCountdown != Countdown)
        {
            Countdown = NeedsCountdown;
            if (Countdown)
                SetTimer(Window, PairingCountdown, 1000, nullptr);
            else
                KillTimer(Window, PairingCountdown);
        }
        if (!Sink)
            return;
        // 串流态本地遥测会以 <=50ms 节拍推动原生 Win32 HUD 即时更新；对背后 Flutter 主窗口仅在非遥测状态变化
        // 或距上次推送满 350ms 时才序列化 55 键 EncodableMap，避免高频点击导致 UI 线程 IPC 过载。
        const auto NowPush = lr::Clock::now();
        const bool IsStreamingNow = Effective.Session.Phase == lr::Phase::Streaming;
        const bool NonTelemetryChanged = !LastSnapshot.has_value() || Deadline ||
            IsStreamingNow != LastFlutterStreaming_ ||
            Effective.Session.Generation != LastFlutterGen_ ||
            Effective.Session.Display != LastFlutterDisplay_ ||
            Effective.Session.Displays.size() != LastFlutterDisplayCount_ ||
            Effective.Session.DisplayStreams.size() != LastFlutterStreamCount_ ||
            Effective.Status != LastFlutterStatus_ ||
            Effective.Accepting != LastFlutterAccepting_ ||
            Effective.Adding != LastFlutterAdding_ ||
            Effective.Confirmation.has_value() != LastFlutterHasConfirm_ ||
            Effective.Peers.size() != LastFlutterPeerCount_ ||
            Effective.Terminals.size() != LastFlutterTerminalCount_ ||
            Effective.Session.PrivacyBlank != LastFlutterPrivacy_ ||
            Effective.Session.Recording != LastFlutterRecording_ ||
            Effective.Session.AudioMuted != LastFlutterAudioMuted_ ||
            Effective.Session.File.Phase != LastFlutterFilePhase_ ||
            Effective.Session.ClipboardPending != LastFlutterClipPending_ ||
            Effective.Session.VideoTransition != LastFlutterTransition_;
        if (IsStreamingNow && !NonTelemetryChanged && NowPush - LastFlutterPush_ < 350ms)
            return;
        auto Next = Snapshot(Effective);
        if (LastSnapshot && *LastSnapshot == Next)
            return;
        LastFlutterPush_ = NowPush;
        LastFlutterStreaming_ = IsStreamingNow;
        LastFlutterGen_ = Effective.Session.Generation;
        LastFlutterDisplay_ = Effective.Session.Display;
        LastFlutterDisplayCount_ = Effective.Session.Displays.size();
        LastFlutterStreamCount_ = Effective.Session.DisplayStreams.size();
        LastFlutterStatus_ = Effective.Status;
        LastFlutterAccepting_ = Effective.Accepting;
        LastFlutterAdding_ = Effective.Adding;
        LastFlutterHasConfirm_ = Effective.Confirmation.has_value();
        LastFlutterPeerCount_ = Effective.Peers.size();
        LastFlutterTerminalCount_ = Effective.Terminals.size();
        LastFlutterPrivacy_ = Effective.Session.PrivacyBlank;
        LastFlutterRecording_ = Effective.Session.Recording;
        LastFlutterAudioMuted_ = Effective.Session.AudioMuted;
        LastFlutterFilePhase_ = Effective.Session.File.Phase;
        LastFlutterClipPending_ = Effective.Session.ClipboardPending;
        LastFlutterTransition_ = Effective.Session.VideoTransition;
        LastSnapshot = std::move(Next);
        Sink->Success(*LastSnapshot);
    }

    HWND Window;
    const bool Receiver, HasInstalledReceiver, InstalledReception;
    bool MachineAgent;
    std::future<std::optional<ReceiverSnapshot>> ReceiverPoll_;
    std::future<std::vector<win::Interface>> LanInterfacesPoll_;
    lr::Clock::time_point LastFlutterPush_{};
    bool LastFlutterStreaming_ = false;
    std::uint64_t LastFlutterGen_ = 0;
    unsigned LastFlutterDisplay_ = 0;
    std::size_t LastFlutterDisplayCount_ = 0;
    std::size_t LastFlutterStreamCount_ = 0;
    std::string LastFlutterStatus_;
    bool LastFlutterAccepting_ = false;
    bool LastFlutterAdding_ = false;
    bool LastFlutterHasConfirm_ = false;
    std::size_t LastFlutterPeerCount_ = 0;
    std::size_t LastFlutterTerminalCount_ = 0;
    bool LastFlutterPrivacy_ = false;
    bool LastFlutterRecording_ = false;
    bool LastFlutterAudioMuted_ = false;
    lr::FilePhase LastFlutterFilePhase_ = lr::FilePhase::Idle;
    bool LastFlutterClipPending_ = false;
    std::string LastFlutterTransition_;
    std::optional<ReceiverSnapshot> Managed_;
    ReceiverView ReceiverPage;
    std::uint64_t ShownConfirmation = 0;
    std::shared_ptr<WorkspaceWake> Wake;
    flutter::MethodChannel<Value> Channel;
    flutter::MethodChannel<Value> Appearance;
    flutter::EventChannel<Value> Events;
    std::unique_ptr<flutter::EventSink<Value>> Sink;
    std::optional<Value> LastSnapshot;
    std::filesystem::path Profile;
    std::string Machine;
    win::InternetSettings Internet;

    struct RelayJoinRequest
    {
        win::InternetSettings Settings;
        std::future<std::string> Completion;
        std::unique_ptr<flutter::MethodResult<Value>> Result;
    };

    struct VirtualInstallRequest
    {
        std::future<std::string> Completion;
        std::unique_ptr<flutter::MethodResult<Value>> Result;
    };

    std::optional<RelayJoinRequest> RelayJoin;
    std::optional<VirtualInstallRequest> VirtualInstall_;
    win::DevicePreferences Preferences;
    std::unique_ptr<win::DiscoveryService> Discovery;
    std::unique_ptr<win::DesktopService> Service;
    std::unique_ptr<win::SessionWindow> Viewer;
    std::map<unsigned, std::unique_ptr<win::SessionWindow>> DetachedWindows;
    std::map<unsigned, std::unique_ptr<win::SessionWindow>> ClosingDetachedWindows;
    std::set<unsigned> EmbeddedDisplays;
    std::set<unsigned> ClosingEmbeddedDisplays;
    std::set<unsigned> FailedEmbeddedDisplays;
    std::uint64_t FailedEmbeddedGeneration = 0;
    unsigned PendingEmbeddedDisplay = 0;
    unsigned SecondaryFpsDisplay_ = 0;
    std::uint64_t SecondaryFpsPrevFrames_ = 0;
    lr::Clock::time_point SecondaryFpsStamp_{};
    double SecondaryFpsEstimate_ = -1;
    HMONITOR CachedLocalMonitor_ = nullptr;
    unsigned CachedLocalRefresh_ = 60u;
    bool VirtualInstallerAvailable_ = FindVirtualDriverFiles().has_value();
    std::optional<bool> LastSystemTransparent_;
    std::optional<int32_t> LastSystemAccent_;
    std::deque<std::filesystem::path> DroppedFiles;
    bool DropOfferInFlight = false;
    lr::Clock::time_point DropOfferSentAt{};
    std::unique_ptr<SessionQualityWindow> QualityWindow;
    Microsoft::WRL::ComPtr<IFileDialog> FilePicker;
    std::optional<FilePickerRequest> PendingFilePicker;
    std::vector<win::Interface> Networks;
    std::optional<win::ReceiverInterfacePreference> ReceptionPreference_;
    bool ReceptionPreferenceRead_ = false;
    bool KeepAwake_ = false;
    bool NetworkRefreshPending_ = false;
    std::optional<lr::IPv4> Advertised;
    std::optional<win::AccountTagDigest> AdvertisedAccountTag_;
    bool AdvertisedTrustedLanDirect_ = false;
    std::jthread MediaWarmup_;
    std::string SyncedAccountUser_;
    std::optional<lr::Digest> SyncedAccountSecret_;
    lr::Clock::time_point NextDiscovery;
    lr::Clock::time_point ViewerStarted;
    std::optional<ViewerTarget> Target;
    std::uint64_t ClipboardPreviewGeneration = 0;
    DWORD ClipboardSequence = 0;
    std::string ClipboardPreview;
    lr::VideoConfig DefaultQuality = lr::AutomaticVideo;
    lr::VideoConfig Quality = lr::AutomaticVideo;
    lr::QualityPolicy DefaultPolicy = lr::AutomaticQuality, QualityPolicy = lr::AutomaticQuality;
    unsigned FileLimitKbps = 0;
    std::string LocalStatus;
    std::string OpenPanel;
    std::int64_t PanelRevision = 0;
    std::uint64_t Generation = 0;
    std::uint64_t PickerGeneration = 0;
    std::uint64_t ClipboardRevision = 0;
    std::wstring ClipboardNotice;
    lr::Clock::time_point ClipboardNoticeUntil{};
    bool HostAudio = true;
    bool DarkMode = false;
    bool LocalAv1 = false;
    bool ToolShowsDisplays = false;
    win::SessionPreferences SessionUi;
    bool VirtualAllowed = true;
    bool ScreenModesAllowed = true;
    bool ScreenScalingAllowed = true;
    lr::DisplayStatus VirtualStatus = lr::DisplayStatus::DriverMissing;
    bool FlutterDialog = false;
    bool FileDialog = false;
    bool PickerDismissRequested = false;
    bool CloseAfterFilePicker = false;
    bool Countdown = false;
    bool SeenViewer = false;
    bool Closing = false;
    bool ViewerEnded = false;
};

WorkspaceBridge::WorkspaceBridge(flutter::BinaryMessenger* Messenger, HWND Window, bool Receiver)
    : Implementation(std::make_unique<State>(Messenger, Window, Receiver))
{
    if (Receiver)
    {
        ChangeWindowMessageFilterEx(Window, win::ShowReceiverMessage(), MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(Window, win::TrackReceiverMessage(), MSGFLT_ALLOW, nullptr);
        try
        {
            Implementation->Initialize();
        }
        catch (const std::exception&)
        {
            Implementation->ShowReceiver(true);
        }
    }
    else if (Implementation->InstalledReception)
    {
        Implementation->ReceiverPage.Track();
    }
}

WorkspaceBridge::~WorkspaceBridge() = default;

bool WorkspaceBridge::DeferCloseForFilePicker() noexcept
{
    return Implementation->DeferCloseForFilePicker();
}

void WorkspaceBridge::ShowReceiver(bool Visible, HWND Workspace) noexcept
{
    Implementation->ShowReceiver(Visible, Workspace);
}

bool WorkspaceBridge::ReceiverViewVisible() const noexcept
{
    return Implementation->ReceiverPage.IsHidden();
}

void WorkspaceBridge::HandleMessage(UINT Message, WPARAM Parameter, LPARAM Value) noexcept
{
    if (Implementation->Receiver && Message && Message == win::TrackReceiverMessage())
    {
        Implementation->ReceiverPage.Bind(reinterpret_cast<HWND>(Parameter));
        if (IsWindowVisible(Implementation->Window))
        {
            Implementation->ReceiverPage.Publish(true);
        }
        return;
    }
    if (!Implementation->Receiver && Implementation->ReceiverPage.HandleMessage(Message, Parameter, Value))
        return;
    if (Message == WM_SETTINGCHANGE || Message == WM_DWMCOLORIZATIONCOLORCHANGED || Message == WM_THEMECHANGED)
    {
        bool Relevant = Message != WM_SETTINGCHANGE || Parameter == SPI_SETHIGHCONTRAST;
        if (!Relevant && Value != 0)
        {
            const auto* Area = reinterpret_cast<const wchar_t*>(Value);
            Relevant = std::wstring_view(Area) == L"ImmersiveColorSet";
        }
        if (Relevant)
        {
            try
            {
                HIGHCONTRASTW Contrast{sizeof(Contrast)};
                bool Transparent = true;
                if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(Contrast), &Contrast, 0) &&
                    (Contrast.dwFlags & HCF_HIGHCONTRASTON))
                {
                    Transparent = false;
                }
                else
                {
                    DWORD RegVal = 1;
                    DWORD Size = sizeof(RegVal);
                    if (RegGetValueW(HKEY_CURRENT_USER,
                            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                            L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &RegVal, &Size) == ERROR_SUCCESS)
                    {
                        Transparent = RegVal != 0;
                    }
                }
                DWORD Abgr = 0;
                DWORD AccentSize = sizeof(Abgr);
                int32_t Argb = static_cast<int32_t>(0xFF0078D4u);
                if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
                        L"AccentColor", RRF_RT_REG_DWORD, nullptr, &Abgr, &AccentSize) == ERROR_SUCCESS)
                {
                    const uint32_t R = Abgr & 0xFFu;
                    const uint32_t G = (Abgr >> 8) & 0xFFu;
                    const uint32_t B = (Abgr >> 16) & 0xFFu;
                    Argb = static_cast<int32_t>(0xFF000000u | (R << 16) | (G << 8) | B);
                }
                if (Implementation->LastSystemTransparent_ != Transparent ||
                    Implementation->LastSystemAccent_ != Argb)
                {
                    Implementation->LastSystemTransparent_ = Transparent;
                    Implementation->LastSystemAccent_ = Argb;
                    Implementation->Appearance.InvokeMethod("systemChanged",
                        std::make_unique<flutter::EncodableValue>(flutter::EncodableMap{
                            {flutter::EncodableValue("transparency"), flutter::EncodableValue(Transparent)},
                            {flutter::EncodableValue("accent"), flutter::EncodableValue(Argb)},
                        }));
                }
            }
            catch (const std::exception&)
            {
            }
        }
    }
    if (!Implementation->Service)
        return;
    try
    {
        if (Message == WM_TIMER && Parameter == ReceiverStatusPoll && Implementation->MachineAgent)
        {
            if (Implementation->PollMachineReceiver())
                Implementation->Publish();
            return;
        }
        if (Message == ReceiverNetworkChanged && Implementation->Receiver)
        {
            if (!Implementation->NetworkRefreshPending_)
            {
                Implementation->NetworkRefreshPending_ =
                    SetTimer(Implementation->Window, ReceiverNetworkRefresh, 350, nullptr) != 0;
            }
            return;
        }
        if (Message == WM_TIMER && Parameter == ReceiverNetworkRefresh)
        {
            KillTimer(Implementation->Window, ReceiverNetworkRefresh);
            Implementation->NetworkRefreshPending_ = false;
            Implementation->RestoreReception(true, true);
            Implementation->Publish();
            return;
        }
        if (Message == OpenFilePicker)
        {
            Implementation->OpenPendingFilePicker();
            return;
        }
        if (Message == WorkspaceChanged)
        {
            Implementation->Wake->AllowNext();
            Implementation->Publish();
            return;
        }
        if (Message == WM_TIMER && (Parameter == DiscoveryTimer || Parameter == PairingCountdown))
            Implementation->Publish();
        if (Message == WM_TIMER && Parameter == ReceptionRetry)
        {
            Implementation->RestoreReception(true);
            Implementation->Publish();
        }
        if (Message == WM_ACTIVATE && LOWORD(Parameter) != WA_INACTIVE && Implementation->Receiver)
        {
            Implementation->RefreshDiscovery(Implementation->Service->Snapshot(), true);
            Implementation->Publish(true);
        }
        if (Message == WM_TIMER && Parameter == ConnectionDeadline)
        {
            KillTimer(Implementation->Window, ConnectionDeadline);
            Implementation->Publish(true);
        }
        if (Message == WM_DISPLAYCHANGE)
        {
            Implementation->CachedLocalMonitor_ = nullptr;
            Implementation->VirtualStatus = win::ProbeVirtualDisplay();
            Implementation->Service->DisplayChanged();
            Implementation->Wake->Post();
        }
        if (Message == WM_WTSSESSION_CHANGE && Parameter == WTS_SESSION_LOCK)
        {
            Implementation->Service->Interrupted();
        }
        if (Message == WM_WTSSESSION_CHANGE && Parameter == WTS_SESSION_UNLOCK && Implementation->Receiver)
        {
            Implementation->RestoreReception(true);
        }
        if (Implementation->Receiver && (Message == WM_WINDOWPOSCHANGED || Message == WM_SIZE))
            Implementation->UpdateInputPause();
    }
    catch (const std::exception&)
    {
        Implementation->Service->Disconnect();
    }
}
