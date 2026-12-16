#include "HdrCaptureState.hpp"
#include "CaptureTiming.hpp"

#ifdef _WIN32
#include <algorithm>
#include <chrono>
#include <new>
#include <stdexcept>

namespace lr::media
{
    namespace
    {
        using ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame;
        using ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool;
        using ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2;
        using ABI::Windows::Graphics::Capture::IGraphicsCaptureItem;
        using ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2;
        using ABI::Windows::Graphics::Capture::IGraphicsCaptureSession3;
        using ABI::Windows::Graphics::Capture::IGraphicsCaptureSession5;
        using ABI::Windows::Graphics::Capture::IGraphicsCaptureSessionStatics;
        using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface;
        using Microsoft::WRL::ComPtr;
        using ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
    } // namespace

    WgcCapture::CaptureState::CaptureState(GstElement* App, GstElement* Pipeline,
        std::uintptr_t Monitor, std::optional<std::int64_t> Adapter, VideoConfig Quality,
        std::optional<float> HdrWhiteNits)
        : Source(GST_APP_SRC(gst_object_ref(App))),
          Config(Quality),
          SourceHdr(HdrWhiteNits.has_value()),
          Device(Adapter ? gst_d3d11_device_new_for_adapter_luid(*Adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT)
                         : gst_d3d11_device_new(0, D3D11_CREATE_DEVICE_BGRA_SUPPORT))
    {
        auto* Native = gst_d3d11_device_get_device_handle(Device.get());
        Context = gst_d3d11_device_get_device_context_handle(Device.get());
        ComPtr<IDXGIDevice> Dxgi;
        detail::RequireHresult(Native->QueryInterface(IID_PPV_ARGS(Dxgi.GetAddressOf())));
        // 在 3A 游戏 99% GPU 负载下，提升采集与色彩转换队列的 GPU 调度优先级以防饥饿。
        Dxgi->SetGPUThreadPriority(7);

        const auto Handle = Monitor ? reinterpret_cast<HMONITOR>(Monitor)
                                    : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        CurrentMonitor = Handle;

        // SDR 模式优先启用原生 DXGI Desktop Duplication 局部动态渲染（GetFrameDirtyRects + GetFrameMoveRects）：
        // 由专属高优先级 DxgiThread 单线程执行 SetThreadDesktop + DuplicateOutput + AcquireNextFrame。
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
            detail::RequireHresult(detail::CreateWinrtFactory<IGraphicsCaptureSessionStatics>(
                RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureSession)
                    ->IsSupported(&Supported));
            if (!Supported)
            {
                throw std::runtime_error("Windows Graphics Capture is unavailable");
            }
            ComPtr<IInspectable> Inspectable;
            detail::RequireHresult(
                CreateDirect3D11DeviceFromDXGIDevice(Dxgi.Get(), Inspectable.GetAddressOf()));
            detail::RequireHresult(Inspectable.As(&Direct3dDevice));
            InitWgcForMonitor(Handle);
        }

        const bool Hdr = Config.Color == VideoColor::Hdr10;
        if (HdrWhiteNits)
        {
            ConfigureHdr(Native, *HdrWhiteNits, Hdr);
        }
        RebuildPoolAndCaps(Pipeline);
    }

    WgcCapture::CaptureState::~CaptureState()
    {
        StopDxgiThread();
        StopPacer();
        CloseWgc();
    }

    void WgcCapture::CaptureState::CloseWgc()
    {
        decltype(Pool) OldPool;
        decltype(Session) OldSession;
        EventRegistrationToken Token;
        {
            std::scoped_lock Guard(Mutex);
            OldPool = std::move(Pool);
            OldSession = std::move(Session);
            Token = Arrived;
            ClearPendingWgc();
            LastFrame.reset();
            Next = {};
        }
        // 旧回调可在此期间取得 Mutex，看到帧池已切换后直接退出。
        if (OldPool)
            OldPool->remove_FrameArrived(Token);
        detail::CloseRuntimeObject(OldSession);
        detail::CloseRuntimeObject(OldPool);
    }

    auto WgcCapture::CaptureState::InitWgcForMonitor(HMONITOR Handle)
        -> void
    {
        auto Interop = detail::CreateWinrtFactory<IGraphicsCaptureItemInterop>(
            RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem);
        ComPtr<IGraphicsCaptureItem> Item;
        if (FAILED(Interop->CreateForMonitor(Handle, IID_PPV_ARGS(Item.GetAddressOf()))))
        {
            const auto Primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
            if (Handle && Handle != Primary)
            {
                throw std::runtime_error("WGC monitor capture unavailable for requested display");
            }
            detail::RequireHresult(
                Interop->CreateForMonitor(Primary, IID_PPV_ARGS(Item.GetAddressOf())));
        }
        detail::RequireHresult(Item->get_Size(&Dimensions));
        if (Dimensions.Width <= 0 || Dimensions.Height <= 0)
        {
            throw std::runtime_error("WGC display size is unavailable");
        }
        const auto PoolFactory = detail::CreateWinrtFactory<IDirect3D11CaptureFramePoolStatics2>(
            RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool);
        const auto PixelFormat = SourceHdr
            ? ABI::Windows::Graphics::DirectX::DirectXPixelFormat_R16G16B16A16Float
            : ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized;
        detail::RequireHresult(PoolFactory->CreateFreeThreaded(Direct3dDevice.Get(), PixelFormat, 3,
            Dimensions, Pool.GetAddressOf()));
        detail::RequireHresult(Pool->CreateCaptureSession(Item.Get(), Session.GetAddressOf()));
        ComPtr<IGraphicsCaptureSession2> Cursor;
        if (SUCCEEDED(Session.As(&Cursor)))
        {
            Cursor->put_IsCursorCaptureEnabled(CursorVisible);
        }
        ComPtr<IGraphicsCaptureSession3> Border;
        if (SUCCEEDED(Session.As(&Border)))
        {
            Border->put_IsBorderRequired(false);
        }
        ComPtr<IGraphicsCaptureSession5> Cadence;
        if (SUCCEEDED(Session.As(&Cadence)))
        {
            Cadence->put_MinUpdateInterval({0});
        }
    }

    auto WgcCapture::CaptureState::Receive(IDirect3D11CaptureFramePool* Frames)
        -> void
    {
        std::unique_lock Guard(Mutex);
        if (Stopped || Frames != Pool.Get())
            return;
        ComPtr<IDirect3D11CaptureFrame> Frame;
        detail::RequireHresult(Frames->TryGetNextFrame(Frame.GetAddressOf()));
        if (!Frame)
            return;
        // 帧池有三个槽。丢弃被替换的旧帧，最多只留下最新的一帧等待截止时间。
        const bool Waiting = PendingWgc != nullptr;
        ClearPendingWgc();
        for (;;)
        {
            ComPtr<IDirect3D11CaptureFrame> Newer;
            if (FAILED(Frames->TryGetNextFrame(Newer.GetAddressOf())) || !Newer)
                break;
            detail::CloseRuntimeObject(Frame);
            Frame = std::move(Newer);
        }
        PendingWgc = std::move(Frame);
        if (CanDeferWgc && Clock::now() < WgcDeadline())
        {
            if (!Waiting)
                PacerWake.notify_all();
            return;
        }
        auto* Output = TakeWgcFrameLocked();
        PushBufferSerialized(Output, std::move(Guard));
    }

    void WgcCapture::CaptureState::ClearPendingWgc()
    {
        detail::CloseRuntimeObject(PendingWgc);
        PendingWgc.Reset();
    }

    auto WgcCapture::CaptureState::WgcDeadline() const noexcept -> Clock::time_point
    {
        return detail::WgcDue(Next, Config.Fps, ThrottleFps.load());
    }

    auto WgcCapture::CaptureState::TakeWgcFrameLocked() -> GstBuffer*
    {
        auto Frame = std::move(PendingWgc);
        struct FrameRelease
        {
            const ComPtr<IDirect3D11CaptureFrame>& Frame;

            ~FrameRelease()
            {
                detail::CloseRuntimeObject(Frame);
            }
        } Release{Frame};

        const auto Now = Clock::now();
        const auto Period = detail::CapturePeriod(Config.Fps, ThrottleFps.load());
        ABI::Windows::Graphics::SizeInt32 Size{};
        detail::RequireHresult(Frame->get_ContentSize(&Size));
        if (Size.Width != Dimensions.Width || Size.Height != Dimensions.Height)
        {
            throw std::runtime_error("WGC display mode changed");
        }
        ComPtr<IDirect3DSurface> Surface;
        detail::RequireHresult(Frame->get_Surface(Surface.GetAddressOf()));
        ComPtr<IDirect3DDxgiInterfaceAccess> Access;
        detail::RequireHresult(Surface.As(&Access));
        ComPtr<ID3D11Texture2D> Texture;
        detail::RequireHresult(Access->GetInterface(IID_PPV_ARGS(Texture.GetAddressOf())));
        auto Output = AcquireBuffer();
        if (!Output)
            return nullptr;
        auto* Memory = gst_buffer_peek_memory(Output.get(), 0);
        if (SourceHdr)
        {
            auto* Target =
                gst_d3d11_memory_get_render_target_view(GST_D3D11_MEMORY_CAST(Memory), 0);
            if (!Target)
            {
                throw std::runtime_error("HDR render target unavailable");
            }
            Draw(Texture.Get(), Target);
        }
        else if (!detail::WriteTexture(Memory, [&](ID3D11Texture2D* Target, UINT Index) noexcept
            {
                Context->CopySubresourceRegion(Target, Index, 0, 0, 0, Texture.Get(), 0, nullptr);
            }))
        {
            throw std::runtime_error("WGC copy target unavailable");
        }
        Next = SourceHdr ? std::max(Now, Next + Period)
                         : (Next < Now - Period ? Now : Next) + Period;
        return FinishCapture(std::move(Output), Now);
    }

    auto WgcCapture::CaptureState::TakeReplayFrameLocked()
        -> GstBuffer*
    {
        if (Stopped || !LastFrame)
        {
            return nullptr;
        }
        auto* Replay = gst_buffer_copy(LastFrame.get());
        if (!Replay)
        {
            return nullptr;
        }
        const auto Now = Clock::now();
        const auto Period = std::chrono::nanoseconds(1000000000 / Config.Fps);
        GST_BUFFER_PTS(Replay) = GST_CLOCK_TIME_NONE;
        GST_BUFFER_DTS(Replay) = GST_CLOCK_TIME_NONE;
        GST_BUFFER_DURATION(Replay) = static_cast<GstClockTime>(Period.count());
        LastPush = Now;
        // 不推进 Next，确保紧随其后到达的真实 WGC 运动帧永远不会被误丢弃。
        return Replay;
    }

    auto WgcCapture::CaptureState::StartPacer()
        -> void
    {
        Pacer = std::jthread(
            [this](std::stop_token Stop)
            {
                // WinRT 帧是 agile 对象。若本线程无法初始化运行时，保持在回调线程立即处理。
                std::optional<Microsoft::WRL::Wrappers::RoInitializeWrapper> Apartment;
                if (!UsesDxgi)
                {
                    const HRESULT Result = Apartment.emplace(RO_INIT_MULTITHREADED);
                    std::scoped_lock Guard(Mutex);
                    CanDeferWgc = SUCCEEDED(Result);
                }
                // 锁内读取动态帧率。DXGI 静止桌面每 500ms 保活一次。
                const auto IdlePeriod = [this]
                {
                    const auto Base = UsesDxgi ? 500u :
                        std::max(16u, 1000u / std::clamp(Config.Fps, 30u, 120u));
                    const auto Throttle = ThrottleFps.load();
                    return std::chrono::milliseconds(
                        Throttle > 0 && Throttle < 60 ? std::max(Base, 1000u / Throttle) : Base);
                };
                while (!Stop.stop_requested() && !Stopped)
                {
                    std::unique_lock Lock(Mutex);
                    const auto Ready = [this] { return Stopped || PendingWgc != nullptr; };
                    if (!PendingWgc)
                    {
                        if (SourceHdr)
                            PacerWake.wait(Lock, Stop, Ready);
                        else
                            PacerWake.wait_for(Lock, Stop, IdlePeriod(), Ready);
                    }
                    if (Stop.stop_requested() || Stopped)
                        break;
                    GstBuffer* Output = nullptr;
                    if (PendingWgc)
                    {
                        const auto Due = WgcDeadline();
                        if (Clock::now() < Due)
                        {
                            PacerWake.wait_until(Lock, Stop, Due, [this, Due]
                                { return Stopped || !PendingWgc || WgcDeadline() != Due; });
                            continue;
                        }
                        try
                        {
                            Output = TakeWgcFrameLocked();
                        }
                        catch (...)
                        {
                            Lock.unlock();
                            gst_app_src_end_of_stream(Source.get());
                            break;
                        }
                    }
                    else if (LastFrame && Clock::now() - LastPush >= IdlePeriod() &&
                        gst_app_src_get_current_level_buffers(Source.get()) == 0)
                    {
                        Output = TakeReplayFrameLocked();
                    }
                    PushBufferSerialized(Output, std::move(Lock));
                }
            });
    }

    auto WgcCapture::CaptureState::PushBufferSerialized(GstBuffer* Buf, std::unique_lock<std::mutex> CaptureLock)
        -> void
    {
        if (!Buf)
        {
            return;
        }
        std::scoped_lock PushGuard(PushMutex);
        // 与更新 caps 保持相同锁顺序。释放采集锁后再进入 appsrc。
        if (CaptureLock.owns_lock())
            CaptureLock.unlock();
        if (Stopped.load(std::memory_order_acquire))
        {
            gst_buffer_unref(Buf);
            return;
        }
        gst_app_src_push_buffer(Source.get(), Buf);
    }

    auto WgcCapture::CaptureState::StopPacer()
        -> void
    {
        Pacer.request_stop();
        PacerWake.notify_all();
        if (Pacer.joinable())
        {
            Pacer.join();
        }
    }

    WgcCapture::WgcCapture(GstElement* Source, GstElement* Pipeline, std::uintptr_t Monitor,
        std::optional<std::int64_t> Adapter, VideoConfig Config, std::optional<float> HdrWhiteNits)
    {
        try
        {
            const HRESULT RoHr = RoInitialize(RO_INIT_MULTITHREADED);
            Apartment = (RoHr == S_OK || RoHr == S_FALSE);
            if (FAILED(RoHr) && RoHr != RPC_E_CHANGED_MODE)
            {
                detail::RequireHresult(RoHr);
            }
            State = std::make_shared<CaptureState>(
                Source, Pipeline, Monitor, Adapter, Config, HdrWhiteNits);
        }
        catch (...)
        {
            if (Apartment)
            {
                RoUninitialize();
            }
            throw;
        }
    }

    WgcCapture::~WgcCapture()
    {
        Stop();
        gst_buffer_pool_set_active(State->Buffers.get(), FALSE);
        State.reset();
        if (Apartment)
        {
            RoUninitialize();
        }
    }

    void WgcCapture::Start()
    {
        if (State->UsesDxgi)
            State->StartDxgiThread();
        else
            StartWgc();
        State->StartPacer();
    }

    void WgcCapture::StartWgc()
    {
        auto Handler = Microsoft::WRL::Make<CaptureState::Handler>(std::weak_ptr<CaptureState>(State));
        if (!Handler)
        {
            throw std::bad_alloc();
        }
        detail::RequireHresult(State->Pool->add_FrameArrived(Handler.Get(), &State->Arrived));
        detail::RequireHresult(State->Session->StartCapture());
    }

    void WgcCapture::Stop()
    {
        if (State->Stopped.exchange(true))
        {
            return;
        }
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
        State->CloseWgc();
        State->DxgiDupl.Reset();
    }

    bool WgcCapture::SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height)
    {
        if (!Monitor || State->Stopped)
        {
            return false;
        }
        if (State->UsesDxgi)
        {
            std::unique_lock Lock(State->Mutex);
            State->SwitchDone = false;
            State->SwitchSucceeded = false;
            State->PendingMonitor.store(Monitor, std::memory_order_release);
            State->ReplayRequested.store(true, std::memory_order_release);
            State->PacerWake.notify_all();
            const bool SwitchCompleted = State->SwitchCv.wait_for(Lock, std::chrono::milliseconds(250),
                [this] { return State->SwitchDone || State->Stopped.load(); });
            return SwitchCompleted && State->SwitchSucceeded;
        }
        if (!State->Direct3dDevice || State->SourceHdr)
        {
            return false;
        }
        try
        {
            State->CloseWgc();
            std::scoped_lock Guard(State->Mutex);
            if (State->Stopped)
                return false;
            State->CurrentMonitor = reinterpret_cast<HMONITOR>(Monitor);
            if (Width >= 64 && Height >= 64)
            {
                State->Config.MaxWidth = Width;
                State->Config.MaxHeight = Height;
            }
            State->InitWgcForMonitor(State->CurrentMonitor);
            State->RebuildPoolAndCaps(nullptr);
            StartWgc();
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
        {
            return true;
        }
        std::scoped_lock Guard(State->Mutex);
        ComPtr<IGraphicsCaptureSession2> Cursor;
        if (State->Stopped || !State->Session || FAILED(State->Session.As(&Cursor)) ||
            FAILED(Cursor->put_IsCursorCaptureEnabled(Visible)))
        {
            return false;
        }
        State->ClearPendingWgc();
        State->LastFrame.reset();
        return true;
    }

    void WgcCapture::ReplayLastFrame()
    {
        std::unique_lock Guard(State->Mutex);
        if (State->UsesDxgi || State->PendingWgc)
        {
            if (State->UsesDxgi)
                State->ReplayRequested.store(true, std::memory_order_release);
            else
                State->Next = {};
            State->PacerWake.notify_all();
            return;
        }
        auto* Replay = State->TakeReplayFrameLocked();
        State->PushBufferSerialized(Replay, std::move(Guard));
    }

    void WgcCapture::SetThrottleFps(unsigned Fps)
    {
        if (!State || State->Stopped)
        {
            return;
        }
        if (State->ThrottleFps.load(std::memory_order_acquire) == Fps)
            return;
        unsigned Prev;
        {
            std::scoped_lock Guard(State->Mutex);
            Prev = State->ThrottleFps.exchange(Fps, std::memory_order_acq_rel);
            if (Prev == Fps)
                return;
            State->Next = {};
        }
        State->PacerWake.notify_all();
        // 从后台低帧率切回前台满帧率（0 或 >=60）时立即唤醒并复位帧节奏，零等待首帧出画
        if ((Fps == 0 || Fps >= 60) && Prev != 0 && Prev < 60)
        {
            ReplayLastFrame();
        }
    }

    void WgcCapture::SetConstantFps(bool Enabled)
    {
        if (!State || State->Stopped)
        {
            return;
        }
        const bool Prev = State->ConstantFps.exchange(Enabled, std::memory_order_acq_rel);
        if (Enabled && !Prev)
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
        std::unique_lock Guard(State->Mutex);
        if (Fps != State->Config.Fps)
        {
            State->Config.Fps = Fps;
            State->Layout.fps_n = static_cast<gint>(Fps);
            State->Next = {};
            State->PacerWake.notify_all();
            auto Caps = State->CaptureCaps();
            std::scoped_lock PushGuard(State->PushMutex);
            gst_app_src_set_caps(State->Source.get(), Caps.get());
        }
        if (SizeChanged)
        {
            if (State->PendingWgc)
            {
                State->Next = {};
                State->PacerWake.notify_all();
                return;
            }
            auto* Replay = State->TakeReplayFrameLocked();
            State->PushBufferSerialized(Replay, std::move(Guard));
        }
    }
} // namespace lr::media
#endif
