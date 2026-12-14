#pragma once

/** @file
 * @brief Windows 原生零队列 DXGI Flip-Discard 硬件呈现器（零拷贝直出 GPU 解码纹理，消除 d3d11videosink 排队延迟）。
 */

#ifdef _WIN32

#include <gst/gst.h>

#include <memory>

namespace lr::media
{
    /** @brief 从 GStreamer appsink 零拷贝接出 D3D11 解码纹理并通过 DXGI FLIP_DISCARD (MaximumFrameLatency=1 + ALLOW_TEARING) 直出窗口。 */
    class NativeDxgiPresenter
    {
    public:
        NativeDxgiPresenter(GstElement* AppSink, void* WindowHandle);
        ~NativeDxgiPresenter();

        NativeDxgiPresenter(const NativeDxgiPresenter&) = delete;
        NativeDxgiPresenter& operator=(const NativeDxgiPresenter&) = delete;

        /** @brief 窗口缩放或 WM_PAINT 时立即用最近一帧重绘，杜绝黑边闪烁。 */
        auto Expose() noexcept -> void;

        /** @brief 停止回调并释放所有 DXGI/D3D11 资源（析构前幂等调用）。 */
        auto Stop() noexcept -> void;

    private:
        struct PresenterState;
        std::unique_ptr<PresenterState> State_;
    };
} // namespace lr::media

#endif
