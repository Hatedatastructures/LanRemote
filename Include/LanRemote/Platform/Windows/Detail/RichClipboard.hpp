#pragma once

/** @file
 * @brief 声明跨机富剪贴板（长文本、PNG 图片、文件与文件夹 CF_HDROP）的快照采集、编解码与流式同步接口。
 */

#include <LanRemote/Platform/Windows/Clipboard.hpp>
#include <LanRemote/Signaling/Control.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace lr::windows
{

    /** @brief 剪贴板文件传输清单中的单个文件或目录条目。 */
    struct ClipboardFileEntry
    {
        /** @brief 经安全清洗的相对路径（使用 `/` 分隔，无盘符与 `..`）。 */
        std::string RelativePath;
        /** @brief 常规文件字节数，目录固定为 0。 */
        std::uint64_t Size = 0;
        /** @brief 是否为目录条目。 */
        bool IsDirectory = false;
    };

    /** @brief 本地剪贴板的一次完整富内容快照。 */
    struct ClipboardSnapshot
    {
        /** @brief 载荷类型。 */
        ClipboardPayloadKind Kind = ClipboardPayloadKind::Empty;
        /** @brief 内容摘要（用于去重与防双向回环）。 */
        Digest Hash{};
        /** @brief 待分片传输的总字节数。 */
        std::uint64_t TotalBytes = 0;
        /** @brief 文本或 PNG 图片的完整字节（文件模式为空）。 */
        Bytes InlineData;
        /** @brief 文件/目录清单（按相对路径有序）。 */
        std::vector<ClipboardFileEntry> Entries;
        /** @brief 发送端对应常规文件的本地绝对路径列表（与非目录 Entries 一一对应）。 */
        std::vector<std::filesystem::path> SourcePaths;
        /** @brief 本次采集因系统剪贴板短暂被占用未能打开时为真（调用方应稍后重试而不推进序列号）。 */
        bool Busy = false;
    };

    /**
     * @brief 采集本机 Windows 剪贴板当前内容（文本、PNG 图片或文件/目录）。
     * @param Window 剪贴板所属窗口句柄，可为空。
     * @return 成功时返回完整快照；空剪贴板或超出安全上限时返回空类型快照。
     */
    [[nodiscard]] auto CaptureRichClipboard(void* Window)
        -> ClipboardSnapshot;

    /**
     * @brief 编码富剪贴板元数据帧体（用于 `Kind::ClipboardMeta`）。
     * @param Snapshot 待发送快照。
     * @return 符合控制帧长度限制的载荷字节。
     * @throws ProtocolError 清单超出协议帧容量时抛出。
     */
    [[nodiscard]] auto EncodeClipboardMeta(const ClipboardSnapshot& Snapshot)
        -> Bytes;

    /**
     * @brief 解码并校验富剪贴板元数据帧体。
     * @param Body 收到的 `Kind::ClipboardMeta` 载荷。
     * @return 校验通过的元数据快照（仅含元数据与清单，不含文件流字节）。
     * @throws ProtocolError 载荷损坏、路径非法或超出安全限额时抛出。
     */
    [[nodiscard]] auto DecodeClipboardMeta(std::span<const std::uint8_t> Body)
        -> ClipboardSnapshot;

    /**
     * @brief 通过已认证控制通道分片发送富剪贴板载荷并发送提交帧。
     * @param Wire 活动控制通道。
     * @param Snapshot 已采集的本地快照。
     * @param Wait 单帧写入超时。
     */
    auto SendRichClipboard(ControlChannel& Wire, const ClipboardSnapshot& Snapshot,
        std::chrono::milliseconds Wait)
        -> asio::awaitable<void>;

    /**
     * @brief 通过已认证控制通道接收富剪贴板分片并原子写入本机 Windows 剪贴板。
     * @param Wire 活动控制通道。
     * @param Meta 已校验的元数据快照。
     * @param StagingRoot 文件暂存根目录。
     * @param InteractiveReadable 运行于 LocalSystem 服务代理时为真，授予交互用户读取权限。
     * @param ClipboardWindow 剪贴板所属窗口句柄。
     * @param Wait 单帧读取超时。
     * @param MayWriteText 文本传输完成后重新检查授权和本机剪贴板是否仍允许写入。
     * @return 成功写入本机剪贴板时返回真。
     */
    auto ReceiveRichClipboard(ControlChannel& Wire, const ClipboardSnapshot& Meta,
        const std::filesystem::path& StagingRoot, bool InteractiveReadable, void* ClipboardWindow,
        std::chrono::milliseconds Wait, std::function<bool()> MayWriteText = {})
        -> asio::awaitable<bool>;

} // namespace lr::windows
