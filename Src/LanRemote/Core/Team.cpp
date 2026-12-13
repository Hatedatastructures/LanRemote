#include <LanRemote/Core/Team.hpp>
#include <LanRemote/Core/Protocol.hpp>

#include <algorithm>
#include <set>

namespace lr
{
    namespace
    {
        constexpr std::size_t MaxAuditRecords = 1000;

        [[nodiscard]] auto RoleAllowsAction(TeamRole Role, TeamAction Action) noexcept
            -> bool
        {
            switch (Action)
            {
            case TeamAction::PreviewWall:
            case TeamAction::ViewOnly:
                return Role >= TeamRole::Viewer;
            case TeamAction::DesktopControl:
            case TeamAction::FileTransfer:
            case TeamAction::Terminal:
                return Role >= TeamRole::Operator;
            case TeamAction::BatchJob:
            case TeamAction::ManageTeam:
                return Role >= TeamRole::Admin;
            }
            return false;
        }
    } // namespace

    auto TeamDirectory::UpsertMember(TeamMember Member)
        -> void
    {
        if (Member.MemberId.empty())
        {
            throw ProtocolError("member id required");
        }
        const auto Found = std::ranges::find(Members_, Member.MemberId, &TeamMember::MemberId);
        if (Found != Members_.end())
        {
            *Found = std::move(Member);
        }
        else
        {
            Members_.push_back(std::move(Member));
        }
    }

    auto TeamDirectory::AssignDevice(TeamDeviceScope Scope)
        -> void
    {
        const auto Found = std::ranges::find(Devices_, Scope.DeviceId, &TeamDeviceScope::DeviceId);
        if (Found != Devices_.end())
        {
            *Found = std::move(Scope);
        }
        else
        {
            Devices_.push_back(std::move(Scope));
        }
    }

    auto TeamDirectory::Authorize(std::string_view MemberId, const Digest& DeviceId, TeamAction Action,
        std::int64_t NowEpochSec, std::string_view Detail)
        -> bool
    {
        const auto* Member = FindMember(MemberId);
        bool Allowed = false;
        if (Member && !Member->Revoked && RoleAllowsAction(Member->Role, Action))
        {
            if (Member->Role == TeamRole::Admin)
            {
                Allowed = true;
            }
            else
            {
                const auto Device = std::ranges::find(Devices_, DeviceId, &TeamDeviceScope::DeviceId);
                if (Device != Devices_.end() && !Device->GroupId.empty())
                {
                    Allowed = std::ranges::find(Member->Groups, Device->GroupId) != Member->Groups.end();
                }
            }
        }
        AppendAudit(MemberId, DeviceId, Action, Allowed, NowEpochSec, Detail);
        return Allowed;
    }

    auto TeamDirectory::RevokeMember(std::string_view MemberId, std::string_view ActorId,
        std::int64_t NowEpochSec)
        -> std::vector<Digest>
    {
        std::vector<Digest> Affected;
        const auto Found = std::ranges::find(Members_, MemberId, &TeamMember::MemberId);
        if (Found == Members_.end())
        {
            return Affected;
        }
        if (Found->Role == TeamRole::Admin)
        {
            for (const auto& Device : Devices_)
            {
                Affected.push_back(Device.DeviceId);
            }
        }
        else
        {
            Affected = DevicesInGroups(Found->Groups);
        }
        Found->Revoked = true;
        Found->Groups.clear();
        AppendAudit(ActorId, std::nullopt, TeamAction::ManageTeam, true, NowEpochSec,
            "revoked member: " + std::string(MemberId));
        return Affected;
    }

    auto TeamDirectory::RemoveMemberFromGroup(std::string_view MemberId, std::string_view GroupId,
        std::string_view ActorId, std::int64_t NowEpochSec)
        -> std::vector<Digest>
    {
        std::vector<Digest> Affected;
        const auto Found = std::ranges::find(Members_, MemberId, &TeamMember::MemberId);
        if (Found == Members_.end())
        {
            return Affected;
        }
        const auto Removed = std::erase(Found->Groups, std::string(GroupId));
        if (Removed > 0 && Found->Role != TeamRole::Admin)
        {
            Affected = DevicesInGroups({std::string(GroupId)});
        }
        AppendAudit(ActorId, std::nullopt, TeamAction::ManageTeam, true, NowEpochSec,
            "removed " + std::string(MemberId) + " from group " + std::string(GroupId));
        return Affected;
    }

    auto TeamDirectory::AuditForDevice(const Digest& DeviceId) const
        -> std::vector<AuditRecord>
    {
        std::vector<AuditRecord> Result;
        for (const auto& Item : Audit_)
        {
            if (Item.TargetDevice && *Item.TargetDevice == DeviceId)
            {
                Result.push_back(Item);
            }
        }
        return Result;
    }

    auto TeamDirectory::AppendAudit(std::string_view ActorId, std::optional<Digest> DeviceId,
        TeamAction Action, bool Allowed, std::int64_t NowEpochSec, std::string_view Detail)
        -> void
    {
        if (Audit_.size() >= MaxAuditRecords)
        {
            Audit_.erase(Audit_.begin());
        }
        Audit_.push_back({++NextAuditSeq_, NowEpochSec, std::string(ActorId), DeviceId, Action, Allowed,
            std::string(Detail)});
    }

    auto TeamDirectory::FindMember(std::string_view MemberId) const
        -> const TeamMember*
    {
        const auto Found = std::ranges::find(Members_, MemberId, &TeamMember::MemberId);
        return Found == Members_.end() ? nullptr : &*Found;
    }

    auto TeamDirectory::DevicesInGroups(const std::vector<std::string>& Groups) const
        -> std::vector<Digest>
    {
        std::vector<Digest> Result;
        for (const auto& Device : Devices_)
        {
            if (!Device.GroupId.empty() && std::ranges::find(Groups, Device.GroupId) != Groups.end())
            {
                Result.push_back(Device.DeviceId);
            }
        }
        return Result;
    }

    auto BatchJobEngine::CreateJob(std::string ActorId, std::string TemplateName, std::string PayloadSummary,
        std::vector<std::pair<Digest, std::string>> Targets, unsigned MaxConcurrency)
        -> std::uint64_t
    {
        if (ActorId.empty() || TemplateName.empty() || Targets.empty())
        {
            throw ProtocolError("invalid batch job specification");
        }
        BatchJob Job;
        Job.JobId = ++NextJobId_;
        Job.ActorId = std::move(ActorId);
        Job.TemplateName = std::move(TemplateName);
        Job.PayloadSummary = std::move(PayloadSummary);
        Job.MaxConcurrency = std::clamp(MaxConcurrency, 1u, 16u);
        std::set<Digest> Seen;
        for (auto& [DeviceId, Name] : Targets)
        {
            if (Seen.insert(DeviceId).second)
            {
                Job.Receipts.push_back({DeviceId, CleanName(Name), BatchDeviceStatus::Pending, 0, {}});
            }
        }
        const auto Id = Job.JobId;
        Jobs_.push_back(std::move(Job));
        return Id;
    }

    auto BatchJobEngine::ClaimNextBatch(std::uint64_t JobId)
        -> std::vector<Digest>
    {
        std::vector<Digest> Claimed;
        auto* Job = FindJobMutable(JobId);
        if (!Job || Job->Cancelled)
        {
            return Claimed;
        }
        unsigned Running = 0;
        for (const auto& Receipt : Job->Receipts)
        {
            if (Receipt.Status == BatchDeviceStatus::Running)
            {
                ++Running;
            }
        }
        for (auto& Receipt : Job->Receipts)
        {
            if (Running >= Job->MaxConcurrency)
            {
                break;
            }
            if (Receipt.Status == BatchDeviceStatus::Pending)
            {
                Receipt.Status = BatchDeviceStatus::Running;
                ++Receipt.Attempts;
                ++Running;
                Claimed.push_back(Receipt.DeviceId);
            }
        }
        return Claimed;
    }

    auto BatchJobEngine::ReportOutcome(std::uint64_t JobId, const Digest& DeviceId, BatchDeviceStatus Status,
        std::string Message)
        -> bool
    {
        auto* Job = FindJobMutable(JobId);
        if (!Job)
        {
            return false;
        }
        const auto Found = std::ranges::find(Job->Receipts, DeviceId, &BatchDeviceReceipt::DeviceId);
        if (Found == Job->Receipts.end() || Found->Status == BatchDeviceStatus::Succeeded)
        {
            return false;
        }
        Found->Status = Status;
        Found->Message = std::move(Message);
        return true;
    }

    auto BatchJobEngine::RetryFailedOnly(std::uint64_t JobId)
        -> std::size_t
    {
        auto* Job = FindJobMutable(JobId);
        if (!Job)
        {
            return 0;
        }
        Job->Cancelled = false;
        std::size_t Requeued = 0;
        for (auto& Receipt : Job->Receipts)
        {
            if (Receipt.Status == BatchDeviceStatus::Failed || Receipt.Status == BatchDeviceStatus::Offline ||
                Receipt.Status == BatchDeviceStatus::Declined || Receipt.Status == BatchDeviceStatus::Cancelled)
            {
                Receipt.Status = BatchDeviceStatus::Pending;
                Receipt.Message.clear();
                ++Requeued;
            }
        }
        return Requeued;
    }

    auto BatchJobEngine::CancelJob(std::uint64_t JobId)
        -> bool
    {
        auto* Job = FindJobMutable(JobId);
        if (!Job)
        {
            return false;
        }
        Job->Cancelled = true;
        for (auto& Receipt : Job->Receipts)
        {
            if (Receipt.Status == BatchDeviceStatus::Pending || Receipt.Status == BatchDeviceStatus::Running)
            {
                Receipt.Status = BatchDeviceStatus::Cancelled;
                Receipt.Message = "cancelled";
            }
        }
        return true;
    }

    auto BatchJobEngine::CancelJobsForActor(std::string_view ActorId)
        -> std::size_t
    {
        std::size_t Cancelled = 0;
        for (auto& Job : Jobs_)
        {
            if (Job.ActorId == ActorId && !Job.Cancelled)
            {
                CancelJob(Job.JobId);
                ++Cancelled;
            }
        }
        return Cancelled;
    }

    auto BatchJobEngine::FindJob(std::uint64_t JobId) const
        -> const BatchJob*
    {
        const auto Found = std::ranges::find(Jobs_, JobId, &BatchJob::JobId);
        return Found == Jobs_.end() ? nullptr : &*Found;
    }

    auto BatchJobEngine::FindJobMutable(std::uint64_t JobId)
        -> BatchJob*
    {
        const auto Found = std::ranges::find(Jobs_, JobId, &BatchJob::JobId);
        return Found == Jobs_.end() ? nullptr : &*Found;
    }

} // namespace lr
