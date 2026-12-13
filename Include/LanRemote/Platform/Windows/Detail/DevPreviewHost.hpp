#pragma once

/** @file
 * @brief 受限开发服务预览租约（仅允许本机回环端口、带明确 TTL 与即时撤销）。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lr::windows
{
    /** @brief 单条已批准的开发预览租约记录。 */
    struct DevPreviewLease
    {
        std::string LeaseId;
        std::string PeerId;
        std::string ProjectLabel;
        std::uint16_t LocalPort = 0;
        std::chrono::steady_clock::time_point ExpiresAt{};
        bool Revoked = false;
    };

    /** @brief 管理主机侧受限开发预览端口租约，严禁暴露非回环地址或全局内网代理。 */
    class DevPreviewHost
    {
    public:
        static constexpr auto DefaultTtl = std::chrono::minutes(15);
        static constexpr auto MaxTtl = std::chrono::minutes(60);

        /** @brief 校验目标主机和端口是否属于允许的回环范围。 */
        [[nodiscard]] static auto ValidLoopbackTarget(std::string_view Host, std::uint16_t Port) -> bool;

        /** @brief 为已授权设备签发单端口回环预览租约。 */
        [[nodiscard]] auto OpenLease(std::string PeerId, std::string ProjectLabel, std::uint16_t LocalPort,
            std::chrono::seconds Ttl, std::chrono::steady_clock::time_point Now) -> std::optional<DevPreviewLease>;

        /** @brief 检查租约是否有效且未过期。 */
        [[nodiscard]] auto IsActive(std::string_view LeaseId, std::string_view PeerId,
            std::chrono::steady_clock::time_point Now) const -> bool;

        /** @brief 按租约标识即时撤销。 */
        auto RevokeLease(std::string_view LeaseId) -> bool;
        /** @brief 按设备撤销全部预览租约。 */
        auto RevokePeer(std::string_view PeerId) -> std::size_t;
        /** @brief 清理所有已过期租约。 */
        auto PruneExpired(std::chrono::steady_clock::time_point Now) -> std::size_t;
        /** @brief 返回当前活跃租约列表。 */
        [[nodiscard]] auto ActiveLeases(std::chrono::steady_clock::time_point Now) const
            -> std::vector<DevPreviewLease>;

    private:
        std::map<std::string, DevPreviewLease> Leases_;
        std::uint64_t NextId_ = 0;
    };

    /** @brief 编码回环预览响应摘要（租约 ID + 端口 + 剩余秒数）。 */
    [[nodiscard]] auto EncodeDevPreviewReply(const DevPreviewLease& Lease,
        std::chrono::steady_clock::time_point Now) -> Bytes;
}
