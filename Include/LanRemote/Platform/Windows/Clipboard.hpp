#pragma once

/** @file
 * @brief 声明 Windows 文本、PNG 图片与文件（CF_HDROP）剪贴板读写与暂存目录工具。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

namespace lr::windows
{

    inline constexpr std::size_t MaxRichClipboardTextBytes = 4 * 1024 * 1024;
    inline constexpr std::size_t MaxRichClipboardImageBytes = 16 * 1024 * 1024;
    inline constexpr std::uint64_t MaxRichClipboardFileBytes = 256ull * 1024 * 1024;
    inline constexpr std::size_t MaxRichClipboardFiles = 256;

    /** @brief 富剪贴板线上载荷类型。 */
    enum class ClipboardPayloadKind : std::uint8_t
    {
        Empty = 0,
        Text = 1,
        ImagePng = 2,
        Files = 3
    };

    struct ClipboardContent
    {
        ClipboardResult Result;
        Bytes Text;
    };

    enum class ClipboardKind
    {
        Empty,
        Text,
        Link,
        Image,
        File
    };

    /** @brief 返回 Windows 全局剪贴板序号，用于零开销检测变更和防回环。 */
    [[nodiscard]] auto ClipboardSequence() noexcept
        -> std::uint32_t;

    ClipboardKind ClassifyClipboard(void* Window);
    std::optional<std::filesystem::path> ClipboardFile(void* Window);

    /** @brief 读取剪贴板 CF_HDROP 中的全部有效文件与目录路径。 */
    [[nodiscard]] auto ClipboardFiles(void* Window, std::size_t MaxItems = MaxRichClipboardFiles)
        -> std::vector<std::filesystem::path>;

    /** @brief 将本地已暂存的文件/目录路径写入 Windows 剪贴板（CF_HDROP + Copy 效果），支持直接 Ctrl+V 粘贴。 */
    [[nodiscard]] auto WriteFilesClipboard(void* Window, const std::vector<std::filesystem::path>& Paths)
        -> ClipboardResult;

    Bytes ClipboardBitmap(void* Window);

    /** @brief 读取剪贴板图片并编码为紧凑 PNG（优先复用原生 PNG 格式）。 */
    [[nodiscard]] auto ReadImageClipboardPng(void* Window,
        std::size_t MaxBytes = MaxRichClipboardImageBytes)
        -> Bytes;

    /** @brief 解码 PNG 图片并原子写入 Windows 剪贴板（CF_DIB + PNG 格式）。 */
    [[nodiscard]] auto WriteImageClipboardPng(void* Window, std::span<const std::uint8_t> PngBytes)
        -> ClipboardResult;

    ClipboardContent ReadTextClipboard(void* Window);
    ClipboardResult WriteTextClipboard(void* Window, std::span<const std::uint8_t> Text,
        bool ProtectMedia = false);

    /** @brief 读取富剪贴板 UTF-8 文本（支持最大 4 MiB）。 */
    [[nodiscard]] auto ReadTextClipboardFull(void* Window,
        std::size_t MaxBytes = MaxRichClipboardTextBytes)
        -> ClipboardContent;

    /** @brief 写入富剪贴板 UTF-8 文本（支持最大 4 MiB）。 */
    [[nodiscard]] auto WriteTextClipboardFull(void* Window, std::span<const std::uint8_t> Text,
        bool ProtectMedia = false)
        -> ClipboardResult;

    /** @brief 创建一次剪贴板文件暂存批次目录并清理过旧缓存；系统服务侧自动授予交互用户只读访问权限。 */
    [[nodiscard]] auto PrepareClipboardStagingDirectory(const std::filesystem::path& Base,
        bool InteractiveReadable = false)
        -> std::filesystem::path;

} // namespace lr::windows
