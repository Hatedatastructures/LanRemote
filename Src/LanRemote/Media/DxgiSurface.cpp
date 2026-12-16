#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Media/Detail/D3d11Memory.hpp>
#include <LanRemote/Media/Detail/DxgiSurface.hpp>

#include <gst/video/video-info.h>

#include <algorithm>
#include <utility>

namespace lr::media::detail
{
    using Microsoft::WRL::ComPtr;

    namespace
    {
        auto Destination(SurfaceMode Mode, int ClientW, int ClientH, int SrcW, int SrcH) noexcept -> RECT
        {
            if (Mode == SurfaceMode::Desktop)
            {
                const auto Fit = FitVideo({0, 0, ClientW, ClientH}, static_cast<unsigned>(SrcW),
                    static_cast<unsigned>(SrcH));
                return {Fit.X, Fit.Y, Fit.X + Fit.Width, Fit.Y + Fit.Height};
            }
            // 手机窗口按最接近的整像素缩放。外层已拒绝无效画面和空客户区。
            const double Scale = std::min(static_cast<double>(ClientW) / static_cast<double>(SrcW),
                static_cast<double>(ClientH) / static_cast<double>(SrcH));
            const int FitW = std::max(1, static_cast<int>(SrcW * Scale + 0.5));
            const int FitH = std::max(1, static_cast<int>(SrcH * Scale + 0.5));
            const int X = (ClientW - FitW) / 2;
            const int Y = (ClientH - FitH) / 2;
            return {X, Y, X + FitW, Y + FitH};
        }

    } // namespace

    auto DxgiSurface::Reset() noexcept -> void
    {
        FallbackInputTex_.Reset();
        FallbackFmt_ = DXGI_FORMAT_UNKNOWN;
        OutputView_.Reset();
        Processor_.Reset();
        Enumerator_.Reset();
        SwapChain_.Reset();
        VideoContext_.Reset();
        VideoDevice_.Reset();
        Context_.Reset();
        Device_.Reset();
        if (GstDevice_)
        {
            gst_object_unref(GstDevice_);
            GstDevice_ = nullptr;
        }
        SwapW_ = 0;
        SwapH_ = 0;
        SrcW_ = 0;
        SrcH_ = 0;
        SwapFlags_ = 0;
        TearingSupported_ = false;
    }

    auto DxgiSurface::EnsureOutputView() noexcept -> bool
    {
        if (!SwapChain_ || !VideoDevice_ || !Enumerator_)
        {
            return false;
        }
        if (OutputView_)
        {
            return true;
        }
        ComPtr<ID3D11Texture2D> BackBuffer;
        if (FAILED(SwapChain_->GetBuffer(0, IID_PPV_ARGS(BackBuffer.GetAddressOf()))))
        {
            return false;
        }
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC OutDesc{};
        OutDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        OutDesc.Texture2D.MipSlice = 0;
        return SUCCEEDED(VideoDevice_->CreateVideoProcessorOutputView(BackBuffer.Get(), Enumerator_.Get(),
            &OutDesc, OutputView_.ReleaseAndGetAddressOf()));
    }

    auto DxgiSurface::Prepare(GstD3D11Device* IncomingDev, UINT ClientW, UINT ClientH, UINT TexW,
        UINT TexH) noexcept -> bool
    {
        if (!IncomingDev || !Window_ || !IsWindow(Window_))
        {
            return false;
        }
        if (GstDevice_ != IncomingDev)
        {
            Reset();
            auto* RawDev = gst_d3d11_device_get_device_handle(IncomingDev);
            auto* RawCtx = gst_d3d11_device_get_device_context_handle(IncomingDev);
            if (!RawDev || !RawCtx)
            {
                return false;
            }
            ComPtr<ID3D11VideoDevice> VidDev;
            ComPtr<ID3D11VideoContext> VidCtx;
            if (FAILED(RawDev->QueryInterface(IID_PPV_ARGS(VidDev.GetAddressOf()))) ||
                FAILED(RawCtx->QueryInterface(IID_PPV_ARGS(VidCtx.GetAddressOf()))))
            {
                return false;
            }
            GstDevice_ = static_cast<GstD3D11Device*>(gst_object_ref(IncomingDev));
            if (Mode_ == SurfaceMode::Phone)
            {
                ComPtr<IDXGIDevice1> Dxgi;
                if (SUCCEEDED(RawDev->QueryInterface(IID_PPV_ARGS(Dxgi.GetAddressOf()))))
                {
                    (void)Dxgi->SetMaximumFrameLatency(1);
                }
            }
            Device_ = RawDev;
            Context_ = RawCtx;
            VideoDevice_ = std::move(VidDev);
            VideoContext_ = std::move(VidCtx);
        }

        if (!SwapChain_)
        {
            auto* RawFactory = gst_d3d11_device_get_dxgi_factory_handle(GstDevice_);
            ComPtr<IDXGIFactory2> Factory2;
            if (!RawFactory || FAILED(RawFactory->QueryInterface(IID_PPV_ARGS(Factory2.GetAddressOf()))))
            {
                return false;
            }
            BOOL AllowTearing = FALSE;
            ComPtr<IDXGIFactory5> Factory5;
            if (Mode_ == SurfaceMode::Desktop && SUCCEEDED(Factory2.As(&Factory5)))
            {
                (void)Factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &AllowTearing,
                    sizeof(AllowTearing));
            }
            TearingSupported_ = AllowTearing != FALSE;
            SwapFlags_ = TearingSupported_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;

            DXGI_SWAP_CHAIN_DESC1 Desc{};
            Desc.Width = ClientW;
            Desc.Height = ClientH;
            Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            Desc.Stereo = FALSE;
            Desc.SampleDesc = {1, 0};
            Desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            Desc.BufferCount = 2;
            Desc.Scaling = DXGI_SCALING_STRETCH;
            Desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            Desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            Desc.Flags = SwapFlags_;

            if (FAILED(Factory2->CreateSwapChainForHwnd(Device_.Get(), Window_, &Desc, nullptr, nullptr,
                    SwapChain_.ReleaseAndGetAddressOf())))
            {
                if (Mode_ == SurfaceMode::Phone)
                    return false;
                // 部分虚拟显卡/远程会话环境不支持 ALLOW_TEARING，自动降级至纯 Flip-Discard。
                TearingSupported_ = false;
                SwapFlags_ = 0u;
                Desc.Flags = SwapFlags_;
                if (FAILED(Factory2->CreateSwapChainForHwnd(Device_.Get(), Window_, &Desc, nullptr, nullptr,
                        SwapChain_.ReleaseAndGetAddressOf())))
                {
                    return false;
                }
            }
            (void)Factory2->MakeWindowAssociation(Window_,
                DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
            SwapW_ = ClientW;
            SwapH_ = ClientH;
        }
        else if (SwapW_ != ClientW || SwapH_ != ClientH)
        {
            OutputView_.Reset();
            if (FAILED(SwapChain_->ResizeBuffers(0, ClientW, ClientH, DXGI_FORMAT_UNKNOWN, SwapFlags_)))
            {
                Reset();
                return false;
            }
            SwapW_ = ClientW;
            SwapH_ = ClientH;
        }

        if (!Enumerator_ || !Processor_ || SrcW_ != TexW || SrcH_ != TexH)
        {
            OutputView_.Reset();
            Processor_.Reset();
            Enumerator_.Reset();
            FallbackInputTex_.Reset();
            D3D11_VIDEO_PROCESSOR_CONTENT_DESC Content{};
            Content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
            Content.InputWidth = TexW;
            Content.InputHeight = TexH;
            Content.OutputWidth = ClientW;
            Content.OutputHeight = ClientH;
            Content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
            if (FAILED(VideoDevice_->CreateVideoProcessorEnumerator(&Content,
                    Enumerator_.ReleaseAndGetAddressOf())) ||
                FAILED(VideoDevice_->CreateVideoProcessor(Enumerator_.Get(), 0,
                    Processor_.ReleaseAndGetAddressOf())))
            {
                return false;
            }
            SrcW_ = TexW;
            SrcH_ = TexH;
        }
        return EnsureOutputView();
    }

    auto DxgiSurface::Present(GstSample* Sample) noexcept -> bool
    {
        if (!Sample || !Window_ || !IsWindow(Window_))
        {
            return false;
        }
        RECT Client{};
        if (!GetClientRect(Window_, &Client))
        {
            return false;
        }
        const int ClientW = Client.right - Client.left;
        const int ClientH = Client.bottom - Client.top;
        if (ClientW <= 0 || ClientH <= 0)
        {
            return false;
        }
        GstCaps* Caps = gst_sample_get_caps(Sample);
        GstBuffer* Buf = gst_sample_get_buffer(Sample);
        if (!Caps || !Buf)
        {
            return false;
        }
        GstVideoInfo Info{};
        if (!gst_video_info_from_caps(&Info, Caps) || Info.width <= 0 || Info.height <= 0)
        {
            return false;
        }
        GstMemory* Mem = gst_buffer_peek_memory(Buf, 0);
        if (!Mem || !gst_is_d3d11_memory(Mem))
        {
            return false;
        }
        auto* D3dMem = GST_D3D11_MEMORY_CAST(Mem);
        if (!D3dMem->device)
        {
            return false;
        }

        // 软件解码接 d3d11upload 时，最新像素可能仍在暂存纹理。直接取资源句柄不会提交上传。
        if (GST_MEMORY_FLAG_IS_SET(Mem, GST_D3D11_MEMORY_TRANSFER_NEED_UPLOAD))
        {
            GstMapInfo Upload{};
            if (!gst_memory_map(Mem, &Upload, static_cast<GstMapFlags>(GST_MAP_READ | GST_MAP_D3D11)))
                return false;
            gst_memory_unmap(Mem, &Upload);
        }
        D3d11DeviceLock DevLock(D3dMem->device);
        auto* RawRes = gst_d3d11_memory_get_resource_handle(D3dMem);
        if (!RawRes)
        {
            return false;
        }
        ComPtr<ID3D11Texture2D> SrcTex;
        if (FAILED(RawRes->QueryInterface(IID_PPV_ARGS(SrcTex.GetAddressOf()))))
        {
            return false;
        }
        D3D11_TEXTURE2D_DESC SrcDesc{};
        SrcTex->GetDesc(&SrcDesc);
        if (!Prepare(D3dMem->device, static_cast<UINT>(ClientW), static_cast<UINT>(ClientH), SrcDesc.Width,
                SrcDesc.Height))
        {
            return false;
        }

        const UINT SubIdx = gst_d3d11_memory_get_subresource_index(D3dMem);
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC InDesc{};
        InDesc.FourCC = 0;
        InDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        InDesc.Texture2D.MipSlice = 0;
        InDesc.Texture2D.ArraySlice = SubIdx;

        ComPtr<ID3D11VideoProcessorInputView> InputView;
        if (FAILED(VideoDevice_->CreateVideoProcessorInputView(SrcTex.Get(), Enumerator_.Get(), &InDesc,
                InputView.GetAddressOf())))
        {
            // 若少数显卡解码纹理不支持直接作为 VPIV，在 VRAM 内零 CPU 拷贝至兼容单切片纹理后呈现。
            if (!FallbackInputTex_ || FallbackFmt_ != SrcDesc.Format)
            {
                D3D11_TEXTURE2D_DESC CopyDesc{};
                CopyDesc.Width = SrcDesc.Width;
                CopyDesc.Height = SrcDesc.Height;
                CopyDesc.MipLevels = 1;
                CopyDesc.ArraySize = 1;
                CopyDesc.Format = SrcDesc.Format;
                CopyDesc.SampleDesc = {1, 0};
                CopyDesc.Usage = D3D11_USAGE_DEFAULT;
                CopyDesc.BindFlags = D3D11_BIND_DECODER;
                if (FAILED(Device_->CreateTexture2D(&CopyDesc, nullptr,
                        FallbackInputTex_.ReleaseAndGetAddressOf())))
                {
                    return false;
                }
                FallbackFmt_ = SrcDesc.Format;
            }
            Context_->CopySubresourceRegion(FallbackInputTex_.Get(), 0, 0, 0, 0, SrcTex.Get(), SubIdx,
                nullptr);
            InDesc.Texture2D.ArraySlice = 0;
            if (FAILED(VideoDevice_->CreateVideoProcessorInputView(FallbackInputTex_.Get(), Enumerator_.Get(),
                    &InDesc, InputView.GetAddressOf())))
            {
                return false;
            }
        }

        D3D11_VIDEO_PROCESSOR_COLOR_SPACE InColor{};
        InColor.Usage = 0;
        InColor.RGB_Range = 0;
        InColor.YCbCr_Matrix = Info.colorimetry.matrix == GST_VIDEO_COLOR_MATRIX_BT601 ? 0u : 1u;
        InColor.YCbCr_xvYCC = 0;
        const bool PhoneRgb = Mode_ == SurfaceMode::Phone &&
            (SrcDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || SrcDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
        InColor.Nominal_Range = PhoneRgb || Info.colorimetry.range == GST_VIDEO_COLOR_RANGE_0_255 ? 2u : 1u;
        VideoContext_->VideoProcessorSetStreamColorSpace(Processor_.Get(), 0, &InColor);

        D3D11_VIDEO_PROCESSOR_COLOR_SPACE OutColor{};
        OutColor.Usage = 0;
        OutColor.RGB_Range = 0;
        OutColor.Nominal_Range = 2;
        VideoContext_->VideoProcessorSetOutputColorSpace(Processor_.Get(), &OutColor);
        VideoContext_->VideoProcessorSetStreamAutoProcessingMode(Processor_.Get(), 0, FALSE);

        D3D11_VIDEO_COLOR Black{};
        Black.RGBA = {0.0f, 0.0f, 0.0f, 1.0f};
        VideoContext_->VideoProcessorSetOutputBackgroundColor(Processor_.Get(), FALSE, &Black);

        const RECT SrcRect{0, 0, Info.width, Info.height};
        const RECT DstRect = Destination(Mode_, ClientW, ClientH, Info.width, Info.height);
        const RECT TargetRect{0, 0, ClientW, ClientH};
        VideoContext_->VideoProcessorSetStreamSourceRect(Processor_.Get(), 0, TRUE, &SrcRect);
        VideoContext_->VideoProcessorSetStreamDestRect(Processor_.Get(), 0, TRUE, &DstRect);
        VideoContext_->VideoProcessorSetOutputTargetRect(Processor_.Get(), TRUE, &TargetRect);

        D3D11_VIDEO_PROCESSOR_STREAM Stream{};
        Stream.Enable = TRUE;
        Stream.pInputSurface = InputView.Get();
        if (FAILED(VideoContext_->VideoProcessorBlt(Processor_.Get(), OutputView_.Get(), 0, 1, &Stream)))
        {
            return false;
        }
        const UINT PresentFlags = TearingSupported_ ? DXGI_PRESENT_ALLOW_TEARING : 0u;
        const HRESULT Hr = SwapChain_->Present(0, PresentFlags);
        if (Hr == DXGI_ERROR_DEVICE_REMOVED || Hr == DXGI_ERROR_DEVICE_RESET)
        {
            Reset();
        }
        return Hr == S_OK;
    }
} // namespace lr::media::detail
