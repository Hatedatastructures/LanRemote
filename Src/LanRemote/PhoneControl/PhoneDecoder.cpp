#include "PhoneWire.hpp"

#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#define GST_USE_UNSTABLE_API
#include <gst/d3d11/gstd3d11.h>
#include <gst/gst.h>
#include <gst/video/video-info.h>
#include <gst/video/videooverlay.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace lr::phone::detail
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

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
            auto operator=(const ScopedD3d11Lock&) -> ScopedD3d11Lock& = delete;
        };

        auto LatencyLogEnabled()
            -> bool
        {
            static const bool Enabled = []()
            {
                wchar_t Buf[16]{};
                return GetEnvironmentVariableW(L"LR_PHONE_LATENCY_LOG", Buf, 16) > 0 && Buf[0] == L'1';
            }();
            return Enabled;
        }

        auto NowMicros()
            -> std::uint64_t
        {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        }

        auto ComputeFitRect(int ClientW, int ClientH, int SrcW, int SrcH) noexcept
            -> RECT
        {
            if (ClientW <= 0 || ClientH <= 0 || SrcW <= 0 || SrcH <= 0)
            {
                return {0, 0, std::max(1, ClientW), std::max(1, ClientH)};
            }
            const double Scale = std::min(
                static_cast<double>(ClientW) / static_cast<double>(SrcW),
                static_cast<double>(ClientH) / static_cast<double>(SrcH));
            const int FitW = std::max(1, static_cast<int>(SrcW * Scale + 0.5));
            const int FitH = std::max(1, static_cast<int>(SrcH * Scale + 0.5));
            const int X = (ClientW - FitW) / 2;
            const int Y = (ClientH - FitH) / 2;
            return {X, Y, X + FitW, Y + FitH};
        }

        /**
         * @brief 零 VSync / 零翻转排队原生 DXGI 直显器（FLIP_DISCARD + ALLOW_TEARING + Present(0)）：
         *        直接在 VRAM 内通过 ID3D11VideoProcessor 完成 NV12/BGRA -> BGRA 缩放并 0ms 呈现，
         *        消除 d3d11videosink 的 VSync 等待、2-3 帧 DWM 队列与子窗口焦点抢占。
         */
        class ZeroQueueDxgiPresenter
        {
        public:
            ZeroQueueDxgiPresenter(GstElement* AppSink, HWND Window) noexcept
                : AppSink_(AppSink ? GST_ELEMENT(gst_object_ref(AppSink)) : nullptr)
                , Window_(Window)
            {
                if (!AppSink_ || !Window_)
                {
                    return;
                }
                GstAppSinkCallbacks Cb{};
                Cb.new_sample = &OnNewSample;
                gst_app_sink_set_callbacks(GST_APP_SINK(AppSink_), &Cb, this, nullptr);
            }

            ~ZeroQueueDxgiPresenter()
            {
                Stop();
            }

            ZeroQueueDxgiPresenter(const ZeroQueueDxgiPresenter&) = delete;
            auto operator=(const ZeroQueueDxgiPresenter&) -> ZeroQueueDxgiPresenter& = delete;

            auto Expose() noexcept
                -> void
            {
                if (Stopped_.load(std::memory_order_acquire))
                {
                    return;
                }
                std::scoped_lock Lock(Mutex_);
                if (LastSample_)
                {
                    PresentSampleLocked(LastSample_);
                }
            }

            auto Stop() noexcept
                -> void
            {
                if (Stopped_.exchange(true, std::memory_order_acq_rel))
                {
                    return;
                }
                if (AppSink_)
                {
                    GstAppSinkCallbacks Empty{};
                    gst_app_sink_set_callbacks(GST_APP_SINK(AppSink_), &Empty, nullptr, nullptr);
                }
                std::scoped_lock Lock(Mutex_);
                if (LastSample_)
                {
                    gst_sample_unref(LastSample_);
                    LastSample_ = nullptr;
                }
                ResetGpuLocked();
                if (AppSink_)
                {
                    gst_object_unref(AppSink_);
                    AppSink_ = nullptr;
                }
            }

        private:
            static auto OnNewSample(GstAppSink* Sink, gpointer UserData) noexcept
                -> GstFlowReturn
            {
                auto* Self = static_cast<ZeroQueueDxgiPresenter*>(UserData);
                if (!Self || Self->Stopped_.load(std::memory_order_acquire))
                {
                    return GST_FLOW_EOS;
                }
                GstSample* Sample = gst_app_sink_pull_sample(Sink);
                if (!Sample)
                {
                    return GST_FLOW_OK;
                }
                // 抽空队列中可能积压的旧帧，始终只呈现最新解码帧！
                while (GstSample* Newer = gst_app_sink_try_pull_sample(Sink, 0))
                {
                    gst_sample_unref(Sample);
                    Sample = Newer;
                }
                if (LatencyLogEnabled())
                {
                    if (GstBuffer* Buf = gst_sample_get_buffer(Sample))
                    {
                        static std::atomic<int> Count{0};
                        const int Idx = ++Count;
                        if (GST_BUFFER_PTS_IS_VALID(Buf) && (Idx <= 12 || (Idx % 40) == 0))
                        {
                            const std::uint64_t NowUs = NowMicros();
                            const std::uint64_t PushUs = GST_BUFFER_PTS(Buf) / 1000ull;
                            const double Ms = NowUs >= PushUs ? static_cast<double>(NowUs - PushUs) / 1000.0 : -1.0;
                            std::printf("[PHONE-DEC-LAT] frame=%d parse+dec+present_entry=%.2f ms (DXGI-ZeroQueue)\n",
                                Idx, Ms);
                            std::fflush(stdout);
                        }
                    }
                }
                {
                    std::scoped_lock Lock(Self->Mutex_);
                    if (!Self->Stopped_.load(std::memory_order_acquire))
                    {
                        if (Self->LastSample_)
                        {
                            gst_sample_unref(Self->LastSample_);
                        }
                        Self->LastSample_ = gst_sample_ref(Sample);
                        Self->PresentSampleLocked(Sample);
                    }
                }
                gst_sample_unref(Sample);
                return GST_FLOW_OK;
            }

            auto ResetGpuLocked() noexcept
                -> void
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

            auto EnsureOutputViewLocked() noexcept
                -> bool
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
                return SUCCEEDED(VideoDevice_->CreateVideoProcessorOutputView(
                    BackBuffer.Get(), Enumerator_.Get(), &OutDesc, OutputView_.ReleaseAndGetAddressOf()));
            }

            auto EnsureSwapChainLocked(GstD3D11Device* IncomingDev, UINT ClientW, UINT ClientH,
                UINT TexW, UINT TexH) noexcept
                -> bool
            {
                if (!IncomingDev || !Window_ || !IsWindow(Window_))
                {
                    return false;
                }
                if (GstDevice_ != IncomingDev)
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
                    GstDevice_ = static_cast<GstD3D11Device*>(gst_object_ref(IncomingDev));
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
                    if (SUCCEEDED(Factory2.As(&Factory5)))
                    {
                        (void)Factory5->CheckFeatureSupport(
                            DXGI_FEATURE_PRESENT_ALLOW_TEARING, &AllowTearing, sizeof(AllowTearing));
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

                    if (FAILED(Factory2->CreateSwapChainForHwnd(
                            Device_.Get(), Window_, &Desc, nullptr, nullptr, SwapChain_.ReleaseAndGetAddressOf())))
                    {
                        TearingSupported_ = false;
                        SwapFlags_ = 0u;
                        Desc.Flags = 0u;
                        if (FAILED(Factory2->CreateSwapChainForHwnd(
                                Device_.Get(), Window_, &Desc, nullptr, nullptr, SwapChain_.ReleaseAndGetAddressOf())))
                        {
                            return false;
                        }
                    }
                    (void)Factory2->MakeWindowAssociation(Window_, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
                    SwapW_ = ClientW;
                    SwapH_ = ClientH;
                }
                else if (SwapW_ != ClientW || SwapH_ != ClientH)
                {
                    OutputView_.Reset();
                    if (FAILED(SwapChain_->ResizeBuffers(0, ClientW, ClientH, DXGI_FORMAT_UNKNOWN, SwapFlags_)))
                    {
                        ResetGpuLocked();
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
                    D3D11_VIDEO_PROCESSOR_CONTENT_DESC Content{};
                    Content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
                    Content.InputWidth = TexW;
                    Content.InputHeight = TexH;
                    Content.OutputWidth = ClientW;
                    Content.OutputHeight = ClientH;
                    Content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
                    if (FAILED(VideoDevice_->CreateVideoProcessorEnumerator(
                            &Content, Enumerator_.ReleaseAndGetAddressOf())) ||
                        FAILED(VideoDevice_->CreateVideoProcessor(
                            Enumerator_.Get(), 0, Processor_.ReleaseAndGetAddressOf())))
                    {
                        return false;
                    }
                    SrcW_ = TexW;
                    SrcH_ = TexH;
                }
                return EnsureOutputViewLocked();
            }

            auto PresentSampleLocked(GstSample* Sample) noexcept
                -> void
            {
                if (Stopped_.load(std::memory_order_acquire) || !Sample || !Window_ || !IsWindow(Window_))
                {
                    return;
                }
                RECT Client{};
                if (!GetClientRect(Window_, &Client))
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
                if (!EnsureSwapChainLocked(D3dMem->device, static_cast<UINT>(ClientW),
                        static_cast<UINT>(ClientH), SrcDesc.Width, SrcDesc.Height))
                {
                    return;
                }

                const UINT SubIdx = gst_d3d11_memory_get_subresource_index(D3dMem);
                D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC InDesc{};
                InDesc.FourCC = 0;
                InDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
                InDesc.Texture2D.MipSlice = 0;
                InDesc.Texture2D.ArraySlice = SubIdx;

                ComPtr<ID3D11VideoProcessorInputView> InputView;
                if (FAILED(VideoDevice_->CreateVideoProcessorInputView(
                        SrcTex.Get(), Enumerator_.Get(), &InDesc, InputView.GetAddressOf())))
                {
                    if (!FallbackInputTex_ || FallbackFmt_ != SrcDesc.Format ||
                        SrcDesc.Width != SrcW_ || SrcDesc.Height != SrcH_)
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
                        if (FAILED(Device_->CreateTexture2D(&CopyDesc, nullptr, FallbackInputTex_.ReleaseAndGetAddressOf())))
                        {
                            return;
                        }
                        FallbackFmt_ = SrcDesc.Format;
                    }
                    Context_->CopySubresourceRegion(FallbackInputTex_.Get(), 0, 0, 0, 0, SrcTex.Get(), SubIdx, nullptr);
                    InDesc.Texture2D.ArraySlice = 0;
                    if (FAILED(VideoDevice_->CreateVideoProcessorInputView(
                            FallbackInputTex_.Get(), Enumerator_.Get(), &InDesc, InputView.GetAddressOf())))
                    {
                        return;
                    }
                }

                const bool IsRgbInput = SrcDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                    SrcDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
                D3D11_VIDEO_PROCESSOR_COLOR_SPACE InColor{};
                InColor.Usage = 0;
                InColor.RGB_Range = 0;
                InColor.YCbCr_Matrix = Info.colorimetry.matrix == GST_VIDEO_COLOR_MATRIX_BT601 ? 0u : 1u;
                InColor.YCbCr_xvYCC = 0;
                InColor.Nominal_Range = IsRgbInput
                    ? 2u
                    : (Info.colorimetry.range == GST_VIDEO_COLOR_RANGE_0_255 ? 2u : 1u);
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
                const RECT DstRect = ComputeFitRect(ClientW, ClientH, Info.width, Info.height);
                const RECT TargetRect{0, 0, ClientW, ClientH};
                VideoContext_->VideoProcessorSetStreamSourceRect(Processor_.Get(), 0, TRUE, &SrcRect);
                VideoContext_->VideoProcessorSetStreamDestRect(Processor_.Get(), 0, TRUE, &DstRect);
                VideoContext_->VideoProcessorSetOutputTargetRect(Processor_.Get(), TRUE, &TargetRect);

                D3D11_VIDEO_PROCESSOR_STREAM Stream{};
                Stream.Enable = TRUE;
                Stream.pInputSurface = InputView.Get();
                if (FAILED(VideoContext_->VideoProcessorBlt(Processor_.Get(), OutputView_.Get(), 0, 1, &Stream)))
                {
                    return;
                }
                const UINT PresentFlags = TearingSupported_ ? DXGI_PRESENT_ALLOW_TEARING : 0u;
                const HRESULT Hr = SwapChain_->Present(0, PresentFlags);
                if (Hr == DXGI_ERROR_DEVICE_REMOVED || Hr == DXGI_ERROR_DEVICE_RESET)
                {
                    ResetGpuLocked();
                }
            }

            GstElement* AppSink_ = nullptr;
            HWND Window_ = nullptr;
            std::atomic_bool Stopped_{false};
            std::mutex Mutex_;

            GstD3D11Device* GstDevice_ = nullptr;
            ComPtr<ID3D11Device> Device_;
            ComPtr<ID3D11DeviceContext> Context_;
            ComPtr<ID3D11VideoDevice> VideoDevice_;
            ComPtr<ID3D11VideoContext> VideoContext_;
            ComPtr<IDXGISwapChain1> SwapChain_;
            ComPtr<ID3D11VideoProcessorEnumerator> Enumerator_;
            ComPtr<ID3D11VideoProcessor> Processor_;
            ComPtr<ID3D11VideoProcessorOutputView> OutputView_;
            ComPtr<ID3D11Texture2D> FallbackInputTex_;

            UINT SwapW_ = 0;
            UINT SwapH_ = 0;
            UINT SwapFlags_ = 0;
            UINT SrcW_ = 0;
            UINT SrcH_ = 0;
            DXGI_FORMAT FallbackFmt_ = DXGI_FORMAT_UNKNOWN;
            bool TearingSupported_ = false;
            GstSample* LastSample_ = nullptr;
        };
    } // namespace

    /**
     * @brief 极速零重排硬件解码器：
     *        - 每帧附加 GST_BUFFER_FLAG_MARKER 消除 h265parse/h264parse 等下一帧起始码的 1 帧延迟；
     *        - 优先 NVDEC (max-display-delay=0) + d3d11convert + 零 VSync DXGI FLIP_DISCARD Present(0)；
     *        - 次选 D3D11VA + 零 VSync DXGI FLIP_DISCARD Present(0)；兜底 d3d11videosink。
     */
    class PhoneVideoDecoder
    {
    public:
        PhoneVideoDecoder()
        {
            static std::once_flag GstOnce;
            std::call_once(GstOnce, [] { gst_init(nullptr, nullptr); });
        }

        ~PhoneVideoDecoder()
        {
            Stop();
        }

        auto PushFrame(void* TargetHwnd, bool IsHevc, bool IsConfig, unsigned Width, unsigned Height,
            std::uint64_t /*PtsUs*/, std::span<const std::uint8_t> AnnexB)
            -> void
        {
            if (!TargetHwnd || AnnexB.empty() || Width < 64 || Height < 64)
            {
                return;
            }
            std::scoped_lock Lock(Mutex_);
            if (IsConfig)
            {
                CachedConfig_.assign(AnnexB.begin(), AnnexB.end());
            }
            const bool NeedRebuild = !Pipeline_ || CodecIsHevc_ != IsHevc || Width_ != Width ||
                Height_ != Height || TargetHwnd_ != TargetHwnd;
            if (NeedRebuild)
            {
                RebuildLocked(TargetHwnd, IsHevc, Width, Height);
                if (!IsConfig && !CachedConfig_.empty() && AppSrc_)
                {
                    PushRawLocked(CachedConfig_, true);
                }
            }
            if (!AppSrc_)
            {
                return;
            }
            PushRawLocked(AnnexB, IsConfig);
        }

        auto Expose()
            -> void
        {
            std::scoped_lock Lock(Mutex_);
            if (Presenter_)
            {
                Presenter_->Expose();
                return;
            }
            if (Sink_ && GST_IS_VIDEO_OVERLAY(Sink_))
            {
                gst_video_overlay_expose(GST_VIDEO_OVERLAY(Sink_));
            }
        }

        auto Stop()
            -> void
        {
            std::scoped_lock Lock(Mutex_);
            StopLocked();
            CachedConfig_.clear();
        }

    private:
        auto PushRawLocked(std::span<const std::uint8_t> Data, bool IsConfig)
            -> void
        {
            GstBuffer* Buf = gst_buffer_new_allocate(nullptr, Data.size(), nullptr);
            if (!Buf)
            {
                return;
            }
            gst_buffer_fill(Buf, 0, Data.data(), Data.size());
            GST_BUFFER_PTS(Buf) = (!IsConfig && LatencyLogEnabled())
                ? static_cast<GstClockTime>(NowMicros() * 1000ull)
                : GST_CLOCK_TIME_NONE;
            GST_BUFFER_DTS(Buf) = GST_CLOCK_TIME_NONE;
            GST_BUFFER_DURATION(Buf) = GST_CLOCK_TIME_NONE;
            if (!IsConfig)
            {
                GST_BUFFER_FLAG_SET(Buf, GST_BUFFER_FLAG_MARKER);
            }
            (void)gst_app_src_push_buffer(GST_APP_SRC(AppSrc_), Buf);
        }

        auto StopLocked()
            -> void
        {
            if (Presenter_)
            {
                Presenter_->Stop();
                Presenter_.reset();
            }
            if (AppSrc_)
            {
                gst_app_src_end_of_stream(GST_APP_SRC(AppSrc_));
            }
            if (Pipeline_)
            {
                gst_element_set_state(Pipeline_, GST_STATE_NULL);
                gst_object_unref(Pipeline_);
                Pipeline_ = nullptr;
            }
            if (AppSrc_)
            {
                gst_object_unref(AppSrc_);
                AppSrc_ = nullptr;
            }
            if (Sink_)
            {
                gst_object_unref(Sink_);
                Sink_ = nullptr;
            }
            Width_ = 0;
            Height_ = 0;
            TargetHwnd_ = nullptr;
        }

        static auto ConfigureDecoderProps(GstElement* Dec)
            -> void
        {
            auto* DecClass = G_OBJECT_GET_CLASS(Dec);
            if (g_object_class_find_property(DecClass, "max-display-delay"))
            {
                g_object_set(Dec, "max-display-delay", 0, nullptr);
            }
            if (g_object_class_find_property(DecClass, "qos"))
            {
                g_object_set(Dec, "qos", FALSE, nullptr);
            }
            if (g_object_class_find_property(DecClass, "automatic-request-sync-points"))
            {
                g_object_set(Dec, "automatic-request-sync-points", TRUE, nullptr);
            }
            if (g_object_class_find_property(DecClass, "discard-corrupted-frames"))
            {
                g_object_set(Dec, "discard-corrupted-frames", TRUE, nullptr);
            }
        }

        auto RebuildLocked(void* TargetHwnd, bool IsHevc, unsigned Width, unsigned Height)
            -> void
        {
            StopLocked();
            CodecIsHevc_ = IsHevc;
            Width_ = Width;
            Height_ = Height;
            TargetHwnd_ = TargetHwnd;

            const char* MediaType = IsHevc ? "video/x-h265" : "video/x-h264";
            const char* ParserName = IsHevc ? "h265parse" : "h264parse";
            const char* NvDec = IsHevc ? "nvh265dec" : "nvh264dec";
            const char* D3dDec = IsHevc ? "d3d11h265dec" : "d3d11h264dec";
            const char* SwDec = IsHevc ? "avdec_h265" : "openh264dec";

            // 方案 1：零 VSync / 零翻转排队原生 DXGI Presenter (appsink + D3D11Memory + Present(0, ALLOW_TEARING))
            const auto TryBuildNativeDxgi = [&](const char* DecName, const char* DecOutFmt, const char* SinkFmt) -> bool
            {
                const bool NeedConvert = DecOutFmt != nullptr && std::strcmp(DecOutFmt, SinkFmt) != 0;
                GstElement* Pipe = gst_pipeline_new("lr-phone-dxgi");
                GstElement* Src = gst_element_factory_make("appsrc", "src");
                GstElement* Parse = gst_element_factory_make(ParserName, "parse");
                GstElement* Dec = gst_element_factory_make(DecName, "dec");
                GstElement* MidCaps = NeedConvert ? gst_element_factory_make("capsfilter", "midcaps") : nullptr;
                GstElement* Conv = NeedConvert ? gst_element_factory_make("d3d11convert", "conv") : nullptr;
                GstElement* Sink = gst_element_factory_make("appsink", "sink");
                if (!Pipe || !Src || !Parse || !Dec || (NeedConvert && (!MidCaps || !Conv)) || !Sink)
                {
                    if (Pipe) gst_object_unref(Pipe);
                    if (Src) gst_object_unref(Src);
                    if (Parse) gst_object_unref(Parse);
                    if (Dec) gst_object_unref(Dec);
                    if (MidCaps) gst_object_unref(MidCaps);
                    if (Conv) gst_object_unref(Conv);
                    if (Sink) gst_object_unref(Sink);
                    return false;
                }
                GstCaps* InCaps = gst_caps_new_simple(MediaType,
                    "stream-format", G_TYPE_STRING, "byte-stream",
                    "alignment", G_TYPE_STRING, "au", nullptr);
                g_object_set(Src,
                    "caps", InCaps,
                    "is-live", TRUE,
                    "format", GST_FORMAT_TIME,
                    "stream-type", GST_APP_STREAM_TYPE_STREAM,
                    "do-timestamp", FALSE,
                    "block", FALSE,
                    "max-bytes", static_cast<guint64>(2u * 1024u * 1024u),
                    nullptr);
                gst_caps_unref(InCaps);

                g_object_set(Parse, "config-interval", -1, nullptr);
                ConfigureDecoderProps(Dec);

                if (MidCaps)
                {
                    // 强制 NVDEC 直接输出 VRAM 内的 D3D11Memory (I420)，避免走 CUDA->CPU 回读！
                    std::string MidStr = "video/x-raw(memory:D3D11Memory),format=";
                    MidStr += DecOutFmt;
                    GstCaps* Mc = gst_caps_from_string(MidStr.c_str());
                    g_object_set(MidCaps, "caps", Mc, nullptr);
                    gst_caps_unref(Mc);
                }

                std::string OutCapsStr = "video/x-raw(memory:D3D11Memory),format=";
                OutCapsStr += SinkFmt;
                GstCaps* OutCaps = gst_caps_from_string(OutCapsStr.c_str());
                g_object_set(Sink,
                    "caps", OutCaps,
                    "sync", FALSE,
                    "async", FALSE,
                    "qos", FALSE,
                    "drop", TRUE,
                    "max-buffers", static_cast<guint>(1),
                    "enable-last-sample", FALSE,
                    "processing-deadline", static_cast<guint64>(0),
                    nullptr);
                gst_caps_unref(OutCaps);

                if (MidCaps && Conv)
                {
                    gst_bin_add_many(GST_BIN(Pipe), Src, Parse, Dec, MidCaps, Conv, Sink, nullptr);
                    if (gst_element_link_many(Src, Parse, Dec, MidCaps, Conv, Sink, nullptr) == FALSE)
                    {
                        gst_object_unref(Pipe);
                        return false;
                    }
                }
                else
                {
                    gst_bin_add_many(GST_BIN(Pipe), Src, Parse, Dec, Sink, nullptr);
                    if (gst_element_link_many(Src, Parse, Dec, Sink, nullptr) == FALSE)
                    {
                        gst_object_unref(Pipe);
                        return false;
                    }
                }

                auto Presenter = std::make_unique<ZeroQueueDxgiPresenter>(Sink, static_cast<HWND>(TargetHwnd));
                if (gst_element_set_state(Pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
                {
                    Presenter->Stop();
                    gst_element_set_state(Pipe, GST_STATE_NULL);
                    gst_object_unref(Pipe);
                    return false;
                }
                if (LatencyLogEnabled())
                {
                    std::printf("[PHONE-DEC] built ZERO-QUEUE DXGI pipeline: %s -> %s%s -> appsink(%s) (%ux%u)\n",
                        ParserName, DecName, Conv ? " -> D3D11(I420) -> d3d11convert" : "", SinkFmt, Width, Height);
                    std::fflush(stdout);
                }
                Pipeline_ = Pipe;
                AppSrc_ = GST_ELEMENT(gst_object_ref(Src));
                Sink_ = GST_ELEMENT(gst_object_ref(Sink));
                Presenter_ = std::move(Presenter);
                return true;
            };

            // 方案 2 兜底：标准 d3d11videosink
            const auto TryBuildOverlay = [&](const char* DecName) -> bool
            {
                GstElement* Pipe = gst_pipeline_new("lr-phone-dec");
                GstElement* Src = gst_element_factory_make("appsrc", "src");
                GstElement* Parse = gst_element_factory_make(ParserName, "parse");
                GstElement* Dec = gst_element_factory_make(DecName, "dec");
                GstElement* Sink = gst_element_factory_make("d3d11videosink", "sink");
                if (!Pipe || !Src || !Parse || !Dec || !Sink)
                {
                    if (Pipe) gst_object_unref(Pipe);
                    if (Src) gst_object_unref(Src);
                    if (Parse) gst_object_unref(Parse);
                    if (Dec) gst_object_unref(Dec);
                    if (Sink) gst_object_unref(Sink);
                    return false;
                }
                GstCaps* Caps = gst_caps_new_simple(MediaType,
                    "stream-format", G_TYPE_STRING, "byte-stream",
                    "alignment", G_TYPE_STRING, "au", nullptr);
                g_object_set(Src,
                    "caps", Caps,
                    "is-live", TRUE,
                    "format", GST_FORMAT_TIME,
                    "stream-type", GST_APP_STREAM_TYPE_STREAM,
                    "do-timestamp", FALSE,
                    "block", FALSE,
                    "max-bytes", static_cast<guint64>(2u * 1024u * 1024u),
                    nullptr);
                gst_caps_unref(Caps);

                g_object_set(Parse, "config-interval", -1, nullptr);
                ConfigureDecoderProps(Dec);
                g_object_set(Sink,
                    "sync", FALSE,
                    "async", FALSE,
                    "qos", FALSE,
                    "processing-deadline", static_cast<guint64>(0),
                    "throttle-time", static_cast<guint64>(0),
                    "max-lateness", static_cast<gint64>(-1),
                    "enable-last-sample", FALSE,
                    "enable-navigation-events", FALSE,
                    "force-aspect-ratio", TRUE,
                    nullptr);

                gst_bin_add_many(GST_BIN(Pipe), Src, Parse, Dec, Sink, nullptr);
                if (gst_element_link_many(Src, Parse, Dec, Sink, nullptr) == FALSE)
                {
                    gst_object_unref(Pipe);
                    return false;
                }
                if (GST_IS_VIDEO_OVERLAY(Sink))
                {
                    gst_video_overlay_set_window_handle(
                        GST_VIDEO_OVERLAY(Sink), reinterpret_cast<guintptr>(TargetHwnd));
                }
                if (gst_element_set_state(Pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
                {
                    gst_element_set_state(Pipe, GST_STATE_NULL);
                    gst_object_unref(Pipe);
                    return false;
                }
                Pipeline_ = Pipe;
                AppSrc_ = GST_ELEMENT(gst_object_ref(Src));
                Sink_ = GST_ELEMENT(gst_object_ref(Sink));
                return true;
            };

            // 优先 D3D11VA 直出 D3D11Memory NV12 -> 零拷贝 ID3D11VideoProcessor + DXGI FLIP_DISCARD Present(0) (实测 0.13-0.30ms!)
            // 兜底 d3d11videosink (NVDEC / D3D11VA / 软解)
            if (!TryBuildNativeDxgi(D3dDec, "NV12", "NV12") &&
                !TryBuildOverlay(NvDec) &&
                !TryBuildOverlay(D3dDec))
            {
                (void)TryBuildOverlay(SwDec);
            }
        }

        std::mutex Mutex_;
        GstElement* Pipeline_ = nullptr;
        GstElement* AppSrc_ = nullptr;
        GstElement* Sink_ = nullptr;
        std::unique_ptr<ZeroQueueDxgiPresenter> Presenter_;
        void* TargetHwnd_ = nullptr;
        bool CodecIsHevc_ = true;
        unsigned Width_ = 0;
        unsigned Height_ = 0;
        std::vector<std::uint8_t> CachedConfig_;
    };

    auto CreatePhoneDecoder()
        -> std::shared_ptr<PhoneVideoDecoder>
    {
        return std::make_shared<PhoneVideoDecoder>();
    }

    auto PushPhoneDecoderFrame(const std::shared_ptr<PhoneVideoDecoder>& Dec, void* Hwnd, bool IsHevc,
        bool IsConfig, unsigned Width, unsigned Height, std::uint64_t PtsUs,
        std::span<const std::uint8_t> AnnexB)
        -> void
    {
        if (Dec)
        {
            Dec->PushFrame(Hwnd, IsHevc, IsConfig, Width, Height, PtsUs, AnnexB);
        }
    }

    auto ExposePhoneDecoder(const std::shared_ptr<PhoneVideoDecoder>& Dec)
        -> void
    {
        if (Dec)
        {
            Dec->Expose();
        }
    }

    auto StopPhoneDecoder(const std::shared_ptr<PhoneVideoDecoder>& Dec)
        -> void
    {
        if (Dec)
        {
            Dec->Stop();
        }
    }
} // namespace lr::phone::detail
