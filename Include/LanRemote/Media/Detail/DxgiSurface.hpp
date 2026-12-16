#pragma once

/** @file
 * @brief 由 Windows 桌面与手机会话各自持有的 D3D11 视频画面。调用方持有呈现锁。
 */
#ifdef _WIN32
#include <gst/d3d11/gstd3d11.h>

#include <d3d11.h>
#include <dxgi1_5.h>
#include <windows.h>
#include <wrl/client.h>

namespace lr::media::detail
{
    enum class SurfaceMode
    {
        Desktop,
        Phone
    };

    class DxgiSurface
    {
    public:
        DxgiSurface(HWND Window, SurfaceMode Mode) noexcept : Window_(Window), Mode_(Mode)
        {
        }

        ~DxgiSurface()
        {
            Reset();
        }

        DxgiSurface(const DxgiSurface&) = delete;
        auto operator=(const DxgiSurface&) -> DxgiSurface& = delete;

        /** @brief 借用样本至返回。仅在交换链提交结果为 S_OK 时返回真。 */
        auto Present(GstSample* Sample) noexcept -> bool;
        auto Reset() noexcept -> void;

    private:
        auto EnsureOutputView() noexcept -> bool;
        auto Prepare(GstD3D11Device* IncomingDev, UINT ClientW, UINT ClientH, UINT TexW, UINT TexH) noexcept
            -> bool;

        const HWND Window_;
        const SurfaceMode Mode_;
        GstD3D11Device* GstDevice_ = nullptr;
        Microsoft::WRL::ComPtr<ID3D11Device> Device_;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> Context_;
        Microsoft::WRL::ComPtr<ID3D11VideoDevice> VideoDevice_;
        Microsoft::WRL::ComPtr<ID3D11VideoContext> VideoContext_;
        Microsoft::WRL::ComPtr<IDXGISwapChain1> SwapChain_;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> Enumerator_;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessor> Processor_;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> OutputView_;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> FallbackInputTex_;

        UINT SwapW_ = 0;
        UINT SwapH_ = 0;
        UINT SwapFlags_ = 0;
        UINT SrcW_ = 0;
        UINT SrcH_ = 0;
        DXGI_FORMAT FallbackFmt_ = DXGI_FORMAT_UNKNOWN;
        bool TearingSupported_ = false;
    };
} // namespace lr::media::detail
#endif
