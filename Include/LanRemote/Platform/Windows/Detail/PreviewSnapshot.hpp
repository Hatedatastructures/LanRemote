#pragma once

/** @file
 * @brief 监控墙只读缩略图采样器，限制分辨率、帧率与单帧字节预算。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace lr::windows
{
    /** @brief 单次监控墙缩略图采样结果。 */
    struct PreviewFrame
    {
        std::uint64_t CapturedAtEpochMs = 0;
        std::uint16_t Width = 0;
        std::uint16_t Height = 0;
        Bytes JpegBytes;
    };

    /** @brief 管理带帧率预算的桌面只读缩略图采样，避免影响前台会话带宽。 */
    class PreviewSampler
    {
    public:
        static constexpr std::uint16_t MaxWidth = 480;
        static constexpr std::uint16_t MaxHeight = 270;
        static constexpr std::size_t MaxPayloadBytes = 40 * 1024;
        static constexpr auto MinInterval = std::chrono::milliseconds(1000);

        /** @brief 采样当前桌面缩略图；若受预算节流则复用最近缓存帧，隐私或桌面不可用时返回空。 */
        [[nodiscard]] auto Capture(bool PrivacyActive, bool DesktopReady) -> std::optional<PreviewFrame>;
        /** @brief 读取主机当前桌面壁纸并缩放为高画质 JPEG 缩略图（设备卡片默认预览，不暴露窗口内容）。 */
        [[nodiscard]] auto CaptureWallpaper() -> std::optional<PreviewFrame>;
        /** @brief 清空缓存缩略图（撤销授权或断开后立即调用）。 */
        auto Clear() -> void;

    private:
        std::optional<PreviewFrame> Cached_;
        std::chrono::steady_clock::time_point LastSample_{};
        std::optional<PreviewFrame> CachedWallpaper_;
        std::wstring CachedWallpaperKey_;
        std::uint64_t CachedWallpaperMtime_ = 0;
    };

    /** @brief 编码监控墙缩略图响应报文：8 字节时间戳 + 2 字节宽 + 2 字节高 + JPEG 数据。 */
    [[nodiscard]] auto EncodePreviewFrame(const PreviewFrame& Frame) -> Bytes;
    /** @brief 解码监控墙缩略图响应报文。 */
    [[nodiscard]] auto DecodePreviewFrame(std::span<const std::uint8_t> Body) -> std::optional<PreviewFrame>;
}
