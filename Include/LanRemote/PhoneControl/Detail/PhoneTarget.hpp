#pragma once

/** @file
 * @brief 手机列表的纯数据匹配，不访问设备。
 */
#include <algorithm>
#include <cctype>
#include <span>
#include <string>
#include <string_view>

namespace lr::phone::detail
{
    struct UsbPhoneCandidate
    {
        std::string Serial;
        std::string Model;
        std::string Brand;
        std::string WlanIp;
    };

    [[nodiscard]] constexpr auto TrimField(std::string_view Text) -> std::string_view
    {
        constexpr std::string_view Space = " \t\r\n";
        const auto Begin = Text.find_first_not_of(Space);
        if (Begin == Text.npos)
            return {};
        return Text.substr(Begin, Text.find_last_not_of(Space) - Begin + 1);
    }

    /** @brief 优先匹配地址，其次按列表顺序匹配型号或序列号。返回值借用候选列表。 */
    [[nodiscard]] inline auto SelectTargetCandidate(std::span<const UsbPhoneCandidate> Candidates,
        std::string_view TargetAddress, std::string_view TargetName) -> const UsbPhoneCandidate*
    {
        if (Candidates.empty())
            return nullptr;
        const auto Address = TrimField(TargetAddress);
        if (!Address.empty())
        {
            const auto Match = std::ranges::find(Candidates, Address, &UsbPhoneCandidate::WlanIp);
            if (Match != Candidates.end())
                return &*Match;
        }
        const auto Name = TrimField(TargetName);
        if (Address.empty() && (Name.empty() || Candidates.size() == 1))
            return &Candidates.front();
        if (Name.empty())
            return nullptr;
        const auto Includes = [Name](std::string_view Value)
        {
            return !Value.empty() &&
                std::search(Name.begin(), Name.end(), Value.begin(), Value.end(),
                    [](unsigned char A, unsigned char B)
                    { return std::tolower(A) == std::tolower(B); }) != Name.end();
        };
        for (const auto& Item : Candidates)
        {
            if (Includes(Item.Model) || Includes(Item.Serial))
                return &Item;
        }
        return nullptr;
    }
} // namespace lr::phone::detail
