#pragma once

/** @file
 * @brief 主机侧受控游戏库：仅允许启动已登记游戏、自动检测卸载状态与绑定键位预设。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lr::windows
{
    /** @brief 已登记游戏条目。 */
    struct GameEntry
    {
        std::string Id;
        std::string Title;
        std::filesystem::path ExecutablePath;
        std::string LayoutPresetId;
        bool Installed = false;
    };

    /** @brief 管理主机明确批准的受控游戏列表，避免任意可执行路径注入。 */
    class GameLibrary
    {
    public:
        /** @brief 新增或更新已批准游戏条目并检测安装状态。 */
        auto Upsert(GameEntry Entry) -> void;
        /** @brief 移除指定游戏条目。 */
        auto Remove(std::string_view GameId) -> bool;
        /** @brief 刷新所有条目在磁盘上的安装状态。 */
        auto RefreshInstalled() -> void;
        /** @brief 查找游戏条目。 */
        [[nodiscard]] auto Find(std::string_view GameId) const -> std::optional<GameEntry>;
        /** @brief 列出所有已登记游戏。 */
        [[nodiscard]] auto List() const -> std::vector<GameEntry>;
        /** @brief 安全启动已登记且已安装的游戏（拒绝未登记或已卸载目标）。 */
        [[nodiscard]] auto Launch(std::string_view GameId, std::string& ErrorText) -> bool;
        /** @brief 序列化游戏列表用于协议应答（UTF-8 TSV，每行 Id\tTitle\tLayout\tInstalled）。 */
        [[nodiscard]] auto EncodeReply() const -> Bytes;

    private:
        std::vector<GameEntry> Entries_;
    };
}
