#include "BridgeState.hpp"

#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include "WorkspaceText.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <sstream>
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
    win::runtime::MergeReceiverPeers(Current.Peers, Reception.Peers);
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
    auto Rows = win::runtime::DeviceRows(Current, Service_->Fingerprint(), Discovery_->Devices(),
        Networks_, Preferences_);
    workspace::List Result;
    Result.reserve(Rows.size());
    for (auto& Row : Rows)
    {
        Result.emplace_back(workspace::EncodeDevice(std::move(Row)));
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
    Value Approval =
        Current.Confirmation ? workspace::EncodeConfirmation(*Current.Confirmation) : Value{};
    const auto Phase = Session.Phase;
    const auto Monitor = MonitorFromWindow(
        Viewer_ && Viewer_->VideoHandle() ? static_cast<HWND>(Viewer_->VideoHandle()) : Window_,
        MONITOR_DEFAULTTONEAREST);
    MONITORINFO Display{};
    Display.cbSize = sizeof(Display);
    GetMonitorInfoW(Monitor, &Display);
    const auto LocalFingerprint = Service_->Fingerprint();
    return workspace::EncodeMap({
        {"machine", Machine_},
        {"devices", Devices(Current)},
        {"interfaces", std::move(Interfaces)},
        {"interface", Selected},
        {"accepting", Current.Accepting},
        {"receiverStateAvailable", !MachineAgent_ || Managed_.has_value()},
        {"canManageReceiver", !MachineAgent_ || (Managed_ && Managed_->CanManage)},
        {"installedReception", InstalledReception_ && !MachineAgent_},
        {"installedReceiverAvailable", HasInstalledReceiver_ && !MachineAgent_},
        {"supportsUnattendedAccess", Receiver_ || (Managed_ && Managed_->CanManage)},
        {"unattendedAccessEnabled", Current.UnattendedAccessEnabled},
        {"trustedLanDirectEnabled", Current.TrustedLanDirectEnabled},
        {"accessPasswordEnabled", Current.AccessPasswordEnabled},
        {"accessLocked", Current.AccessLocked},
        {"supportsSecureDesktop", Managed_ && Managed_->CanManage},
        {"secureDesktopEnabled", Current.SecureDesktopEnabled},
        {"lanPairingRestricted", LanPairingRestricted(Current)},
        // 安装版代理的 PAIR LAN 使用固定的短期码，便携版可指定有效期。
        {"canChooseLanCodeDuration", !MachineAgent_},
        {"autoApprovesPairing", !Receiver_ && !InstalledReception_},
        {"pairingCode", std::move(Code)},
        {"pairingCodePending", Current.PublishingShortPairingCode},
        {"pairingSeconds", Seconds},
        {"pairingPermanent", Current.PairingPermanent},
        {"pairingReusable", Current.PairingReusable},
        {"approval", std::move(Approval)},
        {"terminals", workspace::EncodeTerminals(Current.Terminals)},
        {"active", Session.Phase != lr::Phase::Disconnected},
        {"hosting", Session.Hosting},
        {"filesOnly", Session.Tool == win::SessionTool::Files},
        {"viewOnly", Session.Tool == win::SessionTool::View},
        {"session", win::Utf8(win::PhaseText(Session.Phase)) + " · " + Session.Peer},
        {"phase", workspace::PhaseName(Phase)},
        {"generation", static_cast<std::int64_t>(Session.Generation)},
        {"adding", Current.Adding},
        {"pairedDevice", Current.PairedDevice},
        {"errorCode", Current.StatusCode},
        {"clipboardSupported", Session.ClipboardSupported},
        {"clipSupported", Session.ClipboardSupported},
        {"clipAllowed", Session.ClipboardAllowed},
        {"inputBlocked", Session.InputBlocked},
        {"fileEnabled", Session.File.Available},
        {"file", workspace::EncodeFile(Session.File)},
        {"hostAudio", HostAudio_},
        {"virtualDisplay", VirtualAllowed_},
        {"screenModes", ScreenModesAllowed_ && ScreenScalingAllowed_},
        {"virtualAvailable", VirtualStatus_ == lr::DisplayStatus::Available},
        {"virtualStatus", static_cast<int>(VirtualStatus_)},
        {"virtualInstallerAvailable", VirtualInstallerAvailable_},
        {"sessionPreferences", workspace::EncodeSessionPreferences(SessionUi_)},
        {"quality", workspace::EncodeQuality(DefaultQuality_, DefaultPolicy_)},
        {"sessionQuality", workspace::EncodeQuality(Session.ConfiguredVideo, Session.ConfiguredPolicy)},
        {"localQualityPath", Session.LocalQualityPath},
        {"wirelessDisplay", Session.Hosting && Session.WirelessDisplay},
        {"clipboardItem",
            ClipboardPreviewGeneration_ == Session.Generation ? ClipboardPreview_ : std::string{}},
        {"automaticAdjustment", Session.AutomaticAdjustment},
        {"account", workspace::EncodeAccount(Current.Account)},
        {"assistance", workspace::EncodeAssistance(Current.Assistance, LocalFingerprint)},
        {"sourceWidth", static_cast<int>(Session.SourceWidth)},
        {"sourceHeight", static_cast<int>(Session.SourceHeight)},
        {"viewerWidth", static_cast<int>(Display.rcMonitor.right - Display.rcMonitor.left)},
        {"viewerHeight", static_cast<int>(Display.rcMonitor.bottom - Display.rcMonitor.top)},
        {"openPanel", OpenPanel_},
        {"openPanelRevision", PanelRevision_},
        {"status", Current.Status.empty() ? LocalStatus_ : win::Utf8(win::StatusText(Current.Status))},
        {"network", workspace::EncodeNetwork(Internet_)},
        {"hub", workspace::EncodeHub(Internet_, Current.HubOnline, Current.HubStatus, LocalFingerprint)},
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
    return workspace::EncodeMap({
        {"machine", Info.Peer},
        {"devices", List{}},
        {"interfaces", List{}},
        {"interface", ""},
        {"accepting", false},
        {"pairingCode", ""},
        {"pairingSeconds", 0},
        {"active", Info.Phase != lr::Phase::Disconnected},
        {"hosting", Info.Hosting},
        {"session", Info.Peer},
        {"status", ""},
        {"hub", Map{}},
        {"phase", workspace::PhaseName(Info.Phase)},
        {"generation", static_cast<std::int64_t>(Info.Generation)},
        {"sessionQuality", workspace::EncodeQuality(Info.ConfiguredVideo, Info.ConfiguredPolicy)},
        {"localQualityPath", Info.LocalQualityPath},
        {"sourceWidth", static_cast<int>(Info.SourceWidth)},
        {"sourceHeight", static_cast<int>(Info.SourceHeight)},
        {"sourceRefresh", static_cast<int>(Info.SourceRefresh)},
        {"sourceHdr", Info.SourceRefresh ? Value(Info.SourceHdr) : Value()},
        {"viewerHdr", LocalDisplay.Hdr},
        {"hostAv1", Info.HostAv1 ? Value(*Info.HostAv1) : Value()},
        {"qualityCodecs", std::move(Codecs)},
        {"videoTransition", Info.VideoTransition},
        {"displayModes", workspace::EncodeDisplays(Info.Displays)},
        {"activeDisplay", static_cast<int>(Info.Display)},
        {"managedDisplays", Info.ManagedDisplays},
        {"displayPending", Info.DisplayCommandPending},
        {"displayStatus",
            Info.DisplayDevices ? Value(static_cast<int>(Info.DisplayDevices->Status)) : Value()},
        {"ownedDisplay", Info.DisplayDevices ? static_cast<int>(Info.DisplayDevices->OwnedId) : 0},
        {"extensionAttempts", workspace::EncodeExtensionAttempts(Info.ExtensionAttempts)},
        {"panelCloseF9", SessionUi_.CloseWithF9},
        {"viewerWidth", static_cast<int>(Monitor.rcMonitor.right - Monitor.rcMonitor.left)},
        {"viewerHeight", static_cast<int>(Monitor.rcMonitor.bottom - Monitor.rcMonitor.top)},
        {"qualityFallback", Info.QualityFallback},
        {"automaticAdjustment", Info.AutomaticAdjustment},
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
