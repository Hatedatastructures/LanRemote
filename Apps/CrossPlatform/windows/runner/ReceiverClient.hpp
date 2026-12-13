#pragma once

#include <LanRemote/Platform/Windows/Runtime.hpp>

/** @brief 主窗口可见的机器级接收状态。 */
struct ReceiverSnapshot
{
    lr::Digest Fingerprint{};
    lr::windows::DesktopState State;
    bool CanManage = false;
};

/** @brief 查询经系统身份验证的本机接收代理。 */
[[nodiscard]] auto ReadReceiverSnapshot() -> std::optional<ReceiverSnapshot>;
/** @brief 加载机器证书，TLS 私钥操作由代理执行。 */
[[nodiscard]] auto ReadReceiverIdentity() -> std::optional<lr::Identity>;
/** @brief 加载机器接收代理保存的当前中继设置。 */
[[nodiscard]] auto ReadReceiverNetwork() -> std::optional<lr::windows::InternetSettings>;
/** @brief 将本机已完成的对端配对交给接收代理持久化。 */
[[nodiscard]] auto StoreReceiverPeer(const lr::Peer& Peer) -> bool;
/** @brief 将同账号局域网离线发现凭据同步到后台接收代理（Secret 为空时清除）。 */
[[nodiscard]] auto SyncReceiverAccount(std::string_view User, std::optional<lr::Digest> Secret) -> bool;
