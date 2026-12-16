#pragma once

/** @file
 * @brief 从桌面会话 appsink 取得最新解码样本并通过 DXGI 呈现。
 */

#ifdef _WIN32

#include <gst/gst.h>

#include <memory>

namespace lr::media
{
    /** @brief 桌面端使用 Flip Discard，在支持时允许撕裂。保留上一帧供窗口重绘。 */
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
