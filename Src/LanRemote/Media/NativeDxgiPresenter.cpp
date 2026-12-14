#include <LanRemote/Media/Detail/NativeDxgiPresenter.hpp>

#ifdef _WIN32

#include <LanRemote/Core/Quality.hpp>
#include <LanRemote/Media/Detail/GstHelpers.hpp>

#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <gst/app/gstappsink.h>
#include <gst/d3d11/gstd3d11.h>
#include <gst/video/video-info.h>

#include <algorithm>
#include <atomic>
#include <mutex>

namespace lr::media
{
    namespace
    {
        struct ScopedD3d11Lock
        {
            GstD3D11Device* Device = nullptr;
            explicit ScopedD3d11Lock(GstD3D11Device* Target) noexcept
                : Device(Target)
            {
                if (Device)
                {
                    gst_d3d11_device_lock(Device);
                }
            }
            ~ScopedD3d11Lock()
            {
                if (Device)
                {
                    gst_d3d11_device_unlock(Device);
                }
            }
            ScopedD3d11Lock(const ScopedD3d11Lock&) = delete;
            ScopedD3d11Lock& operator=(const ScopedD3d11Lock&) = delete;
        };
    } // namespace

    using Microsoft::WRL::ComPtr;

    struct NativeDxgiPresenter::PresenterState
    {
        GstElement* AppSink = nullptr;
        HWND Window = nullptr;
        std::atomic<bool> Stopped{false};
        std::mutex Mutex;

        GstD3D11Device* GstDevice = nullptr;
        ComPtr<ID3D11Device> Device;
        ComPtr<ID3D11DeviceContext> Context;
        ComPtr<ID3D11VideoDevice> VideoDevice;
        ComPtr<ID3D11VideoContext> VideoContext;
        ComPtr<IDXGISwapChain1> SwapChain;
        ComPtr<ID3D11VideoProcessorEnumerator> Enumerator;
        ComPtr<ID3D11VideoProcessor> Processor;
        ComPtr<ID3D11VideoProcessorOutputView> OutputView;
        ComPtr<ID3D11Texture2D> FallbackInputTex;
        HANDLE LatencyWaitable = nullptr;

        UINT SwapW = 0;
        UINT SwapH = 0;
        UINT SwapFlags = 0;
        UINT SrcW = 0;
        UINT SrcH = 0;
        DXGI_FORMAT FallbackFmt = DXGI_FORMAT_UNKNOWN;
        bool TearingSupported = false;
        GstSample* LastSample = nullptr;

        ~PresenterState()
        {
            StopAndRelease();
        }

        auto ResetGpuLocked() noexcept -> void
        {
            FallbackInputTex.Reset();
            FallbackFmt = DXGI_FORMAT_UNKNOWN;
            OutputView.Reset();
            Processor.Reset();
            Enumerator.Reset();
            SwapChain.Reset();
            if (LatencyWaitable)
            {
                CloseHandle(LatencyWaitable);
                LatencyWaitable = nullptr;
            }
            VideoContext.Reset();
            VideoDevice.Reset();
            Context.Reset();
            Device.Reset();
            if (GstDevice)
            {
                gst_object_unref(GstDevice);
                GstDevice = nullptr;
            }
            SwapW = 0;
            SwapH = 0;
            SrcW = 0;
            SrcH = 0;
            SwapFlags = 0;
            TearingSupported = false;
        }

        auto StopAndRelease() noexcept -> void
        {
            if (Stopped.exchange(true, std::memory_order_acq_rel))
            {
                return;
            }
            if (AppSink)
            {
                GstAppSinkCallbacks Empty{};
                gst_app_sink_set_callbacks(GST_APP_SINK(AppSink), &Empty, nullptr, nullptr);
            }
            std::scoped_lock Lock(Mutex);
            if (LastSample)
            {
                gst_sample_unref(LastSample);
                LastSample = nullptr;
            }
            ResetGpuLocked();
            if (AppSink)
            {
                gst_object_unref(AppSink);
                AppSink = nullptr;
            }
        }

        auto EnsureOutputViewLocked() noexcept -> bool
        {
            if (!SwapChain || !VideoDevice || !Enumerator)
            {
                return false;
            }
            if (OutputView)
            {
                return true;
            }
            ComPtr<ID3D11Texture2D> BackBuffer;
            if (FAILED(SwapChain->GetBuffer(0, IID_PPV_ARGS(BackBuffer.GetAddressOf()))))
            {
                return false;
            }
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC OutDesc{};
            OutDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            OutDesc.Texture2D.MipSlice = 0;
            return SUCCEEDED(VideoDevice->CreateVideoProcessorOutputView(
                BackBuffer.Get(), Enumerator.Get(), &OutDesc, OutputView.ReleaseAndGetAddressOf()));
        }

        auto EnsureSwapChainAndProcessorLocked(GstD3D11Device* IncomingDev, UINT ClientW, UINT ClientH,
            UINT TexW, UINT TexH) noexcept -> bool
        {
            if (!IncomingDev || !Window || !IsWindow(Window))
            {
                return false;
            }
            if (GstDevice != IncomingDev)
            {
                ResetGpuLocked();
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
                GstDevice = static_cast<GstD3D11Device*>(gst_object_ref(IncomingDev));
                Device = RawDev;
                Context = RawCtx;
                VideoDevice = std::move(VidDev);
                VideoContext = std::move(VidCtx);
            }

            if (!SwapChain)
            {
                auto* RawFactory = gst_d3d11_device_get_dxgi_factory_handle(GstDevice);
                ComPtr<IDXGIFactory2> Factory2;
                if (!RawFactory || FAILED(RawFactory->QueryInterface(IID_PPV_ARGS(Factory2.GetAddressOf()))))
                {
                    return false;
                }
                BOOL AllowTearing = FALSE;
                ComPtr<IDXGIFactory5> Factory5;
                if (SUCCEEDED(Factory2.As(&Factory5)))
                {
                    (void)Factory5->CheckFeatureSupport(
                        DXGI_FEATURE_PRESENT_ALLOW_TEARING, &AllowTearing, sizeof(AllowTearing));
                }
                TearingSupported = AllowTearing != FALSE;
                SwapFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                    (TearingSupported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);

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
                Desc.Flags = SwapFlags;

                if (FAILED(Factory2->CreateSwapChainForHwnd(
                        Device.Get(), Window, &Desc, nullptr, nullptr, SwapChain.ReleaseAndGetAddressOf())))
                {
                    // 部分虚拟显卡/远程会话环境不支持 ALLOW_TEARING，自动降级至纯 Waitable Flip-Discard。
                    TearingSupported = false;
                    SwapFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
                    Desc.Flags = SwapFlags;
                    if (FAILED(Factory2->CreateSwapChainForHwnd(
                            Device.Get(), Window, &Desc, nullptr, nullptr, SwapChain.ReleaseAndGetAddressOf())))
                    {
                        return false;
                    }
                }
                (void)Factory2->MakeWindowAssociation(Window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
                ComPtr<IDXGISwapChain2> Swap2;
                if (SUCCEEDED(SwapChain.As(&Swap2)))
                {
                    (void)Swap2->SetMaximumFrameLatency(1);
                    LatencyWaitable = Swap2->GetFrameLatencyWaitableObject();
                }
                SwapW = ClientW;
                SwapH = ClientH;
            }
            else if (SwapW != ClientW || SwapH != ClientH)
            {
                OutputView.Reset();
                if (FAILED(SwapChain->ResizeBuffers(0, ClientW, ClientH, DXGI_FORMAT_UNKNOWN, SwapFlags)))
                {
                    ResetGpuLocked();
                    return false;
                }
                SwapW = ClientW;
                SwapH = ClientH;
            }

            if (!Enumerator || !Processor || SrcW != TexW || SrcH != TexH)
            {
                OutputView.Reset();
                Processor.Reset();
                Enumerator.Reset();
                D3D11_VIDEO_PROCESSOR_CONTENT_DESC Content{};
                Content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
                Content.InputWidth = TexW;
                Content.InputHeight = TexH;
                Content.OutputWidth = ClientW;
                Content.OutputHeight = ClientH;
                Content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
                if (FAILED(VideoDevice->CreateVideoProcessorEnumerator(
                        &Content, Enumerator.ReleaseAndGetAddressOf())) ||
                    FAILED(VideoDevice->CreateVideoProcessor(
                        Enumerator.Get(), 0, Processor.ReleaseAndGetAddressOf())))
                {
                    return false;
                }
                SrcW = TexW;
                SrcH = TexH;
            }
            return EnsureOutputViewLocked();
        }

        auto PresentSampleLocked(GstSample* Sample) noexcept -> void
        {
            if (Stopped.load(std::memory_order_acquire) || !Sample || !Window || !IsWindow(Window))
            {
                return;
            }
            RECT Client{};
            if (!GetClientRect(Window, &Client))
            {
                return;
            }
            const int ClientW = Client.right - Client.left;
            const int ClientH = Client.bottom - Client.top;
            if (ClientW <= 0 || ClientH <= 0)
            {
                return;
            }
            GstCaps* Caps = gst_sample_get_caps(Sample);
            GstBuffer* Buf = gst_sample_get_buffer(Sample);
            if (!Caps || !Buf)
            {
                return;
            }
            GstVideoInfo Info{};
            if (!gst_video_info_from_caps(&Info, Caps) || Info.width <= 0 || Info.height <= 0)
            {
                return;
            }
            GstMemory* Mem = gst_buffer_peek_memory(Buf, 0);
            if (!Mem || !gst_is_d3d11_memory(Mem))
            {
                return;
            }
            auto* D3dMem = GST_D3D11_MEMORY_CAST(Mem);
            if (!D3dMem->device)
            {
                return;
            }
            if (LatencyWaitable)
            {
                // 最长等待 4ms 让上一帧翻转完成，防止多帧在 DXGI 队列中堆积产生 2~3 帧延迟。
                (void)WaitForSingleObjectEx(LatencyWaitable, 4, FALSE);
            }

            ScopedD3d11Lock DevLock(D3dMem->device);
            auto* RawRes = gst_d3d11_memory_get_resource_handle(D3dMem);
            if (!RawRes)
            {
                return;
            }
            ComPtr<ID3D11Texture2D> SrcTex;
            if (FAILED(RawRes->QueryInterface(IID_PPV_ARGS(SrcTex.GetAddressOf()))))
            {
                return;
            }
            D3D11_TEXTURE2D_DESC SrcDesc{};
            SrcTex->GetDesc(&SrcDesc);
            if (!EnsureSwapChainAndProcessorLocked(D3dMem->device, static_cast<UINT>(ClientW),
                    static_cast<UINT>(ClientH), SrcDesc.Width, SrcDesc.Height))
            {
                return;
            }

            const UINT SubIdx = gst_d3d11_memory_get_subresource_index(D3dMem);
            ID3D11Texture2D* BltTex = SrcTex.Get();
            UINT BltSlice = SubIdx;
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC InDesc{};
            InDesc.FourCC = 0;
            InDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            InDesc.Texture2D.MipSlice = 0;
            InDesc.Texture2D.ArraySlice = BltSlice;

            ComPtr<ID3D11VideoProcessorInputView> InputView;
            if (FAILED(VideoDevice->CreateVideoProcessorInputView(
                    BltTex, Enumerator.Get(), &InDesc, InputView.GetAddressOf())))
            {
                // 若少数显卡解码纹理不支持直接作为 VPIV，在 VRAM 内零 CPU 拷贝至兼容单切片纹理后呈现。
                if (!FallbackInputTex || FallbackFmt != SrcDesc.Format ||
                    SrcDesc.Width != SrcW || SrcDesc.Height != SrcH)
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
                    if (FAILED(Device->CreateTexture2D(&CopyDesc, nullptr, FallbackInputTex.ReleaseAndGetAddressOf())))
                    {
                        return;
                    }
                    FallbackFmt = SrcDesc.Format;
                }
                Context->CopySubresourceRegion(FallbackInputTex.Get(), 0, 0, 0, 0, SrcTex.Get(), SubIdx, nullptr);
                InDesc.Texture2D.ArraySlice = 0;
                if (FAILED(VideoDevice->CreateVideoProcessorInputView(
                        FallbackInputTex.Get(), Enumerator.Get(), &InDesc, InputView.GetAddressOf())))
                {
                    return;
                }
            }

            D3D11_VIDEO_PROCESSOR_COLOR_SPACE InColor{};
            InColor.Usage = 0;
            InColor.RGB_Range = 0;
            InColor.YCbCr_Matrix = Info.colorimetry.matrix == GST_VIDEO_COLOR_MATRIX_BT601 ? 0u : 1u;
            InColor.YCbCr_xvYCC = 0;
            InColor.Nominal_Range =
                Info.colorimetry.range == GST_VIDEO_COLOR_RANGE_0_255 ? 2u : 1u;
            VideoContext->VideoProcessorSetStreamColorSpace(Processor.Get(), 0, &InColor);

            D3D11_VIDEO_PROCESSOR_COLOR_SPACE OutColor{};
            OutColor.Usage = 0;
            OutColor.RGB_Range = 0;
            OutColor.Nominal_Range = 2;
            VideoContext->VideoProcessorSetOutputColorSpace(Processor.Get(), &OutColor);
            VideoContext->VideoProcessorSetStreamAutoProcessingMode(Processor.Get(), 0, FALSE);

            D3D11_VIDEO_COLOR Black{};
            Black.RGBA = {0.0f, 0.0f, 0.0f, 1.0f};
            VideoContext->VideoProcessorSetOutputBackgroundColor(Processor.Get(), FALSE, &Black);

            const auto Fit = FitVideo({0, 0, ClientW, ClientH},
                static_cast<unsigned>(Info.width), static_cast<unsigned>(Info.height));
            const RECT SrcRect{0, 0, Info.width, Info.height};
            const RECT DstRect{Fit.X, Fit.Y, Fit.X + Fit.Width, Fit.Y + Fit.Height};
            const RECT TargetRect{0, 0, ClientW, ClientH};
            VideoContext->VideoProcessorSetStreamSourceRect(Processor.Get(), 0, TRUE, &SrcRect);
            VideoContext->VideoProcessorSetStreamDestRect(Processor.Get(), 0, TRUE, &DstRect);
            VideoContext->VideoProcessorSetOutputTargetRect(Processor.Get(), TRUE, &TargetRect);

            D3D11_VIDEO_PROCESSOR_STREAM Stream{};
            Stream.Enable = TRUE;
            Stream.pInputSurface = InputView.Get();
            if (FAILED(VideoContext->VideoProcessorBlt(Processor.Get(), OutputView.Get(), 0, 1, &Stream)))
            {
                return;
            }
            const UINT PresentFlags = TearingSupported ? DXGI_PRESENT_ALLOW_TEARING : 0u;
            const HRESULT Hr = SwapChain->Present(0, PresentFlags);
            if (Hr == DXGI_ERROR_DEVICE_REMOVED || Hr == DXGI_ERROR_DEVICE_RESET)
            {
                ResetGpuLocked();
            }
        }
    };

    NativeDxgiPresenter::NativeDxgiPresenter(GstElement* AppSink, void* WindowHandle)
        : State_(std::make_unique<PresenterState>())
    {
        State_->AppSink = AppSink ? static_cast<GstElement*>(gst_object_ref(AppSink)) : nullptr;
        State_->Window = static_cast<HWND>(WindowHandle);
        if (!State_->AppSink || !State_->Window)
        {
            return;
        }
        GstAppSinkCallbacks Callbacks{};
        Callbacks.new_sample = +[](GstAppSink* Sink, gpointer UserData) -> GstFlowReturn
        {
            auto& Self = *static_cast<PresenterState*>(UserData);
            if (Self.Stopped.load(std::memory_order_acquire))
            {
                return GST_FLOW_OK;
            }
            GstSample* Sample = gst_app_sink_pull_sample(Sink);
            if (!Sample)
            {
                return GST_FLOW_OK;
            }
            std::scoped_lock Lock(Self.Mutex);
            if (!Self.Stopped.load(std::memory_order_acquire))
            {
                Self.PresentSampleLocked(Sample);
                if (Self.LastSample)
                {
                    gst_sample_unref(Self.LastSample);
                }
                Self.LastSample = Sample;
                Sample = nullptr;
            }
            if (Sample)
            {
                gst_sample_unref(Sample);
            }
            return GST_FLOW_OK;
        };
        gst_app_sink_set_callbacks(GST_APP_SINK(State_->AppSink), &Callbacks, State_.get(), nullptr);
    }

    NativeDxgiPresenter::~NativeDxgiPresenter()
    {
        Stop();
    }

    auto NativeDxgiPresenter::Expose() noexcept -> void
    {
        if (!State_ || State_->Stopped.load(std::memory_order_acquire))
        {
            return;
        }
        std::scoped_lock Lock(State_->Mutex);
        if (!State_->Stopped.load(std::memory_order_acquire) && State_->LastSample)
        {
            State_->PresentSampleLocked(State_->LastSample);
        }
    }

    auto NativeDxgiPresenter::Stop() noexcept -> void
    {
        if (State_)
        {
            State_->StopAndRelease();
        }
    }
} // namespace lr::media

#endif
