#include "BridgeState.hpp"

#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include "WorkspaceText.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <tuple>
#include <utility>
#include <vector>

namespace
{

    namespace win = lr::windows;

    [[nodiscard]] auto FormatSelectedQualityTier(const win::SessionInfo& Info)
        -> std::wstring_view
    {
        const auto& Requested = Info.ConfiguredVideo;
        if (Info.ConfiguredPolicy.SizeMode == lr::VideoSizeMode::Viewport)
        {
            return L"跟随本机屏幕";
        }
        if (Info.ConfiguredPolicy.SizeMode == lr::VideoSizeMode::Source)
        {
            return L"跟随远端屏幕";
        }
        if (Requested.MaxWidth == 1280 && Requested.MaxHeight == 720)
        {
            return L"720p";
        }
        if (Requested.MaxWidth == 1920 && Requested.MaxHeight == 1080)
        {
            return L"1080p";
        }
        if (Requested.MaxWidth == 2560 && Requested.MaxHeight == 1440)
        {
            return L"2K QHD";
        }
        if (Requested.MaxWidth == 3840 && Requested.MaxHeight == 2160)
        {
            return L"4K";
        }
        if (Requested.MaxWidth == 7680 && Requested.MaxHeight == 4320)
        {
            return L"8K";
        }
        return L"自定义";
    }

} // namespace

auto WorkspaceBridge::State::WithMachineReceiver(win::DesktopState Current) const
    -> win::DesktopState
{
    if (!MachineAgent_)
    {
        return Current;
    }
    if (!Managed_)
    {
        if (Current.Status.empty() && LocalStatus_.empty())
        {
            Current.Status = "本机接收服务暂不可用。";
        }
        return Current;
    }
    const auto& Reception = Managed_->State;
    Current.Accepting = Reception.Accepting;
    Current.LanListening = Reception.LanListening;
    Current.HubOnline = Current.HubOnline || Reception.HubOnline;
    Current.Network = Reception.Network;
    Current.UnattendedAccessEnabled = Reception.UnattendedAccessEnabled;
    Current.SecureDesktopEnabled = Reception.SecureDesktopEnabled;
    Current.TrustedLanDirectEnabled = Reception.TrustedLanDirectEnabled;
    Current.ShortPairingCode = Reception.ShortPairingCode;
    Current.PairUntil = Reception.PairUntil;
    Current.PairingPermanent = Reception.PairingPermanent;
    Current.PairingReusable = Reception.PairingReusable;
    if (!Current.Confirmation)
    {
        Current.Confirmation = Reception.Confirmation;
    }
    if (Current.Session.Phase == lr::Phase::Disconnected && Reception.Session.Hosting)
    {
        Current.Session = Reception.Session;
    }
    for (const auto& Peer : Reception.Peers)
    {
        if (const auto Local = std::ranges::find(Current.Peers, Peer.Fingerprint, &lr::Peer::Fingerprint);
            Local == Current.Peers.end())
        {
            Current.Peers.push_back(Peer);
        }
        else
        {
            Local->Direct = Peer.Direct;
        }
    }
    if (!Managed_->CanManage && Current.Status.empty() && LocalStatus_.empty())
    {
        Current.Status = "当前 Windows 帐户未获本机接收管理授权。";
    }
    return Current;
}

auto WorkspaceBridge::State::LanPairingRestricted(const win::DesktopState& Current) const
    -> bool
{
    if (!Receiver_)
    {
        return false;
    }
    const auto Selected = Current.Network
        ? std::ranges::find(Networks_, Current.Network->Address, &win::Interface::Address)
        : Networks_.begin();
    return Selected != Networks_.end() && Selected->InboundFirewallBlocked;
}

auto WorkspaceBridge::State::FindNearby(const std::vector<win::DiscoveredDevice>& Discovered,
    lr::Digest Id, std::optional<lr::Address> LegacyAddress)
    -> std::vector<win::DiscoveredDevice>::const_iterator
{
    const auto Known =
        std::ranges::find(Discovered, std::optional(Id), &win::DiscoveredDevice::Fingerprint);
    if (Known != Discovered.end() || !LegacyAddress)
    {
        return Known;
    }
    return std::ranges::find_if(Discovered,
        [&](const auto& Device) { return !Device.Fingerprint && Device.Address == *LegacyAddress; });
}

auto WorkspaceBridge::State::Devices(const win::DesktopState& Current) const
    -> workspace::List
{
    std::vector<workspace::DeviceRow> Rows;
    const auto Discovered = Discovery_->Devices();
    const auto SetPhoneName = [](workspace::DeviceRow& Row, const win::DiscoveredDevice& Device)
    {
        Row.PhoneModel = Device.Name;
        if (!Row.HasAlias && Device.System == "Android")
        {
            Row.Name = Device.MarketName.empty() ? Device.Name : Device.MarketName;
        }
    };
    for (const auto& Peer : Current.Peers)
    {
        const auto Known = FindNearby(Discovered, Peer.Fingerprint,
            Peer.HubCertificate ? std::nullopt : std::optional(Peer.Address));
        const auto Saved = Preferences_.find(Peer.Fingerprint);
        const auto Prefs = Saved == Preferences_.end() ? win::DevicePreference{} : Saved->second;
        const auto FallbackSystem = Peer.Name.starts_with("LanRemote Mobile") ? "Mobile" : "Windows";
        Rows.push_back({lr::Hex(Peer.Fingerprint), Prefs.Alias.empty() ? Peer.Name : Prefs.Alias,
            Known == Discovered.end() ? FallbackSystem : Known->System,
            Known == Discovered.end() ? Peer.Address : Known->Address, true, Known != Discovered.end(),
            Peer.HubCertificate.has_value(), Prefs.Pinned, Peer.Direct, Prefs.LastConnected});
        Rows.back().HasAlias = !Prefs.Alias.empty();
    }
    for (const auto& Device : Current.Account.Devices)
    {
        if (Device.Fingerprint == Service_->Fingerprint())
        {
            continue;
        }
        const auto Id = lr::Hex(Device.Fingerprint);
        const auto Nearby = FindNearby(Discovered, Device.Fingerprint);
        const auto Row = std::ranges::find(Rows, Id, &workspace::DeviceRow::Id);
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
            const auto Saved = Preferences_.find(Device.Fingerprint);
            const auto Prefs = Saved == Preferences_.end() ? win::DevicePreference{} : Saved->second;
            const auto System = Nearby != Discovered.end() ? Nearby->System
                : Device.Name.starts_with("LanRemote Mobile") ? "Mobile" : "Windows";
            Rows.push_back({Id, Prefs.Alias.empty() ? Device.Name : Prefs.Alias, System,
                Nearby == Discovered.end() ? lr::Address{} : Nearby->Address, false,
                Nearby != Discovered.end(), false, Prefs.Pinned, false, Prefs.LastConnected, true,
                Device.Online});
            Rows.back().HasAlias = !Prefs.Alias.empty();
        }
    }
    for (const auto& Device : Discovered)
    {
        if (Device.Fingerprint == Service_->Fingerprint() ||
            std::ranges::any_of(
                Networks_, [&](const auto& Item) { return Item.Address == Device.Address.Ip; }))
        {
            continue;
        }
        const bool SameAccountLan = Device.Fingerprint.has_value() && Current.Account.LanTag.has_value() &&
            Device.AccountTag == Current.Account.LanTag;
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
            if (Device.Address.Port == lr::phone::PhoneControlPort)
            {
                Existing->System = Device.System;
                Existing->PhoneHost = true;
                SetPhoneName(*Existing, Device);
                Existing->LanShare = Existing->LanShare || Device.LanShare;
                Existing->PhoneReady = Device.PhoneReady;
            }
            if (SameAccountLan)
            {
                Existing->Account = true;
                Existing->AccountOnline = true;
            }
            continue;
        }
        const bool IsPhoneHost = Device.Address.Port == lr::phone::PhoneControlPort;
        if (IsPhoneHost)
        {
            // 手机被控严格遵循安全可见性：仅同账号或手机显式开启「局域网共享 / 免批准直连」才展示。
            if (!Device.Fingerprint.has_value() ||
                (!SameAccountLan && !Device.LanShare && !Device.TrustedLanDirect))
            {
                continue;
            }
            const auto Saved = Preferences_.find(*Device.Fingerprint);
            const auto Prefs = Saved == Preferences_.end() ? win::DevicePreference{} : Saved->second;
            Rows.push_back({lr::Hex(*Device.Fingerprint), Prefs.Alias.empty() ? Device.Name : Prefs.Alias,
                Device.System, Device.Address, false, true, false, Prefs.Pinned, false,
                Prefs.LastConnected, SameAccountLan, SameAccountLan, Device.TrustedLanDirect, true,
                Device.LanShare, Device.PhoneReady});
            Rows.back().HasAlias = !Prefs.Alias.empty();
            SetPhoneName(Rows.back(), Device);
            continue;
        }
        if (SameAccountLan || (Device.TrustedLanDirect && Device.Fingerprint.has_value()))
        {
            const auto Saved = Preferences_.find(*Device.Fingerprint);
            const auto Prefs = Saved == Preferences_.end() ? win::DevicePreference{} : Saved->second;
            Rows.push_back({lr::Hex(*Device.Fingerprint), Prefs.Alias.empty() ? Device.Name : Prefs.Alias,
                Device.System, Device.Address, false, true, false, Prefs.Pinned, false,
                Prefs.LastConnected, SameAccountLan, SameAccountLan, Device.TrustedLanDirect});
            Rows.back().HasAlias = !Prefs.Alias.empty();
        }
        else
        {
            Rows.push_back(
                {Device.Address.Ip.Str(), Device.Name, Device.System, Device.Address, false, true});
        }
    }
    std::ranges::stable_sort(Rows,
        [](const auto& Left, const auto& Right)
        {
            return std::tuple{Left.Pinned, Left.Trusted || Left.Account, Left.LastConnected, Left.Nearby} >
                std::tuple{
                    Right.Pinned, Right.Trusted || Right.Account, Right.LastConnected, Right.Nearby};
        });
    workspace::List Result;
    for (const auto& Row : Rows)
    {
        Result.emplace_back(Row.Encode());
    }
    return Result;
}

auto WorkspaceBridge::State::WorkspaceSnapshot(const win::DesktopState& Current) const
    -> workspace::Value
{
    using workspace::List;
    using workspace::Map;
    using workspace::Value;

    const auto& Session = Current.Session;
    List Interfaces;
    for (const auto& Network : Networks_)
    {
        Interfaces.emplace_back(Network.Address.Str());
    }
    const auto Selected = Current.Network ? Current.Network->Address.Str()
        : Networks_.empty()               ? std::string{}
                                          : Networks_.front().Address.Str();
    auto Code = Current.ShortPairingCode;
    if (Code.empty() && Current.Pairing && !Current.PublishingShortPairingCode)
    {
        Code = Current.Pairing->Str();
    }
    std::int64_t Seconds = 0;
    if (!Code.empty())
    {
        Seconds = Current.PairingPermanent
            ? -1
            : std::max<std::int64_t>(
                  0, std::chrono::ceil<std::chrono::seconds>(Current.PairUntil - lr::Clock::now()).count());
    }
    const Value Approval =
        Current.Confirmation ? workspace::EncodeConfirmation(*Current.Confirmation) : Value{};
    const auto Phase = Session.Phase;
    const auto Monitor = MonitorFromWindow(
        Viewer_ && Viewer_->VideoHandle() ? static_cast<HWND>(Viewer_->VideoHandle()) : Window_,
        MONITOR_DEFAULTTONEAREST);
    MONITORINFO Display{};
    Display.cbSize = sizeof(Display);
    GetMonitorInfoW(Monitor, &Display);
    const auto LocalFingerprint = Service_->Fingerprint();
    return Value(Map{
        {Value("machine"), Value(Machine_)},
        {Value("devices"), Value(Devices(Current))},
        {Value("interfaces"), Value(Interfaces)},
        {Value("interface"), Value(Selected)},
        {Value("accepting"), Value(Current.Accepting)},
        {Value("receiverStateAvailable"), Value(!MachineAgent_ || Managed_.has_value())},
        {Value("canManageReceiver"), Value(!MachineAgent_ || (Managed_ && Managed_->CanManage))},
        {Value("installedReception"), Value(InstalledReception_ && !MachineAgent_)},
        {Value("installedReceiverAvailable"), Value(HasInstalledReceiver_ && !MachineAgent_)},
        {Value("supportsUnattendedAccess"), Value(Receiver_ || (Managed_ && Managed_->CanManage))},
        {Value("unattendedAccessEnabled"), Value(Current.UnattendedAccessEnabled)},
        {Value("trustedLanDirectEnabled"), Value(Current.TrustedLanDirectEnabled)},
        {Value("accessPasswordEnabled"), Value(Current.AccessPasswordEnabled)},
        {Value("accessLocked"), Value(Current.AccessLocked)},
        {Value("supportsSecureDesktop"), Value(Managed_ && Managed_->CanManage)},
        {Value("secureDesktopEnabled"), Value(Current.SecureDesktopEnabled)},
        {Value("lanPairingRestricted"), Value(LanPairingRestricted(Current))},
        // 安装版代理的 PAIR LAN 使用固定的短期码，便携版可指定有效期。
        {Value("canChooseLanCodeDuration"), Value(!MachineAgent_)},
        {Value("autoApprovesPairing"), Value(!Receiver_ && !InstalledReception_)},
        {Value("pairingCode"), Value(Code)},
        {Value("pairingCodePending"), Value(Current.PublishingShortPairingCode)},
        {Value("pairingSeconds"), Value(Seconds)},
        {Value("pairingPermanent"), Value(Current.PairingPermanent)},
        {Value("pairingReusable"), Value(Current.PairingReusable)},
        {Value("approval"), Approval},
        {Value("terminals"), Value(workspace::EncodeTerminals(Current.Terminals))},
        {Value("active"), Value(Session.Phase != lr::Phase::Disconnected)},
        {Value("hosting"), Value(Session.Hosting)},
        {Value("filesOnly"), Value(Session.Tool == win::SessionTool::Files)},
        {Value("viewOnly"), Value(Session.Tool == win::SessionTool::View)},
        {Value("session"), Value(win::Utf8(win::PhaseText(Session.Phase)) + " · " + Session.Peer)},
        {Value("phase"), Value(workspace::PhaseName(Phase))},
        {Value("generation"), Value(static_cast<std::int64_t>(Session.Generation))},
        {Value("adding"), Value(Current.Adding)},
        {Value("pairedDevice"), Value(Current.PairedDevice)},
        {Value("errorCode"), Value(Current.StatusCode)},
        {Value("clipboardSupported"), Value(Session.ClipboardSupported)},
        {Value("clipSupported"), Value(Session.ClipboardSupported)},
        {Value("clipAllowed"), Value(Session.ClipboardAllowed)},
        {Value("inputBlocked"), Value(Session.InputBlocked)},
        {Value("fileEnabled"), Value(Session.File.Available)},
        {Value("file"), workspace::EncodeFile(Session.File)},
        {Value("hostAudio"), Value(HostAudio_)},
        {Value("virtualDisplay"), Value(VirtualAllowed_)},
        {Value("screenModes"), Value(ScreenModesAllowed_ && ScreenScalingAllowed_)},
        {Value("virtualAvailable"), Value(VirtualStatus_ == lr::DisplayStatus::Available)},
        {Value("virtualStatus"), Value(static_cast<int>(VirtualStatus_))},
        {Value("virtualInstallerAvailable"), Value(VirtualInstallerAvailable_)},
        {Value("sessionPreferences"), workspace::EncodeSessionPreferences(SessionUi_)},
        {Value("quality"), workspace::EncodeQuality(DefaultQuality_, DefaultPolicy_)},
        {Value("sessionQuality"),
            workspace::EncodeQuality(Session.ConfiguredVideo, Session.ConfiguredPolicy)},
        {Value("localQualityPath"), Value(Session.LocalQualityPath)},
        {Value("wirelessDisplay"), Value(Session.Hosting && Session.WirelessDisplay)},
        {Value("clipboardItem"),
            Value(ClipboardPreviewGeneration_ == Session.Generation ? ClipboardPreview_ : std::string{})},
        {Value("automaticAdjustment"), Value(Session.AutomaticAdjustment)},
        {Value("account"), workspace::EncodeAccount(Current.Account)},
        {Value("assistance"), workspace::EncodeAssistance(Current.Assistance, LocalFingerprint)},
        {Value("sourceWidth"), Value(static_cast<int>(Session.SourceWidth))},
        {Value("sourceHeight"), Value(static_cast<int>(Session.SourceHeight))},
        {Value("viewerWidth"), Value(static_cast<int>(Display.rcMonitor.right - Display.rcMonitor.left))},
        {Value("viewerHeight"), Value(static_cast<int>(Display.rcMonitor.bottom - Display.rcMonitor.top))},
        {Value("openPanel"), Value(OpenPanel_)},
        {Value("openPanelRevision"), Value(PanelRevision_)},
        {Value("status"),
            Value(Current.Status.empty() ? LocalStatus_ : win::Utf8(win::StatusText(Current.Status)))},
        {Value("network"), workspace::EncodeNetwork(Internet_)},
        {Value("hub"),
            workspace::EncodeHub(Internet_, Current.HubOnline, Current.HubStatus, LocalFingerprint)},
    });
}

auto WorkspaceBridge::State::QualitySnapshot() const
    -> workspace::Value
{
    using workspace::List;
    using workspace::Map;
    using workspace::Value;

    const auto Info = Service_->Snapshot().Session;
    const auto Parent = Viewer_ ? GetParent(static_cast<HWND>(Viewer_->VideoHandle())) : Window_;
    MONITORINFO Monitor{sizeof(Monitor)};
    const auto LocalMonitor = MonitorFromWindow(Parent, MONITOR_DEFAULTTONEAREST);
    GetMonitorInfoW(LocalMonitor, &Monitor);
    const auto LocalDisplay = win::ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(LocalMonitor));
    List Codecs{Value("h264")};
    if (lr::media::SupportsHevcVideo(false, 1280, 720, false))
    {
        Codecs.emplace_back("hevc");
    }
    if (LocalAv1_)
    {
        Codecs.emplace_back("av1");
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
        {Value("phase"), Value(workspace::PhaseName(Info.Phase))},
        {Value("generation"), Value(static_cast<std::int64_t>(Info.Generation))},
        {Value("sessionQuality"), workspace::EncodeQuality(Info.ConfiguredVideo, Info.ConfiguredPolicy)},
        {Value("localQualityPath"), Value(Info.LocalQualityPath)},
        {Value("sourceWidth"), Value(static_cast<int>(Info.SourceWidth))},
        {Value("sourceHeight"), Value(static_cast<int>(Info.SourceHeight))},
        {Value("sourceRefresh"), Value(static_cast<int>(Info.SourceRefresh))},
        {Value("sourceHdr"), Info.SourceRefresh ? Value(Info.SourceHdr) : Value()},
        {Value("viewerHdr"), Value(LocalDisplay.Hdr)},
        {Value("hostAv1"), Info.HostAv1 ? Value(*Info.HostAv1) : Value()},
        {Value("qualityCodecs"), Value(std::move(Codecs))},
        {Value("videoTransition"), Value(Info.VideoTransition)},
        {Value("displayModes"), Value(workspace::EncodeDisplays(Info.Displays))},
        {Value("activeDisplay"), Value(static_cast<int>(Info.Display))},
        {Value("managedDisplays"), Value(Info.ManagedDisplays)},
        {Value("displayPending"), Value(Info.DisplayCommandPending)},
        {Value("displayStatus"),
            Info.DisplayDevices ? Value(static_cast<int>(Info.DisplayDevices->Status)) : Value()},
        {Value("ownedDisplay"),
            Value(Info.DisplayDevices ? static_cast<int>(Info.DisplayDevices->OwnedId) : 0)},
        {Value("extensionAttempts"), Value(workspace::EncodeExtensionAttempts(Info.ExtensionAttempts))},
        {Value("panelCloseF9"), Value(SessionUi_.CloseWithF9)},
        {Value("viewerWidth"), Value(static_cast<int>(Monitor.rcMonitor.right - Monitor.rcMonitor.left))},
        {Value("viewerHeight"), Value(static_cast<int>(Monitor.rcMonitor.bottom - Monitor.rcMonitor.top))},
        {Value("qualityFallback"), Value(Info.QualityFallback)},
        {Value("automaticAdjustment"), Value(Info.AutomaticAdjustment)},
    });
}

auto WorkspaceBridge::State::BuildSessionDetails() const
    -> std::wstring
{
    const auto Info = Service_->Snapshot().Session;
    const auto& Requested = Info.ConfiguredVideo;
    std::wostringstream Detail;
    Detail << std::fixed << std::setprecision(1) << L"所选档位   " << FormatSelectedQualityTier(Info);
    if (Info.ConfiguredPolicy.SizeMode == lr::VideoSizeMode::Fixed)
    {
        Detail << L" · " << Requested.MaxWidth << L" × " << Requested.MaxHeight;
    }
    Detail << L"\r\n实际采集   ";
    if (Info.Capture.Width && Info.Capture.Height)
    {
        Detail << Info.Capture.Width << L" × " << Info.Capture.Height;
    }
    else
    {
        Detail << L"—";
    }
    Detail << L"\r\n实际解码   " << Info.Video.Width << L" × " << Info.Video.Height;
    RECT Surface{};
    if (Viewer_ && Info.Video.Width && Info.Video.Height &&
        GetClientRect(static_cast<HWND>(Viewer_->VideoHandle()), &Surface))
    {
        const auto Presented =
            lr::FitVideo({0, 0, static_cast<int>(Surface.right), static_cast<int>(Surface.bottom)},
                Info.Video.Width, Info.Video.Height);
        if (Presented.Width && Presented.Height)
        {
            Detail << L"\r\n本地显示   " << Presented.Width << L" × " << Presented.Height;
            const auto Scale = static_cast<double>(Presented.Width) / Info.Video.Width;
            if (Scale > 1.01)
            {
                Detail << L" · 放大 " << std::setprecision(2) << Scale << L" 倍" << std::setprecision(1);
            }
        }
    }
    Detail << L"\r\n帧率上限   所选 " << Requested.Fps << L" / 串流 " << Info.TargetFps << L" fps"
           << L"\r\n采集帧率   ";
    if (Info.Capture.Frames)
    {
        Detail << Info.Capture.Fps << L" fps";
    }
    else
    {
        Detail << L"—";
    }
    Detail << L"\r\n发送 / 接收帧率   " << Info.SendFps << L" / " << Info.ReceiveFps << L" fps"
           << L"\r\n接收 RTP   " << Info.BitrateKbps / 1000.0 << L" Mbps" << L"\r\n视频缓冲目标   "
           << Info.MediaBufferMs << L" ms" << L"\r\n呈现队列丢帧   " << Info.Video.Dropped
           << L"\r\n\r\n显示与编解码\r\n显示源   " << Info.SourceWidth << L" × " << Info.SourceHeight;
    if (Info.SourceRefresh)
    {
        Detail << L" · " << Info.SourceRefresh << L" Hz";
    }
    Detail << L"\r\n编码   " << win::Wide(Info.Encoder) << L"\r\n解码与呈现   "
           << win::Wide(Info.Video.Backend) << L"\r\n色彩   "
           << (Info.Color == lr::VideoColor::Hdr10 ? L"HDR10"
                      : Info.ToneMapped            ? L"SDR 色调映射"
                                                   : L"SDR")
           << L"\r\n所选码率目标   " << Requested.Kbps / 1000.0 << L" Mbps" << L"\r\n当前编码目标   "
           << Info.TargetKbps / 1000.0 << L" Mbps";
    if (Info.EncoderLimitKbps)
    {
        Detail << L"\r\n本次编码上限   " << Info.EncoderLimitKbps / 1000.0 << L" Mbps";
    }
    Detail << L"\r\n用户网络上限   ";
    if (Requested.NetworkKbps)
    {
        Detail << Requested.NetworkKbps / 1000.0 << L" Mbps";
    }
    else
    {
        Detail << L"不限速";
    }
    Detail << L"\r\n\r\n连接\r\n设备   " << win::Wide(Info.Peer) << L" · " << win::PhaseText(Info.Phase)
           << L"\r\n信令   " << win::SignalingText(Info) << L"\r\n媒体   " << win::RouteText(Info.Route)
           << L"\r\n媒体 RTT   ";
    if (Info.Video.MediaRttMs >= 0)
    {
        Detail << Info.Video.MediaRttMs << L" ms";
    }
    else
    {
        Detail << L"—";
    }
    if (Info.FirstVideoMs)
    {
        Detail << L"\r\n首帧送显入口   " << *Info.FirstVideoMs << L" ms";
    }
    if (!Info.AutomaticAdjustment.empty())
    {
        Detail << L"\r\n\r\n自动画质\r\n" << win::Wide(Info.AutomaticAdjustment);
    }
    if (const auto Notice = workspace::RemoteInputNotice(Info); !Notice.empty())
    {
        Detail << L"\r\n" << Notice;
    }
    if (Info.ManagedReceiverInput)
    {
        Detail << L"\r\n被控接收进程   "
               << (*Info.ManagedReceiverInput ? L"安装版接收服务" : L"普通客户端");
    }
    if (Info.File.Kbps)
    {
        Detail << L"\r\n文件速率   " << Info.File.Kbps / 1000.0 << L" Mbps";
    }
    if (!Info.MappingStatus.empty())
    {
        Detail << L"\r\n端口映射   " << win::Wide(Info.MappingStatus);
    }
    if (Info.FastInputActive && Info.InputRttMs >= 0)
    {
        Detail << L"\r\n输入快通道  " << std::fixed << std::setprecision(2) << Info.InputRttMs
               << L" ms (UDP直连)";
    }
    if (Info.VoiceUplinkActive)
    {
        Detail << L"\r\n双向语音   麦克风上行中";
        if (!Info.VoiceOutputDevice.empty())
        {
            Detail << L" → " << win::Wide(Info.VoiceOutputDevice);
        }
    }
    if (!Info.QualityFallback.empty())
    {
        Detail << L"\r\n\r\n画质调整\r\n" << win::StatusText(Info.QualityFallback);
    }
    return Detail.str();
}
