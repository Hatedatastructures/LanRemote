#include "HdrCaptureState.hpp"
#include "WinThreadPolicy.hpp"

#ifdef _WIN32
#include <algorithm>
#include <chrono>
#include <vector>

namespace lr::media
{
    auto WgcCapture::CaptureState::TryInitDxgiDuplication(HMONITOR Handle, bool AllowPrimaryFallback)
        -> bool
    {
        using Microsoft::WRL::ComPtr;
        detail::AttachCurrentThreadToInputDesktop();
        auto* NvencNative = gst_d3d11_device_get_device_handle(Device.get());
        ComPtr<IDXGIDevice> NvencDxgi;
        if (!NvencNative || FAILED(NvencNative->QueryInterface(IID_PPV_ARGS(NvencDxgi.GetAddressOf()))))
        {
            return false;
        }
        ComPtr<IDXGIAdapter> NvencAdapter;
        if (FAILED(NvencDxgi->GetAdapter(NvencAdapter.GetAddressOf())))
        {
            return false;
        }
        DXGI_ADAPTER_DESC NvencAdapterDesc{};
        if (FAILED(NvencAdapter->GetDesc(&NvencAdapterDesc)))
        {
            return false;
        }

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
                {
                    break;
                }
                DXGI_OUTPUT_DESC Desc{};
                if (FAILED(Output->GetDesc(&Desc)) || !Desc.AttachedToDesktop)
                {
                    continue;
                }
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
                    {
                        break;
                    }
                    DXGI_ADAPTER_DESC1 CandDesc{};
                    if (FAILED(Cand->GetDesc1(&CandDesc)))
                    {
                        continue;
                    }
                    const bool IsSame =
                        CandDesc.AdapterLuid.LowPart == NvencAdapterDesc.AdapterLuid.LowPart &&
                        CandDesc.AdapterLuid.HighPart == NvencAdapterDesc.AdapterLuid.HighPart;
                    if (ScanAdapter(Cand.Get(), IsSame, Wanted))
                    {
                        if (!IsSame)
                        {
                            FoundAdapter = Cand;
                        }
                        return true;
                    }
                }
            }
            return ScanAdapter(NvencAdapter.Get(), true, Wanted);
        };

        if (!FindOnAllAdapters(Handle))
        {
            if (Handle != nullptr && !AllowPrimaryFallback)
            {
                return false;
            }
            if (Handle != nullptr)
            {
                (void)FindOnAllAdapters(nullptr);
            }
        }
        if (!Matched)
        {
            return false;
        }

        ComPtr<IDXGIOutput1> Output1;
        if (FAILED(Matched.As(&Output1)))
        {
            return false;
        }

        auto CreateDedicatedCaptureDevice = [&](IDXGIAdapter* Adapter, ComPtr<ID3D11Device>& OutDev,
                                                ComPtr<ID3D11DeviceContext>& OutCtx) -> bool
        {
            const D3D_FEATURE_LEVEL Levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
            const HRESULT DevHr = D3D11CreateDevice(Adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, Levels, static_cast<UINT>(std::size(Levels)),
                D3D11_SDK_VERSION, OutDev.ReleaseAndGetAddressOf(), nullptr,
                OutCtx.ReleaseAndGetAddressOf());
            if (FAILED(DevHr))
            {
                return false;
            }
            ComPtr<IDXGIDevice> CapDxgi;
            if (SUCCEEDED(OutDev.As(&CapDxgi)))
            {
                CapDxgi->SetGPUThreadPriority(7);
            }
            return true;
        };

        ComPtr<IDXGIOutputDuplication> Dupl;
        HRESULT DuplHr = E_FAIL;
        auto TryDuplicate = [&](ID3D11Device* Dev, int MaxAttempts = 6) -> HRESULT
        {
            HRESULT Hr = E_FAIL;
            for (int Attempt = 0; Attempt < MaxAttempts; ++Attempt)
            {
                detail::AttachCurrentThreadToInputDesktop();
                Hr = Output1->DuplicateOutput(Dev, Dupl.ReleaseAndGetAddressOf());
                if (SUCCEEDED(Hr))
                {
                    return Hr;
                }
                // DXGI_ERROR_UNSUPPORTED 属于永久性跨显卡不支持，绝不浪费 240ms 重试以免切屏超时失步。
                if (Hr != E_ACCESSDENIED && Hr != DXGI_ERROR_NOT_CURRENTLY_AVAILABLE &&
                    Hr != DXGI_ERROR_SESSION_DISCONNECTED)
                {
                    break;
                }
                if (Attempt + 1 < MaxAttempts)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                }
            }
            return Hr;
        };

        // 关键解耦：严禁在 NVENC 使用的同一个 ID3D11Device (NvencNative) 上创建 IDXGIOutputDuplication！
        // 同设备 DuplicateOutput 会让 NVIDIA WDDM 驱动把 NvEncLockBitstream 与 DWM VSync 帧锁串行化。
        // 始终在同一显卡（或输出显卡）创建独立采集 ID3D11Device，通过双缓冲 SharedTexture + ID3D11Fence 零拷贝桥接至 NVENC！
        ComPtr<ID3D11Device> CapDev;
        ComPtr<ID3D11DeviceContext> CapCtx;
        if (SameAdapter)
        {
            if (!CreateDedicatedCaptureDevice(NvencAdapter.Get(), CapDev, CapCtx))
            {
                return false;
            }
            DuplHr = TryDuplicate(CapDev.Get(), 6);
        }
        else
        {
            // 优先单次尝试在 NVENC 所在显卡上用独立采集设备直采 IDD/SudoVDA 虚拟屏（不重试 DXGI_ERROR_UNSUPPORTED）
            if (CreateDedicatedCaptureDevice(NvencAdapter.Get(), CapDev, CapCtx))
            {
                DuplHr = TryDuplicate(CapDev.Get(), 1);
                if (SUCCEEDED(DuplHr))
                {
                    SameAdapter = true;
                }
            }
            if (FAILED(DuplHr))
            {
                if (!CreateDedicatedCaptureDevice(FoundAdapter.Get(), CapDev, CapCtx))
                {
                    return false;
                }
                DuplHr = TryDuplicate(CapDev.Get(), 6);
            }
        }
        if (FAILED(DuplHr))
        {
            return false;
        }

        const int W = MatchedDesc.DesktopCoordinates.right - MatchedDesc.DesktopCoordinates.left;
        const int H = MatchedDesc.DesktopCoordinates.bottom - MatchedDesc.DesktopCoordinates.top;
        if (W <= 0 || H <= 0)
        {
            return false;
        }

        detail::D3d11DeviceLock Lock(Device.get());
        DxgiDupl = std::move(Dupl);
        DxgiSameAdapter = SameAdapter;
        DxgiUseStagingBridge = false;
        DxgiCapDev = std::move(CapDev);
        DxgiCapCtx = std::move(CapCtx);
        CurrentMonitor = MatchedDesc.Monitor;
        CurrentMonitorRect = MatchedDesc.DesktopCoordinates;
        Dimensions = {W, H};
        CanvasInitialized = false;
        SeededStaticFrame = false;
        MoveScratch.Reset();
        CanvasTex.Reset();
        for (auto& Tex : SharedSrcRing)
        {
            Tex.Reset();
        }
        for (auto& Tex : SharedDstRing)
        {
            Tex.Reset();
        }
        CapCtx4.Reset();
        NvencCtx4.Reset();
        CapFence.Reset();
        NvencFence.Reset();
        SharedFenceValue = 0;
        SharedRingIndex = 0;
        StagingSrcTex.Reset();
        return InitDxgiBridgeResourcesLocked(NvencNative, W, H, SameAdapter);
    }

    auto WgcCapture::CaptureState::ApplyDxgiDirtyAndMoveRectsLocked(ID3D11Texture2D* AcquiredTex,
        bool FullCopy, const DXGI_OUTDUPL_MOVE_RECT* Moves, UINT MoveCount, const RECT* Dirties,
        UINT DirtyCount)
        -> void
    {
        auto* CapCtx = DxgiCapCtx.Get();
        if (FullCopy)
        {
            CapCtx->CopyResource(CanvasTex.Get(), AcquiredTex);
            CanvasInitialized = true;
            return;
        }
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
                    {
                        continue;
                    }
                    D3D11_BOX SrcBox{
                        static_cast<UINT>(std::clamp<int>(M.SourcePoint.x, 0, Dimensions.Width)),
                        static_cast<UINT>(std::clamp<int>(M.SourcePoint.y, 0, Dimensions.Height)),
                        0,
                        static_cast<UINT>(std::clamp<int>(M.SourcePoint.x + W, 0, Dimensions.Width)),
                        static_cast<UINT>(std::clamp<int>(M.SourcePoint.y + H, 0, Dimensions.Height)),
                        1};
                    if (SrcBox.right <= SrcBox.left || SrcBox.bottom <= SrcBox.top)
                    {
                        continue;
                    }
                    CapCtx->CopySubresourceRegion(MoveScratch.Get(), 0,
                        static_cast<UINT>(
                            std::clamp<int>(M.DestinationRect.left, 0, Dimensions.Width)),
                        static_cast<UINT>(
                            std::clamp<int>(M.DestinationRect.top, 0, Dimensions.Height)),
                        0, CanvasTex.Get(), 0, &SrcBox);
                }
                for (UINT I = 0; I < MoveCount; ++I)
                {
                    const auto& M = Moves[I];
                    D3D11_BOX DstBox{
                        static_cast<UINT>(
                            std::clamp<int>(M.DestinationRect.left, 0, Dimensions.Width)),
                        static_cast<UINT>(
                            std::clamp<int>(M.DestinationRect.top, 0, Dimensions.Height)),
                        0,
                        static_cast<UINT>(
                            std::clamp<int>(M.DestinationRect.right, 0, Dimensions.Width)),
                        static_cast<UINT>(
                            std::clamp<int>(M.DestinationRect.bottom, 0, Dimensions.Height)),
                        1};
                    if (DstBox.right <= DstBox.left || DstBox.bottom <= DstBox.top)
                    {
                        continue;
                    }
                    CapCtx->CopySubresourceRegion(CanvasTex.Get(), 0, DstBox.left, DstBox.top, 0,
                        MoveScratch.Get(), 0, &DstBox);
                }
            }
            else
            {
                CapCtx->CopyResource(CanvasTex.Get(), AcquiredTex);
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
            {
                continue;
            }
            CapCtx->CopySubresourceRegion(CanvasTex.Get(), 0, Box.left, Box.top, 0, AcquiredTex, 0,
                &Box);
        }
    }

    auto WgcCapture::CaptureState::StartDxgiThread()
        -> void
    {
        if (!UsesDxgi)
        {
            return;
        }
        {
            std::scoped_lock Guard(Mutex);
            DxgiStarted = true;
        }
        SwitchCv.notify_all();
    }

    auto WgcCapture::CaptureState::StopDxgiThread()
        -> void
    {
        {
            std::scoped_lock Guard(Mutex);
            DxgiStarted = true;
        }
        DxgiThread.request_stop();
        SwitchCv.notify_all();
        if (DxgiThread.joinable())
        {
            DxgiThread.join();
        }
    }

    auto WgcCapture::CaptureState::RunDxgiLoop(std::stop_token Stop, HMONITOR InitialMonitor)
        -> void
    {
        using Microsoft::WRL::ComPtr;
        detail::AttachCurrentThreadToInputDesktop();
        // 使用 ABOVE_NORMAL + MMCSS "Games" + 1ms 时钟域：保证微秒级 DWM 唤醒同时绝不饿死 d3d11convert / NVENC。
        const detail::ScopedMmcssPriority Priority(
            L"Games", nullptr, true, THREAD_PRIORITY_ABOVE_NORMAL);
        const bool AllowFallback = (InitialMonitor == nullptr);
        {
            bool Ready = false;
            for (int Attempt = 0; Attempt < (AllowFallback ? 1 : 8) && !Stop.stop_requested() && !Stopped;
                 ++Attempt)
            {
                {
                    std::scoped_lock Guard(Mutex);
                    Ready = TryInitDxgiDuplication(InitialMonitor, AllowFallback);
                }
                if (Ready)
                {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            std::scoped_lock Guard(Mutex);
            DxgiInitOk = Ready;
            DxgiInitDone = true;
        }
        SwitchCv.notify_all();
        if (!DxgiInitOk)
        {
            return;
        }

        // 等待 Endpoint::Start() 将管线切入 PLAYING 并调用 WgcCapture::Start() 后再开始推帧
        {
            std::unique_lock Lock(Mutex);
            SwitchCv.wait(Lock,
                [this, &Stop] { return DxgiStarted || Stopped.load() || Stop.stop_requested(); });
            if (Stopped.load() || Stop.stop_requested())
            {
                return;
            }
        }

        std::vector<std::uint8_t> MetaBuf;
        MetaBuf.reserve(64 * 1024);
        auto FirstFrameWaitSince = Clock::now();
        Clock::time_point NextReplay{};

        while (!Stop.stop_requested() && !Stopped)
        {
            // 检查是否有热切显示器请求（<15ms 零重连切换桌面/副屏）
            if (const auto SwitchTo = PendingMonitor.exchange(0, std::memory_order_acq_rel);
                SwitchTo != 0)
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
                        {
                            SeededStaticFrame = true;
                        }
                    }
                    else
                    {
                        (void)TryInitDxgiDuplication(CurrentMonitor, CurrentMonitor == nullptr);
                        if (DxgiDupl)
                        {
                            RebuildPoolAndCaps(nullptr);
                        }
                    }
                    FirstFrameWaitSince = Clock::now();
                    SwitchSucceeded = Ok;
                    SwitchDone = true;
                }
                SwitchCv.notify_all();
                if (Immediate)
                {
                    PushBufferSerialized(Immediate);
                }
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

            // 仅在冷启动首帧尚未通过 appsrc src pad 期间主动让出 D3D11 设备锁；一旦首帧通过即全程零睡眠满血运行。
            if (!DownstreamReady.load(std::memory_order_acquire) && CanvasInitialized &&
                gst_app_src_get_current_level_buffers(Source.get()) >= 1)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

            DXGI_OUTDUPL_FRAME_INFO FrameInfo{};
            ComPtr<IDXGIResource> Resource;
            const bool ConstantActive = ConstantFps.load(std::memory_order_relaxed);
            const UINT WaitMs = CanvasInitialized ? (ConstantActive ? 1u : 2u) : 20u;
            const HRESULT AcquireHr = DxgiDupl->AcquireNextFrame(WaitMs, &FrameInfo,
                Resource.GetAddressOf());
            if (AcquireHr == DXGI_ERROR_WAIT_TIMEOUT)
            {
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
                    {
                        PushBufferSerialized(Seed);
                    }
                    continue;
                }
                const bool NeedForcePush = ReplayRequested.exchange(false, std::memory_order_acq_rel);
                const auto NowPush = Clock::now();
                const unsigned CurThrottle = ThrottleFps.load(std::memory_order_relaxed);
                const unsigned TargetFps = std::clamp(CurThrottle ? CurThrottle : Config.Fps, 1u, 240u);
                const auto FramePeriod = std::chrono::nanoseconds(1000000000 / TargetFps);
                // 独立维护 NextReplay 节拍，绝不改写实帧限频 Next，彻底杜绝静态复推帧误杀随后到达的真实鼠标/拖拽帧！
                const bool ConstantDue = CanvasInitialized && ConstantActive &&
                    (NextReplay == Clock::time_point{} || NowPush >= NextReplay);
                if (NeedForcePush || ConstantDue)
                {
                    GstBuffer* Replay = nullptr;
                    {
                        std::scoped_lock Guard(Mutex);
                        Replay = TakeReplayFrameLocked();
                    }
                    if (Replay)
                    {
                        if (ConstantDue)
                        {
                            NextReplay = NextReplay == Clock::time_point{}
                                ? (NowPush + FramePeriod)
                                : std::max(NextReplay + FramePeriod, NowPush);
                        }
                        PushBufferSerialized(Replay);
                    }
                }
                continue;
            }
            if (FAILED(AcquireHr))
            {
                detail::AttachCurrentThreadToInputDesktop();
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

                auto ReleaseNow() noexcept -> void
                {
                    if (Dupl)
                    {
                        Dupl->ReleaseFrame();
                        Dupl.Reset();
                    }
                }

                ~FrameGuard()
                {
                    ReleaseNow();
                }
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
                    {
                        PushBufferSerialized(Replay);
                    }
                }
                continue;
            }

            ComPtr<ID3D11Texture2D> AcquiredTex;
            if (FAILED(Resource.As(&AcquiredTex)))
            {
                continue;
            }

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

            // 帧率门控前置到显存拷贝之前，保留 1/4 帧周期容差确保高刷 VSync 轻微抖动不误丢帧。
            const auto GateNow = Clock::now();
            const unsigned GateThrottle = ThrottleFps.load(std::memory_order_relaxed);
            const unsigned GateFps = std::clamp(GateThrottle ? GateThrottle : Config.Fps, 1u, 240u);
            const auto GatePeriod = std::chrono::nanoseconds(1000000000 / GateFps);
            const bool GateForce = ReplayRequested.exchange(false, std::memory_order_acq_rel);
            if (!GateForce && CanvasInitialized && Next > GateNow + GatePeriod / 4)
            {
                continue;
            }

            UINT MoveCount = 0;
            UINT DirtyCount = 0;
            const DXGI_OUTDUPL_MOVE_RECT* Moves = nullptr;
            const RECT* Dirties = nullptr;
            std::uint64_t DirtyArea = 0;
            const std::uint64_t FrameArea = std::uint64_t{static_cast<unsigned>(Dimensions.Width)} *
                static_cast<unsigned>(Dimensions.Height);
            if (!DxgiSameAdapter && CanvasInitialized && FrameInfo.TotalMetadataBufferSize > 0)
            {
                if (MetaBuf.size() < FrameInfo.TotalMetadataBufferSize)
                {
                    MetaBuf.resize(FrameInfo.TotalMetadataBufferSize);
                }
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
                {
                    break;
                }
                const auto Now = Clock::now();
                const auto Period = std::chrono::nanoseconds(1000000000 / std::max(1u, Config.Fps));
                const bool FullCopy = DxgiSameAdapter || !CanvasInitialized ||
                    (MoveCount == 0 && DirtyCount == 0) || DirtyArea * 100ull >= FrameArea * 65ull;

                const std::size_t Slot =
                    DxgiUseStagingBridge ? 0u : (SharedRingIndex++ % SharedSrcRing.size());
                std::uint64_t WaitFenceVal = 0;
                auto* CapCtx = DxgiCapCtx.Get();
                if (DxgiSameAdapter && !DxgiUseStagingBridge)
                {
                    // 同显卡独立采集设备：写入双缓冲共享纹理槽 + GPU 异步围栏 Signal + 立刻释放 DWM 帧锁。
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
                    CanvasInitialized = true;
                }
                else
                {
                    ApplyDxgiDirtyAndMoveRectsLocked(
                        AcquiredTex.Get(), FullCopy, Moves, MoveCount, Dirties, DirtyCount);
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
                        TransferDxgiStagingBridgeLocked(FullCopy, Moves, MoveCount, Dirties, DirtyCount);
                    }
                }

                GstBufferPoolAcquireParams Params{};
                Params.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT;
                GstBuffer* Raw = nullptr;
                if (gst_buffer_pool_acquire_buffer(Buffers.get(), &Raw, &Params) != GST_FLOW_OK)
                {
                    continue;
                }
                Next = (Next < GateNow - GatePeriod ? GateNow : Next) + GatePeriod;
                std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)> Output(Raw, gst_buffer_unref);
                auto* Memory = gst_buffer_peek_memory(Output.get(), 0);
                GstMapInfo Map{};
                if (gst_memory_map(Memory, &Map, static_cast<GstMapFlags>(GST_MAP_WRITE | GST_MAP_D3D11)))
                {
                    {
                        detail::D3d11DeviceLock Lock(Device.get());
                        if (WaitFenceVal != 0 && NvencCtx4 && NvencFence)
                        {
                            NvencCtx4->Wait(NvencFence.Get(), WaitFenceVal);
                        }
                        // 同上下文直接排队进 d3d11convert，省去多余 Context->Flush() 的额外 WDDM 提交开销
                        Context->CopySubresourceRegion(reinterpret_cast<ID3D11Texture2D*>(Map.data),
                            gst_d3d11_memory_get_subresource_index(GST_D3D11_MEMORY_CAST(Memory)),
                            0, 0, 0, SharedDstRing[Slot].Get(), 0, nullptr);
                    }
                    gst_memory_unmap(Memory, &Map);
                    GST_BUFFER_DURATION(Output.get()) = static_cast<GstClockTime>(Period.count());
                    LastFrame.reset(gst_buffer_ref(Output.get()));
                    LastPush = Now;
                    ToPush = Output.release();
                }
            }
            if (ToPush)
            {
                NextReplay = Clock::now() + GatePeriod;
                PushBufferSerialized(ToPush);
            }
        }
    }
} // namespace lr::media
#endif
