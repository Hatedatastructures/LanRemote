#include "MobileDirectState.hpp"
#include <LanRemote/Media/Endpoint.hpp>

#include <gst/app/gstappsink.h>
#include <gst/video/video-event.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace lr::media
{
    namespace
    {
        template <class T>
        auto GstOwned(T* Ptr)
        {
            return std::unique_ptr<T, void (*)(T*)>(Ptr, [](T* P) { gst_object_unref(P); });
        }

        [[nodiscard]] auto HasElementFactory(const char* Name)
            -> bool
        {
            return static_cast<bool>(GstOwned(gst_element_factory_find(Name)));
        }

        [[nodiscard]] auto ComputeNvencVbvKbits(unsigned Kbps, unsigned Fps) noexcept
            -> unsigned
        {
            // 3 帧弹性 VBV 缓冲（下限 1500 kbits、上限 24000 kbits），
            // 彻底避免窗口拖拽/快速滚动瞬间 VBV 撞顶引发 QP 暴涨糊屏，同时保持超低端到端延迟。
            const unsigned ClampedFps = std::clamp(Fps, 30u, 144u);
            return std::clamp((Kbps * 3u) / ClampedFps, 1500u, 24000u);
        }

        [[nodiscard]] auto FormatNvencElement(const char* ElementName, unsigned Kbps, unsigned Fps,
            bool FullBitrate)
            -> std::string
        {
            // 默认限顶低延迟 VBR（rc-mode=vbr + qp-max-i=28/qp-max-p=30）：静止省流且拖拽绝不糊屏；
            // 开启「码率实时打满」时热切 rc-mode=cbr，保持满码率无波动输出。
            const unsigned VbvKbits = ComputeNvencVbvKbits(Kbps, Fps);
            return std::string(ElementName) +
                " name=encoder preset=p1 tune=ultra-low-latency rc-mode=" +
                (FullBitrate ? "cbr" : "vbr") +
                " multi-pass=disabled spatial-aq=false temporal-aq=false strict-gop=true "
                "zerolatency=true bframes=0 gop-size=-1 repeat-sequence-header=true aud=false "
                "qp-max-i=28 qp-max-p=30 bitrate=" +
                std::to_string(Kbps) + " max-bitrate=" + std::to_string(Kbps) +
                " vbv-buffer-size=" + std::to_string(VbvKbits);
        }
    } // namespace

    MobileDirectHost::Impl::Impl(MobileDirectOptions Config)
        : Options_(std::move(Config)), AudioEnabled_(Options_.ShareAudio)
    {
        Initialize({});
        GenerateSessionKey();

#ifdef _WIN32
        OpenListenSocket();

        try
        {
            HighResTimer_.emplace();
            // 远控会话启动时唤醒可能处于熄屏节能状态的被控端显示器，避免 DXGI 采集不到任何帧
            SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
            INPUT WakeInput{};
            WakeInput.type = INPUT_MOUSE;
            WakeInput.mi.dwFlags = MOUSEEVENTF_MOVE;
            SendInput(1, &WakeInput, sizeof(WakeInput));
            // 虚拟屏切换拓扑后给 DWM 150ms 稳定期，避免刚建屏时 DXGI 抓到空/黑交换链
            if (Options_.Video.VirtualDisplay)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            }
            // 优先采用原生零拷贝 DXGI 脏矩形局部动态渲染，异常或安全桌面自动无缝回退 GStreamer DXGI / H.264。
            std::vector<std::pair<bool, bool>> Attempts;
            Attempts.reserve(4);
            const auto AddAttempt = [&](bool UseWgc, bool AllowHevc)
            {
                const std::pair<bool, bool> Pair{UseWgc, AllowHevc};
                if (std::ranges::find(Attempts, Pair) == Attempts.end())
                {
                    Attempts.push_back(Pair);
                }
            };
            AddAttempt(true, Options_.PreferHevc);
            AddAttempt(false, Options_.PreferHevc);
            AddAttempt(true, false);
            AddAttempt(false, false);
            std::exception_ptr LastError;
            bool Started = false;
            for (const auto [UseWgc, AllowHevc] : Attempts)
            {
                try
                {
                    TeardownPipeline();
                    BuildPipeline(UseWgc, AllowHevc);
                    Started = true;
                    break;
                }
                catch (...)
                {
                    LastError = std::current_exception();
                }
            }
            if (!Started)
            {
                if (LastError)
                {
                    std::rethrow_exception(LastError);
                }
                throw std::runtime_error("cannot start direct stream pipeline");
            }
        }
        catch (...)
        {
            Close();
            throw;
        }
#else
        throw std::runtime_error("MobileDirectHost is only supported on Windows");
#endif
    }

    auto MobileDirectHost::Impl::Start()
        -> void
    {
#ifdef _WIN32
        InitUdpEngine();
        Worker_ = std::thread([this] { RunWorker(); });
#endif
    }

    MobileDirectHost::Impl::~Impl()
    {
        Close();
    }

    auto MobileDirectHost::Impl::TeardownPipeline()
        -> void
    {
#ifdef _WIN32
        if (NativeCapture_)
        {
            NativeCapture_->Stop();
        }
#endif
        if (Pipeline_)
        {
            gst_element_set_state(Pipeline_, GST_STATE_NULL);
        }
#ifdef _WIN32
        NativeCapture_.reset();
#endif
        auto ClearElement = [](GstElement*& Elem)
        {
            if (Elem)
            {
                gst_object_unref(Elem);
                Elem = nullptr;
            }
        };
        ClearElement(Encoder_);
        ClearElement(Sink_);
        ClearElement(Pipeline_);
    }

    auto MobileDirectHost::Impl::BuildPipeline(bool UseWgc, bool AllowHevc)
        -> void
    {
#ifdef _WIN32
        const bool HasNvencHevc =
            AllowHevc && !Options_.Video.Software && HasElementFactory("nvd3d11h265enc");
        const bool HasNvencAvc =
            !HasNvencHevc && !Options_.Video.Software && HasElementFactory("nvd3d11h264enc");
        const bool HasMf =
            !HasNvencHevc && !HasNvencAvc && !Options_.Video.Software && HasElementFactory("mfh264enc");
        const auto W = Options_.Video.MaxWidth;
        const auto H = Options_.Video.MaxHeight;
        const auto Fps = Options_.Video.Fps;
        const auto Kbps = std::clamp(Options_.Video.Kbps, 1000u, 500000u);
        TargetBitrateKbps_.store(Kbps, std::memory_order_relaxed);
        CurrentBitrateKbps_.store(Kbps, std::memory_order_relaxed);
        UsesNvenc_ = HasNvencHevc || HasNvencAvc;
        // 仅 WGC scRGB 管线执行 PQ 转换；DXGI 回退路径绝不将 8-bit BGRA 误标为 bt2100-pq（避免严重过曝）
        const bool Hdr10 = UseWgc && HasNvencHevc && Options_.Video.Color == VideoColor::Hdr10;
        ActiveHdr10_ = Hdr10;
        const std::string CaptureTag = UseWgc ? "WGC Direct" : "DXGI Direct";

        // 单帧零积压硬件管线：DXGI/WGC -> d3d11convert -> queue(max=1) -> NVENC(无 parser 缓冲) -> appsink(max=1)
        std::string Desc;
        if (UseWgc)
        {
            Desc = "appsrc name=capture is-live=true do-timestamp=true format=time max-buffers=1 "
                   "max-bytes=0 leaky-type=downstream ! ";
        }
        else
        {
            Desc = "d3d11screencapturesrc name=capture show-cursor=true";
            if (Options_.Monitor != 0)
            {
                Desc += " monitor-handle=" + std::to_string(Options_.Monitor);
            }
            Desc += " ! video/x-raw(memory:D3D11Memory),format=BGRA,framerate=" + std::to_string(Fps) +
                "/1 ! ";
        }
        Desc += std::string(
                    "d3d11convert gamma-mode=none primaries-mode=none ! "
                    "video/x-raw(memory:D3D11Memory),format=") +
            (Hdr10 ? "P010_10LE,colorimetry=bt2100-pq,width=" : "NV12,colorimetry=bt709,width=") +
            std::to_string(W) + ",height=" + std::to_string(H) + ",framerate=" + std::to_string(Fps) +
            "/1,pixel-aspect-ratio=1/1 ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 "
            "leaky=downstream ! ";

        const bool FullBitrate = FullBitrate_.load(std::memory_order_acquire);
        if (HasNvencHevc)
        {
            Desc += FormatNvencElement("nvd3d11h265enc", Kbps, Fps, FullBitrate) +
                (Hdr10 ? " ! video/x-h265,stream-format=byte-stream,alignment=au,profile=main-10 ! "
                       : " ! video/x-h265,stream-format=byte-stream,alignment=au ! ");
            Codec_ = "h265";
            Backend_ = CaptureTag + (Hdr10 ? " / NVENC H.265 10-bit HDR" : " / NVENC H.265");
        }
        else if (HasNvencAvc)
        {
            Desc += FormatNvencElement("nvd3d11h264enc", Kbps, Fps, FullBitrate) +
                " ! video/x-h264,stream-format=byte-stream,alignment=au ! ";
            Codec_ = "h264";
            Backend_ = CaptureTag + " / NVENC H.264";
        }
        else if (HasMf)
        {
            Desc += "mfh264enc name=encoder low-latency=true gop-size=-1 bitrate=" +
                std::to_string(Kbps) +
                " ! h264parse name=parsed config-interval=-1 ! "
                "video/x-h264,stream-format=byte-stream,alignment=au ! ";
            Codec_ = "h264";
            Backend_ = CaptureTag + " / MF H.264";
        }
        else
        {
            Desc += "d3d11download ! videoconvert ! video/x-raw,format=I420 ! openh264enc name=encoder "
                    "complexity=low rate-control=bitrate enable-frame-skip=true bitrate=" +
                std::to_string(Kbps * 1000u) +
                " ! h264parse name=parsed config-interval=-1 ! "
                "video/x-h264,stream-format=byte-stream,alignment=au ! ";
            Codec_ = "h264";
            Backend_ = CaptureTag + " / OpenH264";
        }
        Desc += "appsink name=sink sync=false async=false emit-signals=false max-buffers=2 drop=false";

        GError* Err = nullptr;
        Pipeline_ = gst_parse_launch(Desc.c_str(), &Err);
        if (Err || !Pipeline_)
        {
            const std::string Msg = Err ? Err->message : "cannot build direct stream pipeline";
            g_clear_error(&Err);
            if (Pipeline_)
            {
                gst_object_unref(Pipeline_);
                Pipeline_ = nullptr;
            }
            throw std::runtime_error(Msg);
        }
        Encoder_ = gst_bin_get_by_name(GST_BIN(Pipeline_), "encoder");
        Sink_ = gst_bin_get_by_name(GST_BIN(Pipeline_), "sink");
        if (UseWgc)
        {
            auto Capture = GstOwned(gst_bin_get_by_name(GST_BIN(Pipeline_), "capture"));
            gint64 Luid = 0;
            const bool HasLuid = Encoder_ &&
                g_object_class_find_property(G_OBJECT_GET_CLASS(Encoder_), "adapter-luid") != nullptr;
            if (HasLuid)
            {
                g_object_get(Encoder_, "adapter-luid", &Luid, nullptr);
            }
            NativeCapture_ = std::make_unique<WgcCapture>(Capture.get(), Pipeline_, Options_.Monitor,
                HasLuid && Luid ? std::optional<std::int64_t>(Luid) : std::nullopt, Options_.Video,
                Options_.CaptureHdr ? std::optional(Options_.SdrWhiteNits) : std::nullopt);
            NativeCapture_->SetCursorCapture(true);
            NativeCapture_->SetConstantFps(FullFps_.load(std::memory_order_acquire));
            if (!Options_.CaptureHdr && NativeCapture_->UsesDxgiDirtyRects())
            {
                Backend_ = std::string("DXGI DirtyRect / ") +
                    (HasNvencHevc ? "NVENC H.265" : HasNvencAvc ? "NVENC H.264" : "Encoder");
            }
        }
        const auto Change = gst_element_set_state(Pipeline_, GST_STATE_PLAYING);
        if (Change == GST_STATE_CHANGE_FAILURE ||
            (Change == GST_STATE_CHANGE_ASYNC &&
                gst_element_get_state(Pipeline_, nullptr, nullptr, 3 * GST_SECOND) ==
                    GST_STATE_CHANGE_FAILURE))
        {
            throw std::runtime_error("cannot start direct stream pipeline");
        }
        if (NativeCapture_)
        {
            NativeCapture_->Start();
        }
#else
        (void)UseWgc;
        (void)AllowHevc;
#endif
    }

    auto MobileDirectHost::Impl::ApplyEncoderBitrate(unsigned Kbps, bool RequestKey)
        -> void
    {
        const unsigned Clamped = std::clamp(Kbps, 2000u, 500000u);
        CurrentBitrateKbps_.store(Clamped, std::memory_order_relaxed);
#ifdef _WIN32
        UpdateTcpSendBuffer(Clamped);
#endif
        {
            std::scoped_lock Lock(ForceKeyMutex_);
            if (!Encoder_ || Stopping_.load())
            {
                return;
            }
            auto* Klass = G_OBJECT_GET_CLASS(Encoder_);
            if (g_object_class_find_property(Klass, "bitrate") != nullptr)
            {
                if (UsesNvenc_)
                {
                    // 升码率时先升 max-bitrate 再升 bitrate，降码率时先降 bitrate 再降 max-bitrate，
                    // 且不再动态改写 vbv-buffer-size，杜绝 NvEncReconfigureEncoder 失败触发 40~150ms 会话重建！
                    const bool HasMaxBitrate =
                        g_object_class_find_property(Klass, "max-bitrate") != nullptr;
                    guint CurBitrate = 0;
                    g_object_get(Encoder_, "bitrate", &CurBitrate, nullptr);
                    if (HasMaxBitrate)
                    {
                        if (Clamped >= CurBitrate)
                        {
                            g_object_set(Encoder_, "max-bitrate", static_cast<guint>(Clamped),
                                "bitrate", static_cast<guint>(Clamped), nullptr);
                        }
                        else
                        {
                            g_object_set(Encoder_, "bitrate", static_cast<guint>(Clamped),
                                "max-bitrate", static_cast<guint>(Clamped), nullptr);
                        }
                    }
                    else
                    {
                        g_object_set(Encoder_, "bitrate", static_cast<guint>(Clamped), nullptr);
                    }
                }
                else if (Backend_.find("OpenH264") != std::string::npos)
                {
                    g_object_set(Encoder_, "bitrate", static_cast<guint>(Clamped * 1000u), nullptr);
                }
                else
                {
                    g_object_set(Encoder_, "bitrate", static_cast<guint>(Clamped), nullptr);
                }
            }
        }
        if (RequestKey)
        {
            ForceKeyframe();
        }
    }

    auto MobileDirectHost::Impl::SetBitrateKbps(unsigned Kbps)
        -> void
    {
        const unsigned Clamped = std::clamp(Kbps, 2000u, 500000u);
        TargetBitrateKbps_.store(Clamped, std::memory_order_relaxed);
        ApplyEncoderBitrate(Clamped, true);
    }

    auto MobileDirectHost::Impl::SetStreamPerformance(bool FullFps, bool FullBitrate)
        -> void
    {
        FullFps_.store(FullFps, std::memory_order_release);
        FullBitrate_.store(FullBitrate, std::memory_order_release);
        {
            std::scoped_lock Lock(ForceKeyMutex_);
#ifdef _WIN32
            if (NativeCapture_)
            {
                NativeCapture_->SetConstantFps(FullFps);
            }
#endif
            if (Encoder_ && UsesNvenc_ && !Stopping_.load())
            {
                if (g_object_class_find_property(G_OBJECT_GET_CLASS(Encoder_), "rc-mode") != nullptr)
                {
                    gst_util_set_object_arg(G_OBJECT(Encoder_), "rc-mode",
                        FullBitrate ? "cbr" : "vbr");
                }
            }
        }
        if (FullBitrate)
        {
            const unsigned Target = TargetBitrateKbps_.load(std::memory_order_relaxed);
            ApplyEncoderBitrate(Target, false);
        }
    }

    auto MobileDirectHost::Impl::ForceKeyframe()
        -> void
    {
        std::scoped_lock Lock(ForceKeyMutex_);
        if (!Encoder_ || Stopping_.load())
        {
            return;
        }
        // 直接向编码器 sink pad 下发单个 downstream FKU 事件：d3d11screencapturesrc 不处理 upstream FKU。
        bool Sent = false;
        if (auto SinkPad = GstOwned(gst_element_get_static_pad(Encoder_, "sink")))
        {
            Sent = gst_pad_send_event(SinkPad.get(),
                       gst_video_event_new_downstream_force_key_unit(
                           GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE, TRUE, 0)) !=
                FALSE;
        }
        if (!Sent)
        {
            if (auto SrcPad = GstOwned(gst_element_get_static_pad(Encoder_, "src")))
            {
                gst_pad_send_event(SrcPad.get(),
                    gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
            }
        }
#ifdef _WIN32
        if (NativeCapture_)
        {
            NativeCapture_->ReplayLastFrame();
        }
#endif
    }

    auto MobileDirectHost::Impl::SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height,
        unsigned DisplayId)
        -> void
    {
        if (Stopping_.load() || Failed_.load() || !Monitor || Width < 64 || Height < 64)
        {
            return;
        }
        std::scoped_lock Lock(SwitchMutex_);
        PendingSwitch_ = MonitorSwitchRequest{Monitor, Width, Height, DisplayId};
    }

    auto MobileDirectHost::Impl::Close()
        -> void
    {
        if (Stopping_.exchange(true))
        {
            return;
        }
        CloseUdpEngine();
#ifdef _WIN32
        ShutdownClientSocket();
#endif
        {
            std::scoped_lock Lock(ForceKeyMutex_);
#ifdef _WIN32
            if (NativeCapture_)
            {
                NativeCapture_->Stop();
            }
#endif
            if (Pipeline_)
            {
                gst_element_set_state(Pipeline_, GST_STATE_NULL);
            }
        }
        // 先回收 Worker_（InputThread_ 与 AudioThread_ 的唯一启动方），再依次回收子线程，彻底消除 SOCKET/管线 UAF 竞态。
        if (Worker_.joinable())
        {
            Worker_.join();
        }
        if (InputThread_.joinable())
        {
            InputThread_.join();
        }
        if (AudioThread_.joinable())
        {
            AudioThread_.join();
        }
#ifdef _WIN32
        CloseTcpSockets();
#endif
        {
            std::scoped_lock Lock(ForceKeyMutex_);
            TeardownPipeline();
        }
#ifdef _WIN32
        HighResTimer_.reset();
#endif
    }

#ifdef _WIN32
    auto MobileDirectHost::Impl::RunWorker()
        -> void
    {
        const detail::ScopedMmcssPriority ThreadGuard(
            L"Games", nullptr, false, THREAD_PRIORITY_HIGHEST);
        struct DisplayAwakeGuard
        {
            DisplayAwakeGuard()
            {
                SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
            }

            ~DisplayAwakeGuard()
            {
                SetThreadExecutionState(ES_CONTINUOUS);
            }
        } const AwakeGuard;

        const SOCKET Accepted = AcceptAndAuthenticateClient();
        if (Accepted == INVALID_SOCKET)
        {
            return;
        }
        ForceKeyframe();

        bool GotFirstKeyframe = false;
        bool RetriedWgc = NativeCapture_ != nullptr;
        const auto StartClock = std::chrono::steady_clock::now();
        auto LastInitKeyReq = StartClock;
        TcpAimdState Aimd{StartClock, StartClock};

        auto Bus = Pipeline_ ? GstOwned(gst_element_get_bus(Pipeline_))
                             : GstOwned(static_cast<GstBus*>(nullptr));
        while (!Stopping_.load() && !Failed_.load())
        {
            if (const unsigned PendingKbps =
                    UdpPendingBitrateKbps_.exchange(0u, std::memory_order_acq_rel);
                PendingKbps != 0u)
            {
                ApplyEncoderBitrate(PendingKbps, false);
            }
            if (UdpForceKeyPending_.exchange(false, std::memory_order_acq_rel))
            {
                ForceKeyframe();
            }
            std::optional<MonitorSwitchRequest> PendingSwitch;
            {
                std::scoped_lock Lock(SwitchMutex_);
                if (PendingSwitch_)
                {
                    PendingSwitch = std::exchange(PendingSwitch_, std::nullopt);
                }
            }
            if (PendingSwitch)
            {
                try
                {
                    {
                        std::scoped_lock Lock(ForceKeyMutex_);
                        TeardownPipeline();
                        Options_.Monitor = PendingSwitch->Monitor;
                        Options_.Video.MaxWidth = PendingSwitch->Width;
                        Options_.Video.MaxHeight = PendingSwitch->Height;
                        BuildPipeline(false, Codec_ == "h265");
                        Bus = Pipeline_ ? GstOwned(gst_element_get_bus(Pipeline_))
                                        : GstOwned(static_cast<GstBus*>(nullptr));
                    }
                    GotFirstKeyframe = false;
                    RetriedWgc = NativeCapture_ != nullptr;
                    if (!SendDisplayChangedNotice(Accepted, PendingSwitch->Width,
                            PendingSwitch->Height, PendingSwitch->DisplayId))
                    {
                        MarkFailed();
                        break;
                    }
                    ForceKeyframe();
                }
                catch (...)
                {
                    MarkFailed();
                    break;
                }
            }

            GstSample* Sample =
                Sink_ ? gst_app_sink_try_pull_sample(GST_APP_SINK(Sink_), 5 * GST_MSECOND) : nullptr;
            if (!Sample)
            {
                bool PipelineDead = false;
                if (Bus)
                {
                    if (GstMessage* Msg = gst_bus_pop_filtered(Bus.get(),
                            static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS)))
                    {
                        gst_message_unref(Msg);
                        PipelineDead = true;
                    }
                }
                const bool StalledFirstFrame = !GotFirstKeyframe &&
                    (std::chrono::steady_clock::now() - StartClock >= std::chrono::milliseconds(1600));
                if (!RetriedWgc && (PipelineDead || StalledFirstFrame))
                {
                    // 虚拟屏或跨显卡 DXGI 采集首帧黑屏/出错时，自动热切换至同 GPU LUID 的 WGC 采集
                    RetriedWgc = true;
                    try
                    {
                        std::scoped_lock Lock(ForceKeyMutex_);
                        TeardownPipeline();
                        BuildPipeline(true, Codec_ == "h265");
                        Bus = Pipeline_ ? GstOwned(gst_element_get_bus(Pipeline_))
                                        : GstOwned(static_cast<GstBus*>(nullptr));
                    }
                    catch (...)
                    {
                        MarkFailed();
                        break;
                    }
                    ForceKeyframe();
                    continue;
                }
                if (PipelineDead)
                {
                    MarkFailed();
                    break;
                }
                continue;
            }
            std::unique_ptr<GstSample, decltype(&gst_sample_unref)> Guard(Sample, gst_sample_unref);
            GstBuffer* Buf = gst_sample_get_buffer(Sample);
            if (!Buf)
            {
                continue;
            }
            const bool IsKey = !GST_BUFFER_FLAG_IS_SET(Buf, GST_BUFFER_FLAG_DELTA_UNIT);
            if (!GotFirstKeyframe)
            {
                if (!IsKey)
                {
                    const auto Now = std::chrono::steady_clock::now();
                    if (Now - LastInitKeyReq >= std::chrono::milliseconds(100))
                    {
                        LastInitKeyReq = Now;
                        ForceKeyframe();
                    }
                    continue;
                }
                GotFirstKeyframe = true;
            }
            GstMapInfo Map{};
            if (!gst_buffer_map(Buf, &Map, GST_MAP_READ))
            {
                continue;
            }
            const auto SendStart = std::chrono::steady_clock::now();
            const auto NowUs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(SendStart - StartClock).count());
            std::int64_t SendUs = 0;
            bool UsedTcp = false;
            const bool Sent = SendVideoFramePayload(
                Accepted, {Map.data, Map.size}, IsKey, NowUs, SendUs, UsedTcp);
            gst_buffer_unmap(Buf, &Map);

            if (!Sent)
            {
                MarkFailed();
                break;
            }
            UpdateTcpAimd(UsedTcp, IsKey, SendUs, std::chrono::steady_clock::now(), Aimd);
            Frames_.fetch_add(1, std::memory_order_relaxed);
        }
    }
#endif

    MobileDirectHost::MobileDirectHost(MobileDirectOptions Config)
        : State_(std::make_shared<Impl>(std::move(Config)))
    {
        try
        {
            State_->Start();
        }
        catch (...)
        {
            State_->Close();
            throw;
        }
    }

    MobileDirectHost::~MobileDirectHost()
    {
        if (State_)
        {
            State_->Close();
        }
    }

    auto MobileDirectHost::Port() const noexcept -> std::uint16_t
    {
        return State_->Port_;
    }

    auto MobileDirectHost::UdpPort() const noexcept -> std::uint16_t
    {
        return State_->UdpPort_;
    }

    auto MobileDirectHost::KeyBase64() const -> std::string
    {
        return State_->KeyB64_;
    }

    auto MobileDirectHost::Connected() const noexcept -> bool
    {
        return State_->Connected_.load();
    }

    auto MobileDirectHost::Failed() const noexcept -> bool
    {
        return State_->Failed_.load();
    }

    auto MobileDirectHost::Frames() const noexcept -> std::uint64_t
    {
        return State_->Frames_.load();
    }

    auto MobileDirectHost::BytesSent() const noexcept -> std::uint64_t
    {
        return State_->BytesSent_.load();
    }

    auto MobileDirectHost::BackendName() const -> std::string
    {
        return State_->Backend_;
    }

    auto MobileDirectHost::CodecName() const -> std::string
    {
        return State_->Codec_;
    }

    auto MobileDirectHost::IsHdr10() const noexcept -> bool
    {
        return State_->ActiveHdr10_;
    }

    void MobileDirectHost::SetBitrateKbps(unsigned Kbps)
    {
        State_->SetBitrateKbps(Kbps);
    }

    void MobileDirectHost::SetStreamPerformance(bool FullFps, bool FullBitrate)
    {
        State_->SetStreamPerformance(FullFps, FullBitrate);
    }

    void MobileDirectHost::ForceKeyframe()
    {
        State_->ForceKeyframe();
    }

    void MobileDirectHost::SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height,
        unsigned DisplayId)
    {
        State_->SwitchMonitor(Monitor, Width, Height, DisplayId);
    }

    void MobileDirectHost::Close()
    {
        State_->Close();
    }
} // namespace lr::media
