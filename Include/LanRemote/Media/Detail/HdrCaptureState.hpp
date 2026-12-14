#pragma once

/** @file
 * @brief WgcCapture 内部状态与 Direct3D11/DXGI/WGC 共享辅助声明（供 HdrCapture、HdrTonemap、DxgiDuplicator 共用）。
 */

#include "HdrCapture.hpp"

#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <roapi.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <wrl.h>
#include <wrl/wrappers/corewrappers.h>
#include <gst/app/gstappsrc.h>
#include <gst/d3d11/gstd3d11.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace lr::media
{
    namespace detail
    {
        using WgcFrameHandler =
            __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable;

        struct DesktopSyncResult
        {
            bool Changed = false;
            bool Attached = false;
            bool IsWinlogon = false;
        };

        /**
         * @brief 将当前采集线程持久绑定到活动输入桌面（Default/Winlogon），并持有 HDESK 直到切换或退出。
         * @details 避免 SetThreadDesktop 后立即 CloseDesktop 导致句柄失效，支持 UAC/锁屏桌面毫秒级无感切入。
         */
        inline auto AttachCurrentThreadToInputDesktop() noexcept
            -> DesktopSyncResult
        {
            struct DesktopHolder
            {
                HDESK Owned = nullptr;

                ~DesktopHolder()
                {
                    if (Owned)
                    {
                        CloseDesktop(Owned);
                    }
                }
            };
            thread_local DesktopHolder Holder;

            DesktopSyncResult Result{};
            HDESK Desk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
            if (!Desk)
            {
                Desk = OpenInputDesktop(
                    0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP);
            }
            if (!Desk)
            {
                return Result;
            }
            wchar_t InputName[64]{};
            const bool HasInputName =
                GetUserObjectInformationW(Desk, UOI_NAME, InputName, sizeof(InputName), nullptr) != FALSE;
            wchar_t CurrentName[64]{};
            HDESK Current = GetThreadDesktop(GetCurrentThreadId());
            const bool HasCurrentName = Current &&
                GetUserObjectInformationW(Current, UOI_NAME, CurrentName, sizeof(CurrentName), nullptr) != FALSE;
            Result.IsWinlogon = HasInputName && _wcsicmp(InputName, L"Winlogon") == 0;
            if (HasInputName && HasCurrentName && _wcsicmp(InputName, CurrentName) == 0)
            {
                CloseDesktop(Desk);
                Result.Attached = true;
                return Result;
            }
            if (!SetThreadDesktop(Desk))
            {
                CloseDesktop(Desk);
                return Result;
            }
            if (Holder.Owned && Holder.Owned != Desk)
            {
                CloseDesktop(Holder.Owned);
            }
            Holder.Owned = Desk;
            Result.Changed = true;
            Result.Attached = true;
            return Result;
        }

        /** @brief 校验 COM / WinRT 返回码，失败时抛出 std::system_error。 */
        inline auto RequireHresult(HRESULT Result)
            -> void
        {
            if (FAILED(Result))
            {
                throw std::system_error(Result, std::system_category(),
                    "WGC or Direct3D11 operation failed");
            }
        }

        /** @brief 获取指定 WinRT 运行时类的激活工厂接口。 */
        template <class T>
        [[nodiscard]] inline auto CreateWinrtFactory(const wchar_t* Type)
            -> Microsoft::WRL::ComPtr<T>
        {
            Microsoft::WRL::ComPtr<T> Result;
            RequireHresult(RoGetActivationFactory(
                Microsoft::WRL::Wrappers::HStringReference(Type).Get(),
                IID_PPV_ARGS(Result.GetAddressOf())));
            return Result;
        }

        /** @brief 若对象实现 IClosable 则主动关闭以立即释放 WinRT/D3D 表面资源。 */
        template <class T>
        inline auto CloseRuntimeObject(const Microsoft::WRL::ComPtr<T>& Object)
            -> void
        {
            Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> Closable;
            if (Object && SUCCEEDED(Object.As(&Closable)))
            {
                Closable->Close();
            }
        }

        /** @brief RAII 锁定 GstD3D11Device 的即时上下文互斥锁。 */
        struct D3d11DeviceLock
        {
            explicit D3d11DeviceLock(GstD3D11Device* DevicePtr) : Device(DevicePtr)
            {
                gst_d3d11_device_lock(Device);
            }

            ~D3d11DeviceLock()
            {
                gst_d3d11_device_unlock(Device);
            }

            D3d11DeviceLock(const D3d11DeviceLock&) = delete;
            D3d11DeviceLock& operator=(const D3d11DeviceLock&) = delete;

            GstD3D11Device* Device;
        };

        /** @brief GStreamer 引用计数对象释放删除器。 */
        template <class T>
        inline auto UnrefGstObject(T* Object)
            -> void
        {
            if (Object)
            {
                gst_object_unref(Object);
            }
        }
    } // namespace detail

    struct WgcCapture::CaptureState
    {
        CaptureState(GstElement* App, GstElement* Pipeline, std::uintptr_t Monitor,
            std::optional<std::int64_t> Adapter, VideoConfig Quality,
            std::optional<float> HdrWhiteNits);
        ~CaptureState();

        CaptureState(const CaptureState&) = delete;
        CaptureState& operator=(const CaptureState&) = delete;

        /** @brief 根据当前视频布局生成 D3D11 内存 GstCaps。 */
        [[nodiscard]] auto CaptureCaps() const
            -> std::unique_ptr<GstCaps, decltype(&gst_caps_unref)>;

        /** @brief 重建 D3D11 缓冲池并向 appsrc / 管线下发最新 caps 与设备上下文。 */
        auto RebuildPoolAndCaps(GstElement* Pipeline = nullptr)
            -> void;

        /** @brief 编译并初始化 scRGB -> HDR10 PQ 或 SDR 色调映射着色器与采样纹理。 */
        auto ConfigureHdr(ID3D11Device* Native, float SdrWhiteNits, bool Hdr)
            -> void;

        /** @brief 将源 scRGB 帧通过 GPU 全屏三角通道映射并渲染到目标 RTV。 */
        auto Draw(ID3D11Texture2D* Frame, ID3D11RenderTargetView* Target)
            -> void;

        /** @brief 在已持有 D3D11 设备锁前提下建立 DXGI 采集设备与 NVENC 设备间的共享纹理环、GPU 围栏或暂存桥。 */
        [[nodiscard]] auto InitDxgiBridgeResourcesLocked(ID3D11Device* NvencNative, int Width,
            int Height, bool SameAdapter)
            -> bool;

        /** @brief 静止桌面冷启动/切屏时单次 GDI 抓图并上传至 D3D11 缓冲池首帧。 */
        [[nodiscard]] auto SeedStaticFrameLocked()
            -> GstBuffer*;

        /** @brief 为指定显示器初始化 WGC 捕获帧池与会话。 */
        auto InitWgcForMonitor(HMONITOR Handle)
            -> void;

        /** @brief 处理 WGC FrameArrived 回调，抽取最新帧并拷贝或色调映射后推送到 appsrc。 */
        auto Receive(ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool* Frames)
            -> void;

        /** @brief 复制最近一帧缓存用于静止桌面保活或切分率重放（调用方持有 Mutex）。 */
        [[nodiscard]] auto TakeReplayFrameLocked()
            -> GstBuffer*;

        /** @brief 在采集线程中扫描 DXGI 适配器并建立独立采集设备的 Desktop Duplication。 */
        [[nodiscard]] auto TryInitDxgiDuplication(HMONITOR Handle, bool AllowPrimaryFallback = true)
            -> bool;

        /** @brief 在跨显卡或暂存桥模式下将 DXGI 移动矩形与脏矩形增量合成到 CanvasTex。 */
        auto ApplyDxgiDirtyAndMoveRectsLocked(ID3D11Texture2D* AcquiredTex, bool FullCopy,
            const DXGI_OUTDUPL_MOVE_RECT* Moves, UINT MoveCount, const RECT* Dirties, UINT DirtyCount)
            -> void;

        /** @brief 仅传输脏区包围盒经由 StagingSrcTex 上传至 NVENC 设备的 SharedDstRing[0]。 */
        auto TransferDxgiStagingBridgeLocked(bool FullCopy, const DXGI_OUTDUPL_MOVE_RECT* Moves,
            UINT MoveCount, const RECT* Dirties, UINT DirtyCount)
            -> void;

        /** @brief 唤醒等待中的 DXGI 采集线程开始推帧。 */
        auto StartDxgiThread()
            -> void;

        /** @brief 停止并回收 DXGI 采集线程。 */
        auto StopDxgiThread()
            -> void;

        /** @brief DXGI Desktop Duplication 单线程采集主循环（含热切屏与帧率门控）。 */
        auto RunDxgiLoop(std::stop_token Stop, HMONITOR InitialMonitor)
            -> void;

        /** @brief 启动静止画面保活 Pacer 线程。 */
        auto StartPacer()
            -> void;

        /** @brief 串行化推送帧缓冲到 appsrc，确保停止时不触发悬空推帧。 */
        auto PushBufferSerialized(GstBuffer* Buf)
            -> void;

        /** @brief 停止并回收 Pacer 线程。 */
        auto StopPacer()
            -> void;

        std::unique_ptr<GstAppSrc, void (*)(GstAppSrc*)> Source;
        VideoConfig Config;
        const bool SourceHdr;
        GstVideoInfo Layout{};
        std::unique_ptr<GstD3D11Device, void (*)(GstD3D11Device*)> Device;
        std::unique_ptr<GstBufferPool, void (*)(GstBufferPool*)> Buffers;
        std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)> LastFrame{nullptr, gst_buffer_unref};
        ID3D11DeviceContext* Context = nullptr;
        Microsoft::WRL::ComPtr<ID3D11VertexShader> Vertex;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> Pixel;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> Sampler;
        Microsoft::WRL::ComPtr<ID3D11Buffer> WhiteLevel;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> SampleTexture;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> SampleView;
        ABI::Windows::Graphics::SizeInt32 Dimensions{};
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>
            Direct3dDevice;
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool> Pool;
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession> Session;
        Microsoft::WRL::ComPtr<IDXGIOutputDuplication> DxgiDupl;
        Microsoft::WRL::ComPtr<ID3D11Device> DxgiCapDev;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> DxgiCapCtx;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> CanvasTex;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> MoveScratch;
        std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 2> SharedSrcRing;
        std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 2> SharedDstRing;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext4> CapCtx4;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext4> NvencCtx4;
        Microsoft::WRL::ComPtr<ID3D11Fence> CapFence;
        Microsoft::WRL::ComPtr<ID3D11Fence> NvencFence;
        std::uint64_t SharedFenceValue = 0;
        std::size_t SharedRingIndex = 0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> StagingSrcTex;
        std::mutex PushMutex;
        HMONITOR CurrentMonitor = nullptr;
        RECT CurrentMonitorRect{};
        bool UsesDxgi = false;
        bool DxgiSameAdapter = true;
        bool DxgiUseStagingBridge = false;
        bool CanvasInitialized = false;
        bool SeededStaticFrame = false;
        std::atomic_bool DownstreamReady{false};
        gulong DownstreamProbeId = 0;
        bool CursorVisible = false;
        bool SwitchDone = false;
        bool SwitchSucceeded = false;
        bool DxgiInitDone = false;
        bool DxgiInitOk = false;
        bool DxgiStarted = false;
        std::condition_variable SwitchCv;
        std::atomic<std::uintptr_t> PendingMonitor{0};
        std::atomic_bool ReplayRequested{false};
        std::atomic<unsigned> ThrottleFps{0};
        std::atomic_bool ConstantFps{false};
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
                  detail::WgcFrameHandler, IAgileObject, Microsoft::WRL::FtmBase>
        {
            explicit Handler(std::weak_ptr<CaptureState> Owner) : Owner(std::move(Owner))
            {
            }

            HRESULT STDMETHODCALLTYPE Invoke(
                ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool* Frames,
                IInspectable*) override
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
} // namespace lr::media
#endif
