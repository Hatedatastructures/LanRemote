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

    auto DeviceRow::Encode() const
        -> Value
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
            {Value("phoneHost"), Value(PhoneHost)},
            {Value("phoneModel"), Value(PhoneModel)},
            {Value("hasAlias"), Value(HasAlias)},
            {Value("lanShare"), Value(LanShare)},
            {Value("phoneReady"), Value(PhoneReady)},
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

    auto EncodeDisplays(const std::vector<lr::DisplayMode>& Modes)
        -> List
    {
        List Displays;
        for (const auto& Mode : Modes)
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
        return Displays;
    }

    auto EncodeExtensionAttempts(const std::vector<win::ExtensionAttempt>& Attempts)
        -> List
    {
        List Encoded;
        for (const auto& Attempt : Attempts)
        {
            Encoded.emplace_back(Map{
                {Value("width"), Value(static_cast<int>(Attempt.Mode.Width))},
                {Value("height"), Value(static_cast<int>(Attempt.Mode.Height))},
                {Value("refresh"), Value(static_cast<int>(Attempt.Mode.Refresh))},
                {Value("confirmed"), Value(Attempt.Confirmed)},
            });
        }
        return Encoded;
    }

    auto EncodeTerminals(const std::vector<lr::terminal::TerminalInfo>& Terminals)
        -> List
    {
        List Encoded;
        for (const auto& Item : Terminals)
        {
            Encoded.emplace_back(Map{
                {Value("id"), Value(static_cast<std::int64_t>(Item.Id))},
                {Value("pid"), Value(static_cast<std::int64_t>(Item.Pid))},
                {Value("peer"), Value(Item.Peer)},
                {Value("attached"), Value(Item.Attached)},
            });
        }
        return Encoded;
    }

    auto EncodeConfirmation(const win::Confirmation& Request)
        -> Value
    {
        return Value(Map{
            {Value("id"), Value(static_cast<std::int64_t>(Request.Id))},
            {Value("name"), Value(Request.Peer.Name)},
            {Value("pairing"), Value(Request.Pairing)},
            {Value("filesOnly"), Value(Request.Tool == win::SessionTool::Files)},
            {Value("terminalOnly"), Value(Request.Tool == win::SessionTool::Terminal)},
            {Value("directory"), Value(Request.Directory)},
            {Value("viewOnly"), Value(Request.Tool == win::SessionTool::View)},
            {Value("clipboardRead"), Value(Request.Tool == win::SessionTool::ClipboardRead)},
            {Value("clipboardWrite"), Value(Request.Tool == win::SessionTool::ClipboardWrite)},
            {Value("assistance"), Value(Request.Origin == win::ConnectionOrigin::Assistance)},
            {Value("fingerprint"), Value(lr::Hex(Request.Peer.Fingerprint))},
        });
    }

    auto EncodeSessionPreferences(const win::SessionPreferences& Prefs)
        -> Value
    {
        return Value(Map{
            {Value("launch"), Value(static_cast<int>(Prefs.Launch))},
            {Value("panelF8"), Value(Prefs.PanelWithF8)},
            {Value("closeF9"), Value(Prefs.CloseWithF9)},
            {Value("exitF10"), Value(Prefs.ExitWithF10)},
        });
    }

    auto EncodeAccount(const win::AccountState& Account)
        -> Value
    {
        return Value(Map{
            {Value("user"), Value(Account.User)},
            {Value("busy"), Value(Account.Busy)},
            {Value("online"), Value(Account.Online)},
            {Value("lanTagActive"), Value(Account.LanTag.has_value())},
            {Value("status"), Value(win::Utf8(win::StatusText(Account.Status)))},
        });
    }

    auto EncodeAssistance(const win::AssistanceState& Assistance, lr::Digest LocalFingerprint)
        -> Value
    {
        const std::int64_t Seconds = Assistance.Key
            ? std::max<std::int64_t>(
                  0, std::chrono::ceil<std::chrono::seconds>(Assistance.Until - lr::Clock::now()).count())
            : 0;
        return Value(Map{
            {Value("busy"), Value(Assistance.Busy)},
            {Value("enabled"), Value(Assistance.Enabled)},
            {Value("fixed"), Value(Assistance.Fixed)},
            {Value("device"), Value(lr::Hex(LocalFingerprint))},
            {Value("key"), Value(Assistance.Key ? lr::Hex(*Assistance.Key) : std::string{})},
            {Value("status"), Value(win::Utf8(win::StatusText(Assistance.Status)))},
            {Value("seconds"), Value(Seconds)},
        });
    }

    auto EncodeNetwork(const win::InternetSettings& Internet)
        -> Value
    {
        return Value(Map{
            {Value("routeMode"), Value(std::string(win::RouteModeName(Internet.RouteMode)))},
            {Value("proxyKind"), Value(std::string(lr::ProxyTypeName(Internet.Proxy.Type)))},
            {Value("proxyHost"), Value(Internet.Proxy.Host)},
            {Value("proxyPort"), Value(static_cast<int>(Internet.Proxy.Port))},
            {Value("proxyUser"), Value(Internet.Proxy.User)},
            {Value("proxyHasPassword"), Value(!Internet.Proxy.Password.empty())},
            {Value("portMapping"), Value(std::string(win::PortMappingName(Internet.PortMapping)))},
            {Value("mappedAddress"),
                Value(Internet.MappedAddress.Value ? Internet.MappedAddress.Str() : std::string{})},
        });
    }

    auto EncodeHub(const win::InternetSettings& Internet, bool HubOnline, const std::string& HubStatus,
        lr::Digest LocalFingerprint)
        -> Value
    {
        return Value(Map{
            {Value("enabled"), Value(Internet.Enabled && Internet.UseHub)},
            {Value("online"), Value(HubOnline)},
            {Value("status"), Value(win::Utf8(win::StatusText(HubStatus)))},
            {Value("address"), Value(Internet.HubAddress.Value ? Internet.HubAddress.Str() : std::string{})},
            {Value("port"), Value(static_cast<std::int32_t>(Internet.HubPort))},
            {Value("pin"), Value(Internet.HubCertificate ? lr::Hex(*Internet.HubCertificate) : std::string{})},
            {Value("localPin"), Value(lr::Hex(LocalFingerprint))},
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
