#include "BridgeState.hpp"

#include <LanRemote/Platform/Windows/ReceiverPipe.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include "PairEntry.hpp"
#include "WorkspaceText.hpp"

#include <shellapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <stdexcept>
#include <utility>

namespace
{

    namespace win = lr::windows;

} // namespace

auto WorkspaceBridge::State::HandleWorkspaceCall(const flutter::MethodCall<workspace::Value>& Call,
    std::unique_ptr<flutter::MethodResult<workspace::Value>>& Result)
    -> void
{
    try
    {
        if (Call.method_name() == "openInstalledReceiver")
        {
            if (!HasInstalledReceiver_ || !ReceiverPage_.Open())
            {
                throw std::runtime_error("被控服务还未就绪。请确认本机已登录，稍后重试。");
            }
            Result->Success();
            return;
        }
        if (Receiver_ && Call.method_name() == "closeInstalledReceiver")
        {
            ShowReceiver(false);
            Result->Success();
            return;
        }
        Initialize();
        if (Call.method_name() == "snapshot")
        {
            auto Current = Service_->Snapshot();
            RefreshDiscovery(Current);
            // 恢复前台会主动读取快照。与事件推送使用同一接收状态，避免覆盖服务的真实开关。
            Result->Success(WorkspaceSnapshot(WithMachineReceiver(std::move(Current))));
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
            Wake_->Post();
        }
        else
        {
            Result->NotImplemented();
        }
    }
    catch (const std::exception& Error)
    {
        Result->Error("invalidOperation", win::Utf8(win::StatusText(Error.what())),
            workspace::Value(workspace::Map{
                {workspace::Value("installedReceiverAvailable"), workspace::Value(HasInstalledReceiver_)},
            }));
    }
}

auto WorkspaceBridge::State::RequireStreaming(std::uint64_t Requested) const
    -> win::SessionInfo
{
    const auto Info = Service_->Snapshot().Session;
    if (!Requested || Info.Phase != lr::Phase::Streaming || Info.Generation != Requested)
    {
        throw std::runtime_error("会话已变化，请重试。");
    }
    return Info;
}

auto WorkspaceBridge::State::HandlePairingCommand(std::string_view Action, const workspace::Map& Args)
    -> void
{
    if (Action == "cancelCode")
    {
        Service_->CancelPairing();
        return;
    }
    if (Action == "makeCode")
    {
        const bool PublicCode = workspace::Toggle(Args, "public");
        const bool Permanent = workspace::Provided(Args, "permanent") && workspace::Toggle(Args, "permanent");
        const std::int64_t DurationSeconds = Permanent
            ? 0
            : (workspace::Provided(Args, "durationSeconds") ? workspace::Integer(Args, "durationSeconds")
                                                            : 0);
        if (DurationSeconds < 0)
        {
            throw std::runtime_error("添加码有效期必须大于或等于 0。");
        }
        const bool Reusable =
            workspace::Provided(Args, "reusable") ? workspace::Toggle(Args, "reusable") : true;
        auto Current = Service_->Snapshot();
        Current.Pairing.reset();
        if (PublicCode && !win::CanPairPublicly(Internet_, Current))
        {
            throw std::runtime_error("请先开启接收并等待自建服务注册。");
        }
        if (Receiver_ && !PublicCode && Internet_.RouteMode != win::RouteMode::Lan)
        {
            RefreshDiscovery(Current, true);
            if (LanPairingRestricted(Current))
            {
                throw std::runtime_error("当前网络的防火墙阻止所有入站连接。请通过中继配对。");
            }
        }
        Service_->StartPairing(std::chrono::seconds(DurationSeconds), PublicCode,
            win::PairingFormat::NumericPreferred, Reusable || DurationSeconds == 0);
        return;
    }
    auto Code = workspace::Text(Args, "code");
    if (lr::ValidHubPairCode(Code))
    {
        if (!Internet_.Enabled || !Internet_.UseHub || Internet_.RouteMode == win::RouteMode::Lan ||
            !Internet_.HubCertificate)
        {
            throw std::runtime_error("请先连接对方使用的自建中继，再输入数字添加码。");
        }
        Service_->Pair(std::move(Code));
        return;
    }
    const auto Checked = win::CheckPairEntry(Code, Service_->Fingerprint(), std::nullopt, Internet_);
    if (!Checked.Code)
    {
        throw std::runtime_error(Checked.Feedback);
    }
    Service_->Pair(*Checked.Code);
}

auto WorkspaceBridge::State::HandleAccountCommand(std::string_view Action, const workspace::Map& Args)
    -> void
{
    if (Action == "accountLogin")
    {
        const auto User = workspace::Text(Args, "user");
        const auto Invite = workspace::Text(Args, "invite");
        const auto Token = lr::Unhex(Invite);
        if (!Invite.empty() && !Token)
        {
            throw std::runtime_error("请检查管理员发放的 64 位注册邀请码。");
        }
        const auto Current = Service_->Snapshot();
        if (Current.Account.Busy || !Current.Account.User.empty())
        {
            throw std::runtime_error("先结束当前账号操作或退出已登录账号。");
        }
        Service_->LoginAccount(User, workspace::Text(Args, "password"), Token);
        return;
    }
    if (Action == "accountLogout")
    {
        Service_->LogoutAccount();
        if (MachineAgent_)
        {
            static_cast<void>(SyncReceiverAccount({}, std::nullopt));
            SyncedAccountUser_.clear();
            SyncedAccountSecret_.reset();
        }
        return;
    }
    const auto Id = lr::Unhex(workspace::Text(Args, "id"));
    if (!Id)
    {
        throw std::runtime_error("设备 ID 无效。");
    }
    Service_->RemoveAccountDevice(*Id);
}

auto WorkspaceBridge::State::HandleAssistanceCommand(std::string_view Action, const workspace::Map& Args)
    -> void
{
    if (Action == "assistanceStop")
    {
        Service_->StopAssistance();
        return;
    }
    if (Action == "assistanceStart")
    {
        const auto Invite = workspace::Text(Args, "invite");
        const auto Token = lr::Unhex(Invite);
        if (!Invite.empty() && !Token)
        {
            throw std::runtime_error("请检查管理员发放的 64 位协助邀请码。");
        }
        if (!Service_->Snapshot().Accepting)
        {
            throw std::runtime_error("请先在本机接收页开启接收。");
        }
        Service_->StartAssistance(
            Token, workspace::Toggle(Args, "fixed"), workspace::Toggle(Args, "rotate"));
        return;
    }
    const auto Id = lr::Unhex(workspace::Text(Args, "id"));
    const auto Key = lr::Unhex(workspace::Text(Args, "key"));
    if (!Id || !Key)
    {
        throw std::runtime_error("请检查对方提供的设备 ID 和协助密钥。");
    }
    if (*Id == Service_->Fingerprint())
    {
        throw std::runtime_error("请输入另一台设备的 ID。");
    }
    if (!Internet_.Enabled || Internet_.RouteMode == win::RouteMode::Lan)
    {
        throw std::runtime_error("先配置与对方相同的自建服务和证书指纹。");
    }
    StartViewer({*Id, "协助连接 " + lr::Hex(*Id).substr(0, 12), {}}, {},
        win::ConnectionOrigin::Assistance, Key);
}

auto WorkspaceBridge::State::HandleClipboardCommand(std::string_view Action, const workspace::Map& Args)
    -> void
{
    const auto Info = RequireStreaming(static_cast<std::uint64_t>(workspace::Integer(Args, "generation")));
    if (!Info.File.Available)
    {
        throw std::runtime_error("文件通道尚未就绪。");
    }
    if (Action == "clipboardInspect")
    {
        const auto Sequence = GetClipboardSequenceNumber();
        constexpr std::array Names{"empty", "text", "link", "image", "file"};
        ClipboardPreview_ = Names.at(static_cast<unsigned>(win::ClassifyClipboard(Window_)));
        if (!Sequence || Sequence != GetClipboardSequenceNumber())
        {
            throw std::runtime_error("剪贴板刚刚变化，请重新检查。");
        }
        ClipboardSequence_ = Sequence;
        ClipboardPreviewGeneration_ = Info.Generation;
        return;
    }
    if (ClipboardPreviewGeneration_ != Info.Generation ||
        ClipboardSequence_ != GetClipboardSequenceNumber())
    {
        throw std::runtime_error("剪贴板内容已变化，请重新检查。");
    }
    if (ClipboardPreview_ == "file")
    {
        const auto Path = win::ClipboardFile(Window_);
        if (!Path || ClipboardSequence_ != GetClipboardSequenceNumber())
        {
            throw std::runtime_error("请在资源管理器复制一个本地文件后重试。");
        }
        Service_->OfferFile(*Path, Info.Generation);
    }
    else if (ClipboardPreview_ == "image")
    {
        auto Image = win::ClipboardBitmap(Window_);
        if (Image.empty() || ClipboardSequence_ != GetClipboardSequenceNumber())
        {
            throw std::runtime_error("无法读取该图片。请保存为文件后发送，或复制小于 16 MiB 的位图。");
        }
        Service_->OfferClipboardBitmap(std::move(Image), Info.Generation);
    }
    else
    {
        throw std::runtime_error("没有可发送的文件或图片。");
    }
    ClipboardPreview_.clear();
}

auto WorkspaceBridge::State::HandleFileCommand(std::string_view Action, const workspace::Map& Args)
    -> void
{
    const auto Info = RequireStreaming(static_cast<std::uint64_t>(workspace::Integer(Args, "generation")));
    if (Action == "clipboardAllow")
    {
        if (!Info.Hosting || !Info.ClipboardSupported)
        {
            throw std::runtime_error("剪贴板权限由被控端管理。");
        }
        Service_->AllowClipboard(workspace::Toggle(Args, "enabled"), Info.Generation);
        return;
    }
    if (Action == "sendFile")
    {
        QueueFilePicker(Info, false);
        return;
    }
    const auto Id = static_cast<std::uint64_t>(workspace::Integer(Args, "id"));
    if (!Id || Id != Info.File.Id)
    {
        throw std::runtime_error("该文件请求已失效。");
    }
    if (Action == "cancelFile")
    {
        Service_->CancelFile(Info.Generation, Id);
    }
    else if (workspace::Toggle(Args, "allow"))
    {
        QueueFilePicker(Info, true);
    }
    else
    {
        Service_->ApproveFile(std::nullopt, Info.Generation, Id);
    }
}

auto WorkspaceBridge::State::HandleDeviceCommand(std::string_view Action, const workspace::Map& Args)
    -> void
{
    const auto Id = lr::Unhex(workspace::Text(Args, "id"));
    const auto Current = Service_->Snapshot();
    const auto Peer =
        std::ranges::find_if(Current.Peers, [&](const auto& Item) { return Id && Item.Fingerprint == *Id; });
    const auto Account = std::ranges::find_if(
        Current.Account.Devices, [&](const auto& Item) { return Id && Item.Fingerprint == *Id; });
    const auto Nearby = Discovery_->Devices();
    const auto DiscoveredHint = Id
        ? FindNearby(Nearby, *Id,
              Peer != Current.Peers.end() && !Peer->HubCertificate ? std::optional(Peer->Address)
                                                                   : std::nullopt)
        : Nearby.end();
    const bool SameAccountLan = DiscoveredHint != Nearby.end() && Current.Account.LanTag.has_value() &&
        DiscoveredHint->AccountTag == Current.Account.LanTag;
    const bool TrustedLanDirect = DiscoveredHint != Nearby.end() && DiscoveredHint->TrustedLanDirect;
    const bool IsPhoneHost =
        DiscoveredHint != Nearby.end() && DiscoveredHint->Address.Port == lr::phone::PhoneControlPort;
    const bool AllowedPhoneHost =
        IsPhoneHost && (SameAccountLan || DiscoveredHint->LanShare || TrustedLanDirect);
    if (!Id ||
        (Peer == Current.Peers.end() && Account == Current.Account.Devices.end() && !SameAccountLan &&
            !TrustedLanDirect && !AllowedPhoneHost))
    {
        throw std::runtime_error("此设备需要重新配对或重新登录账号。");
    }
    if (Action == "connect")
    {
        if (AllowedPhoneHost)
        {
            lr::phone::PhoneConnectOptions Opts;
            Opts.PhoneName = DiscoveredHint->Name;
            Opts.DisplayName = workspace::Text(Args, "phoneDisplayName");
            Opts.Address = DiscoveredHint->Address.Ip;
            Opts.Port = DiscoveredHint->Address.Port;
            Opts.ClientFingerprint = Service_->Fingerprint();
            Opts.ClientName = Machine_;
            if (SameAccountLan)
            {
                const auto [User, Secret] = Service_->AccountLanCredentials();
                static_cast<void>(User);
                Opts.AccountLanSecret = Secret;
            }
            Opts.StartScreenOff = true;
            Opts.DarkTheme = DarkMode_;
            Opts.OwnerWindow = Window_;
            Opts.OnStatus = [this](std::string Msg)
            {
                PostWorkspaceTask([this, M = std::move(Msg)]() mutable
                {
                    LocalStatus_ = std::move(M);
                    Wake_->Post();
                });
            };
            PhoneControl_.Connect(std::move(Opts));
            return;
        }
        const auto Manual = workspace::Text(Args, "address");
        const bool AllowLanDirect =
            Internet_.RouteMode == win::RouteMode::Automatic || Internet_.RouteMode == win::RouteMode::Lan;
        const bool KnownLan = DiscoveredHint != Nearby.end() && AllowLanDirect && Manual.empty();
        const bool IsSameAccount = SameAccountLan || Account != Current.Account.Devices.end();
        if (KnownLan && IsSameAccount)
        {
            const auto DisplayName = Account != Current.Account.Devices.end() ? Account->Name
                : Peer != Current.Peers.end()                                 ? Peer->Name
                                                                              : DiscoveredHint->Name;
            StartViewer({*Id, DisplayName, DiscoveredHint->Address}, DiscoveredHint->Address,
                win::ConnectionOrigin::Account, std::nullopt, true);
            return;
        }
        if (KnownLan && TrustedLanDirect && Peer == Current.Peers.end())
        {
            StartViewer({*Id, DiscoveredHint->Name, DiscoveredHint->Address}, DiscoveredHint->Address,
                win::ConnectionOrigin::Paired, std::nullopt, false, true);
            return;
        }
        const bool UseAccountHub =
            Account != Current.Account.Devices.end() && Account->Online && Manual.empty() && !KnownLan;
        if (UseAccountHub)
        {
            StartViewer({*Id, Account->Name, {}}, {}, win::ConnectionOrigin::Account);
            return;
        }
        if (Peer == Current.Peers.end())
        {
            throw std::runtime_error("请在对方电脑登录同一账号并开启接收。设备上线后会自动显示。");
        }
        auto Address = KnownLan ? DiscoveredHint->Address : Peer->Address;
        if (!Manual.empty())
        {
            const auto Ip = lr::IPv4::Parse(Manual);
            if (!Ip || !Ip->IsLocalRange() || Peer->HubCertificate)
            {
                throw std::runtime_error("请输入可达的局域网 IPv4。");
            }
            Address.Ip = *Ip;
        }
        StartViewer(*Peer, Address);
        return;
    }
    if (Action == "direct")
    {
        const bool Enabled = workspace::Toggle(Args, "enabled");
        if (Receiver_ && Enabled &&
            (!IsWindowVisible(Window_) || Current.Session.Phase != lr::Phase::Disconnected))
        {
            throw std::runtime_error("请结束当前远控，并在被控机上为此设备启用免确认。");
        }
        Service_->SetDirect(*Id, Enabled);
        return;
    }
    if (Action == "revoke")
    {
        Service_->Revoke(*Id);
        return;
    }
    UpdateDevicePreference(Action, *Id, Args);
}

auto WorkspaceBridge::State::Command(std::string_view Action, const workspace::Value* Payload)
    -> bool
{
    static const workspace::Map NoArgs;
    const auto* Arguments = Payload ? std::get_if<workspace::Map>(Payload) : nullptr;
    const auto& Args = Arguments ? *Arguments : NoArgs;
    LocalStatus_.clear();
    if (MachineAgent_ && MachineCommand(Action, Args))
    {
        return true;
    }
    if (Receiver_)
    {
        constexpr std::string_view Actions[]{"discover", "localDialog", "accept", "makeCode",
            "cancelCode", "confirm", "disconnect", "hub", "network", "clipboardAllow", "hostAudio",
            "revoke", "direct", "unattendedAccess", "trustedLanDirect", "setAccessPassword",
            "setAccessLocked"};
        if (std::ranges::find(Actions, Action) == std::end(Actions))
        {
            throw std::runtime_error("此窗口只管理本机接收。");
        }
    }
    if (Action == "discover")
    {
        RefreshDiscovery(Service_->Snapshot(), true);
        Service_->RefreshAccountDirectory();
        VirtualStatus_ = win::ProbeVirtualDisplay();
        VirtualInstallerAvailable_ = workspace::FindVirtualDriverFiles().has_value();
    }
    else if (Action == "displayLayout")
    {
        // 仅打开 Windows 显示设置，屏幕排列和方向由用户在系统窗口中调整。
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(Window_, L"open", L"ms-settings:display",
                nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        {
            throw std::runtime_error("无法打开显示设置，请从 Windows 设置进入系统 → 显示。");
        }
    }
    else if (Action == "localDialog")
    {
        FlutterDialog_ = workspace::Toggle(Args, "engaged");
        UpdateInputPause();
    }
    else if (Action == "unattendedAccess")
    {
        SetUnattendedAccess(Args);
    }
    else if (Action == "trustedLanDirect")
    {
        SetTrustedLanDirect(Args);
    }
    else if (Action == "setAccessPassword")
    {
        Service_->SetAccessPassword(workspace::Text(Args, "password"));
    }
    else if (Action == "setAccessLocked")
    {
        Service_->SetAccessLocked(workspace::Toggle(Args, "enabled"));
    }
    else if (Action == "setClientAccessPassword")
    {
        Service_->SetClientAccessPassword(workspace::Text(Args, "password"));
    }
    else if (Action == "accept")
    {
        ConfigureReception(Args);
    }
    else if (Action == "makeCode" || Action == "cancelCode" || Action == "pair")
    {
        HandlePairingCommand(Action, Args);
    }
    else if (Action == "endTerminal")
    {
        const auto Id = workspace::Integer(Args, "id");
        if (Id > 0)
        {
            Service_->EndTerminal(static_cast<std::uint64_t>(Id));
        }
    }
    else if (Action == "confirm")
    {
        const auto Active = Service_->Snapshot().Confirmation;
        const auto Id = workspace::Integer(Args, "id");
        if (Id <= 0 || !Active || Active->Id != static_cast<std::uint64_t>(Id))
        {
            throw std::runtime_error("请求已失效。");
        }
        const bool Allow = workspace::Toggle(Args, "allow");
        if (Receiver_ && !IsWindowVisible(Window_))
        {
            throw std::runtime_error("请在被控机上打开本机接收确认。");
        }
        if (Receiver_ && !Active->Pairing && Allow)
        {
            ShowReceiver(false);
        }
        Service_->Confirm(Active->Id, Allow);
    }
    else if (Action == "disconnect" || Action == "cancelConnect")
    {
        if (Action == "cancelConnect")
        {
            Service_->CancelPairRequest();
        }
        if (Viewer_)
        {
            Closing_ = true;
            Viewer_->Close();
        }
        Service_->Disconnect();
    }
    else if (Action == "hub" || Action == "network")
    {
        ConfigureHub(Args);
    }
    else if (Action == "accountLogin" || Action == "accountLogout" || Action == "accountRemove")
    {
        HandleAccountCommand(Action, Args);
    }
    else if (Action == "assistanceStart" || Action == "assistanceStop" || Action == "assistanceConnect")
    {
        HandleAssistanceCommand(Action, Args);
    }
    else if (Action == "quality")
    {
        ConfigureQuality(Args);
    }
    else if (Action == "sessionPreferences")
    {
        ApplySessionPreferences(Args);
    }
    else if (Action == "hostAudio")
    {
        SetHostAudio(workspace::Toggle(Args, "enabled"));
    }
    else if (Action == "virtualDisplay")
    {
        AllowVirtual(true);
    }
    else if (Action == "refreshVirtualDisplay")
    {
        VirtualStatus_ = win::ProbeVirtualDisplay();
        if (VirtualStatus_ == lr::DisplayStatus::Available)
        {
            AllowVirtual(true);
        }
    }
    else if (Action == "activatePhoneHost")
    {
        wchar_t ExePath[MAX_PATH]{};
        GetModuleFileNameW(nullptr, ExePath, MAX_PATH);
        const auto AppDir = std::filesystem::path(ExePath).parent_path();
        const auto TargetAddress = workspace::Text(Args, "address");
        const auto TargetName = workspace::Text(Args, "name");
        const auto Res = lr::phone::ActivateUsbPhoneHost(AppDir, TargetAddress, TargetName);
        if (!Res.Ok)
        {
            throw std::runtime_error(Res.Message);
        }
        LocalStatus_ = Res.Message;
        Discovery_->Browse(Networks_);
    }
    else if (Action == "screenModes")
    {
        ScreenModesAllowed_ = true;
        ScreenScalingAllowed_ = true;
        Service_->AllowScreenModes(true);
    }
    else if (Action == "clipboardInspect" || Action == "clipboardSendItem")
    {
        HandleClipboardCommand(Action, Args);
    }
    else if (Action == "clipboardAllow" || Action == "sendFile" || Action == "receiveFile" ||
        Action == "cancelFile")
    {
        HandleFileCommand(Action, Args);
    }
    else if (Action == "connect" || Action == "direct" || Action == "revoke" || Action == "rename" ||
        Action == "pin")
    {
        HandleDeviceCommand(Action, Args);
    }
    else
    {
        return false;
    }
    return true;
}

auto WorkspaceBridge::State::MachineCommand(std::string_view Action, const workspace::Map& Args)
    -> bool
{
    std::string Request;
    if (Action == "accept")
    {
        if (workspace::Toggle(Args, "enabled"))
        {
            auto Interface = workspace::Text(Args, "interface");
            if (Interface.empty())
            {
                const auto ActiveNetworks = win::LanInterfaces();
                if (!ActiveNetworks.empty())
                {
                    Interface = ActiveNetworks.front().Address.Str();
                }
            }
            if (Interface.empty())
            {
                throw std::runtime_error("没有可用的局域网 IPv4 接口，请检查网络连接。");
            }
            Request = "LISTEN " + Interface;
        }
        else
        {
            Request = "STOP";
        }
    }
    else if (Action == "makeCode")
    {
        Request = workspace::Toggle(Args, "public") ? "PAIR RELAY" : "PAIR LAN";
    }
    else if (Action == "cancelCode")
    {
        Request = "CANCEL-CODE";
    }
    else if (Action == "unattendedAccess")
    {
        Request = workspace::Toggle(Args, "enabled") ? "UNATTENDED 1" : "UNATTENDED 0";
    }
    else if (Action == "trustedLanDirect")
    {
        Request = workspace::Toggle(Args, "enabled") ? "TRUSTED-LAN 1" : "TRUSTED-LAN 0";
    }
    else if (Action == "secureDesktop")
    {
        Request = workspace::Toggle(Args, "enabled") ? "SECURE-DESKTOP 1" : "SECURE-DESKTOP 0";
    }
    else if (Action == "confirm" && Managed_ && Managed_->State.Confirmation &&
        !Service_->Snapshot().Confirmation)
    {
        const auto Id = workspace::Integer(Args, "id");
        if (Id <= 0 || Managed_->State.Confirmation->Id != static_cast<std::uint64_t>(Id))
        {
            throw std::runtime_error("请求已失效。");
        }
        Request = "CONFIRM " + std::to_string(Id) + (workspace::Toggle(Args, "allow") ? " 1" : " 0");
    }
    else if (Action == "disconnect" && Managed_ && Managed_->State.Session.Hosting &&
        Service_->Snapshot().Session.Phase == lr::Phase::Disconnected)
    {
        Request = "DISCONNECT";
    }
    else if (Action == "clipboardAllow" && Managed_ && Managed_->State.Session.Hosting)
    {
        if (static_cast<std::uint64_t>(workspace::Integer(Args, "generation")) !=
            Managed_->State.Session.Generation)
        {
            throw std::runtime_error("请求已失效。");
        }
        Request = workspace::Toggle(Args, "enabled") ? "CLIPBOARD 1" : "CLIPBOARD 0";
    }
    else if (Action == "direct" || Action == "revoke")
    {
        const auto Fingerprint = lr::Unhex(workspace::Text(Args, "id"));
        if (!Fingerprint)
        {
            throw std::runtime_error("无效的设备标识。");
        }
        if (Action == "direct")
        {
            Request = "DIRECT " + lr::Hex(*Fingerprint) + (workspace::Toggle(Args, "enabled") ? " 1" : " 0");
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
    if (*Reply == "ERR interface")
    {
        throw std::runtime_error("所选网卡不可用，请在设置中重新选择网络接口。");
    }
    if (*Reply != "OK")
    {
        throw std::runtime_error("本机接收服务未接受此操作。");
    }
    if (Action == "revoke")
    {
        if (const auto Fingerprint = lr::Unhex(workspace::Text(Args, "id")))
        {
            Service_->Revoke(*Fingerprint);
        }
    }
    if (Action == "accept")
    {
        // 代理异步应用监听操作。即使目标状态已生效，也要把权威值重新发给请求方。
        LastSnapshot_.reset();
    }
    static_cast<void>(PollMachineReceiver());
    return true;
}
