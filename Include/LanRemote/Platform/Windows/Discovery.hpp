#pragma once

#include <LanRemote/Platform/Windows/System.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace lr::windows
{

    /** @brief 用于局域网离线同账号发现的 16 字节单向账号标签。 */
    using AccountTagDigest = std::array<std::uint8_t, 16>;

    /** @brief 局域网离线 UDP 发现广播与组播端口。 */
    inline constexpr std::uint16_t DiscoveryPort = 45863;

    struct DiscoveredDevice
    {
        std::string Name;
        std::string System;
        Address Address;
        std::optional<Digest> Fingerprint;
        /** @brief 可选的同账号单向标签，供离线局域网自动匹配同账号设备。 */
        std::optional<AccountTagDigest> AccountTag;
        /** @brief 主机是否显式开启了「信任当前局域网免批准直连」。 */
        bool TrustedLanDirect = false;
        /** @brief 设备是否显式开启了「局域网共享」（允许同网段发现并在连接时由被控端弹窗核验 IP）。 */
        bool LanShare = false;
        /** @brief 手机被控端是否已就绪真息屏引擎（由 UDP 发现报文 phone_ready=1 实时通告）。 */
        bool PhoneReady = false;
        /** @brief Android 设备的可选商品名，Name 仍保留可用于 USB 匹配的原始型号。 */
        std::string MarketName{};
    };

    class DiscoveryService
    {
    public:
        explicit DiscoveryService(std::function<void()> Changed = {});
        ~DiscoveryService();
        void Browse(const std::vector<Interface>& Networks);
        void Advertise(const std::optional<Interface>& Network, std::string_view Name,
            std::optional<Digest> Fingerprint = {},
            std::optional<AccountTagDigest> AccountTag = {},
            bool TrustedLanDirect = false);
        [[nodiscard]] std::vector<DiscoveredDevice> Devices() const;
        [[nodiscard]] std::string Status() const;

    private:
        struct State;
        std::unique_ptr<State> Implementation;
    };

} // namespace lr::windows
