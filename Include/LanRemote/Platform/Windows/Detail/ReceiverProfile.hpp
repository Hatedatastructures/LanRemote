#pragma once

/** @file
 * @brief 准备安装版接收代理的机器级配置。
 */

#include <filesystem>

namespace lr::windows
{
    /**
     * @brief 在受保护的 ReceiverData 下加载或一次发布 Machine 配置。
     * @param Root 由 MSI 创建并保护的配置根目录。
     * @return 通过所有权、ACL 和 DPAPI 验证的机器配置目录。
     * @throws std::exception 路径、权限或旧数据有冲突时保留现有资料并报告失败。
     */
    [[nodiscard]] auto PrepareReceiverProfile(const std::filesystem::path& Root)
        -> std::filesystem::path;
}
