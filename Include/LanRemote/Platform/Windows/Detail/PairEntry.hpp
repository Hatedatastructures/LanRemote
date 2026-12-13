#pragma once

#include <LanRemote/Core/Protocol.hpp>
#include <LanRemote/Platform/Windows/Network.hpp>

namespace lr::windows
{

    struct PairEntry
    {
        std::optional<PairCode> Code;
        std::string Feedback;
    };

    inline constexpr int MaxPairEntryLength = 320;

    inline PairEntry CheckPairEntry(std::string_view Text, const Digest& LocalIdentity,
        std::optional<IPv4> Expected, const InternetSettings& Internet)
    {
        const auto First = Text.find_first_not_of(" \t\r\n");
        if (First == Text.npos)
            return {{}, "请粘贴对方刚生成的完整添加码。"};
        Text = Text.substr(First, Text.find_last_not_of(" \t\r\n") - First + 1);
        if (Text.size() > MaxPairEntryLength)
            return {{}, "添加码过长。请只复制对方生成的添加码。"};
        const auto Code = PairCode::Parse(Text);
        if (!Code || (!Code->HubCertificate && Code->Address.Port != PairingPort))
            return {{}, "需要完整的 LR1 或 LR2 添加码。请回到对方电脑重新复制。"};
        if (Code->Fingerprint == LocalIdentity)
            return {{}, "这是这台电脑的添加码。请在另一台电脑上输入，或向对方索取添加码。"};
        if (Code->HubCertificate)
        {
            if (Expected)
                return {{}, "这是自建服务添加码。请从首页点「添加设备」，或向所选设备索取局域网码。"};
            if (!Internet.Enabled || !Internet.UseHub)
                return {{}, "请在「网络」开启公网连接并选择「自建服务」，再输入此码。"};
            if (Code->Address.Ip != Internet.HubAddress || Code->Address.Port != Internet.HubPort ||
                Code->HubCertificate != Internet.HubCertificate)
                return {{}, "此码的服务地址、端口或证书与本机设置不同。请向管理员核对后重试。"};
            return {Code,
                "经自建服务 " + Code->Address.Ip.Str() + ":" + std::to_string(Code->Address.Port) +
                    " 配对。发送后请对方核对设备并确认。"};
        }
        if (Expected && *Expected != Code->Address.Ip)
        {
            return {{},
                "此码指向 " + Code->Address.Ip.Str() + "。请使用所选设备 " + Expected->Str() +
                    " 的局域网添加码。"};
        }
        if (!Code->Address.Ip.IsLocalRange())
        {
            if (!Code->Address.Ip.IsPublicUnicast())
                return {{}, "添加码中的 IPv4 地址无法用于连接。请对方重新生成。"};
            if (!Internet.Enabled || Internet.UseHub)
                return {{},
                    "这是直达 IPv4 公网码。请选择「直达 IPv4 / TURN」，或向对方索取当前模式的添加码。"};
        }
        return {Code, "目标 " + Code->Address.Ip.Str() + "。发送后会验证证书，并请对方确认。"};
    }

} // namespace lr::windows
