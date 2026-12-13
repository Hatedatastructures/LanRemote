#pragma once

/** @file
 * @brief 声明团队角色权限、成员撤权联动、作业审计及批量维护任务状态机（覆盖 W04、W06）。
 */

#include <LanRemote/Core/Types.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lr
{

    /** @brief 团队成员角色，权限按最小原则逐级递增。 */
    enum class TeamRole : std::uint8_t
    {
        /** @brief 仅可查看负责分组内的屏幕墙与只读画面，不能接管输入或执行批量作业。 */
        Viewer = 1,
        /** @brief 可接管桌面、收发文件与打开终端，不可变更团队成员权限。 */
        Operator = 2,
        /** @brief 拥有完整设备管理、批量维护作业与团队成员/撤权权限。 */
        Admin = 3
    };

    /** @brief 受团队权限控制的操作类型。 */
    enum class TeamAction : std::uint8_t
    {
        PreviewWall = 1,
        ViewOnly,
        DesktopControl,
        FileTransfer,
        Terminal,
        BatchJob,
        ManageTeam
    };

    /** @brief 团队成员与所属设备分组授权记录。 */
    struct TeamMember
    {
        std::string MemberId;
        std::string DisplayName;
        TeamRole Role = TeamRole::Viewer;
        /** @brief 允许访问的分组 ID 列表；空列表对普通成员表示无权限，Admin 拥有全部权限。 */
        std::vector<std::string> Groups;
        bool Revoked = false;
    };

    /** @brief 设备归属分组信息。 */
    struct TeamDeviceScope
    {
        Digest DeviceId{};
        std::string GroupId;
        std::string Owner;
        std::string Location;
    };

    /** @brief 不可变审计记录（操作人、目标、动作、时间、结果）。 */
    struct AuditRecord
    {
        std::uint64_t Sequence = 0;
        std::int64_t TimestampEpochSec = 0;
        std::string ActorId;
        std::optional<Digest> TargetDevice;
        TeamAction Action = TeamAction::PreviewWall;
        bool Allowed = false;
        std::string Detail;
    };

    /** @brief 批量维护任务中单台设备的执行状态。 */
    enum class BatchDeviceStatus : std::uint8_t
    {
        Pending = 0,
        Running,
        Succeeded,
        Offline,
        Declined,
        Failed,
        Cancelled
    };

    /** @brief 批量任务中单台设备的执行回执。 */
    struct BatchDeviceReceipt
    {
        Digest DeviceId{};
        std::string DeviceName;
        BatchDeviceStatus Status = BatchDeviceStatus::Pending;
        unsigned Attempts = 0;
        std::string Message;
    };

    /** @brief 一次批量维护任务定义与逐机回执快照。 */
    struct BatchJob
    {
        std::uint64_t JobId = 0;
        std::string ActorId;
        std::string TemplateName;
        std::string PayloadSummary;
        unsigned MaxConcurrency = 3;
        bool Cancelled = false;
        std::vector<BatchDeviceReceipt> Receipts;
    };

    /** @brief 管理团队角色、设备分组授权、成员撤权与按设备可追溯审计日志。 */
    class TeamDirectory
    {
    public:
        /** @brief 登记或更新团队成员；新建成员时默认未撤权。 */
        auto UpsertMember(TeamMember Member)
            -> void;

        /** @brief 登记或更新设备的所属分组与位置信息。 */
        auto AssignDevice(TeamDeviceScope Scope)
            -> void;

        /** @brief 判定成员是否获准对目标设备执行指定操作，并追加审计记录。 */
        [[nodiscard]] auto Authorize(std::string_view MemberId, const Digest& DeviceId, TeamAction Action,
            std::int64_t NowEpochSec, std::string_view Detail = {})
            -> bool;

        /** @brief 立即撤销成员权限，返回该成员原本可访问的设备列表供上游关闭存量会话与预览。 */
        auto RevokeMember(std::string_view MemberId, std::string_view ActorId, std::int64_t NowEpochSec)
            -> std::vector<Digest>;

        /** @brief 将成员移出指定分组，返回失去权限的设备列表。 */
        auto RemoveMemberFromGroup(std::string_view MemberId, std::string_view GroupId,
            std::string_view ActorId, std::int64_t NowEpochSec)
            -> std::vector<Digest>;

        /** @brief 查询目标设备的全部审计日志。 */
        [[nodiscard]] auto AuditForDevice(const Digest& DeviceId) const
            -> std::vector<AuditRecord>;

        /** @brief 返回完整有界审计日志（最多保留最近 1000 条）。 */
        [[nodiscard]] auto AuditLog() const noexcept
            -> const std::vector<AuditRecord>&
        {
            return Audit_;
        }

    private:
        auto AppendAudit(std::string_view ActorId, std::optional<Digest> DeviceId, TeamAction Action,
            bool Allowed, std::int64_t NowEpochSec, std::string_view Detail)
            -> void;

        [[nodiscard]] auto FindMember(std::string_view MemberId) const
            -> const TeamMember*;

        [[nodiscard]] auto DevicesInGroups(const std::vector<std::string>& Groups) const
            -> std::vector<Digest>;

        std::vector<TeamMember> Members_;
        std::vector<TeamDeviceScope> Devices_;
        std::vector<AuditRecord> Audit_;
        std::uint64_t NextAuditSeq_ = 0;
    };

    /** @brief 批量维护任务编排器：冻结目标清单、限并发派发、逐机回执、仅重试失败项、禁止追发新入组设备。 */
    class BatchJobEngine
    {
    public:
        /** @brief 创建批量任务，创建瞬间冻结目标设备列表（新入组设备永不被追发历史任务）。 */
        [[nodiscard]] auto CreateJob(std::string ActorId, std::string TemplateName,
            std::string PayloadSummary, std::vector<std::pair<Digest, std::string>> Targets,
            unsigned MaxConcurrency = 3)
            -> std::uint64_t;

        /** @brief 按并发上限取出下一批待执行设备 ID 并将其状态标记为 Running。 */
        [[nodiscard]] auto ClaimNextBatch(std::uint64_t JobId)
            -> std::vector<Digest>;

        /** @brief 记录单台设备的最终执行结果（Succeeded / Offline / Declined / Failed / Cancelled）。 */
        auto ReportOutcome(std::uint64_t JobId, const Digest& DeviceId, BatchDeviceStatus Status,
            std::string Message = {})
            -> bool;

        /** @brief 仅重试失败、离线或被拒绝的设备；已成功的设备绝不重复执行。 */
        auto RetryFailedOnly(std::uint64_t JobId)
            -> std::size_t;

        /** @brief 取消任务，将所有 Pending 项置为 Cancelled，同时保留已成功回执。 */
        auto CancelJob(std::uint64_t JobId)
            -> bool;

        /** @brief 当发起人被撤权时，立即取消该成员名下所有未完成任务。 */
        auto CancelJobsForActor(std::string_view ActorId)
            -> std::size_t;

        /** @brief 查询指定任务的当前回执快照。 */
        [[nodiscard]] auto FindJob(std::uint64_t JobId) const
            -> const BatchJob*;

    private:
        [[nodiscard]] auto FindJobMutable(std::uint64_t JobId)
            -> BatchJob*;

        std::vector<BatchJob> Jobs_;
        std::uint64_t NextJobId_ = 0;
    };

} // namespace lr
