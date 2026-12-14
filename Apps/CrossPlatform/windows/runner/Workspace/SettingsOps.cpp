#include "BridgeState.hpp"

#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <LanRemote/Platform/Windows/ReceiverPipe.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include <LanRemote/Signaling/Hub.hpp>

#include <dwmapi.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace
{

    namespace win = lr::windows;

} // namespace

auto WorkspaceBridge::State::HandleAppearanceCall(const flutter::MethodCall<workspace::Value>& Call,
    std::unique_ptr<flutter::MethodResult<workspace::Value>>& Result)
    -> void
{
    try
    {
        if (Call.method_name() == "read")
        {
            const auto Mode = lr::String(lr::LoadUserSettings(win::AppDataDirectory() / L"appearance.bin"));
            Result->Success(Mode == "light" || Mode == "dark" || Mode == "system"
                    ? workspace::Value(Mode)
                    : workspace::Value());
        }
        else if (Call.method_name() == "write")
        {
            const auto* Mode = Call.arguments() ? std::get_if<std::string>(Call.arguments()) : nullptr;
            if (!Mode || (*Mode != "light" && *Mode != "dark" && *Mode != "system"))
            {
                throw std::runtime_error("请选择有效的主题。");
            }
            lr::SaveUserSettings(win::AppDataDirectory() / L"appearance.bin", lr::ToBytes(*Mode));
            Result->Success();
        }
        else if (Call.method_name() == "accent")
        {
            Result->Success(workspace::Value(workspace::LocalSystemAccent()));
        }
        else if (Call.method_name() == "transparency")
        {
            Result->Success(workspace::Value(workspace::LocalSystemTransparent()));
        }
        else if (Call.method_name() == "apply")
        {
            const auto* Dark = Call.arguments() ? std::get_if<bool>(Call.arguments()) : nullptr;
            if (!Dark)
            {
                throw std::runtime_error("无法识别窗口主题。");
            }
            DarkMode_ = *Dark;
            const BOOL Immersive = DarkMode_;
            DwmSetWindowAttribute(Window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &Immersive, sizeof(Immersive));
            if (Viewer_)
            {
                Viewer_->SetDarkTheme(DarkMode_);
            }
            for (auto& [DisplayId, Sub] : DetachedWindows_)
            {
                static_cast<void>(DisplayId);
                if (Sub)
                {
                    Sub->SetDarkTheme(DarkMode_);
                }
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
}

auto WorkspaceBridge::State::NotifySystemAppearanceChanged(
    UINT Message, WPARAM Parameter, LPARAM Value) noexcept
    -> void
{
    bool Relevant = Message != WM_SETTINGCHANGE || Parameter == SPI_SETHIGHCONTRAST;
    if (!Relevant && Value != 0)
    {
        const auto* Area = reinterpret_cast<const wchar_t*>(Value);
        Relevant = std::wstring_view(Area) == L"ImmersiveColorSet";
    }
    if (!Relevant)
    {
        return;
    }
    try
    {
        const bool Transparent = workspace::LocalSystemTransparent();
        const std::int32_t Argb = workspace::LocalSystemAccent();
        if (LastSystemTransparent_ != Transparent || LastSystemAccent_ != Argb)
        {
            LastSystemTransparent_ = Transparent;
            LastSystemAccent_ = Argb;
            Appearance_.InvokeMethod("systemChanged",
                std::make_unique<workspace::Value>(workspace::Map{
                    {workspace::Value("transparency"), workspace::Value(Transparent)},
                    {workspace::Value("accent"), workspace::Value(Argb)},
                }));
        }
    }
    catch (const std::exception&)
    {
    }
}

auto WorkspaceBridge::State::RestoreReception(bool Refresh, bool NetworkChanged)
    -> void
{
    const auto Path = Profile_ / L"receiver-interface.bin";
    if (!ReceptionPreferenceRead_)
    {
        try
        {
            ReceptionPreference_ =
                win::ReceiverInterfacePreference::Decode(lr::String(lr::LoadUserSettings(Path)));
            ReceptionPreferenceRead_ = true;
        }
        catch (const std::system_error&)
        {
            LocalStatus_ = "暂时无法读取接收网卡设置。";
            SetTimer(Window_, workspace::ReceptionRetry, 2000, nullptr);
            return;
        }
        catch (const std::exception&)
        {
            LocalStatus_ = "接收网卡设置无效，请重新选择。";
            KillTimer(Window_, workspace::ReceptionRetry);
            return;
        }
    }
    const auto Current = Service_->Snapshot();
    if (!ReceptionPreference_ || (Current.Accepting && !NetworkChanged))
    {
        KillTimer(Window_, workspace::ReceptionRetry);
        return;
    }
    SetTimer(Window_, workspace::ReceptionRetry, 2000, nullptr);
    if (Refresh)
    {
        RefreshDiscovery(Current, true, NetworkChanged);
    }
    if (const auto* Network = ReceptionPreference_->Find(Networks_, workspace::AdapterGuid))
    {
        const auto& Bound = Current.Network;
        const bool SameInterface = Bound && Bound->Index == Network->Index &&
            Bound->Address == Network->Address && Bound->Prefix == Network->Prefix;
        if (SameInterface)
        {
            Service_->RefreshHubRegistration();
        }
        else
        {
            Service_->Listen(*Network);
        }
        if (ReceptionPreference_->Adapter.empty())
        {
            auto Guid = workspace::AdapterGuid(Network->Index);
            if (!Guid.empty())
            {
                ReceptionPreference_->Adapter = std::move(Guid);
                try
                {
                    lr::SaveUserSettings(Path, lr::ToBytes(ReceptionPreference_->Encode()));
                }
                catch (const std::exception&)
                {
                    LocalStatus_ = "已开启接收，但无法保存网卡标识。";
                }
            }
        }
    }
    else if (Current.Accepting)
    {
        Service_->Listen(std::nullopt);
    }
}

auto WorkspaceBridge::State::UpdateKeepAwake(const win::DesktopState& Current)
    -> void
{
    const bool ShouldKeepAwake =
        Receiver_ && ReceptionPreference_.has_value() && Current.UnattendedAccessEnabled;
    if (ShouldKeepAwake != KeepAwake_)
    {
        const auto Flags = ShouldKeepAwake ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS;
        if (SetThreadExecutionState(Flags))
        {
            KeepAwake_ = ShouldKeepAwake;
        }
    }
}

auto WorkspaceBridge::State::ConfigureHub(const workspace::Map& Args)
    -> void
{
    if (RelayJoin_)
    {
        throw std::runtime_error("请等待当前中转登记完成。");
    }
    auto Updated = Internet_;
    const bool EditingServer = workspace::Provided(Args, "enabled");
    if (EditingServer)
    {
        Updated.Enabled = workspace::Toggle(Args, "enabled");
        Updated.UseHub = true;
    }
    if (workspace::Provided(Args, "routeMode"))
    {
        Updated.RouteMode = win::ParseRouteMode(workspace::Text(Args, "routeMode"));
    }
    if (workspace::Provided(Args, "portMapping"))
    {
        Updated.PortMapping = win::ParsePortMapping(workspace::Text(Args, "portMapping"));
    }
    if (workspace::Provided(Args, "mappedAddress"))
    {
        const auto Mapped = lr::IPv4::Parse(workspace::Text(Args, "mappedAddress"));
        if (!Mapped || !Mapped->IsPublicUnicast())
        {
            throw std::runtime_error("请输入路由器的公网 IPv4。");
        }
        Updated.MappedAddress = *Mapped;
    }
    auto Proxy = Updated.Proxy;
    if (workspace::Provided(Args, "proxyKind"))
    {
        Proxy.Type = lr::ParseProxyType(workspace::Text(Args, "proxyKind"));
        if (Proxy.Type == lr::ProxyType::None)
        {
            Proxy = {};
        }
    }
    if (Proxy.Type != lr::ProxyType::None)
    {
        if (workspace::Provided(Args, "proxyHost"))
        {
            Proxy.Host = workspace::Text(Args, "proxyHost");
        }
        if (workspace::Provided(Args, "proxyPort"))
        {
            Proxy.Port = workspace::Limit(Args, "proxyPort", Proxy.Port, 1, 65535);
        }
        if (workspace::Provided(Args, "proxyUser"))
        {
            Proxy.User = workspace::Text(Args, "proxyUser");
        }
        if (Proxy.Type != Updated.Proxy.Type || Proxy.Host != Updated.Proxy.Host ||
            Proxy.Port != Updated.Proxy.Port || Proxy.User != Updated.Proxy.User)
        {
            Proxy.Password.clear();
        }
        if (workspace::Provided(Args, "proxyPassword"))
        {
            Proxy.Password = workspace::Text(Args, "proxyPassword");
        }
    }
    Updated.Proxy = std::move(Proxy);
    if (EditingServer && Updated.Enabled)
    {
        const auto Address = lr::IPv4::Parse(workspace::Text(Args, "address"));
        const auto Port = workspace::Integer(Args, "port");
        const auto Pin = lr::Unhex(workspace::Text(Args, "pin"));
        if (!Address || !win::ValidHubAddress(*Address) || Port <= 0 || Port > 65535 || !Pin)
        {
            throw std::runtime_error("请检查服务器 IPv4、TCP 端口与 64 位十六进制证书指纹。");
        }
        Updated.HubAddress = *Address;
        Updated.HubPort = static_cast<unsigned>(Port);
        Updated.HubCertificate = Pin;
    }
    if (EditingServer && !Updated.Enabled && Updated.RouteMode == win::RouteMode::Proxy)
    {
        Updated.RouteMode = win::RouteMode::Automatic;
    }
    if (Updated.RouteMode == win::RouteMode::Proxy && (!Updated.Enabled || !Updated.UseHub))
    {
        throw std::runtime_error("代理模式需要启用已核验证书的自建服务。");
    }
    SaveNetwork(std::move(Updated));
}

auto WorkspaceBridge::State::SaveNetwork(win::InternetSettings Updated)
    -> void
{
    win::ValidateInternet(Updated);
    if (MachineAgent_)
    {
        const auto Reply = win::CallReceiverPipe("NETWORK " + lr::String(win::EncodeInternet(Updated)));
        if (!Reply || *Reply != "OK")
        {
            throw std::runtime_error("当前 Windows 帐户无法修改机器级网络设置。");
        }
    }
    else
    {
        win::SaveInternet(Profile_ / L"internet.bin", Updated);
    }
    Service_->ConfigureInternet(Updated);
    Internet_ = std::move(Updated);
}

auto WorkspaceBridge::State::JoinRelay(const workspace::Value* Payload,
    std::unique_ptr<flutter::MethodResult<workspace::Value>>& Result)
    -> void
{
    if (RelayJoin_)
    {
        throw std::runtime_error("请等待当前中转登记完成。");
    }
    const auto* Args = Payload ? std::get_if<workspace::Map>(Payload) : nullptr;
    const auto Code =
        Args ? lr::RelayConnectionCode::Parse(workspace::Text(*Args, "connectionCode")) : std::nullopt;
    if (!Code || !win::ValidHubAddress(Code->Service.Ip))
    {
        throw std::runtime_error("连接码不完整或格式有误，请重新复制。");
    }
    const auto Current = Service_->Snapshot();
    if (Current.HubOnline && Internet_.Enabled && Internet_.UseHub &&
        Internet_.HubAddress == Code->Service.Ip && Internet_.HubPort == Code->Service.Port &&
        Internet_.HubCertificate == Code->Certificate)
    {
        Result->Success();
        return;
    }
    if (Current.Session.Phase != lr::Phase::Disconnected)
    {
        throw std::runtime_error("请先结束当前远控，再更换中转服务。");
    }
    auto Updated = Internet_;
    Updated.Enabled = Updated.UseHub = true;
    Updated.HubAddress = Code->Service.Ip;
    Updated.HubPort = Code->Service.Port;
    Updated.HubCertificate = Code->Certificate;
    if (Updated.RouteMode == win::RouteMode::Lan)
    {
        Updated.RouteMode = win::RouteMode::Automatic;
    }
    auto Task = std::make_shared<std::promise<std::string>>();
    auto Completion = Task->get_future();
    Service_->VerifyRelayEnrollment(Updated, Code->Invitation,
        [Task, WakeRef = Wake_](std::string Error)
        {
            Task->set_value(std::move(Error));
            WakeRef->Post();
        });
    RelayJoin_.emplace(RelayJoinRequest{std::move(Updated), std::move(Completion), std::move(Result)});
}

auto WorkspaceBridge::State::FinishRelayJoin()
    -> void
{
    if (!RelayJoin_ ||
        RelayJoin_->Completion.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        return;
    }
    auto Request = std::move(*RelayJoin_);
    RelayJoin_.reset();
    try
    {
        const auto Error = Request.Completion.get();
        if (!Error.empty())
        {
            Request.Result->Error("relayEnrollment", Error);
            return;
        }
        if (Service_->Snapshot().Session.Phase != lr::Phase::Disconnected)
        {
            Request.Result->Error("relayEnrollment",
                "设备已通过中转验证。请结束当前远控，再用同一连接码保存设置。");
            return;
        }
        SaveNetwork(std::move(Request.Settings));
        LocalStatus_ = "本机已登记到中转服务。";
        Request.Result->Success();
    }
    catch (const std::exception&)
    {
        Request.Result->Error("relayEnrollment",
            "无法保存中转设置。请检查本机配置目录，并用同一连接码重试。");
    }
}

auto WorkspaceBridge::State::InstallVirtualDisplay(
    std::unique_ptr<flutter::MethodResult<workspace::Value>>& Result)
    -> void
{
    if (VirtualInstall_)
    {
        throw std::runtime_error("正在安装虚拟屏幕驱动，请完成管理员授权并稍候。");
    }
    VirtualStatus_ = win::ProbeVirtualDisplay();
    if (VirtualStatus_ == lr::DisplayStatus::Available)
    {
        AllowVirtual(true);
        LocalStatus_ = "SudoVDA 虚拟屏幕驱动已就绪。";
        Result->Success();
        Wake_->Post();
        return;
    }
    const auto Files = workspace::FindVirtualDriverFiles();
    if (!Files)
    {
        throw std::runtime_error("当前目录缺少虚拟屏幕驱动安装包（drivers\\SudoVDA）。");
    }
    auto Task = std::make_shared<std::promise<std::string>>();
    auto Completion = Task->get_future();
    const auto Owner = Window_;
    std::thread(
        [Task, WakeRef = Wake_, Owner, DriverFiles = *Files]()
        {
            Task->set_value(workspace::RunVirtualDriverInstaller(Owner, DriverFiles));
            WakeRef->Post();
        })
        .detach();
    VirtualInstall_.emplace(VirtualInstallRequest{std::move(Completion), std::move(Result)});
}

auto WorkspaceBridge::State::FinishVirtualInstall()
    -> void
{
    if (!VirtualInstall_ ||
        VirtualInstall_->Completion.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        return;
    }
    auto Request = std::move(*VirtualInstall_);
    VirtualInstall_.reset();
    const auto Error = Request.Completion.get();
    VirtualStatus_ = win::ProbeVirtualDisplay();
    if (!Error.empty())
    {
        Request.Result->Error("virtualInstall", Error);
        return;
    }
    if (VirtualStatus_ == lr::DisplayStatus::Available)
    {
        try
        {
            AllowVirtual(true);
        }
        catch (const std::exception&)
        {
        }
        LocalStatus_ = "SudoVDA 虚拟屏幕驱动已安装并就绪。";
        Request.Result->Success();
        return;
    }
    Request.Result->Error("virtualInstall",
        "驱动安装已完成但尚未检测到可用虚拟显示适配器，如系统提示请重启电脑后再试。");
}

auto WorkspaceBridge::State::ConfigureQuality(const workspace::Map& Args)
    -> void
{
    const auto Mode = workspace::Text(Args, "mode");
    const auto ResolveSettings = [&](const lr::VideoConfig& Base, lr::QualityPolicy Policy)
    {
        if (Mode == "performance")
        {
            return std::pair{lr::AutomaticVideo, lr::AutomaticQuality};
        }
        if (Mode == "compatibility")
        {
            return std::pair{lr::AutomaticVideo, lr::CompatibilityQuality};
        }
        if (!Mode.empty())
        {
            throw std::runtime_error("请选择有效的画质模式。");
        }
        Policy.Mode = lr::QualityMode::Custom;
        return std::pair{workspace::ReadQuality(Args, Base), workspace::ReadPolicy(Args, Policy)};
    };
    const bool InSession = workspace::Provided(Args, "session") && workspace::Toggle(Args, "session");
    if (InSession)
    {
        if (!Viewer_ || ViewerEnded_ || Closing_)
        {
            throw std::runtime_error("请先连接可用的设备。");
        }
        const auto Selected = workspace::Provided(Args, "generation")
            ? static_cast<std::uint64_t>(workspace::Integer(Args, "generation"))
            : Generation_.load(std::memory_order_acquire);
        static_cast<void>(RequireStreaming(Selected));
        const auto Info = Service_->Snapshot().Session;
        if (!Info.VideoTransition.empty())
        {
            throw std::runtime_error("请等当前画面切换完成。");
        }
        const auto [Replacement, Policy] = ResolveSettings(Info.ConfiguredVideo, Info.ConfiguredPolicy);
        Service_->ChangeQuality(Replacement, Selected, Policy);
    }
    else
    {
        const auto [Replacement, Policy] = ResolveSettings(DefaultQuality_, DefaultPolicy_);
        win::SaveQuality(Profile_ / L"video-settings.txt", Replacement, &Policy);
        DefaultQuality_ = Replacement;
        DefaultPolicy_ = Policy;
        LocalStatus_ = "默认画质已保存，将用于下次连接。";
    }
}

auto WorkspaceBridge::State::SaveSessionUi(const win::SessionPreferences& NextPreferences) const
    -> void
{
    const lr::Bytes Settings{1, static_cast<std::uint8_t>(NextPreferences.Launch),
        static_cast<std::uint8_t>(NextPreferences.LastFullscreen),
        static_cast<std::uint8_t>(NextPreferences.PanelWithF8),
        static_cast<std::uint8_t>(NextPreferences.CloseWithF9),
        static_cast<std::uint8_t>(NextPreferences.ExitWithF10)};
    lr::SaveUserSettings(Profile_ / L"session-ui.bin", Settings);
}

auto WorkspaceBridge::State::ApplySessionPreferences(const workspace::Map& Args)
    -> void
{
    auto Updated = SessionUi_;
    if (workspace::Provided(Args, "launch"))
    {
        const auto Mode = workspace::Integer(Args, "launch");
        if (Mode < 0 || Mode > static_cast<int>(win::SessionLaunch::Remember))
        {
            throw std::runtime_error("启动模式无效。");
        }
        Updated.Launch = static_cast<win::SessionLaunch>(Mode);
    }
    if (workspace::Provided(Args, "panelF8"))
    {
        Updated.PanelWithF8 = workspace::Toggle(Args, "panelF8");
    }
    if (workspace::Provided(Args, "closeF9"))
    {
        Updated.CloseWithF9 = workspace::Toggle(Args, "closeF9");
    }
    if (workspace::Provided(Args, "exitF10"))
    {
        Updated.ExitWithF10 = workspace::Toggle(Args, "exitF10");
    }
    SaveSessionUi(Updated);
    SessionUi_ = Updated;
    if (Viewer_)
    {
        Viewer_->SetPreferences(SessionUi_);
    }
}

auto WorkspaceBridge::State::SaveFileLimit(const workspace::Map& Args)
    -> void
{
    const auto Requested = workspace::Integer(Args, "kbps");
    if (Requested < 0 || (Requested && Requested < 32) ||
        Requested > static_cast<std::int64_t>(lr::MaxNetworkKbps))
    {
        throw std::runtime_error("文件限速应为自动或 32 至 1,000,000 Kbps。");
    }
    const auto Next = static_cast<unsigned>(Requested);
    const auto File = Profile_ / L"file-speed.txt";
    const auto Temporary = Profile_ / L"file-speed.tmp";
    std::ofstream Output(Temporary, std::ios::trunc);
    Output << Next << '\n';
    Output.close();
    if (!Output || !MoveFileExW(Temporary.c_str(), File.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        throw std::runtime_error("无法保存文件限速。");
    }
    Service_->SetFileLimit(Next);
    FileLimitKbps_ = Next;
}

auto WorkspaceBridge::State::SetHostAudio(bool Enabled)
    -> void
{
    lr::SaveUserSettings(Profile_ / L"audio.bin", lr::ToBytes(Enabled ? "enabled" : "disabled"));
    HostAudio_ = Enabled;
    Service_->AllowSystemAudio(Enabled);
}

auto WorkspaceBridge::State::AllowVirtual(bool Enabled)
    -> void
{
    VirtualStatus_ = win::ProbeVirtualDisplay();
    const auto Path = Profile_ / L"virtual-display.txt";
    const auto Temporary = Profile_ / L"virtual-display.tmp";
    std::ofstream File(Temporary, std::ios::trunc);
    File << Enabled << '\n';
    File.close();
    if (!File || !MoveFileExW(Temporary.c_str(), Path.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        throw std::runtime_error("无法保存虚拟屏权限。");
    }
    VirtualAllowed_ = Enabled;
    Service_->AllowVirtualDisplay(Enabled);
}

auto WorkspaceBridge::State::ConfigureReception(const workspace::Map& Args)
    -> void
{
    if (InstalledReception_)
    {
        throw std::runtime_error("请打开本机接收管理。");
    }
    if (!workspace::Toggle(Args, "enabled"))
    {
        Service_->Listen(std::nullopt);
        try
        {
            lr::SaveUserSettings(Profile_ / L"receiving-enabled.bin", lr::ToBytes("disabled"));
        }
        catch (const std::exception&)
        {
        }
        if (Receiver_)
        {
            ReceptionPreferenceRead_ = true;
            ReceptionPreference_.reset();
            KillTimer(Window_, workspace::ReceptionRetry);
            lr::SaveUserSettings(Profile_ / L"receiver-interface.bin", {});
        }
        return;
    }
    Networks_ = win::LanInterfaces();
    const auto Address = lr::IPv4::Parse(workspace::Text(Args, "interface"));
    auto Network = std::ranges::find_if(
        Networks_, [&](const auto& Item) { return Address && Item.Address == *Address; });
    if (Network == Networks_.end() && !Networks_.empty())
    {
        Network = Networks_.begin();
    }
    if (Network == Networks_.end())
    {
        throw std::runtime_error("请选择可用的局域网 IPv4 接口。");
    }
    try
    {
        lr::SaveUserSettings(Profile_ / L"receiving-enabled.bin", lr::ToBytes("enabled"));
        lr::SaveUserSettings(Profile_ / L"preferred-interface.bin", lr::ToBytes(Network->Address.Str()));
    }
    catch (const std::exception&)
    {
    }
    if (Receiver_)
    {
        auto Guid = workspace::AdapterGuid(Network->Index);
        if (Guid.empty())
        {
            throw std::runtime_error("暂时无法识别所选网卡，请重试。");
        }
        win::ReceiverInterfacePreference Preference{std::move(Guid), Network->Address};
        lr::SaveUserSettings(Profile_ / L"receiver-interface.bin", lr::ToBytes(Preference.Encode()));
        ReceptionPreference_ = std::move(Preference);
        ReceptionPreferenceRead_ = true;
        SetTimer(Window_, workspace::ReceptionRetry, 2000, nullptr);
    }
    Service_->Listen(*Network);
}

auto WorkspaceBridge::State::SetUnattendedAccess(const workspace::Map& Args)
    -> void
{
    if (!Receiver_ || !IsWindowVisible(Window_))
    {
        throw std::runtime_error("请在被控机上打开安装版接收管理。");
    }
    const bool Enabled = workspace::Toggle(Args, "enabled");
    if (Enabled && Service_->Snapshot().Session.Phase != lr::Phase::Disconnected)
    {
        throw std::runtime_error("请先结束当前远控，再启用免确认。");
    }
    const auto Setting = Enabled ? lr::ToBytes("enabled") : lr::ToBytes("disabled");
    lr::SaveUserSettings(Profile_ / L"unattended.bin", Setting);
    Service_->SetUnattendedAccess(Enabled);
}

auto WorkspaceBridge::State::SetTrustedLanDirect(const workspace::Map& Args)
    -> void
{
    const bool Enabled = workspace::Toggle(Args, "enabled");
    const auto Setting = Enabled ? lr::ToBytes("enabled") : lr::ToBytes("disabled");
    lr::SaveUserSettings(Profile_ / L"trusted-lan-direct.bin", Setting);
    Service_->SetTrustedLanDirect(Enabled);
    auto Snap = Service_->Snapshot();
    Snap.TrustedLanDirectEnabled = Enabled;
    RefreshDiscovery(Snap);
}

auto WorkspaceBridge::State::UpdateDevicePreference(
    std::string_view Action, lr::Digest Id, const workspace::Map& Args)
    -> void
{
    auto Copy = Preferences_;
    auto& Item = Copy[Id];
    if (Action == "pin")
    {
        Item.Pinned = workspace::Toggle(Args, "enabled");
    }
    else
    {
        const auto Name = workspace::Text(Args, "name");
        if (win::Wide(Name).size() > 32)
        {
            throw std::runtime_error("设备备注最多 32 个字符。");
        }
        Item.Alias = Name.empty() ? std::string{} : lr::CleanName(Name);
    }
    win::SaveDevicePreferences(Profile_ / L"device-preferences.bin", Copy);
    Preferences_ = std::move(Copy);
}
