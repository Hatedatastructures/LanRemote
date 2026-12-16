#pragma once

/** @file
 * @brief 从同一份接收端、账户和附近设备快照生成有序的工作区设备列表。
 */
#include <LanRemote/Platform/Windows/DevicePreferences.hpp>
#include <LanRemote/Platform/Windows/Discovery.hpp>
#include <LanRemote/Platform/Windows/Runtime.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace lr::windows::runtime
{
    struct DeviceRow
    {
        std::string Id;
        std::string Name;
        std::string System;
        lr::Address Address;
        bool Trusted = false;
        bool Nearby = false;
        bool Hub = false;
        bool Pinned = false;
        bool Direct = false;
        std::int64_t LastConnected = 0;
        bool Account = false;
        bool AccountOnline = false;
        bool TrustedLanDirect = false;
        bool PhoneHost = false;
        bool LanShare = false;
        bool PhoneReady = false;
        std::string PhoneModel;
        bool HasAlias = false;
    };

    /** @brief 同指纹保留本地条目，仅更新直连授权。新设备按接收服务顺序追加。 */
    auto MergeReceiverPeers(std::vector<Peer>& Local, std::span<const Peer> Receiver) -> void;

    /** @brief 只用于列表展示。连接命令仍以当前信任记录和发现结果单独核验。 */
    [[nodiscard]] auto DeviceRows(const DesktopState& State, const Digest& Self,
        std::span<const DiscoveredDevice> Discovered, std::span<const Interface> Networks,
        const DevicePreferences& Preferences) -> std::vector<DeviceRow>;
} // namespace lr::windows::runtime
