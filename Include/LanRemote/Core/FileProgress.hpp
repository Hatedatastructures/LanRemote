#pragma once

/** @file
 * @brief 声明文件传输的进度快照。
 */

#include <cstdint>
#include <string>

namespace lr
{
    /** @brief 表示一条文件传输记录当前所处的阶段。 */
    enum class FilePhase
    {
        /** @brief 尚无传输。 */
        Idle,
        /** @brief 等待本地调度。 */
        Queued,
        /** @brief 等待对端答复。 */
        AwaitingPeer,
        /** @brief 收到对端的传输请求。 */
        Incoming,
        /** @brief 正在发送。 */
        Sending,
        /** @brief 正在接收。 */
        Receiving,
        /** @brief 已传输完成。 */
        Complete,
        /** @brief 传输请求被拒绝。 */
        Declined,
        /** @brief 传输已取消。 */
        Cancelled,
        /** @brief 传输失败。 */
        Failed
    };

    /** @brief 保存文件传输状态和进度。 */
    struct FileProgress
    {
        /** @brief 指示文件传输功能是否可用。 */
        bool Available = false;
        /** @brief 当前传输阶段。 */
        FilePhase Phase = FilePhase::Idle;
        /** @brief 当前传输标识。 */
        std::uint64_t Id = 0;
        /** @brief 显示给用户的文件名。 */
        std::string Name;
        /** @brief 文件总字节数。 */
        std::uint64_t Total = 0;
        /** @brief 已传输字节数。 */
        std::uint64_t Transferred = 0;
        /** @brief 当前速率，单位为千比特每秒。 */
        unsigned Kbps = 0;
    };
} // namespace lr
