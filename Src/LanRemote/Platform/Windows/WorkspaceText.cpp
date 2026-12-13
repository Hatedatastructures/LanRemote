#include "WorkspaceText.hpp"

namespace lr::windows
{

    std::wstring PhaseText(lr::Phase Phase)
    {
        switch (Phase)
        {
        case lr::Phase::Authenticating:
            return L"正在验证设备";
        case lr::Phase::Confirmation:
            return L"等待确认";
        case lr::Phase::Negotiating:
            return L"正在协商视频和键鼠";
        case lr::Phase::Streaming:
            return L"正在远控";
        case lr::Phase::Reconnecting:
            return L"正在重连";
        default:
            return L"已断开";
        }
    }

    const wchar_t* RouteText(lr::MediaRoute Route)
    {
        switch (Route)
        {
        case lr::MediaRoute::Internet:
            return L"公网直连 · WebRTC UDP";
        case lr::MediaRoute::TurnUdp:
            return L"自建中继 · TURN UDP";
        case lr::MediaRoute::TurnTls:
            return L"自建中继 · TURN TLS";
        default:
            return L"局域网直连";
        }
    }

    const wchar_t* SignalingText(const SessionInfo& Session)
    {
        if (Session.Proxied)
            return L"经代理连接自建服务";
        return Session.SignalingViaHub ? L"自建服务" : L"设备直连";
    }

    bool CanPairPublicly(const InternetSettings& Settings, const DesktopState& State)
    {
        return Settings.Enabled && State.Accepting && !State.Confirmation && !State.Pairing &&
            (Settings.UseHub ? State.HubOnline : Settings.Address.Value != 0);
    }

    std::wstring StatusText(std::string_view Message)
    {
        if (Message == "CryptUnprotectData failed")
            return L"Windows 无法解密当前账户的 LanRemote 本地数据。";
        if (Message == "relay pairing code or request rejected")
            return L"数字添加码无效、已过期或尝试次数受限。请核对中继，或请对方重新生成。";
        if (Message == "account credentials or invitation rejected")
            return L"账号、密码或邀请码验证失败。请核对后重试。";
        if (Message == "assistance key or request rejected")
            return L"协助密钥已过期、已使用或请求被拒绝。请对方检查协助状态。";
        if (Message == "proxy mode requires a self-hosted pairing code")
            return L"当前使用代理。请使用对方通过同一自建服务生成的公网添加码。";
        if (Message.starts_with("invalid proxy settings") || Message.starts_with("proxy route requires"))
            return L"代理配置有误。请检查协议、地址、端口和认证信息。";
        if (Message.starts_with("proxy authentication failed"))
            return L"代理身份验证失败。请检查代理用户名和密码。";
        if (Message.starts_with("proxy declined tunnel"))
            return L"代理拒绝连接此自建服务，请检查代理的连接规则。";
        if (Message.find("proxy") != Message.npos)
            return L"无法通过已配置的代理连接。请检查地址、端口和代理可用性。";
        if (Message == "paired")
            return L"设备已配对。现在可以在设备行点「连接」。";
        if (Message == "pairing cancelled")
            return L"已取消配对请求。";
        if (Message == "enable receiving first")
            return L"先开启接收远控，再生成添加码。";
        constexpr std::string_view NamedConfirmation = "waiting for local confirmation: ";
        if (Message.starts_with(NamedConfirmation))
            return L"已核验「" + Wide(Message.substr(NamedConfirmation.size())) +
                L"」的设备证书。请在那台电脑上点「允许配对」。";
        if (Message.starts_with("waiting for local confirmation"))
            return L"已核验设备证书。请在对方电脑上点「允许配对」。";
        if (Message == "pairing code already used")
            return L"此码已经使用过。已配对设备可从列表连接，需要重新配对时请对方生成新码。";
        if (Message == "pairing code passed its advertised deadline")
            return L"此码已超过标明的有效时间。请对方重新生成添加码，并检查两台电脑的时钟。";
        if (Message == "WebRTC media link was interrupted")
            return L"画面连接暂时中断，正在恢复…";
        if (Message == "the input channel is recovering")
            return L"远端键鼠暂停，正在恢复…";
        if (Message == "WebRTC media link recovery timed out")
            return L"画面连接中断。";
        if (Message == "the input channel recovery timed out")
            return L"远端键鼠连接中断。";
        if (Message == "renewing media relay credentials")
            return L"正在续期中继并恢复画面…";
        if (Message == "the remote device ended the session")
            return L"被控端已结束本次会话。";
        if (Message == "the signaling connection was interrupted")
            return L"与被控端的控制连接中断。";
        if (Message == "media packets stopped while the sender was active")
            return L"对方仍在发送画面，接收端已连续数秒收不到视频。";
        if (Message.starts_with("local video presentation failed"))
            return L"主控电脑的 D3D11 画面输出失败。";
        if (Message.find("self-hosted") != Message.npos)
        {
            if (Message.find("device is offline") != Message.npos)
                return L"对方已从自建服务离线。请对方开启接收，待服务显示已注册后重试。";
            if (Message.find("TLS failed") != Message.npos)
                return L"未能验证中转服务身份。请联系服务提供者获取新的连接码。";
            if (Message.find("denied device admission") != Message.npos)
                return L"这台电脑未获准使用中转。请向服务提供者获取这台电脑专用的连接码。";
            if (Message.find("original") != Message.npos || Message.find("does not match") != Message.npos)
                return L"这台设备使用另一个中转服务。请重新连接原来的服务后重试。";
            if (Message.find("registration is offline") != Message.npos)
                return L"本机尚未注册到服务。请开启接收并查看服务状态。";
            if (Message.find("disabled") != Message.npos)
                return L"此连接需要自建服务。请打开网络设置并启用原服务。";
            if (Message.find("busy") != Message.npos)
                return L"自建服务繁忙或配额已用尽，请稍后重试。";
            if (Message.find("credentials") != Message.npos)
                return L"自建服务未签发可用的 TURN 凭据。请管理员检查中继服务，再重试。";
            if (Message.find("negotiate") != Message.npos)
                return L"该端口未协商 LanRemote 协议。请核对服务端口和版本。";
        }
        if (Message.find("native 7680x4320 display") != Message.npos)
            return L"8K 需要被控电脑设为 7680×4320。可在设置中选择其他画质。";
        if (Message.find("capture display") != Message.npos)
            return L"所选的被控显示器已变更或断开。重新连接后可选择可用屏幕。";
        if (Message.find("AV1 hardware") != Message.npos)
            return L"对应分辨率的 AV1 硬件编解码不可用。可检查显卡驱动或选择 H.264。";
        if (Message.find("virtual display") != Message.npos)
            return L"被控端的虚拟屏不可用。请检查驱动、显示模式和虚拟屏权限。";
        if (Message.find("active HDR") != Message.npos)
            return L"被控屏幕未启用 HDR。可在 Windows 显示设置启用 HDR，或选择自动色彩。";
        if (Message.find("advanced protocol") != Message.npos)
            return L"这项连接设置需要两端使用支持高级画质的版本。";
        if (Message.find("TURN TLS certificate") != Message.npos)
            return L"中继证书无效或已更换。请向服务器管理员核对证书的 SHA-256 指纹。";
        if (Message.find("outside this local") != Message.npos ||
            Message.find("active LAN interface") != Message.npos)
            return L"该地址在当前局域网上不可达。请检查两端网卡和 IPv4，公网地址需要开启公网连接。";
        if (Message.find("Internet") != Message.npos || Message.find("TURN") != Message.npos)
            return L"公网连接未就绪。请检查双方的网络设置、被控机端口转发和中继配置。";
        if (Message.find("certificate") != Message.npos || Message.find("revoked trust") != Message.npos)
            return L"设备证书未通过验证，或对方已撤销信任。请先与对方核对设备，再使用新码配对。";
        if (Message.find("declined") != Message.npos)
            return L"对方拒绝了请求，或本机确认已超时。请与对方确认后再试。";
        if (Message.find("pairing code expired") != Message.npos)
            return L"添加码已过期或使用。请在被控机生成新码。";
        if (Message.find("locked") != Message.npos)
            return L"桌面已锁定或显示器发生变化。请解锁后重新开启接收远控。";
        if (Message.find("other device is busy") != Message.npos)
            return L"对方正在处理另一个会话。请稍后重试。";
        if (Message.find("another operation") != Message.npos)
            return L"已有配对请求或连接进行中。请等本次操作结束。";
        if (Message.find("desktop or its media backend") != Message.npos)
            return L"对方桌面暂不可用。请对方解锁电脑，再次连接。";
        if (Message.find("selected LAN interface") != Message.npos)
            return L"所选网卡已断开。刷新设备后，可重新选择本机接收网卡。";
        if (Message.find("timed out") != Message.npos || Message.find("refused") != Message.npos)
            return L"对方未在期限内响应。检查接收开关、地址、配对有效期和防火墙。";
        if (Message.find("media") != Message.npos || Message.find("encoder") != Message.npos)
            return L"视频链路未就绪。可尝试降低画质或选择软件兼容模式。详情 " + Wide(Message);
        return Wide(Message);
    }

} // namespace lr::windows
