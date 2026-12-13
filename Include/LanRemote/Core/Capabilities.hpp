#pragma once

/** @file
 * @brief 声明跨版本能力协商掩码与功能降级说明（覆盖 C04、C08）。
 */

#include <cstdint>
#include <string_view>

namespace lr
{

    /** @brief 端到端会话能力位，新增能力按位追加以保证跨版本向后兼容。 */
    enum class CapabilityFlag : std::uint64_t
    {
        None = 0,
        DesktopControl = 1ull << 0,
        ViewOnly = 1ull << 1,
        Files = 1ull << 2,
        FileResume = 1ull << 3,
        Terminal = 1ull << 4,
        TerminalSpectator = 1ull << 5,
        RichClipboard = 1ull << 6,
        MultiDisplay = 1ull << 7,
        VirtualDisplay = 1ull << 8,
        PrivacyScreen = 1ull << 9,
        WakeOnLan = 1ull << 10,
        Gamepad = 1ull << 11,
        GameLibrary = 1ull << 12,
        PreviewWall = 1ull << 13,
        DevPreview = 1ull << 14,
        AudioUplink = 1ull << 15,
        TeamJobs = 1ull << 16,
        SyncBroadcast = 1ull << 17
    };

    /** @brief 按位合并能力标志。 */
    [[nodiscard]] constexpr auto operator|(CapabilityFlag Left, CapabilityFlag Right) noexcept
        -> CapabilityFlag
    {
        return static_cast<CapabilityFlag>(
            static_cast<std::uint64_t>(Left) | static_cast<std::uint64_t>(Right));
    }

    /** @brief 按位取能力交集。 */
    [[nodiscard]] constexpr auto operator&(CapabilityFlag Left, CapabilityFlag Right) noexcept
        -> CapabilityFlag
    {
        return static_cast<CapabilityFlag>(
            static_cast<std::uint64_t>(Left) & static_cast<std::uint64_t>(Right));
    }

    /** @brief 判定能力集合是否包含目标能力。 */
    [[nodiscard]] constexpr auto HasCapability(CapabilityFlag Set, CapabilityFlag Target) noexcept
        -> bool
    {
        return (static_cast<std::uint64_t>(Set) & static_cast<std::uint64_t>(Target)) ==
            static_cast<std::uint64_t>(Target);
    }

    /** @brief 返回双方协商后实际启用的共同能力集。 */
    [[nodiscard]] constexpr auto NegotiateCapabilities(CapabilityFlag Local, CapabilityFlag Remote) noexcept
        -> CapabilityFlag
    {
        return Local & Remote;
    }

    /** @brief 返回对端缺少某能力时的用户可读降级提示。 */
    [[nodiscard]] constexpr auto MissingCapabilityHint(CapabilityFlag Target) noexcept
        -> std::string_view
    {
        switch (Target)
        {
        case CapabilityFlag::Terminal:
            return "对端主机版本暂不支持交互终端，仍可进入已授权桌面。";
        case CapabilityFlag::FileResume:
            return "对端主机暂不支持断点续传，已降级为整文件传输。";
        case CapabilityFlag::PrivacyScreen:
            return "对端主机未启用隐私屏，请升级至 0.6.50+ 并使用安装版服务。";
        case CapabilityFlag::Gamepad:
            return "对端主机未启用虚拟手柄驱动，手柄输入不可用。";
        case CapabilityFlag::PreviewWall:
            return "对端主机暂不支持屏幕墙低带宽预览。";
        case CapabilityFlag::DevPreview:
            return "对端主机暂不支持限时开发服务预览。";
        case CapabilityFlag::TeamJobs:
            return "对端主机未接入团队维护作业授权。";
        default:
            return "对端版本暂不支持该扩展能力，请升级两端后重试。";
        }
    }

} // namespace lr
