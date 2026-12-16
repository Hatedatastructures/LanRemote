#include "Codec.hpp"

#include "../Utils.hpp"

#include <LanRemote/Core/Protocol.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include "WorkspaceText.hpp"

#include <iphlpapi.h>
#include <shellapi.h>
#include <wincodec.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <memory>
#include <stdexcept>

namespace workspace
{

    namespace win = lr::windows;

    auto EncodeDevice(win::runtime::DeviceRow&& Row)
        -> Value
    {
        return EncodeMap({
            {"id", std::move(Row.Id)},
            {"name", std::move(Row.Name)},
            {"system", std::move(Row.System)},
            {"address", Row.Address.Ip.Value ? Row.Address.Ip.Str() : std::string{}},
            {"trusted", Row.Trusted},
            {"nearby", Row.Nearby},
            {"hub", Row.Hub},
            {"pinned", Row.Pinned},
            {"direct", Row.Direct},
            {"lastConnected", Row.LastConnected},
            {"account", Row.Account},
            {"accountOnline", Row.AccountOnline},
            {"trustedLanDirect", Row.TrustedLanDirect},
            {"phoneHost", Row.PhoneHost},
            {"phoneModel", std::move(Row.PhoneModel)},
            {"hasAlias", Row.HasAlias},
            {"lanShare", Row.LanShare},
            {"phoneReady", Row.PhoneReady},
        });
    }

    auto Field(const Map& Values, const char* Key)
        -> const Value&
    {
        static const Value Empty;
        const auto Found = Values.find(Value(Key));
        return Found == Values.end() ? Empty : Found->second;
    }

    auto Text(const Map& Values, const char* Key)
        -> std::string
    {
        if (const auto* StringVal = std::get_if<std::string>(&Field(Values, Key)))
        {
            return *StringVal;
        }
        return {};
    }

    auto Toggle(const Map& Values, const char* Key)
        -> bool
    {
        if (const auto* BoolVal = std::get_if<bool>(&Field(Values, Key)))
        {
            return *BoolVal;
        }
        throw std::runtime_error("请求缺少开关状态。");
    }

    auto Integer(const Map& Values, const char* Key)
        -> std::int64_t
    {
        const auto& Raw = Field(Values, Key);
        if (const auto* Number = std::get_if<std::int32_t>(&Raw))
        {
            return *Number;
        }
        if (const auto* Number = std::get_if<std::int64_t>(&Raw))
        {
            return *Number;
        }
        throw std::runtime_error("请求缺少数值。");
    }

    auto Provided(const Map& Values, const char* Key)
        -> bool
    {
        return !std::holds_alternative<std::monostate>(Field(Values, Key));
    }

    auto Limit(const Map& Values, const char* Key, unsigned Old, unsigned Min, unsigned Max)
        -> unsigned
    {
        if (!Provided(Values, Key))
        {
            return Old;
        }
        const auto Number = Integer(Values, Key);
        if (Number < static_cast<std::int64_t>(Min) || Number > static_cast<std::int64_t>(Max))
        {
            throw std::runtime_error("画质设置超出了可用范围。");
        }
        return static_cast<unsigned>(Number);
    }

    auto EncodeQuality(const lr::VideoConfig& Quality, const lr::QualityPolicy& Policy)
        -> Value
    {
        return EncodeMap({
            {"width", static_cast<int>(Quality.MaxWidth)},
            {"height", static_cast<int>(Quality.MaxHeight)},
            {"fps", static_cast<int>(Quality.Fps)},
            {"maxKbps", static_cast<int>(Quality.NetworkKbps)},
            {"bitrateKbps", static_cast<int>(Quality.Kbps)},
            {"jitterMs", static_cast<int>(Quality.JitterMs)},
            {"codec", Quality.Codec == lr::VideoCodec::Av1       ? "av1"
                        : Quality.Codec == lr::VideoCodec::Hevc ? "hevc"
                                                                : "h264"},
            {"color", Quality.Color == lr::VideoColor::Hdr10         ? "hdr10"
                        : Quality.Color == lr::VideoColor::Automatic ? "automatic"
                                                                     : "sdr"},
            {"virtualDisplay", Quality.VirtualDisplay},
            {"software", Quality.Software},
            {"sizeMode", Policy.SizeMode == lr::VideoSizeMode::Viewport   ? "viewport"
                        : Policy.SizeMode == lr::VideoSizeMode::Source ? "source"
                                                                       : "fixed"},
            {"adaptFps", Policy.AdaptFps},
            {"adaptSize", Policy.AdaptSize},
            {"adaptBitrate", Policy.AdaptBitrate},
            {"mode", Policy.Mode == lr::QualityMode::Performance       ? "performance"
                        : Policy.Mode == lr::QualityMode::Compatibility ? "compatibility"
                                                                        : "custom"},
        });
    }

    auto ReadQuality(const Map& Args, lr::VideoConfig Current)
        -> lr::VideoConfig
    {
        Current.MaxWidth = Limit(Args, "width", Current.MaxWidth, 320, 7680);
        Current.MaxHeight = Limit(Args, "height", Current.MaxHeight, 180, 7680);
        Current.Fps = Limit(Args, "fps", Current.Fps, 15, 240);
        Current.NetworkKbps = Limit(Args, "maxKbps", Current.NetworkKbps, 0, lr::MaxNetworkKbps);
        if (Current.NetworkKbps && Current.NetworkKbps < 1000)
        {
            throw std::runtime_error("网络限速最低为 1 Mbps。");
        }
        const auto Codec = Text(Args, "codec");
        if (!Codec.empty())
        {
            if (Codec == "h264")
            {
                Current.Codec = lr::VideoCodec::H264;
            }
            else if (Codec == "hevc")
            {
                Current.Codec = lr::VideoCodec::Hevc;
            }
            else if (Codec == "av1")
            {
                Current.Codec = lr::VideoCodec::Av1;
            }
            else
            {
                throw std::runtime_error("请选择 H.264、H.265 或 AV1。");
            }
        }
        Current.Kbps = Limit(Args, "bitrateKbps", Current.Kbps, 500, lr::MaxRequestedVideoKbps);
        Current.JitterMs = Limit(Args, "jitterMs", Current.JitterMs, 10, 300);
        if (Provided(Args, "software"))
        {
            Current.Software = Toggle(Args, "software");
        }
        if (Provided(Args, "virtualDisplay"))
        {
            Current.VirtualDisplay = Toggle(Args, "virtualDisplay");
        }
        const auto Color = Text(Args, "color");
        if (!Color.empty())
        {
            if (Color == "automatic" || Color == "auto")
            {
                Current.Color = lr::VideoColor::Automatic;
            }
            else if (Color == "sdr")
            {
                Current.Color = lr::VideoColor::Sdr;
            }
            else if (Color == "hdr10")
            {
                Current.Color = lr::VideoColor::Hdr10;
            }
            else
            {
                throw std::runtime_error("请选择自动、SDR 或 HDR10。");
            }
        }
        if (Current.Codec == lr::VideoCodec::H264 && Current.Color != lr::VideoColor::Sdr)
        {
            throw std::runtime_error("HDR 和自动色彩需要 AV1。H.264 可使用 SDR。");
        }
        if (Current.Software &&
            (Current.Codec != lr::VideoCodec::H264 || Current.MaxWidth > 1280 || Current.MaxHeight > 720 ||
                Current.Fps > 30))
        {
            throw std::runtime_error("软件兼容模式使用 H.264 SDR，最高 1280×720、30 帧。");
        }
        try
        {
            lr::MakeAdvancedConnect({lr::VideoForWire(Current), {}});
        }
        catch (const lr::ProtocolError&)
        {
            throw std::runtime_error("该分辨率和帧率组合不可用。请选择偶数尺寸或降低画质。");
        }
        return Current;
    }

    auto ReadPolicy(const Map& Args, lr::QualityPolicy Current)
        -> lr::QualityPolicy
    {
        if (Provided(Args, "sizeMode"))
        {
            const auto Mode = Text(Args, "sizeMode");
            if (Mode == "fixed")
            {
                Current.SizeMode = lr::VideoSizeMode::Fixed;
            }
            else if (Mode == "viewport")
            {
                Current.SizeMode = lr::VideoSizeMode::Viewport;
            }
            else if (Mode == "source")
            {
                Current.SizeMode = lr::VideoSizeMode::Source;
            }
            else
            {
                throw std::runtime_error("请选择有效的分辨率来源。");
            }
        }
        if (Provided(Args, "adaptFps"))
        {
            Current.AdaptFps = Toggle(Args, "adaptFps");
        }
        if (Provided(Args, "adaptSize"))
        {
            Current.AdaptSize = Toggle(Args, "adaptSize");
        }
        if (Provided(Args, "adaptBitrate"))
        {
            Current.AdaptBitrate = Toggle(Args, "adaptBitrate");
        }
        return Current;
    }

    auto PhaseName(lr::Phase Phase)
        -> const char*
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

    auto EncodeFile(const lr::FileProgress& File)
        -> Value
    {
        constexpr std::array Names{"idle", "queued", "awaitingPeer", "incoming", "sending", "receiving",
            "complete", "declined", "cancelled", "failed"};
        return EncodeMap({
            {"id", static_cast<std::int64_t>(File.Id)},
            {"stage", Names.at(static_cast<unsigned>(File.Phase))},
            {"name", File.Name},
            {"size", static_cast<std::int64_t>(File.Total)},
            {"completed", static_cast<std::int64_t>(File.Transferred)},
            {"kbps", static_cast<int>(File.Kbps)},
            {"incoming", File.Phase == lr::FilePhase::Incoming || File.Phase == lr::FilePhase::Receiving},
        });
    }

    auto EncodeDisplays(const std::vector<lr::DisplayMode>& Modes)
        -> List
    {
        List Displays;
        Displays.reserve(Modes.size());
        for (const auto& Mode : Modes)
        {
            Displays.emplace_back(EncodeMap({
                {"id", static_cast<int>(Mode.Id)},
                {"width", static_cast<int>(Mode.Width)},
                {"height", static_cast<int>(Mode.Height)},
                {"refresh", static_cast<int>(Mode.Refresh)},
                {"primary", Mode.Primary},
                {"virtual", Mode.IsVirtual},
            }));
        }
        return Displays;
    }

    auto EncodeExtensionAttempts(const std::vector<win::ExtensionAttempt>& Attempts)
        -> List
    {
        List Encoded;
        Encoded.reserve(Attempts.size());
        for (const auto& Attempt : Attempts)
        {
            Encoded.emplace_back(EncodeMap({
                {"width", static_cast<int>(Attempt.Mode.Width)},
                {"height", static_cast<int>(Attempt.Mode.Height)},
                {"refresh", static_cast<int>(Attempt.Mode.Refresh)},
                {"confirmed", Attempt.Confirmed},
            }));
        }
        return Encoded;
    }

    auto EncodeTerminals(const std::vector<lr::terminal::TerminalInfo>& Terminals)
        -> List
    {
        List Encoded;
        Encoded.reserve(Terminals.size());
        for (const auto& Item : Terminals)
        {
            Encoded.emplace_back(EncodeMap({
                {"id", static_cast<std::int64_t>(Item.Id)},
                {"pid", static_cast<std::int64_t>(Item.Pid)},
                {"peer", Item.Peer},
                {"attached", Item.Attached},
            }));
        }
        return Encoded;
    }

    auto EncodeConfirmation(const win::Confirmation& Request)
        -> Value
    {
        return EncodeMap({
            {"id", static_cast<std::int64_t>(Request.Id)},
            {"name", Request.Peer.Name},
            {"pairing", Request.Pairing},
            {"filesOnly", Request.Tool == win::SessionTool::Files},
            {"terminalOnly", Request.Tool == win::SessionTool::Terminal},
            {"directory", Request.Directory},
            {"viewOnly", Request.Tool == win::SessionTool::View},
            {"clipboardRead", Request.Tool == win::SessionTool::ClipboardRead},
            {"clipboardWrite", Request.Tool == win::SessionTool::ClipboardWrite},
            {"assistance", Request.Origin == win::ConnectionOrigin::Assistance},
            {"fingerprint", lr::Hex(Request.Peer.Fingerprint)},
        });
    }

    auto EncodeSessionPreferences(const win::SessionPreferences& Prefs)
        -> Value
    {
        return EncodeMap({
            {"launch", static_cast<int>(Prefs.Launch)},
            {"panelF8", Prefs.PanelWithF8},
            {"closeF9", Prefs.CloseWithF9},
            {"exitF10", Prefs.ExitWithF10},
        });
    }

    auto EncodeAccount(const win::AccountState& Account)
        -> Value
    {
        return EncodeMap({
            {"user", Account.User},
            {"busy", Account.Busy},
            {"online", Account.Online},
            {"lanTagActive", Account.LanTag.has_value()},
            {"status", win::Utf8(win::StatusText(Account.Status))},
        });
    }

    auto EncodeAssistance(const win::AssistanceState& Assistance, lr::Digest LocalFingerprint)
        -> Value
    {
        const std::int64_t Seconds = Assistance.Key
            ? std::max<std::int64_t>(
                  0, std::chrono::ceil<std::chrono::seconds>(Assistance.Until - lr::Clock::now()).count())
            : 0;
        return EncodeMap({
            {"busy", Assistance.Busy},
            {"enabled", Assistance.Enabled},
            {"fixed", Assistance.Fixed},
            {"device", lr::Hex(LocalFingerprint)},
            {"key", Assistance.Key ? lr::Hex(*Assistance.Key) : std::string{}},
            {"status", win::Utf8(win::StatusText(Assistance.Status))},
            {"seconds", Seconds},
        });
    }

    auto EncodeNetwork(const win::InternetSettings& Internet)
        -> Value
    {
        return EncodeMap({
            {"routeMode", std::string(win::RouteModeName(Internet.RouteMode))},
            {"proxyKind", std::string(lr::ProxyTypeName(Internet.Proxy.Type))},
            {"proxyHost", Internet.Proxy.Host},
            {"proxyPort", static_cast<int>(Internet.Proxy.Port)},
            {"proxyUser", Internet.Proxy.User},
            {"proxyHasPassword", !Internet.Proxy.Password.empty()},
            {"portMapping", std::string(win::PortMappingName(Internet.PortMapping))},
            {"mappedAddress", Internet.MappedAddress.Value ? Internet.MappedAddress.Str() : std::string{}},
        });
    }

    auto EncodeHub(const win::InternetSettings& Internet, bool HubOnline, const std::string& HubStatus,
        lr::Digest LocalFingerprint)
        -> Value
    {
        return EncodeMap({
            {"enabled", Internet.Enabled && Internet.UseHub},
            {"online", HubOnline},
            {"status", win::Utf8(win::StatusText(HubStatus))},
            {"address", Internet.HubAddress.Value ? Internet.HubAddress.Str() : std::string{}},
            {"port", static_cast<std::int32_t>(Internet.HubPort)},
            {"pin", Internet.HubCertificate ? lr::Hex(*Internet.HubCertificate) : std::string{}},
            {"localPin", lr::Hex(LocalFingerprint)},
        });
    }

    auto FindVirtualDriverFiles()
        -> std::optional<VirtualDriverFiles>
    {
        try
        {
            const auto Root = ExecutableDirectory();
            const auto Script = Root / L"Install-VirtualDisplayDriver.ps1";
            if (!std::filesystem::is_regular_file(Script))
            {
                return std::nullopt;
            }
            for (const auto& Sub : {Root / L"drivers" / L"SudoVDA", Root / L"drivers" / L"sudovda"})
            {
                if (std::filesystem::is_regular_file(Sub / L"SudoVDA.inf"))
                {
                    return VirtualDriverFiles{Script, Sub};
                }
            }
        }
        catch (const std::exception&)
        {
        }
        return std::nullopt;
    }

    auto RunVirtualDriverInstaller(HWND Owner, const VirtualDriverFiles& Files)
        -> std::string
    {
        std::string Error;
        try
        {
            const std::wstring Params =
                L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" +
                Files.Script.wstring() + L"\" -DriverDir \"" + Files.DriverDir.wstring() + L"\"";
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
        return Error;
    }

    auto LocalSystemTransparent()
        -> bool
    {
        HIGHCONTRASTW Contrast{sizeof(Contrast)};
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(Contrast), &Contrast, 0) &&
            (Contrast.dwFlags & HCF_HIGHCONTRASTON))
        {
            return false;
        }
        DWORD RegValue = 1;
        DWORD Size = sizeof(RegValue);
        if (RegGetValueW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"EnableTransparency",
                RRF_RT_REG_DWORD, nullptr, &RegValue, &Size) == ERROR_SUCCESS)
        {
            return RegValue != 0;
        }
        return true;
    }

    auto LocalSystemAccent()
        -> std::int32_t
    {
        DWORD Abgr = 0;
        DWORD Size = sizeof(Abgr);
        std::int32_t Argb = static_cast<std::int32_t>(0xFF0078D4u);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor",
                RRF_RT_REG_DWORD, nullptr, &Abgr, &Size) == ERROR_SUCCESS)
        {
            const std::uint32_t Red = Abgr & 0xFFu;
            const std::uint32_t Green = (Abgr >> 8) & 0xFFu;
            const std::uint32_t Blue = (Abgr >> 16) & 0xFFu;
            Argb = static_cast<std::int32_t>(0xFF000000u | (Red << 16) | (Green << 8) | Blue);
        }
        return Argb;
    }

    auto AdapterGuid(unsigned Index)
        -> std::string
    {
        NET_LUID Luid{};
        GUID Guid{};
        if (ConvertInterfaceIndexToLuid(Index, &Luid) != NO_ERROR ||
            ConvertInterfaceLuidToGuid(&Luid, &Guid) != NO_ERROR)
        {
            return {};
        }
        wchar_t TextBuffer[39]{};
        if (!StringFromGUID2(Guid, TextBuffer, static_cast<int>(std::size(TextBuffer))))
        {
            return {};
        }
        return win::Utf8(TextBuffer);
    }

    auto RemoteInputNotice(const win::SessionInfo& Info)
        -> std::wstring_view
    {
        if (Info.InputCovered)
        {
            return L"被控端 Windows 安全提示挡住了操作";
        }
        if (Info.InputPaused)
        {
            return L"被控端已暂停输入，请完成本地确认或关闭接收管理窗口";
        }
        if (Info.InputIntegrityBlocked)
        {
            if (Info.ManagedReceiverInput.value_or(false))
            {
                return L"Windows 拒绝操作完整性级别更高的窗口";
            }
            return L"此窗口需要更高权限，请连接被控机的安装版接收端";
        }
        if (Info.InputBlocked)
        {
            return L"Windows 暂时拒绝输入。操作管理员窗口时，请使用被控机的安装版接收端";
        }
        return {};
    }

    auto MediaOutputDirectory(REFKNOWNFOLDERID FolderId)
        -> std::filesystem::path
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

    auto TimestampTag()
        -> std::wstring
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

    auto SaveVideoStillPng(const lr::media::VideoStill& Still, const std::filesystem::path& Path)
        -> bool
    {
        const auto ExpectedBytes =
            static_cast<std::size_t>(Still.Width) * static_cast<std::size_t>(Still.Height) * 4u;
        if (!Still.Width || !Still.Height || Still.Pixels.size() < ExpectedBytes)
        {
            return false;
        }
        using Microsoft::WRL::ComPtr;
        ComPtr<IWICImagingFactory> Factory;
        if (FAILED(CoCreateInstance(
                CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Factory))))
        {
            return false;
        }
        ComPtr<IWICStream> Stream;
        if (FAILED(Factory->CreateStream(&Stream)) ||
            FAILED(Stream->InitializeFromFilename(Path.c_str(), GENERIC_WRITE)))
        {
            return false;
        }
        ComPtr<IWICBitmapEncoder> Encoder;
        if (FAILED(Factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &Encoder)) ||
            FAILED(Encoder->Initialize(Stream.Get(), WICBitmapEncoderNoCache)))
        {
            return false;
        }
        ComPtr<IWICBitmapFrameEncode> Frame;
        if (FAILED(Encoder->CreateNewFrame(&Frame, nullptr)) || FAILED(Frame->Initialize(nullptr)) ||
            FAILED(Frame->SetSize(Still.Width, Still.Height)))
        {
            return false;
        }
        WICPixelFormatGUID Format = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(Frame->SetPixelFormat(&Format)))
        {
            return false;
        }
        const UINT Stride = Still.Width * 4u;
        const UINT Size = Stride * Still.Height;
        if (FAILED(Frame->WritePixels(Still.Height, Stride, Size,
                const_cast<BYTE*>(reinterpret_cast<const BYTE*>(Still.Pixels.data())))))
        {
            return false;
        }
        return SUCCEEDED(Frame->Commit()) && SUCCEEDED(Encoder->Commit());
    }

    auto SelectFile(HWND Owner, const std::optional<std::wstring>& Suggested,
        Microsoft::WRL::ComPtr<IFileDialog>& Dialog, const bool& Closing)
        -> std::optional<std::filesystem::path>
    {
        using Microsoft::WRL::ComPtr;
        auto Check = [](HRESULT Result)
        {
            if (FAILED(Result))
            {
                throw std::runtime_error("无法打开文件选择器。");
            }
        };
        Check(CoCreateInstance(Suggested ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(Dialog.GetAddressOf())));
        FILEOPENDIALOGOPTIONS Options{};
        Check(Dialog->GetOptions(&Options));
        Check(Dialog->SetOptions(Options | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR |
            (Suggested ? FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST : FOS_FILEMUSTEXIST)));
        if (Suggested)
        {
            Check(Dialog->SetFileName(Suggested->c_str()));
        }
        if (Closing)
        {
            return {};
        }
        const auto Result = Dialog->Show(Owner);
        TraceStartup("file.picker.show.return");
        if (Result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        {
            return {};
        }
        Check(Result);
        ComPtr<IShellItem> Item;
        Check(Dialog->GetResult(Item.GetAddressOf()));
        PWSTR Path = nullptr;
        Check(Item->GetDisplayName(SIGDN_FILESYSPATH, &Path));
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> Owned(Path, CoTaskMemFree);
        return std::filesystem::path(Owned.get());
    }

} // namespace workspace
