#include "HdrCapture.hpp"

#include <windows.h>
#include <timeapi.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <array>
#include <roapi.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <wrl.h>
#include <wrl/wrappers/corewrappers.h>
#include <gst/app/gstappsrc.h>
#include <gst/d3d11/gstd3d11.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

namespace lr::media
{
    namespace
    {

        using namespace ABI::Windows::Graphics::Capture;
        using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
        using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface;
        using Microsoft::WRL::ComPtr;
        using Microsoft::WRL::Wrappers::HStringReference;
        using ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
        using FrameHandler =
            __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable;

        void AttachCurrentThreadToInputDesktop() noexcept
        {
            HDESK Desk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
            if (!Desk)
                Desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_SWITCHDESKTOP);
            if (Desk)
            {
                (void)SetThreadDesktop(Desk);
                CloseDesktop(Desk);
            }
        }

        void Require(HRESULT Result)
        {
            if (FAILED(Result))
                throw std::system_error(Result, std::system_category(), "WGC or Direct3D11 operation failed");
        }

        template <class T>
        ComPtr<T> Factory(const wchar_t* Type)
        {
            ComPtr<T> Result;
            Require(
                RoGetActivationFactory(HStringReference(Type).Get(), IID_PPV_ARGS(Result.GetAddressOf())));
            return Result;
        }

        template <class T>
        void CloseRuntimeObject(const ComPtr<T>& Object)
        {
            ComPtr<ABI::Windows::Foundation::IClosable> Closable;
            if (Object && SUCCEEDED(Object.As(&Closable)))
                Closable->Close();
        }

        constexpr char CaptureShader[] = R"HLSL(
struct Vertex {
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};
Vertex vertex(uint id : SV_VertexID) {
    Vertex output;
    output.uv = float2((id << 1) & 2, id & 2);
    output.position = float4(output.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}
Texture2D screen : register(t0);
SamplerState bilinear : register(s0);
float4 pq(Vertex input) : SV_TARGET {
    // WGC scRGB is linear BT.709 with 1.0 = 80 cd/m². PQ uses a 10,000 cd/m² scale.
    const float3x3 to2020 = float3x3(0.627404, 0.329283, 0.043313,
                                    0.069097, 0.919540, 0.011362,
                                    0.016391, 0.088013, 0.895595);
    float3 nits = saturate(mul(to2020, screen.Sample(bilinear, input.uv).rgb) * 0.008);
    float3 power = pow(nits, 0.1593017578125);
    return float4(pow((0.8359375 + 18.8515625 * power) / (1.0 + 18.6875 * power), 78.84375), 1);
}
cbuffer DisplayParameters : register(b0) { float scRgbPerWhite; }
float4 sdr(Vertex input) : SV_TARGET {
    float3 rgb = max(0.0, screen.Sample(bilinear, input.uv).rgb) / scRgbPerWhite;
    float luminance = dot(rgb, float3(0.2126, 0.7152, 0.0722));
    float mapped = luminance <= 0.75 ? luminance : 0.75 + 0.25 * (1.0 - exp(-4.0 * (luminance - 0.75)));
    rgb = saturate(rgb * (mapped / max(luminance, 0.00001)));
    float3 srgb = lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - 0.055, step(0.0031308, rgb));
    return float4(srgb, 1);
}
)HLSL";

        ComPtr<ID3DBlob> Compile(const char* Entry, const char* Profile)
        {
            ComPtr<ID3DBlob> Result;
            Require(D3DCompile(CaptureShader, sizeof(CaptureShader) - 1, nullptr, nullptr, nullptr, Entry,
                Profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, Result.GetAddressOf(), nullptr));
            return Result;
        }

        struct DeviceLock
        {
            explicit DeviceLock(GstD3D11Device* Device) : Device(Device)
            {
                gst_d3d11_device_lock(Device);
            }

            ~DeviceLock()
            {
                gst_d3d11_device_unlock(Device);
            }

            GstD3D11Device* Device;
        };

        template <class T>
        void Unref(T* Object)
        {
            if (Object)
                gst_object_unref(Object);
        }

        struct ScopedCapturePriority
        {
            HANDLE Mmcss = nullptr;
            bool HighResTimer = false;

            ScopedCapturePriority() noexcept
            {
                HighResTimer = (timeBeginPeriod(1) == TIMERR_NOERROR);
                using SetMmFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
                static const auto SetMm = []() -> SetMmFn
                {
                    if (const auto Mod = LoadLibraryW(L"avrt.dll"))
                        return reinterpret_cast<SetMmFn>(GetProcAddress(Mod, "AvSetMmThreadCharacteristicsW"));
                    return nullptr;
                }();
                if (SetMm)
                {
                    DWORD Index = 0;
                    Mmcss = SetMm(L"Games", &Index);
                }
                // 使用 ABOVE_NORMAL + MMCSS "Games"：在保证微秒级 DWM 帧唤醒的同时，绝不饿死同设备上的 d3d11convert / NVENC 线程。
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            }

            ~ScopedCapturePriority() noexcept
            {
                if (HighResTimer)
                    timeEndPeriod(1);
                if (!Mmcss)
                    return;
                using RevertFn = BOOL(WINAPI*)(HANDLE);
                static const auto Revert = []() -> RevertFn
                {
                    if (const auto Mod = LoadLibraryW(L"avrt.dll"))
                        return reinterpret_cast<RevertFn>(GetProcAddress(Mod, "AvRevertMmThreadCharacteristics"));
                    return nullptr;
                }();
                if (Revert)
                    Revert(Mmcss);
            }
        };

    } // namespace

    struct WgcCapture::CaptureState
    {
        CaptureState(GstElement* App, GstElement* Pipeline, std::uintptr_t Monitor,
            std::optional<std::int64_t> Adapter, VideoConfig Quality, std::optional<float> HdrWhiteNits)
            : Source(GST_APP_SRC(gst_object_ref(App)), Unref<GstAppSrc>), Config(Quality),
              SourceHdr(HdrWhiteNits.has_value()),
              Device(Adapter
                      ? gst_d3d11_device_new_for_adapter_luid(*Adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT)
                      : gst_d3d11_device_new(0, D3D11_CREATE_DEVICE_BGRA_SUPPORT),
                  Unref<GstD3D11Device>),
              Buffers(nullptr, Unref<GstBufferPool>)
        {
            auto* Native = gst_d3d11_device_get_device_handle(Device.get());
            Context = gst_d3d11_device_get_device_context_handle(Device.get());
            ComPtr<IDXGIDevice> Dxgi;
            Require(Native->QueryInterface(IID_PPV_ARGS(Dxgi.GetAddressOf())));
            // 在 3A 游戏 99% GPU 负载下，提升采集与色彩转换队列的 GPU 调度优先级以防饥饿。
            Dxgi->SetGPUThreadPriority(7);

            const auto Handle = Monitor ? reinterpret_cast<HMONITOR>(Monitor)
                                        : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
            CurrentMonitor = Handle;

            // SDR 模式优先启用原生 DXGI Desktop Duplication 局部动态渲染（GetFrameDirtyRects + GetFrameMoveRects）：
            // 由专属高优先级 DxgiThread 单线程执行 SetThreadDesktop + DuplicateOutput + AcquireNextFrame，
            // 彻底消除跨线程持有 IDXGIOutputDuplication 在 Session 1 服务中触发的 E_ACCESSDENIED 静默失败。
            if (!SourceHdr)
            {
                std::unique_lock Lock(Mutex);
                DxgiInitDone = false;
                DxgiInitOk = false;
                DxgiThread = std::jthread([this, Handle](std::stop_token Stop)
                {
                    RunDxgiLoop(Stop, Handle);
                });
                SwitchCv.wait(Lock, [this] { return DxgiInitDone || Stopped.load(); });
                if (DxgiInitOk)
                {
                    UsesDxgi = true;
                }
                else
                {
                    Lock.unlock();
                    StopDxgiThread();
                }
            }
            if (!UsesDxgi)
            {
                boolean Supported = false;
                Require(Factory<IGraphicsCaptureSessionStatics>(
                    RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureSession)
                        ->IsSupported(&Supported));
                if (!Supported)
                    throw std::runtime_error("Windows Graphics Capture is unavailable");
                ComPtr<IInspectable> Inspectable;
                Require(CreateDirect3D11DeviceFromDXGIDevice(Dxgi.Get(), Inspectable.GetAddressOf()));
                Require(Inspectable.As(&Direct3dDevice));
                InitWgcForMonitor(Handle);
            }

            const bool Hdr = Config.Color == VideoColor::Hdr10;
            if (HdrWhiteNits)
                ConfigureHdr(Native, *HdrWhiteNits, Hdr);
            RebuildPoolAndCaps(Pipeline);
        }

        void RebuildPoolAndCaps(GstElement* Pipeline = nullptr)
        {
            const bool Hdr = Config.Color == VideoColor::Hdr10;
            gst_video_info_set_format(&Layout, Hdr ? GST_VIDEO_FORMAT_RGB10A2_LE : GST_VIDEO_FORMAT_BGRA,
                SourceHdr ? Config.MaxWidth : static_cast<unsigned>(Dimensions.Width),
                SourceHdr ? Config.MaxHeight : static_cast<unsigned>(Dimensions.Height));
            Layout.fps_n = static_cast<gint>(Config.Fps);
            Layout.fps_d = 1;
            if (Hdr)
            {
                Layout.colorimetry = {GST_VIDEO_COLOR_RANGE_0_255, GST_VIDEO_COLOR_MATRIX_RGB,
                    GST_VIDEO_TRANSFER_SMPTE2084, GST_VIDEO_COLOR_PRIMARIES_BT2020};
            }
            else
            {
                gst_video_colorimetry_from_string(&Layout.colorimetry, "sRGB");
            }
            auto Caps = CaptureCaps();
            {
                std::scoped_lock PushGuard(PushMutex);
                gst_app_src_set_caps(Source.get(), Caps.get());
            }

            if (Buffers)
                gst_buffer_pool_set_active(Buffers.get(), FALSE);
            Buffers.reset(gst_d3d11_buffer_pool_new(Device.get()));
            auto* BufferConfig = gst_buffer_pool_get_config(Buffers.get());
            gst_buffer_pool_config_set_params(BufferConfig, Caps.get(), static_cast<guint>(Layout.size),
                SourceHdr ? 4 : 6, SourceHdr ? 8 : 14);
            auto* Parameters = gst_d3d11_allocation_params_new(Device.get(), &Layout,
                GST_D3D11_ALLOCATION_FLAG_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0);
            gst_buffer_pool_config_set_d3d11_allocation_params(BufferConfig, Parameters);
            gst_d3d11_allocation_params_free(Parameters);
            if (!gst_buffer_pool_set_config(Buffers.get(), BufferConfig) ||
                !gst_buffer_pool_set_active(Buffers.get(), TRUE))
            {
                throw std::runtime_error("capture texture pool initialization failed");
            }
            if (Pipeline)
            {
                auto* PipelineContext = gst_d3d11_context_new(Device.get());
                gst_element_set_context(Pipeline, PipelineContext);
                gst_context_unref(PipelineContext);
            }
            if (!DownstreamProbeId)
            {
                if (auto* SrcPad = gst_element_get_static_pad(GST_ELEMENT(Source.get()), "src"))
                {
                    DownstreamProbeId = gst_pad_add_probe(
                        SrcPad, GST_PAD_PROBE_TYPE_BUFFER,
                        +[](GstPad*, GstPadProbeInfo*, gpointer Data) -> GstPadProbeReturn
                        {
                            static_cast<CaptureState*>(Data)->DownstreamReady.store(true, std::memory_order_release);
                            return GST_PAD_PROBE_REMOVE;
                        },
                        this, nullptr);
                    gst_object_unref(SrcPad);
                }
            }
        }

        void InitWgcForMonitor(HMONITOR Handle)
        {
            auto Interop = Factory<IGraphicsCaptureItemInterop>(
                RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem);
            ComPtr<IGraphicsCaptureItem> Item;
            if (FAILED(Interop->CreateForMonitor(Handle, IID_PPV_ARGS(Item.GetAddressOf()))))
            {
                const auto Primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
                if (Handle && Handle != Primary)
                    throw std::runtime_error("WGC monitor capture unavailable for requested display");
                Require(Interop->CreateForMonitor(Primary, IID_PPV_ARGS(Item.GetAddressOf())));
            }
            Require(Item->get_Size(&Dimensions));
            if (Dimensions.Width <= 0 || Dimensions.Height <= 0)
                throw std::runtime_error("WGC display size is unavailable");
            const auto PoolFactory = Factory<IDirect3D11CaptureFramePoolStatics2>(
                RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool);
            const auto PixelFormat = SourceHdr
                ? ABI::Windows::Graphics::DirectX::DirectXPixelFormat_R16G16B16A16Float
                : ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized;
            Require(PoolFactory->CreateFreeThreaded(Direct3dDevice.Get(), PixelFormat, 3, Dimensions,
                Pool.GetAddressOf()));
            Require(Pool->CreateCaptureSession(Item.Get(), Session.GetAddressOf()));
            ComPtr<IGraphicsCaptureSession2> Cursor;
            if (SUCCEEDED(Session.As(&Cursor)))
                Cursor->put_IsCursorCaptureEnabled(CursorVisible);
            ComPtr<IGraphicsCaptureSession3> Border;
            if (SUCCEEDED(Session.As(&Border)))
                Border->put_IsBorderRequired(false);
            ComPtr<IGraphicsCaptureSession5> Cadence;
            if (SUCCEEDED(Session.As(&Cadence)))
                Cadence->put_MinUpdateInterval({0});
        }

        bool TryInitDxgiDuplication(HMONITOR Handle, bool AllowPrimaryFallback = true)
        {
            AttachCurrentThreadToInputDesktop();
            auto* NvencNative = gst_d3d11_device_get_device_handle(Device.get());
            ComPtr<IDXGIDevice> NvencDxgi;
            if (!NvencNative || FAILED(NvencNative->QueryInterface(IID_PPV_ARGS(NvencDxgi.GetAddressOf()))))
                return false;
            ComPtr<IDXGIAdapter> NvencAdapter;
            if (FAILED(NvencDxgi->GetAdapter(NvencAdapter.GetAddressOf())))
                return false;
            DXGI_ADAPTER_DESC NvencAdapterDesc{};
            if (FAILED(NvencAdapter->GetDesc(&NvencAdapterDesc)))
                return false;

            // 先在 NVENC 所在显卡查找（单显卡/独显直连零拷贝），找不到再遍历全部 DXGI 显卡（兼容双显卡笔记本核显屏 + 独显 NVENC + SudoVDA）
            ComPtr<IDXGIAdapter1> FoundAdapter;
            ComPtr<IDXGIOutput> Matched;
            DXGI_OUTPUT_DESC MatchedDesc{};
            bool SameAdapter = false;

            auto ScanAdapter = [&](IDXGIAdapter* Candidate, bool IsNvencAdapter, HMONITOR Wanted) -> bool
            {
                for (UINT Idx = 0;; ++Idx)
                {
                    ComPtr<IDXGIOutput> Output;
                    if (Candidate->EnumOutputs(Idx, Output.GetAddressOf()) == DXGI_ERROR_NOT_FOUND)
                        break;
                    DXGI_OUTPUT_DESC Desc{};
                    if (FAILED(Output->GetDesc(&Desc)) || !Desc.AttachedToDesktop)
                        continue;
                    if (Wanted == nullptr || Desc.Monitor == Wanted)
                    {
                        Matched = Output;
                        MatchedDesc = Desc;
                        SameAdapter = IsNvencAdapter;
                        return true;
                    }
                }
                return false;
            };

            auto FindOnAllAdapters = [&](HMONITOR Wanted) -> bool
            {
                // 每次都新建 DXGI Factory 枚举（避免旧 IDXGIDevice->GetAdapter 缓存过期输出列表，
                // 确保新建 SudoVDA 扩展虚拟屏挂载后立即在同一 GPU 上零拷贝发现！）
                ComPtr<IDXGIFactory1> Factory;
                if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(Factory.GetAddressOf()))))
                {
                    for (UINT AIdx = 0;; ++AIdx)
                    {
                        ComPtr<IDXGIAdapter1> Cand;
                        if (Factory->EnumAdapters1(AIdx, Cand.GetAddressOf()) == DXGI_ERROR_NOT_FOUND)
                            break;
                        DXGI_ADAPTER_DESC1 CandDesc{};
                        if (FAILED(Cand->GetDesc1(&CandDesc)))
                            continue;
                        const bool IsSame = CandDesc.AdapterLuid.LowPart == NvencAdapterDesc.AdapterLuid.LowPart &&
                            CandDesc.AdapterLuid.HighPart == NvencAdapterDesc.AdapterLuid.HighPart;
                        if (ScanAdapter(Cand.Get(), IsSame, Wanted))
                        {
                            if (!IsSame)
                                FoundAdapter = Cand;
                            return true;
                        }
                    }
                }
                return ScanAdapter(NvencAdapter.Get(), true, Wanted);
            };

            if (!FindOnAllAdapters(Handle))
            {
                if (Handle != nullptr && !AllowPrimaryFallback)
                    return false;
                if (Handle != nullptr)
                    (void)FindOnAllAdapters(nullptr);
            }
            if (!Matched)
                return false;

            ComPtr<IDXGIOutput1> Output1;
            if (FAILED(Matched.As(&Output1)))
                return false;

            auto CreateDedicatedCaptureDevice = [&](IDXGIAdapter* Adapter, ComPtr<ID3D11Device>& OutDev,
                                                    ComPtr<ID3D11DeviceContext>& OutCtx) -> bool
            {
                const D3D_FEATURE_LEVEL Levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
                const HRESULT DevHr = D3D11CreateDevice(Adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, Levels, static_cast<UINT>(std::size(Levels)),
                    D3D11_SDK_VERSION, OutDev.ReleaseAndGetAddressOf(), nullptr, OutCtx.ReleaseAndGetAddressOf());
                if (FAILED(DevHr))
                    return false;
                ComPtr<IDXGIDevice> CapDxgi;
                if (SUCCEEDED(OutDev.As(&CapDxgi)))
                    CapDxgi->SetGPUThreadPriority(7);
                return true;
            };

            ComPtr<IDXGIOutputDuplication> Dupl;
            HRESULT DuplHr = E_FAIL;
            auto TryDuplicate = [&](ID3D11Device* Dev, int MaxAttempts = 6) -> HRESULT
            {
                HRESULT Hr = E_FAIL;
                for (int Attempt = 0; Attempt < MaxAttempts; ++Attempt)
                {
                    AttachCurrentThreadToInputDesktop();
                    Hr = Output1->DuplicateOutput(Dev, Dupl.ReleaseAndGetAddressOf());
                    if (SUCCEEDED(Hr))
                        return Hr;
                    // DXGI_ERROR_UNSUPPORTED 属于永久性跨显卡不支持，绝不浪费 240ms 重试以免切屏超时失步。
                    if (Hr != E_ACCESSDENIED && Hr != DXGI_ERROR_NOT_CURRENTLY_AVAILABLE &&
                        Hr != DXGI_ERROR_SESSION_DISCONNECTED)
                    {
                        break;
                    }
                    if (Attempt + 1 < MaxAttempts)
                        std::this_thread::sleep_for(std::chrono::milliseconds(30));
                }
                return Hr;
            };

            // 关键解耦：严禁在 NVENC 使用的同一个 ID3D11Device (NvencNative) 上创建 IDXGIOutputDuplication！
            // 同设备 DuplicateOutput 会让 NVIDIA WDDM 驱动把 NvEncLockBitstream 与 DWM VSync 帧锁串行化（单帧从 2ms 暴涨至 19ms 并堆满 5~6 帧异步环）。
            // 始终在同一显卡（或输出显卡）创建独立采集 ID3D11Device，通过双缓冲 SharedTexture + ID3D11Fence GPU 异步围栏零拷贝桥接至 NVENC！
            ComPtr<ID3D11Device> CapDev;
            ComPtr<ID3D11DeviceContext> CapCtx;
            if (SameAdapter)
            {
                if (!CreateDedicatedCaptureDevice(NvencAdapter.Get(), CapDev, CapCtx))
                    return false;
                DuplHr = TryDuplicate(CapDev.Get(), 6);
            }
            else
            {
                // 优先单次尝试在 NVENC 所在显卡上用独立采集设备直采 IDD/SudoVDA 虚拟屏（不重试 DXGI_ERROR_UNSUPPORTED）
                if (CreateDedicatedCaptureDevice(NvencAdapter.Get(), CapDev, CapCtx))
                {
                    DuplHr = TryDuplicate(CapDev.Get(), 1);
                    if (SUCCEEDED(DuplHr))
                        SameAdapter = true;
                }
                if (FAILED(DuplHr))
                {
                    if (!CreateDedicatedCaptureDevice(FoundAdapter.Get(), CapDev, CapCtx))
                        return false;
                    DuplHr = TryDuplicate(CapDev.Get(), 6);
                }
            }
            if (FAILED(DuplHr))
                return false;

            const int W = MatchedDesc.DesktopCoordinates.right - MatchedDesc.DesktopCoordinates.left;
            const int H = MatchedDesc.DesktopCoordinates.bottom - MatchedDesc.DesktopCoordinates.top;
            if (W <= 0 || H <= 0)
                return false;

            DeviceLock Lock(Device.get());
            DxgiDupl = std::move(Dupl);
            DxgiSameAdapter = SameAdapter;
            DxgiUseStagingBridge = false;
            DxgiCapDev = std::move(CapDev);
            DxgiCapCtx = std::move(CapCtx);
            CurrentMonitor = MatchedDesc.Monitor;
            CurrentMonitorRect = MatchedDesc.DesktopCoordinates;
            Dimensions = {W, H};
            CanvasInitialized = false;
            CanvasDirtyFull = false;
            SeededStaticFrame = false;
            MoveScratch.Reset();
            CanvasTex.Reset();
            for (auto& T : SharedSrcRing)
                T.Reset();
            for (auto& T : SharedDstRing)
                T.Reset();
            CapCtx4.Reset();
            NvencCtx4.Reset();
            CapFence.Reset();
            NvencFence.Reset();
            SharedFenceValue = 0;
            SharedRingIndex = 0;
            StagingSrcTex.Reset();

            D3D11_TEXTURE2D_DESC CanvasDesc{};
            CanvasDesc.Width = static_cast<UINT>(W);
            CanvasDesc.Height = static_cast<UINT>(H);
            CanvasDesc.MipLevels = 1;
            CanvasDesc.ArraySize = 1;
            CanvasDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            CanvasDesc.SampleDesc.Count = 1;
            CanvasDesc.Usage = D3D11_USAGE_DEFAULT;
            CanvasDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (!SameAdapter)
            {
                if (FAILED(DxgiCapDev->CreateTexture2D(&CanvasDesc, nullptr, CanvasTex.ReleaseAndGetAddressOf())))
                {
                    DxgiDupl.Reset();
                    return false;
                }
            }

            // 独立采集设备与 NVENC 设备间建立双缓冲零拷贝共享纹理环 + GPU 异步 ID3D11Fence（杜绝单纹理覆盖撕裂与跨队列气泡）
            auto TryOpenLegacySharedRing = [&]() -> bool
            {
                D3D11_TEXTURE2D_DESC LegacyDesc = CanvasDesc;
                LegacyDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
                for (std::size_t Slot = 0; Slot < SharedSrcRing.size(); ++Slot)
                {
                    if (FAILED(DxgiCapDev->CreateTexture2D(&LegacyDesc, nullptr,
                            SharedSrcRing[Slot].ReleaseAndGetAddressOf())))
                    {
                        for (auto& T : SharedSrcRing) T.Reset();
                        for (auto& T : SharedDstRing) T.Reset();
                        return false;
                    }
                    ComPtr<IDXGIResource> SharedRes;
                    HANDLE SharedHandle = nullptr;
                    if (FAILED(SharedSrcRing[Slot].As(&SharedRes)) ||
                        FAILED(SharedRes->GetSharedHandle(&SharedHandle)) || !SharedHandle ||
                        FAILED(NvencNative->OpenSharedResource(
                            SharedHandle, IID_PPV_ARGS(SharedDstRing[Slot].ReleaseAndGetAddressOf()))))
                    {
                        for (auto& T : SharedSrcRing) T.Reset();
                        for (auto& T : SharedDstRing) T.Reset();
                        return false;
                    }
                }
                return true;
            };
            auto TryOpenNtSharedRing = [&]() -> bool
            {
                ComPtr<ID3D11Device1> NvencDev1;
                if (FAILED(NvencNative->QueryInterface(IID_PPV_ARGS(NvencDev1.GetAddressOf()))))
                    return false;
                D3D11_TEXTURE2D_DESC NtDesc = CanvasDesc;
                NtDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
                for (std::size_t Slot = 0; Slot < SharedSrcRing.size(); ++Slot)
                {
                    if (FAILED(DxgiCapDev->CreateTexture2D(&NtDesc, nullptr,
                            SharedSrcRing[Slot].ReleaseAndGetAddressOf())))
                    {
                        for (auto& T : SharedSrcRing) T.Reset();
                        for (auto& T : SharedDstRing) T.Reset();
                        return false;
                    }
                    ComPtr<IDXGIResource1> SharedRes1;
                    HANDLE NtHandle = nullptr;
                    bool Ready = false;
                    if (SUCCEEDED(SharedSrcRing[Slot].As(&SharedRes1)) &&
                        SUCCEEDED(SharedRes1->CreateSharedHandle(
                            nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &NtHandle)) &&
                        NtHandle)
                    {
                        Ready = SUCCEEDED(NvencDev1->OpenSharedResource1(
                            NtHandle, IID_PPV_ARGS(SharedDstRing[Slot].ReleaseAndGetAddressOf())));
                        CloseHandle(NtHandle);
                    }
                    if (!Ready)
                    {
                        for (auto& T : SharedSrcRing) T.Reset();
                        for (auto& T : SharedDstRing) T.Reset();
                        return false;
                    }
                }
                return true;
            };

            const bool SharedReady = TryOpenLegacySharedRing() || TryOpenNtSharedRing();
            if (SharedReady)
            {
                // 建立跨设备 GPU-to-GPU 异步围栏（无 CPU 等待），确保 NvencCtx 严格在 CapCtx CopyResource 完成后读取同一槽位。
                ComPtr<ID3D11Device5> CapDev5;
                ComPtr<ID3D11Device5> NvencDev5;
                if (SUCCEEDED(DxgiCapDev.As(&CapDev5)) &&
                    SUCCEEDED(NvencNative->QueryInterface(IID_PPV_ARGS(NvencDev5.GetAddressOf()))) &&
                    SUCCEEDED(DxgiCapCtx.As(&CapCtx4)) &&
                    SUCCEEDED(Context->QueryInterface(IID_PPV_ARGS(NvencCtx4.GetAddressOf()))))
                {
                    ComPtr<ID3D11Fence> SrcFence;
                    HANDLE FenceHandle = nullptr;
                    if (SUCCEEDED(CapDev5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(SrcFence.GetAddressOf()))) &&
                        SUCCEEDED(SrcFence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &FenceHandle)) &&
                        FenceHandle)
                    {
                        ComPtr<ID3D11Fence> DstFence;
                        if (SUCCEEDED(NvencDev5->OpenSharedFence(FenceHandle, IID_PPV_ARGS(DstFence.GetAddressOf()))))
                        {
                            CapFence = std::move(SrcFence);
                            NvencFence = std::move(DstFence);
                        }
                        CloseHandle(FenceHandle);
                    }
                }
            }
            else
            {
                if (!CanvasTex &&
                    FAILED(DxgiCapDev->CreateTexture2D(&CanvasDesc, nullptr, CanvasTex.ReleaseAndGetAddressOf())))
                {
                    DxgiDupl.Reset();
                    return false;
                }
                D3D11_TEXTURE2D_DESC StagingDesc = CanvasDesc;
                StagingDesc.Usage = D3D11_USAGE_STAGING;
                StagingDesc.BindFlags = 0;
                StagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(DxgiCapDev->CreateTexture2D(&StagingDesc, nullptr, StagingSrcTex.ReleaseAndGetAddressOf())) ||
                    FAILED(NvencNative->CreateTexture2D(&CanvasDesc, nullptr, SharedDstRing[0].ReleaseAndGetAddressOf())))
                {
                    DxgiDupl.Reset();
                    CanvasTex.Reset();
                    StagingSrcTex.Reset();
                    SharedDstRing[0].Reset();
                    return false;
                }
                DxgiUseStagingBridge = true;
            }
            return true;
        }

        ~CaptureState()
        {
            StopDxgiThread();
            StopPacer();
            CloseRuntimeObject(Session);
            CloseRuntimeObject(Pool);
            Session.Reset();
            Pool.Reset();
            DxgiDupl.Reset();
            CanvasTex.Reset();
            MoveScratch.Reset();
            for (auto& T : SharedSrcRing)
                T.Reset();
            for (auto& T : SharedDstRing)
                T.Reset();
            CapCtx4.Reset();
            NvencCtx4.Reset();
            CapFence.Reset();
            NvencFence.Reset();
            StagingSrcTex.Reset();
            DxgiCapCtx.Reset();
            DxgiCapDev.Reset();
        }

        std::unique_ptr<GstCaps, decltype(&gst_caps_unref)> CaptureCaps() const
        {
            std::unique_ptr<GstCaps, decltype(&gst_caps_unref)> Caps(gst_video_info_to_caps(&Layout),
                gst_caps_unref);
            gst_caps_set_features(Caps.get(), 0,
                gst_caps_features_new(GST_CAPS_FEATURE_MEMORY_D3D11_MEMORY, nullptr));
            return Caps;
        }

        void ConfigureHdr(ID3D11Device* Native, float SdrWhiteNits, bool Hdr)
        {
            const auto Vs = Compile("vertex", "vs_5_0");
            const auto Ps = Compile(Hdr ? "pq" : "sdr", "ps_5_0");
            Require(Native->CreateVertexShader(Vs->GetBufferPointer(), Vs->GetBufferSize(), nullptr,
                Vertex.GetAddressOf()));
            Require(Native->CreatePixelShader(Ps->GetBufferPointer(), Ps->GetBufferSize(), nullptr,
                Pixel.GetAddressOf()));
            D3D11_SAMPLER_DESC SamplerInfo{};
            SamplerInfo.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            SamplerInfo.AddressU = SamplerInfo.AddressV = SamplerInfo.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            SamplerInfo.ComparisonFunc = D3D11_COMPARISON_NEVER;
            SamplerInfo.MaxLOD = D3D11_FLOAT32_MAX;
            Require(Native->CreateSamplerState(&SamplerInfo, Sampler.GetAddressOf()));
            if (!Hdr)
            {
                const float Parameters[] = {SdrWhiteNits / 80.f, 0, 0, 0};
                const D3D11_BUFFER_DESC Description{sizeof(Parameters), D3D11_USAGE_IMMUTABLE,
                    D3D11_BIND_CONSTANT_BUFFER};
                const D3D11_SUBRESOURCE_DATA Data{Parameters, 0, 0};
                Require(Native->CreateBuffer(&Description, &Data, WhiteLevel.GetAddressOf()));
            }

            D3D11_TEXTURE2D_DESC Copy{};
            Copy.Width = static_cast<UINT>(Dimensions.Width);
            Copy.Height = static_cast<UINT>(Dimensions.Height);
            Copy.MipLevels = Copy.ArraySize = Copy.SampleDesc.Count = 1;
            Copy.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            Copy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            Require(Native->CreateTexture2D(&Copy, nullptr, SampleTexture.GetAddressOf()));
            Require(
                Native->CreateShaderResourceView(SampleTexture.Get(), nullptr, SampleView.GetAddressOf()));
        }

        void Draw(ID3D11Texture2D* Frame, ID3D11RenderTargetView* Target)
        {
            DeviceLock Lock(Device.get());
            D3D11_TEXTURE2D_DESC FrameDesc{};
            Frame->GetDesc(&FrameDesc);
            ComPtr<ID3D11ShaderResourceView> DirectView;
            ID3D11ShaderResourceView* Resource = SampleView.Get();
            if ((FrameDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0 &&
                SUCCEEDED(gst_d3d11_device_get_device_handle(Device.get())
                              ->CreateShaderResourceView(Frame, nullptr, DirectView.GetAddressOf())))
            {
                Resource = DirectView.Get();
            }
            else
            {
                Context->CopyResource(SampleTexture.Get(), Frame);
            }
            D3D11_VIEWPORT Viewport{0, 0, static_cast<float>(Config.MaxWidth),
                static_cast<float>(Config.MaxHeight), 0, 1};
            Context->RSSetViewports(1, &Viewport);
            Context->RSSetState(nullptr);
            Context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
            Context->OMSetDepthStencilState(nullptr, 0);
            Context->IASetInputLayout(nullptr);
            Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            Context->VSSetShader(Vertex.Get(), nullptr, 0);
            Context->GSSetShader(nullptr, nullptr, 0);
            Context->PSSetShader(Pixel.Get(), nullptr, 0);
            auto* Sampling = Sampler.Get();
            auto* Parameters = WhiteLevel.Get();
            Context->PSSetConstantBuffers(0, 1, &Parameters);
            Context->PSSetSamplers(0, 1, &Sampling);
            Context->PSSetShaderResources(0, 1, &Resource);
            Context->OMSetRenderTargets(1, &Target, nullptr);
            Context->Draw(3, 0);
            Resource = nullptr;
            Context->PSSetShaderResources(0, 1, &Resource);
            Context->OMSetRenderTargets(0, nullptr, nullptr);
        }

        void Receive(IDirect3D11CaptureFramePool* Frames)
        {
            GstBuffer* ToPush = nullptr;
            {
                std::scoped_lock Guard(Mutex);
                if (Stopped)
                    return;
                ComPtr<IDirect3D11CaptureFrame> Frame;
                Require(Frames->TryGetNextFrame(Frame.GetAddressOf()));
                if (!Frame)
                    return;
                // 清空 WGC 缓冲池中积压的旧帧，始终只采集合成器最新一帧，彻底消除 2~3 帧排队延迟。
                for (;;)
                {
                    ComPtr<IDirect3D11CaptureFrame> Newer;
                    if (FAILED(Frames->TryGetNextFrame(Newer.GetAddressOf())) || !Newer)
                        break;
                    CloseRuntimeObject(Frame);
                    Frame = std::move(Newer);
                }

                struct FrameRelease
                {
                    const ComPtr<IDirect3D11CaptureFrame>& Frame;

                    ~FrameRelease()
                    {
                        CloseRuntimeObject(Frame);
                    }
                } Release{Frame};

                const auto Now = Clock::now();
                const auto Period = std::chrono::nanoseconds(1000000000 / Config.Fps);
                // 仅在目标帧率低于 120Hz 时做限帧，并留出 1/3 帧周期容差防止 DWM 正常 ±2ms 调度抖动误杀真实运动帧。
                if (Config.Fps < 120 && Next > Now + Period / 3)
                    return;
                ABI::Windows::Graphics::SizeInt32 Size{};
                Require(Frame->get_ContentSize(&Size));
                if (Size.Width != Dimensions.Width || Size.Height != Dimensions.Height)
                    throw std::runtime_error("WGC display mode changed");
                ComPtr<IDirect3DSurface> Surface;
                Require(Frame->get_Surface(Surface.GetAddressOf()));
                ComPtr<IDirect3DDxgiInterfaceAccess> Access;
                Require(Surface.As(&Access));
                ComPtr<ID3D11Texture2D> Texture;
                Require(Access->GetInterface(IID_PPV_ARGS(Texture.GetAddressOf())));
                GstBufferPoolAcquireParams Params{};
                Params.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT;
                GstBuffer* Raw = nullptr;
                if (gst_buffer_pool_acquire_buffer(Buffers.get(), &Raw, &Params) != GST_FLOW_OK)
                    return;
                Next = SourceHdr ? std::max(Now, Next + Period) : (Next < Now - Period ? Now : Next) + Period;
                std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)> Output(Raw, gst_buffer_unref);
                auto* Memory = gst_buffer_peek_memory(Output.get(), 0);
                if (SourceHdr)
                {
                    auto* Target = gst_d3d11_memory_get_render_target_view(GST_D3D11_MEMORY_CAST(Memory), 0);
                    if (!Target)
                        throw std::runtime_error("HDR render target unavailable");
                    Draw(Texture.Get(), Target);
                }
                else
                {
                    GstMapInfo Map{};
                    if (!gst_memory_map(Memory, &Map, static_cast<GstMapFlags>(GST_MAP_WRITE | GST_MAP_D3D11)))
                    {
                        throw std::runtime_error("WGC copy target unavailable");
                    }
                    {
                        DeviceLock Lock(Device.get());
                        Context->CopySubresourceRegion(reinterpret_cast<ID3D11Texture2D*>(Map.data),
                            gst_d3d11_memory_get_subresource_index(GST_D3D11_MEMORY_CAST(Memory)), 0, 0, 0,
                            Texture.Get(), 0, nullptr);
                    }
                    gst_memory_unmap(Memory, &Map);
                }
                GST_BUFFER_DURATION(Output.get()) = static_cast<GstClockTime>(Period.count());
                if (!SourceHdr)
                    LastFrame.reset(gst_buffer_ref(Output.get()));
                LastPush = Now;
                ToPush = Output.release();
            }
            if (ToPush)
                PushBufferSerialized(ToPush);
        }

        GstBuffer* TakeReplayFrameLocked()
        {
            if (Stopped || !LastFrame)
                return nullptr;
            auto* Replay = gst_buffer_copy(LastFrame.get());
            if (!Replay)
                return nullptr;
            const auto Now = Clock::now();
            const auto Period = std::chrono::nanoseconds(1000000000 / Config.Fps);
            GST_BUFFER_PTS(Replay) = GST_CLOCK_TIME_NONE;
            GST_BUFFER_DTS(Replay) = GST_CLOCK_TIME_NONE;
            GST_BUFFER_DURATION(Replay) = static_cast<GstClockTime>(Period.count());
            LastPush = Now;
            // 不推进 Next，确保紧随其后到达的真实 WGC 运动帧永远不会被误丢弃。
            return Replay;
        }

        void StartDxgiThread()
        {
            if (!UsesDxgi)
                return;
            {
                std::scoped_lock Guard(Mutex);
                DxgiStarted = true;
            }
            SwitchCv.notify_all();
        }

        void StopDxgiThread()
        {
            {
                std::scoped_lock Guard(Mutex);
                DxgiStarted = true;
            }
            DxgiThread.request_stop();
            SwitchCv.notify_all();
            if (DxgiThread.joinable())
                DxgiThread.join();
        }

        GstBuffer* SeedStaticFrameLocked()
        {
            if (Stopped || Dimensions.Width <= 0 || Dimensions.Height <= 0 || !Buffers)
                return nullptr;
            const int W = Dimensions.Width;
            const int H = Dimensions.Height;
            std::vector<std::uint32_t> FallbackPixels;
            const void* PixelSrc = nullptr;

            HDC ScreenDc = GetDC(nullptr);
            HDC MemDc = ScreenDc ? CreateCompatibleDC(ScreenDc) : nullptr;
            BITMAPINFO Bmi{};
            Bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            Bmi.bmiHeader.biWidth = W;
            Bmi.bmiHeader.biHeight = -H;
            Bmi.bmiHeader.biPlanes = 1;
            Bmi.bmiHeader.biBitCount = 32;
            Bmi.bmiHeader.biCompression = BI_RGB;
            void* Bits = nullptr;
            HBITMAP Dib = MemDc ? CreateDIBSection(ScreenDc, &Bmi, DIB_RGB_COLORS, &Bits, nullptr, 0) : nullptr;
            if (Dib && Bits)
            {
                HGDIOBJ Old = SelectObject(MemDc, Dib);
                const bool Captured = BitBlt(MemDc, 0, 0, W, H, ScreenDc, CurrentMonitorRect.left,
                                          CurrentMonitorRect.top, SRCCOPY | CAPTUREBLT) != FALSE;
                SelectObject(MemDc, Old);
                if (Captured)
                    PixelSrc = Bits;
            }
            if (!PixelSrc)
            {
                FallbackPixels.assign(static_cast<std::size_t>(W) * static_cast<std::size_t>(H), 0xFF101216u);
                PixelSrc = FallbackPixels.data();
            }

            GstBuffer* Result = nullptr;
            GstBufferPoolAcquireParams Params{};
            Params.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT;
            GstBuffer* Raw = nullptr;
            if (gst_buffer_pool_acquire_buffer(Buffers.get(), &Raw, &Params) == GST_FLOW_OK)
            {
                std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)> Output(Raw, gst_buffer_unref);
                auto* Memory = gst_buffer_peek_memory(Output.get(), 0);
                GstMapInfo Map{};
                if (gst_memory_map(Memory, &Map, static_cast<GstMapFlags>(GST_MAP_WRITE | GST_MAP_D3D11)))
                {
                    {
                        DeviceLock Lock(Device.get());
                        auto* DstTex = reinterpret_cast<ID3D11Texture2D*>(Map.data);
                        const UINT Sub = gst_d3d11_memory_get_subresource_index(GST_D3D11_MEMORY_CAST(Memory));
                        Context->UpdateSubresource(DstTex, Sub, nullptr, PixelSrc, static_cast<UINT>(W * 4), 0);
                    }
                    gst_memory_unmap(Memory, &Map);
                    const auto Now = Clock::now();
                    const auto Period = std::chrono::nanoseconds(1000000000 / std::max(1u, Config.Fps));
                    GST_BUFFER_DURATION(Output.get()) = static_cast<GstClockTime>(Period.count());
                    LastFrame.reset(gst_buffer_ref(Output.get()));
                    LastPush = Now;
                    Next = Now + Period;
                    Result = Output.release();
                }
            }
            if (Dib)
                DeleteObject(Dib);
            if (MemDc)
                DeleteDC(MemDc);
            if (ScreenDc)
                ReleaseDC(nullptr, ScreenDc);
            return Result;
        }

        void RunDxgiLoop(std::stop_token Stop, HMONITOR InitialMonitor)
        {
            AttachCurrentThreadToInputDesktop();
            ScopedCapturePriority Priority;
            const bool AllowFallback = (InitialMonitor == nullptr);
            {
                bool Ready = false;
                for (int Attempt = 0; Attempt < (AllowFallback ? 1 : 8) && !Stop.stop_requested() && !Stopped; ++Attempt)
                {
                    {
                        std::scoped_lock Guard(Mutex);
                        Ready = TryInitDxgiDuplication(InitialMonitor, AllowFallback);
                    }
                    if (Ready)
                        break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                }
                std::scoped_lock Guard(Mutex);
                DxgiInitOk = Ready;
                DxgiInitDone = true;
            }
            SwitchCv.notify_all();
            if (!DxgiInitOk)
                return;

            // 等待 Endpoint::Start() 将管线切入 PLAYING 并调用 WgcCapture::Start() 后再开始推帧
            {
                std::unique_lock Lock(Mutex);
                SwitchCv.wait(Lock, [this, &Stop] { return DxgiStarted || Stopped.load() || Stop.stop_requested(); });
                if (Stopped.load() || Stop.stop_requested())
                    return;
            }

            std::vector<std::uint8_t> MetaBuf;
            MetaBuf.reserve(64 * 1024);
            auto FirstFrameWaitSince = Clock::now();

            while (!Stop.stop_requested() && !Stopped)
            {
                // 检查是否有热切显示器请求（<15ms 零重连切换桌面/副屏）
                if (const auto SwitchTo = PendingMonitor.exchange(0, std::memory_order_acq_rel); SwitchTo != 0)
                {
                    bool Ok = false;
                    GstBuffer* Immediate = nullptr;
                    {
                        std::scoped_lock Guard(Mutex);
                        DxgiDupl.Reset();
                        LastFrame.reset();
                        Ok = TryInitDxgiDuplication(reinterpret_cast<HMONITOR>(SwitchTo), false);
                        if (Ok)
                        {
                            RebuildPoolAndCaps(nullptr);
                            // 切屏瞬间立即从新显示器注入首帧，确保新建静止扩展屏 <25ms 秒出画
                            Immediate = SeedStaticFrameLocked();
                            if (Immediate)
                                SeededStaticFrame = true;
                        }
                        else
                        {
                            (void)TryInitDxgiDuplication(CurrentMonitor, CurrentMonitor == nullptr);
                            if (DxgiDupl)
                                RebuildPoolAndCaps(nullptr);
                        }
                        FirstFrameWaitSince = Clock::now();
                        SwitchSucceeded = Ok;
                        SwitchDone = true;
                    }
                    SwitchCv.notify_all();
                    if (Immediate)
                        PushBufferSerialized(Immediate);
                }

                if (!DxgiDupl)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    std::scoped_lock Guard(Mutex);
                    if (!Stopped && !DxgiDupl)
                    {
                        if (TryInitDxgiDuplication(CurrentMonitor, CurrentMonitor == nullptr))
                        {
                            RebuildPoolAndCaps(nullptr);
                            FirstFrameWaitSince = Clock::now();
                        }
                    }
                    continue;
                }

            // 仅在冷启动首帧尚未通过 appsrc src pad（下游 d3d11convert / NVENC 正在 set_caps 编译着色器/打开 NVENC）期间
            // 主动让出 D3D11 设备锁；一旦首帧通过，DownstreamReady 永久置 true，后续全程零睡眠满血 144~240Hz 运行！
                if (!DownstreamReady.load(std::memory_order_acquire) && CanvasInitialized &&
                    gst_app_src_get_current_level_buffers(Source.get()) >= 1)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }

                DXGI_OUTDUPL_FRAME_INFO FrameInfo{};
                ComPtr<IDXGIResource> Resource;
                const UINT WaitMs = CanvasInitialized ? 2u : 20u;
                const HRESULT AcquireHr = DxgiDupl->AcquireNextFrame(WaitMs, &FrameInfo, Resource.GetAddressOf());
                if (AcquireHr == DXGI_ERROR_WAIT_TIMEOUT)
                {
                    // 若连接/切屏后目标桌面完全静止，40ms 后单次注入第 0 帧并轻触 DWM 重绘，确保零超时秒出画，后续仍走纯 DXGI 脏矩形
                    if (!CanvasInitialized && !SeededStaticFrame &&
                        Clock::now() - FirstFrameWaitSince >= std::chrono::milliseconds(40))
                    {
                        GstBuffer* Seed = nullptr;
                        {
                            std::scoped_lock Guard(Mutex);
                            if (!CanvasInitialized && !SeededStaticFrame)
                            {
                                Seed = SeedStaticFrameLocked();
                                SeededStaticFrame = true;
                            }
                        }
                        if (Seed)
                            PushBufferSerialized(Seed);
                        continue;
                    }
                    // 静止画面零显存拷贝、零编码带宽；仅在显式请求重放时补发
                    if (ReplayRequested.exchange(false, std::memory_order_acq_rel))
                    {
                        GstBuffer* Replay = nullptr;
                        {
                            std::scoped_lock Guard(Mutex);
                            Replay = TakeReplayFrameLocked();
                        }
                        if (Replay)
                            PushBufferSerialized(Replay);
                    }
                    continue;
                }
                if (FAILED(AcquireHr))
                {
                    AttachCurrentThreadToInputDesktop();
                    {
                        std::scoped_lock Guard(Mutex);
                        DxgiDupl.Reset();
                        CanvasInitialized = false;
                        SeededStaticFrame = false;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    continue;
                }

                struct FrameGuard
                {
                    ComPtr<IDXGIOutputDuplication> Dupl;
                    void ReleaseNow() noexcept
                    {
                        if (Dupl)
                        {
                            Dupl->ReleaseFrame();
                            Dupl.Reset();
                        }
                    }
                    ~FrameGuard() { ReleaseNow(); }
                } ReleaseGuard{DxgiDupl};

                // 始终拒绝 LastPresentTime == 0（仅鼠标指针/无桌面呈现的未初始化黑帧），防止首帧拷入黑屏或空转
                if (FrameInfo.LastPresentTime.QuadPart == 0)
                {
                    if (CanvasInitialized && ReplayRequested.exchange(false, std::memory_order_acq_rel))
                    {
                        GstBuffer* Replay = nullptr;
                        {
                            std::scoped_lock Guard(Mutex);
                            Replay = TakeReplayFrameLocked();
                        }
                        if (Replay)
                            PushBufferSerialized(Replay);
                    }
                    continue;
                }

                ComPtr<ID3D11Texture2D> AcquiredTex;
                if (FAILED(Resource.As(&AcquiredTex)))
                    continue;

                D3D11_TEXTURE2D_DESC TexDesc{};
                AcquiredTex->GetDesc(&TexDesc);
                if (static_cast<int>(TexDesc.Width) != Dimensions.Width ||
                    static_cast<int>(TexDesc.Height) != Dimensions.Height)
                {
                    AcquiredTex.Reset();
                    Resource.Reset();
                    ReleaseGuard.ReleaseNow();
                    std::scoped_lock Guard(Mutex);
                    DxgiDupl.Reset();
                    CanvasInitialized = false;
                    continue;
                }

                // 帧率门控前置到显存拷贝之前：240Hz 屏推 120Hz/60Hz 时直接零拷贝跳过多余帧，
                // 同时保留 1/4 帧周期容差，确保原生 160/165Hz VSync 轻微抖动绝不误丢帧。
                const auto GateNow = Clock::now();
                const unsigned GateThrottle = ThrottleFps.load(std::memory_order_relaxed);
                const unsigned GateFps = std::clamp(GateThrottle ? GateThrottle : Config.Fps, 1u, 240u);
                const auto GatePeriod = std::chrono::nanoseconds(1000000000 / GateFps);
                const bool GateForce = ReplayRequested.exchange(false, std::memory_order_acq_rel);
                if (!GateForce && CanvasInitialized && Next > GateNow + GatePeriod / 4)
                {
                    continue;
                }

                // 仅在跨显卡（需要 CPU/PCIe 局部脏区传输）时读取 DWM 脏矩形元数据；
                // 同卡零拷贝模式下 AcquiredTex 已是完整合成桌面，单次 VRAM 直拷比 3 次脏区重建快 3 倍且消除双 DeviceLock 争用！
                UINT MoveCount = 0;
                UINT DirtyCount = 0;
                const DXGI_OUTDUPL_MOVE_RECT* Moves = nullptr;
                const RECT* Dirties = nullptr;
                std::uint64_t DirtyArea = 0;
                const std::uint64_t FrameArea =
                    std::uint64_t{static_cast<unsigned>(Dimensions.Width)} * static_cast<unsigned>(Dimensions.Height);
                if (!DxgiSameAdapter && CanvasInitialized && FrameInfo.TotalMetadataBufferSize > 0)
                {
                    if (MetaBuf.size() < FrameInfo.TotalMetadataBufferSize)
                        MetaBuf.resize(FrameInfo.TotalMetadataBufferSize);
                    UINT MoveBytes = 0;
                    if (SUCCEEDED(DxgiDupl->GetFrameMoveRects(static_cast<UINT>(MetaBuf.size()),
                            reinterpret_cast<DXGI_OUTDUPL_MOVE_RECT*>(MetaBuf.data()), &MoveBytes)))
                    {
                        MoveCount = MoveBytes / sizeof(DXGI_OUTDUPL_MOVE_RECT);
                        Moves = reinterpret_cast<const DXGI_OUTDUPL_MOVE_RECT*>(MetaBuf.data());
                    }
                    UINT DirtyBytes = 0;
                    const UINT Offset = MoveBytes;
                    if (Offset < MetaBuf.size() &&
                        SUCCEEDED(DxgiDupl->GetFrameDirtyRects(static_cast<UINT>(MetaBuf.size() - Offset),
                            reinterpret_cast<RECT*>(MetaBuf.data() + Offset), &DirtyBytes)))
                    {
                        DirtyCount = DirtyBytes / sizeof(RECT);
                        Dirties = reinterpret_cast<const RECT*>(MetaBuf.data() + Offset);
                    }
                    for (UINT I = 0; I < DirtyCount; ++I)
                    {
                        const int L = std::clamp<int>(Dirties[I].left, 0, Dimensions.Width);
                        const int T = std::clamp<int>(Dirties[I].top, 0, Dimensions.Height);
                        const int R = std::clamp<int>(Dirties[I].right, L, Dimensions.Width);
                        const int B = std::clamp<int>(Dirties[I].bottom, T, Dimensions.Height);
                        DirtyArea += static_cast<std::uint64_t>(R - L) * static_cast<std::uint64_t>(B - T);
                    }
                }

                GstBuffer* ToPush = nullptr;
                {
                    std::scoped_lock Guard(Mutex);
                    if (Stopped)
                        break;
                    const auto Now = Clock::now();
                    const auto Period = std::chrono::nanoseconds(1000000000 / std::max(1u, Config.Fps));
                    const bool FullCopy = DxgiSameAdapter || !CanvasInitialized || (MoveCount == 0 && DirtyCount == 0) ||
                        DirtyArea * 100ull >= FrameArea * 65ull;

                    const std::size_t Slot = DxgiUseStagingBridge ? 0u : (SharedRingIndex++ % SharedSrcRing.size());
                    std::uint64_t WaitFenceVal = 0;
                    {
                        auto* CapCtx = DxgiCapCtx.Get();
                        if (DxgiSameAdapter && !DxgiUseStagingBridge)
                        {
                            // 同显卡独立采集设备：在 CapCtx 写入双缓冲共享纹理槽 + GPU 异步围栏 Signal + 立刻释放 DWM 帧锁，
                            // 完全不碰 NVENC 上下文且零撕裂、零单纹理阻塞！
                            CapCtx->CopyResource(SharedSrcRing[Slot].Get(), AcquiredTex.Get());
                            if (CapCtx4 && CapFence)
                            {
                                WaitFenceVal = ++SharedFenceValue;
                                CapCtx4->Signal(CapFence.Get(), WaitFenceVal);
                            }
                            CapCtx->Flush();
                            AcquiredTex.Reset();
                            Resource.Reset();
                            ReleaseGuard.ReleaseNow();
                            CanvasDirtyFull = true;
                            CanvasInitialized = true;
                        }
                        else
                        {
                            // 跨显卡或暂存桥模式：先在采集设备上完成脏区合成并立刻释放 DWM 帧锁（绝不在持有 DWM 帧锁时 Map 阻塞！）
                            if (FullCopy)
                            {
                                CapCtx->CopyResource(CanvasTex.Get(), AcquiredTex.Get());
                                CanvasInitialized = true;
                            }
                            else
                            {
                                if (MoveCount > 0)
                                {
                                    if (!MoveScratch)
                                    {
                                        D3D11_TEXTURE2D_DESC ScratchDesc{};
                                        CanvasTex->GetDesc(&ScratchDesc);
                                        (void)DxgiCapDev->CreateTexture2D(&ScratchDesc, nullptr, MoveScratch.GetAddressOf());
                                    }
                                    if (MoveScratch)
                                    {
                                        for (UINT I = 0; I < MoveCount; ++I)
                                        {
                                            const auto& M = Moves[I];
                                            const int W = M.DestinationRect.right - M.DestinationRect.left;
                                            const int H = M.DestinationRect.bottom - M.DestinationRect.top;
                                            if (W <= 0 || H <= 0)
                                                continue;
                                            D3D11_BOX SrcBox{
                                                static_cast<UINT>(std::clamp<int>(M.SourcePoint.x, 0, Dimensions.Width)),
                                                static_cast<UINT>(std::clamp<int>(M.SourcePoint.y, 0, Dimensions.Height)),
                                                0,
                                                static_cast<UINT>(std::clamp<int>(M.SourcePoint.x + W, 0, Dimensions.Width)),
                                                static_cast<UINT>(std::clamp<int>(M.SourcePoint.y + H, 0, Dimensions.Height)),
                                                1};
                                            if (SrcBox.right <= SrcBox.left || SrcBox.bottom <= SrcBox.top)
                                                continue;
                                            CapCtx->CopySubresourceRegion(MoveScratch.Get(), 0,
                                                static_cast<UINT>(std::clamp<int>(M.DestinationRect.left, 0, Dimensions.Width)),
                                                static_cast<UINT>(std::clamp<int>(M.DestinationRect.top, 0, Dimensions.Height)),
                                                0, CanvasTex.Get(), 0, &SrcBox);
                                        }
                                        for (UINT I = 0; I < MoveCount; ++I)
                                        {
                                            const auto& M = Moves[I];
                                            D3D11_BOX DstBox{
                                                static_cast<UINT>(std::clamp<int>(M.DestinationRect.left, 0, Dimensions.Width)),
                                                static_cast<UINT>(std::clamp<int>(M.DestinationRect.top, 0, Dimensions.Height)),
                                                0,
                                                static_cast<UINT>(std::clamp<int>(M.DestinationRect.right, 0, Dimensions.Width)),
                                                static_cast<UINT>(std::clamp<int>(M.DestinationRect.bottom, 0, Dimensions.Height)),
                                                1};
                                            if (DstBox.right <= DstBox.left || DstBox.bottom <= DstBox.top)
                                                continue;
                                            CapCtx->CopySubresourceRegion(CanvasTex.Get(), 0, DstBox.left, DstBox.top, 0,
                                                MoveScratch.Get(), 0, &DstBox);
                                        }
                                    }
                                    else
                                    {
                                        CapCtx->CopyResource(CanvasTex.Get(), AcquiredTex.Get());
                                    }
                                }
                                for (UINT I = 0; I < DirtyCount; ++I)
                                {
                                    D3D11_BOX Box{
                                        static_cast<UINT>(std::clamp<int>(Dirties[I].left, 0, Dimensions.Width)),
                                        static_cast<UINT>(std::clamp<int>(Dirties[I].top, 0, Dimensions.Height)),
                                        0,
                                        static_cast<UINT>(std::clamp<int>(Dirties[I].right, 0, Dimensions.Width)),
                                        static_cast<UINT>(std::clamp<int>(Dirties[I].bottom, 0, Dimensions.Height)),
                                        1};
                                    if (Box.right <= Box.left || Box.bottom <= Box.top)
                                        continue;
                                    CapCtx->CopySubresourceRegion(CanvasTex.Get(), 0, Box.left, Box.top, 0,
                                        AcquiredTex.Get(), 0, &Box);
                                }
                            }
                            // 脏区已拷贝到 CanvasTex，立刻释放 DWM 桌面帧锁再做共享/暂存传输
                            AcquiredTex.Reset();
                            Resource.Reset();
                            ReleaseGuard.ReleaseNow();
                            if (!DxgiUseStagingBridge)
                            {
                                CapCtx->CopyResource(SharedSrcRing[Slot].Get(), CanvasTex.Get());
                                if (CapCtx4 && CapFence)
                                {
                                    WaitFenceVal = ++SharedFenceValue;
                                    CapCtx4->Signal(CapFence.Get(), WaitFenceVal);
                                }
                                CapCtx->Flush();
                            }
                            else
                            {
                                // 脏区局部暂存桥：仅传输脏矩形包围盒，彻底兼容无共享句柄的 IDD 虚拟显卡
                                int MinL = FullCopy ? 0 : Dimensions.Width;
                                int MinT = FullCopy ? 0 : Dimensions.Height;
                                int MaxR = FullCopy ? Dimensions.Width : 0;
                                int MaxB = FullCopy ? Dimensions.Height : 0;
                                if (!FullCopy)
                                {
                                    for (UINT I = 0; I < MoveCount; ++I)
                                    {
                                        MinL = std::min<int>(MinL, std::clamp<int>(Moves[I].DestinationRect.left, 0, Dimensions.Width));
                                        MinT = std::min<int>(MinT, std::clamp<int>(Moves[I].DestinationRect.top, 0, Dimensions.Height));
                                        MaxR = std::max<int>(MaxR, std::clamp<int>(Moves[I].DestinationRect.right, 0, Dimensions.Width));
                                        MaxB = std::max<int>(MaxB, std::clamp<int>(Moves[I].DestinationRect.bottom, 0, Dimensions.Height));
                                    }
                                    for (UINT I = 0; I < DirtyCount; ++I)
                                    {
                                        MinL = std::min<int>(MinL, std::clamp<int>(Dirties[I].left, 0, Dimensions.Width));
                                        MinT = std::min<int>(MinT, std::clamp<int>(Dirties[I].top, 0, Dimensions.Height));
                                        MaxR = std::max<int>(MaxR, std::clamp<int>(Dirties[I].right, 0, Dimensions.Width));
                                        MaxB = std::max<int>(MaxB, std::clamp<int>(Dirties[I].bottom, 0, Dimensions.Height));
                                    }
                                    if (MaxR <= MinL || MaxB <= MinT)
                                    {
                                        MinL = 0; MinT = 0; MaxR = Dimensions.Width; MaxB = Dimensions.Height;
                                    }
                                }
                                const D3D11_BOX UnionBox{static_cast<UINT>(MinL), static_cast<UINT>(MinT), 0,
                                    static_cast<UINT>(MaxR), static_cast<UINT>(MaxB), 1};
                                CapCtx->CopySubresourceRegion(StagingSrcTex.Get(), 0, UnionBox.left, UnionBox.top, 0,
                                    CanvasTex.Get(), 0, &UnionBox);
                                D3D11_MAPPED_SUBRESOURCE Mapped{};
                                if (SUCCEEDED(CapCtx->Map(StagingSrcTex.Get(), 0, D3D11_MAP_READ, 0, &Mapped)))
                                {
                                    const auto* Base = static_cast<const std::uint8_t*>(Mapped.pData) +
                                        static_cast<std::size_t>(UnionBox.top) * Mapped.RowPitch +
                                        static_cast<std::size_t>(UnionBox.left) * 4u;
                                    {
                                        DeviceLock Lock(Device.get());
                                        Context->UpdateSubresource(SharedDstRing[0].Get(), 0, &UnionBox, Base,
                                            Mapped.RowPitch, 0);
                                    }
                                    CapCtx->Unmap(StagingSrcTex.Get(), 0);
                                }
                            }
                        }
                    }

                    GstBufferPoolAcquireParams Params{};
                    Params.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT;
                    GstBuffer* Raw = nullptr;
                    if (gst_buffer_pool_acquire_buffer(Buffers.get(), &Raw, &Params) != GST_FLOW_OK)
                        continue;
                    Next = (Next < GateNow - GatePeriod ? GateNow : Next) + GatePeriod;
                    std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)> Output(Raw, gst_buffer_unref);
                    auto* Memory = gst_buffer_peek_memory(Output.get(), 0);
                    GstMapInfo Map{};
                    if (gst_memory_map(Memory, &Map, static_cast<GstMapFlags>(GST_MAP_WRITE | GST_MAP_D3D11)))
                    {
                        {
                            DeviceLock Lock(Device.get());
                            if (WaitFenceVal != 0 && NvencCtx4 && NvencFence)
                                NvencCtx4->Wait(NvencFence.Get(), WaitFenceVal);
                            // 同上下文直接排队进 d3d11convert，省去多余 Context->Flush() 的额外 WDDM 提交开销
                            Context->CopySubresourceRegion(reinterpret_cast<ID3D11Texture2D*>(Map.data),
                                gst_d3d11_memory_get_subresource_index(GST_D3D11_MEMORY_CAST(Memory)), 0, 0, 0,
                                SharedDstRing[Slot].Get(), 0, nullptr);
                        }
                        gst_memory_unmap(Memory, &Map);
                        GST_BUFFER_DURATION(Output.get()) = static_cast<GstClockTime>(Period.count());
                        LastFrame.reset(gst_buffer_ref(Output.get()));
                        LastPush = Now;
                        ToPush = Output.release();
                    }
                }
                if (ToPush)
                    PushBufferSerialized(ToPush);
            }
        }

        void StartPacer()
        {
            if (SourceHdr)
                return;
            Pacer = std::jthread(
                [this](std::stop_token Stop)
                {
                    // DXGI 静止桌面仅需 2Hz (500ms) 低频保活，彻底消除 50ms 重复帧与用户点击/拖动首帧的编码器队头碰撞
                    const auto BaseIdleStep = std::chrono::milliseconds(
                        UsesDxgi ? 500u : std::max(16u, 1000u / std::clamp(Config.Fps, 30u, 120u)));
                    while (!Stop.stop_requested() && !Stopped)
                    {
                        const unsigned Throttle = ThrottleFps.load(std::memory_order_acquire);
                        const auto IdleStep = (Throttle > 0 && Throttle < 60)
                            ? std::max(BaseIdleStep, std::chrono::milliseconds(1000u / std::max(1u, Throttle)))
                            : BaseIdleStep;
                        GstBuffer* Replay = nullptr;
                        {
                            std::unique_lock Lock(Mutex);
                            PacerWake.wait_for(Lock, Stop, IdleStep, [this] { return Stopped.load(); });
                            if (Stop.stop_requested() || Stopped)
                                break;
                            const unsigned CurThrottle = ThrottleFps.load(std::memory_order_acquire);
                            const auto CurStep = (CurThrottle > 0 && CurThrottle < 60)
                                ? std::max(BaseIdleStep, std::chrono::milliseconds(1000u / std::max(1u, CurThrottle)))
                                : BaseIdleStep;
                            if (LastFrame && Clock::now() - LastPush >= CurStep &&
                                gst_app_src_get_current_level_buffers(Source.get()) == 0)
                                Replay = TakeReplayFrameLocked();
                        }
                        if (Replay)
                            PushBufferSerialized(Replay);
                    }
                });
        }

        void PushBufferSerialized(GstBuffer* Buf)
        {
            if (!Buf)
                return;
            std::scoped_lock PushGuard(PushMutex);
            if (Stopped.load(std::memory_order_acquire))
            {
                gst_buffer_unref(Buf);
                return;
            }
            gst_app_src_push_buffer(Source.get(), Buf);
        }

        void StopPacer()
        {
            Pacer.request_stop();
            PacerWake.notify_all();
            if (Pacer.joinable())
                Pacer.join();
        }

        std::unique_ptr<GstAppSrc, void (*)(GstAppSrc*)> Source;
        VideoConfig Config;
        const bool SourceHdr;
        GstVideoInfo Layout{};
        std::unique_ptr<GstD3D11Device, void (*)(GstD3D11Device*)> Device;
        std::unique_ptr<GstBufferPool, void (*)(GstBufferPool*)> Buffers;
        std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)> LastFrame{nullptr, gst_buffer_unref};
        ID3D11DeviceContext* Context = nullptr;
        ComPtr<ID3D11VertexShader> Vertex;
        ComPtr<ID3D11PixelShader> Pixel;
        ComPtr<ID3D11SamplerState> Sampler;
        ComPtr<ID3D11Buffer> WhiteLevel;
        ComPtr<ID3D11Texture2D> SampleTexture;
        ComPtr<ID3D11ShaderResourceView> SampleView;
        ABI::Windows::Graphics::SizeInt32 Dimensions{};
        ComPtr<IDirect3DDevice> Direct3dDevice;
        ComPtr<IDirect3D11CaptureFramePool> Pool;
        ComPtr<IGraphicsCaptureSession> Session;
        ComPtr<IDXGIOutputDuplication> DxgiDupl;
        ComPtr<ID3D11Device> DxgiCapDev;
        ComPtr<ID3D11DeviceContext> DxgiCapCtx;
        ComPtr<ID3D11Texture2D> CanvasTex;
        ComPtr<ID3D11Texture2D> MoveScratch;
        std::array<ComPtr<ID3D11Texture2D>, 2> SharedSrcRing;
        std::array<ComPtr<ID3D11Texture2D>, 2> SharedDstRing;
        ComPtr<ID3D11DeviceContext4> CapCtx4;
        ComPtr<ID3D11DeviceContext4> NvencCtx4;
        ComPtr<ID3D11Fence> CapFence;
        ComPtr<ID3D11Fence> NvencFence;
        std::uint64_t SharedFenceValue = 0;
        std::size_t SharedRingIndex = 0;
        ComPtr<ID3D11Texture2D> StagingSrcTex;
        std::mutex PushMutex;
        HMONITOR CurrentMonitor = nullptr;
        RECT CurrentMonitorRect{};
        bool UsesDxgi = false;
        bool DxgiSameAdapter = true;
        bool DxgiUseStagingBridge = false;
        bool CanvasInitialized = false;
        bool CanvasDirtyFull = false;
        bool SeededStaticFrame = false;
        std::atomic_bool DownstreamReady{false};
        gulong DownstreamProbeId = 0;
        bool CursorVisible = true;
        bool SwitchDone = false;
        bool SwitchSucceeded = false;
        bool DxgiInitDone = false;
        bool DxgiInitOk = false;
        bool DxgiStarted = false;
        std::condition_variable SwitchCv;
        std::atomic<std::uintptr_t> PendingMonitor{0};
        std::atomic_bool ReplayRequested{false};
        std::atomic<unsigned> ThrottleFps{0};
        EventRegistrationToken Arrived{};
        std::atomic_bool Stopped{false};
        std::mutex Mutex;
        std::condition_variable_any PacerWake;
        std::jthread Pacer;
        std::jthread DxgiThread;
        Clock::time_point Next{};
        Clock::time_point LastPush{};

        struct Handler final
            : Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                  FrameHandler, IAgileObject, Microsoft::WRL::FtmBase>
        {
            explicit Handler(std::weak_ptr<CaptureState> Owner) : Owner(std::move(Owner))
            {
            }

            HRESULT STDMETHODCALLTYPE Invoke(IDirect3D11CaptureFramePool* Frames, IInspectable*) override
            {
                if (auto Capture = Owner.lock())
                {
                    try
                    {
                        Capture->Receive(Frames);
                    }
                    catch (...)
                    {
                        gst_app_src_end_of_stream(Capture->Source.get());
                    }
                }
                return S_OK;
            }

            const std::weak_ptr<CaptureState> Owner;
        };
    };

    WgcCapture::WgcCapture(GstElement* Source, GstElement* Pipeline, std::uintptr_t Monitor,
        std::optional<std::int64_t> Adapter, VideoConfig Config, std::optional<float> HdrWhiteNits)
    {
        try
        {
            const HRESULT RoHr = RoInitialize(RO_INIT_MULTITHREADED);
            Apartment = (RoHr == S_OK || RoHr == S_FALSE);
            if (FAILED(RoHr) && RoHr != RPC_E_CHANGED_MODE)
                Require(RoHr);
            State = std::make_shared<CaptureState>(Source, Pipeline, Monitor, Adapter, Config, HdrWhiteNits);
        }
        catch (...)
        {
            if (Apartment)
                RoUninitialize();
            throw;
        }
    }

    WgcCapture::~WgcCapture()
    {
        Stop();
        gst_buffer_pool_set_active(State->Buffers.get(), FALSE);
        State.reset();
        if (Apartment)
            RoUninitialize();
    }

    void WgcCapture::Start()
    {
        if (State->UsesDxgi)
        {
            State->StartDxgiThread();
            State->StartPacer();
            return;
        }
        auto Handler = Microsoft::WRL::Make<CaptureState::Handler>(std::weak_ptr<CaptureState>(State));
        if (!Handler)
            throw std::bad_alloc();
        Require(State->Pool->add_FrameArrived(Handler.Get(), &State->Arrived));
        Require(State->Session->StartCapture());
        State->StartPacer();
    }

    void WgcCapture::Stop()
    {
        if (State->Stopped.exchange(true))
            return;
        if (State->DownstreamProbeId && !State->DownstreamReady.load(std::memory_order_acquire))
        {
            if (auto* SrcPad = gst_element_get_static_pad(GST_ELEMENT(State->Source.get()), "src"))
            {
                gst_pad_remove_probe(SrcPad, State->DownstreamProbeId);
                gst_object_unref(SrcPad);
            }
            State->DownstreamProbeId = 0;
        }
        State->SwitchCv.notify_all();
        State->StopDxgiThread();
        State->StopPacer();
        if (State->Pool)
            State->Pool->remove_FrameArrived(State->Arrived);
        CloseRuntimeObject(State->Session);
        CloseRuntimeObject(State->Pool);
        // Wait for any work already submitted by the frame callback before resetting the media pipeline.
        std::scoped_lock Guard(State->Mutex);
        State->DxgiDupl.Reset();
        State->LastFrame.reset();
    }

    bool WgcCapture::SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height)
    {
        if (!Monitor || State->Stopped)
            return false;
        if (State->UsesDxgi)
        {
            std::unique_lock Lock(State->Mutex);
            State->SwitchDone = false;
            State->SwitchSucceeded = false;
            State->PendingMonitor.store(Monitor, std::memory_order_release);
            State->ReplayRequested.store(true, std::memory_order_release);
            const bool SwitchCompleted = State->SwitchCv.wait_for(Lock, std::chrono::milliseconds(250),
                [this] { return State->SwitchDone || State->Stopped.load(); });
            return SwitchCompleted && State->SwitchSucceeded;
        }
        if (!State->Direct3dDevice || State->SourceHdr)
            return false;
        try
        {
            std::scoped_lock Guard(State->Mutex);
            if (State->Pool)
                State->Pool->remove_FrameArrived(State->Arrived);
            CloseRuntimeObject(State->Session);
            CloseRuntimeObject(State->Pool);
            State->Session.Reset();
            State->Pool.Reset();
            State->LastFrame.reset();
            State->CurrentMonitor = reinterpret_cast<HMONITOR>(Monitor);
            if (Width >= 64 && Height >= 64)
            {
                State->Config.MaxWidth = Width;
                State->Config.MaxHeight = Height;
            }
            State->InitWgcForMonitor(State->CurrentMonitor);
            State->RebuildPoolAndCaps(nullptr);
            auto Handler = Microsoft::WRL::Make<CaptureState::Handler>(std::weak_ptr<CaptureState>(State));
            if (!Handler)
                return false;
            Require(State->Pool->add_FrameArrived(Handler.Get(), &State->Arrived));
            Require(State->Session->StartCapture());
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool WgcCapture::UsesDxgiDirtyRects() const noexcept
    {
        return State && State->UsesDxgi;
    }

    bool WgcCapture::SetCursorCapture(bool Visible)
    {
        State->CursorVisible = Visible;
        if (State->UsesDxgi)
            return true;
        ComPtr<IGraphicsCaptureSession2> Cursor;
        if (State->Stopped || !State->Session || FAILED(State->Session.As(&Cursor)) ||
            FAILED(Cursor->put_IsCursorCaptureEnabled(Visible)))
            return false;
        std::scoped_lock Guard(State->Mutex);
        State->LastFrame.reset();
        return true;
    }

    void WgcCapture::ReplayLastFrame()
    {
        if (State->UsesDxgi)
        {
            // DXGI 模式下由单线程 DxgiThread 统一推帧（2ms 唤醒），杜绝跨线程乱序抢跑与切屏旧 caps 竞态
            State->ReplayRequested.store(true, std::memory_order_release);
            return;
        }
        GstBuffer* Replay = nullptr;
        {
            std::scoped_lock Guard(State->Mutex);
            Replay = State->TakeReplayFrameLocked();
        }
        if (Replay)
            State->PushBufferSerialized(Replay);
    }

    void WgcCapture::SetThrottleFps(unsigned Fps)
    {
        if (!State || State->Stopped)
            return;
        const unsigned Prev = State->ThrottleFps.exchange(Fps, std::memory_order_acq_rel);
        // 从后台低帧率切回前台满帧率（0 或 >=60）时立即唤醒并复位帧节奏，零等待首帧出画
        if ((Fps == 0 || Fps >= 60) && Prev != 0 && Prev < 60)
        {
            {
                std::scoped_lock Guard(State->Mutex);
                State->Next = {};
            }
            ReplayLastFrame();
        }
    }

    void WgcCapture::UpdateFormat(unsigned Fps, bool SizeChanged)
    {
        GstBuffer* Replay = nullptr;
        {
            std::scoped_lock Guard(State->Mutex);
            if (Fps != State->Config.Fps)
            {
                State->Config.Fps = Fps;
                State->Layout.fps_n = static_cast<gint>(Fps);
                State->Next = {};
                auto Caps = State->CaptureCaps();
                {
                    std::scoped_lock PushGuard(State->PushMutex);
                    gst_app_src_set_caps(State->Source.get(), Caps.get());
                }
            }
            // Feed the new converter caps once even if a static desktop produces no capture callback.
            if (SizeChanged)
                Replay = State->TakeReplayFrameLocked();
        }
        if (Replay)
            State->PushBufferSerialized(Replay);
    }

} // namespace lr::media
