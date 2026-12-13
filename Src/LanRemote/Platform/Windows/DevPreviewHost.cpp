#include "DevPreviewHost.hpp"

#include <algorithm>

namespace lr::windows
{
    auto DevPreviewHost::ValidLoopbackTarget(std::string_view Host, std::uint16_t Port) -> bool
    {
        if (Port < 1024)
            return false;
        return Host.empty() || Host == "127.0.0.1" || Host == "localhost" || Host == "::1";
    }

    auto DevPreviewHost::OpenLease(std::string PeerId, std::string ProjectLabel, std::uint16_t LocalPort,
        std::chrono::seconds Ttl, std::chrono::steady_clock::time_point Now) -> std::optional<DevPreviewLease>
    {
        PruneExpired(Now);
        if (PeerId.empty() || !ValidLoopbackTarget("127.0.0.1", LocalPort))
            return std::nullopt;
        if (Ttl.count() <= 0)
            Ttl = std::chrono::duration_cast<std::chrono::seconds>(DefaultTtl);
        if (Ttl > std::chrono::duration_cast<std::chrono::seconds>(MaxTtl))
            Ttl = std::chrono::duration_cast<std::chrono::seconds>(MaxTtl);

        // 限制全局与单对端活跃租约数量并截断标签长度，防止长连接或异常请求无限占内存。
        constexpr std::size_t MaxTotalLeases = 32;
        constexpr std::size_t MaxPerPeerLeases = 8;
        constexpr std::size_t MaxLabelBytes = 128;
        if (ProjectLabel.size() > MaxLabelBytes)
            ProjectLabel.resize(MaxLabelBytes);
        std::size_t PeerCount = 0;
        for (const auto& [Key, Existing] : Leases_)
        {
            if (Existing.PeerId == PeerId)
                ++PeerCount;
        }
        if (Leases_.size() >= MaxTotalLeases || PeerCount >= MaxPerPeerLeases)
            return std::nullopt;

        DevPreviewLease Lease;
        Lease.LeaseId = "preview-" + std::to_string(++NextId_);
        Lease.PeerId = std::move(PeerId);
        Lease.ProjectLabel = ProjectLabel.empty() ? "localhost:" + std::to_string(LocalPort) : std::move(ProjectLabel);
        Lease.LocalPort = LocalPort;
        Lease.ExpiresAt = Now + Ttl;
        Lease.Revoked = false;
        Leases_.insert_or_assign(Lease.LeaseId, Lease);
        return Lease;
    }

    auto DevPreviewHost::IsActive(std::string_view LeaseId, std::string_view PeerId,
        std::chrono::steady_clock::time_point Now) const -> bool
    {
        const auto Found = Leases_.find(std::string(LeaseId));
        if (Found == Leases_.end())
            return false;
        const auto& Lease = Found->second;
        return !Lease.Revoked && Lease.PeerId == PeerId && Now < Lease.ExpiresAt;
    }

    auto DevPreviewHost::RevokeLease(std::string_view LeaseId) -> bool
    {
        const auto Found = Leases_.find(std::string(LeaseId));
        if (Found == Leases_.end())
            return false;
        Found->second.Revoked = true;
        Leases_.erase(Found);
        return true;
    }

    auto DevPreviewHost::RevokePeer(std::string_view PeerId) -> std::size_t
    {
        std::size_t Removed = 0;
        for (auto It = Leases_.begin(); It != Leases_.end();)
        {
            if (It->second.PeerId == PeerId)
            {
                It = Leases_.erase(It);
                ++Removed;
            }
            else
            {
                ++It;
            }
        }
        return Removed;
    }

    auto DevPreviewHost::PruneExpired(std::chrono::steady_clock::time_point Now) -> std::size_t
    {
        std::size_t Removed = 0;
        for (auto It = Leases_.begin(); It != Leases_.end();)
        {
            if (It->second.Revoked || Now >= It->second.ExpiresAt)
            {
                It = Leases_.erase(It);
                ++Removed;
            }
            else
            {
                ++It;
            }
        }
        return Removed;
    }

    auto DevPreviewHost::ActiveLeases(std::chrono::steady_clock::time_point Now) const -> std::vector<DevPreviewLease>
    {
        std::vector<DevPreviewLease> Out;
        for (const auto& [Id, Lease] : Leases_)
        {
            if (!Lease.Revoked && Now < Lease.ExpiresAt)
                Out.push_back(Lease);
        }
        return Out;
    }

    auto EncodeDevPreviewReply(const DevPreviewLease& Lease, std::chrono::steady_clock::time_point Now) -> Bytes
    {
        const auto Remaining = Now < Lease.ExpiresAt
            ? static_cast<std::uint32_t>(
                std::chrono::duration_cast<std::chrono::seconds>(Lease.ExpiresAt - Now).count())
            : 0u;
        const std::string Line = Lease.LeaseId + "\t" + std::to_string(Lease.LocalPort) + "\t" +
            std::to_string(Remaining) + "\t" + Lease.ProjectLabel;
        return Bytes(Line.begin(), Line.end());
    }
}
