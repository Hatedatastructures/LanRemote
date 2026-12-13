#pragma once

/** @file
 * @brief 安装版接收的网卡选择和旧 IPv4 设置兼容。
 */

#include <LanRemote/Platform/Windows/System.hpp>

#include <span>

namespace lr::windows
{
    /** @brief 网卡稳定标识和优先选用的 IPv4。旧设置只有 IPv4。 */
    struct ReceiverInterfacePreference
    {
        std::string Adapter;
        IPv4 Address;

        [[nodiscard]] auto Encode() const -> std::string
        {
            return "LRINTERFACE1 " + Adapter + ' ' + Address.Str();
        }

        [[nodiscard]] static auto Decode(std::string_view Text) -> std::optional<ReceiverInterfacePreference>
        {
            constexpr std::string_view Version = "LRINTERFACE1 ";
            if (Text.empty())
            {
                return std::nullopt;
            }
            std::string Adapter;
            if (Text.starts_with(Version))
            {
                Text.remove_prefix(Version.size());
                const auto Delimiter = Text.find(' ');
                if (Delimiter != 38 || Text.front() != '{' || Text[Delimiter - 1] != '}')
                {
                    throw ProtocolError("invalid saved receiver interface");
                }
                Adapter = Text.substr(0, Delimiter);
                Text.remove_prefix(Delimiter + 1);
            }
            const auto Address = IPv4::Parse(Text);
            if (!Address)
            {
                throw ProtocolError("invalid saved receiver interface");
            }
            return ReceiverInterfacePreference{std::move(Adapter), *Address};
        }

        /** @brief 在保存的网卡上优先沿用原地址，其次使用该网卡的当前地址。 */
        template <class AdapterId>
        [[nodiscard]] auto Find(std::span<const Interface> Networks, AdapterId Identify) const -> const Interface*
        {
            const Interface* Fallback = nullptr;
            for (const auto& Network : Networks)
            {
                if (!Adapter.empty() && Identify(Network.Index) != Adapter)
                {
                    continue;
                }
                if (Network.Address == Address)
                {
                    return &Network;
                }
                if (!Adapter.empty() && !Fallback)
                {
                    Fallback = &Network;
                }
            }
            return Fallback;
        }
    };
} // namespace lr::windows
