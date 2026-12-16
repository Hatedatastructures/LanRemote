#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Media/Detail/EncoderControl.hpp>
#include <LanRemote/Media/Detail/EndpointState.hpp>
#include <LanRemote/Media/Detail/GstHelpers.hpp>

#ifdef _WIN32
#include <LanRemote/Core/AsyncRuntime.hpp>
#include <gst/d3d11/gstd3d11.h>
#include <gst/video/videooverlay.h>
#endif

#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace lr::media
{
#ifdef _WIN32
    struct ReceiverDevice
    {
        std::mutex Mutex;
        detail::GstObjectPtr<GstD3D11Device> Device;

        void Attach(GstElement* Pipeline, GstElement* Decoder) noexcept
        {
            detail::GstObjectPtr<GstD3D11Device> Ready;
            {
                std::scoped_lock Guard(Mutex);
                Ready = std::move(Device);
            }
            if (!Ready)
                return;
            const auto Adapter = detail::QueryAdapterLuid(Decoder);
            gint64 Luid = 0;
            g_object_get(Ready.get(), "adapter-luid", &Luid, nullptr);
            auto* Native = gst_d3d11_device_get_device_handle(Ready.get());
            if (!Adapter || *Adapter != Luid || !Native || FAILED(Native->GetDeviceRemovedReason()))
                return;
            if (auto* Context = gst_d3d11_context_new(Ready.get()))
            {
                gst_element_set_context(Pipeline, Context);
                gst_context_unref(Context);
            }
        }
    };

    auto PrepareReceiverDevice(const VideoConfig& Video) noexcept -> std::shared_ptr<ReceiverDevice>
    {
        if (!detail::CanPrepareDevice(Video))
            return {};
        try
        {
            auto Result = std::make_shared<ReceiverDevice>();
            boost::asio::post(AsyncRuntime::Shared().ComputePool(), [Weak = std::weak_ptr(Result), Video]
                {
                    if (Weak.expired())
                        return;
                    try
                    {
                        Initialize({});
                        if (!std::string_view(detail::SelectReceiverVideoFactory(Video)).starts_with("d3d11"))
                            return;
                        auto Device = detail::Object(gst_d3d11_device_new(0, D3D11_CREATE_DEVICE_BGRA_SUPPORT));
                        // 不持有会话或管线。请求已退出或交接已结束时，在本线程释放迟到的设备。
                        if (auto Target = Weak.lock())
                        {
                            std::scoped_lock Guard(Target->Mutex);
                            Target->Device = std::move(Device);
                        }
                    }
                    catch (const std::exception&)
                    {
                        // 正式启动时会检查必需的插件并报告错误。
                    }
                });
            return Result;
        }
        catch (const std::exception&)
        {
            return {};
        }
    }
#endif

    Endpoint::EndpointState::EndpointState(media::Options Config)
        : Options(std::move(Config)), TargetKbps(Options.Video.Kbps), DesiredKbps(Options.Video.Kbps)
    {
    }

    Endpoint::EndpointState::~EndpointState()
    {
        Stopping = true;
#ifdef _WIN32
        // 本地 WebRTC 先唤醒等待媒体缓冲的任务，避免管道切到 NULL 时互等。
        // 中继已通过 BeginClose 请求释放时保留其原有关闭路径。
        if (Pipeline && Rtc && !CloseReply)
        {
            gst_element_send_event(Pipeline, gst_event_new_flush_start());
        }
        StopDirectWorker();
        if (NativeCapture)
        {
            NativeCapture->Stop();
        }
        if (NativePresenter)
        {
            NativePresenter->Stop();
        }
#endif
        GstWebRTCDataChannel* ClosingChannel = nullptr;
        GstWebRTCDataChannel* ClosingMotion = nullptr;
        CloseDataChannels(ClosingChannel, ClosingMotion);
        if (Pipeline)
        {
            gst_element_set_state(Pipeline, GST_STATE_NULL);
        }
#ifdef _WIN32
        CleanupDirectBridge();
        StopRecordingInternal();
        NativeCapture.reset();
        NativePresenter.reset();
#else
        detail::DetachLinuxRenderSink(Options, Video);
#endif
        CleanupDataChannels(ClosingChannel, ClosingMotion);
        for (auto* Pad : {RequestPad, AudioRequestPad})
        {
            if (Pad)
            {
                gst_element_release_request_pad(Rtc, Pad);
                gst_object_unref(Pad);
            }
        }
        for (auto* Elem : {AudioOutput, Sink, Encoded, MediaElement, Pipeline})
        {
            if (Elem)
            {
                gst_object_unref(Elem);
            }
        }
    }

    auto Endpoint::EndpointState::WatchCodec(GstElement* Target, const char* PadName)
        -> void
    {
        const auto Pad = detail::StaticPad(Target, PadName);
        gst_pad_add_probe(
            Pad.get(), GST_PAD_PROBE_TYPE_BUFFER,
            +[](GstPad*, GstPadProbeInfo*, gpointer Data) -> GstPadProbeReturn
            {
                auto& Self = *static_cast<EndpointState*>(Data);
#ifdef _WIN32
                detail::ElevateMediaThreadPriority();
#endif
                if (Self.CodecFrames.fetch_add(1, std::memory_order_relaxed) == 0 && !Self.Options.Sending)
                {
                    MarkFirst(Self.DecodeTick);
                }
                return GST_PAD_PROBE_OK;
            },
            this, nullptr);
    }

    auto Endpoint::EndpointState::WatchCapture(GstElement* Capture)
        -> void
    {
        const auto Pad = detail::StaticPad(Capture, "src");
        const auto Mask = static_cast<GstPadProbeType>(
            GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM);
        gst_pad_add_probe(
            Pad.get(), Mask,
            +[](GstPad*, GstPadProbeInfo* Info, gpointer Data) -> GstPadProbeReturn
            {
                auto& Self = *static_cast<EndpointState*>(Data);
                if (GST_PAD_PROBE_INFO_TYPE(Info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
                {
                    auto* Event = GST_PAD_PROBE_INFO_EVENT(Info);
                    if (GST_EVENT_TYPE(Event) == GST_EVENT_CAPS)
                    {
                        Self.PendingCaptureSize = detail::FrameSizeFromCaps(Event);
                    }
                    return GST_PAD_PROBE_OK;
                }
                if (Self.Options.CaptureAllowed && !Self.Options.CaptureAllowed())
                {
                    return GST_PAD_PROBE_DROP;
                }
#ifdef _WIN32
                detail::ElevateMediaThreadPriority();
#endif
                MarkFirst(Self.CaptureTick);
                Self.CaptureFrames.Publish(Self.PendingCaptureSize);
                return GST_PAD_PROBE_OK;
            },
            this, nullptr);
    }

    auto Endpoint::EndpointState::Watch(GstElement* Target, const char* PadName, bool Bytes)
        -> void
    {
        const auto Pad = detail::StaticPad(Target, PadName);
        if (Bytes)
        {
            const auto Mask = static_cast<GstPadProbeType>(
                GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST);
            gst_pad_add_probe(
                Pad.get(), Mask,
                +[](GstPad*, GstPadProbeInfo* Info, gpointer Data) -> GstPadProbeReturn
                {
                    auto& Self = *static_cast<EndpointState*>(Data);
                    const auto Length = (GST_PAD_PROBE_INFO_TYPE(Info) & GST_PAD_PROBE_TYPE_BUFFER_LIST)
                        ? gst_buffer_list_calculate_size(GST_PAD_PROBE_INFO_BUFFER_LIST(Info))
                        : gst_buffer_get_size(GST_PAD_PROBE_INFO_BUFFER(Info));
                    if (!Self.RtpBytes.fetch_add(Length, std::memory_order_relaxed))
                    {
                        MarkFirst(Self.RtpTick);
                    }
                    return GST_PAD_PROBE_OK;
                },
                this, nullptr);
            return;
        }
        auto Mask = GST_PAD_PROBE_TYPE_BUFFER;
#ifdef _WIN32
        if (!Options.Sending)
        {
            Mask = static_cast<GstPadProbeType>(Mask | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM);
        }
#endif
        gst_pad_add_probe(
            Pad.get(), Mask,
            +[](GstPad*, GstPadProbeInfo* Info, gpointer Data) -> GstPadProbeReturn
            {
                auto& Self = *static_cast<EndpointState*>(Data);
#ifdef _WIN32
                if (GST_PAD_PROBE_INFO_TYPE(Info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
                {
                    auto* Event = GST_PAD_PROBE_INFO_EVENT(Info);
                    if (GST_EVENT_TYPE(Event) == GST_EVENT_CAPS)
                    {
                        Self.PendingFrameSize = detail::FrameSizeFromCaps(Event);
                    }
                    return GST_PAD_PROBE_OK;
                }
                detail::ElevateMediaThreadPriority();
                if (!Self.Options.Sending)
                {
                    MarkFirst(Self.FirstFrameTick);
                    Self.Frames.Publish(Self.PendingFrameSize);
                    Self.RecordActiveFrameTime(true);
                    return GST_PAD_PROBE_OK;
                }
#endif
                Self.RecordActiveFrameTime(false);
                MarkFirst(Self.FirstFrameTick);
                if (Self.Options.Sending && !Self.KeyframeTick.load(std::memory_order_relaxed))
                {
                    const auto* RawBuf = GST_PAD_PROBE_INFO_BUFFER(Info);
                    if (!GST_BUFFER_FLAG_IS_SET(RawBuf, GST_BUFFER_FLAG_DELTA_UNIT))
                    {
                        MarkFirst(Self.KeyframeTick);
                    }
                }
                Self.Frames.Publish();
                return GST_PAD_PROBE_OK;
            },
            this, nullptr);
    }

    auto Endpoint::EndpointState::LinkSender(GstElement* Branch, GstPad*& Requested)
        -> void
    {
        const auto Output = detail::StaticPad(Branch, "src");
        Requested = gst_element_request_pad_simple(Rtc, "sink_%u");
        if (!Requested || gst_pad_link(Output.get(), Requested) != GST_PAD_LINK_OK)
        {
            throw std::runtime_error("cannot link sender to WebRTC");
        }
        GstWebRTCRTPTransceiver* Raw = nullptr;
        g_object_get(Requested, "transceiver", &Raw, nullptr);
        const auto Transceiver = detail::Gobject(Raw);
        if (!Transceiver)
        {
            throw std::runtime_error("missing sender transceiver");
        }
        g_object_set(Transceiver.get(), "direction", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY,
            nullptr);
    }

    auto Endpoint::EndpointState::ConfigureSender()
        -> void
    {
#ifdef _WIN32
        const bool CanChange = CanChangeVideoFormat();
#else
        const bool CanChange = false;
#endif
        auto Plan = detail::BuildSenderChainPlan(Options, CanChange);
        BitrateInBps = Plan.BitrateInBps;
        Backend = std::move(Plan.Backend);
        Video = detail::ParseBin(Plan.Chain);
        gst_bin_add(GST_BIN(Pipeline), Video);

        auto Encoder = detail::BinElement(Video, "encoder");
        detail::ConfigureLowLatencyEncoderProperties(Encoder.get(), Options, Plan);
        const auto Capture = detail::BinElement(Video, "capture");
#ifdef _WIN32
        const bool ShowInitialCursor = Options.PeerPorts == LanPorts::SystemAssigned;
        DesiredCursorCapture.store(ShowInitialCursor, std::memory_order_relaxed);
        CursorCaptured = ShowInitialCursor;
        if (Capture && !Options.TestPattern && !Plan.NativeSource)
        {
            DesktopSource = Capture.get(); // Owned by the video bin.
            HasCaptureApi = detail::HasProperty(DesktopSource, "capture-api");
            if (HasCaptureApi)
            {
                // DXGI is the element default, with WGC fallback for unsupported outputs.
                if (Options.UseWgc)
                {
                    gst_util_set_object_arg(G_OBJECT(DesktopSource), "capture-api", "wgc");
                }
                g_object_set(DesktopSource, "show-border", FALSE, nullptr);
            }
        }
        if (Plan.NativeSource)
        {
            const auto AdapterLuid = detail::QueryAdapterLuid(Encoder.get());
            NativeCapture = std::make_unique<WgcCapture>(Capture.get(), Pipeline, Options.Monitor,
                AdapterLuid, Options.Video,
                Options.CaptureHdr ? std::optional(Options.SdrWhiteNits) : std::nullopt);
            NativeCapture->SetCursorCapture(ShowInitialCursor);
            if (!Options.CaptureHdr)
            {
                Backend = NativeCapture->UsesDxgiDirtyRects() ? "DXGI DirtyRect" : "WGC native";
            }
        }
#endif
        if (Options.PeerPorts == LanPorts::SystemAssigned)
        {
            detail::AttachPlayoutDelayExtension(Video);
        }
        if (Options.Video.NetworkKbps && !Options.DirectLanKey.has_value())
        {
            ConfigureCongestionControl();
        }
        if (!Backend.empty())
        {
            Backend += " / ";
        }
        Backend += detail::LongName(Plan.Factory);
#ifdef _WIN32
        if (Options.DirectLanKey.has_value())
        {
            AttachDirectSender(Options.Video.Codec, Plan.Nvenc);
        }
#endif
        MediaElement = Encoder.release();
        Encoded = gst_bin_get_by_name(GST_BIN(Video), "encoded");
        if (Capture)
        {
            WatchCapture(Capture.get());
        }
        WatchCodec(MediaElement, "sink");
        Watch(Encoded, "src", false);
        if (!Options.DirectLanKey.has_value())
        {
            Watch(Video, "src", true);
            LinkSender(Video, RequestPad);
        }
    }

    auto Endpoint::EndpointState::ConfigureReceiver()
        -> void
    {
#ifdef _WIN32
        const auto Plan = detail::BuildReceiverChainPlan(Options);
        ReceiveWidthLimit = Plan.ReceiveWidthLimit;
        ReceiveHeightLimit = Plan.ReceiveHeightLimit;
        Video = detail::ParseBin(Plan.Chain);
        gst_bin_add(GST_BIN(Pipeline), Video);
        MediaElement = gst_bin_get_by_name(GST_BIN(Video), "decoder");
        if (auto Prepared = std::move(Options.PreparedDevice);
            Prepared && detail::CanPrepareDevice(Options.Video) &&
            std::string_view(Plan.Factory).starts_with("d3d11"))
        {
            Prepared->Attach(Pipeline, MediaElement);
        }
        Sink = gst_bin_get_by_name(GST_BIN(Video), "render");
        if (Options.VideoWindow)
        {
            if (Plan.NativePresenter)
            {
                NativePresenter = std::make_unique<NativeDxgiPresenter>(Sink, Options.VideoWindow);
            }
            else
            {
                gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(Sink),
                    reinterpret_cast<guintptr>(Options.VideoWindow));
                gst_video_overlay_handle_events(GST_VIDEO_OVERLAY(Sink), FALSE);
            }
        }
        if (!Plan.DirectVideo)
        {
            Watch(Video, "sink", true);
            Backend = detail::LongName(Plan.Factory);
        }
        else
        {
            AttachDirectReceiver(Options.Video.Codec);
        }
        WatchCodec(MediaElement, "src");
        Watch(Sink, "sink", false);
        AttachRecorderProbe();
#else
        ConfigureLinuxVideo();
#endif
        AttachReceiverPadLink();
    }

#ifdef _WIN32
    auto Endpoint::EndpointState::ConfigureAudio()
        -> void
    {
        if (Options.Sending)
        {
            Audio = detail::ParseBin(detail::BuildAudioSenderChain());
            gst_bin_add(GST_BIN(Pipeline), Audio);
            LinkSender(Audio, AudioRequestPad);
            return;
        }
        Audio = detail::ParseBin(detail::BuildAudioReceiverChain());
        gst_bin_add(GST_BIN(Pipeline), Audio);
        AudioOutput = gst_bin_get_by_name(GST_BIN(Audio), "audio_output");
        g_object_set(AudioOutput, "mute", Options.AudioMuted, nullptr);
        const auto Decoder = detail::BinElement(Audio, "audio_decoder");
        const auto Output = detail::StaticPad(Decoder.get(), "src");
        gst_pad_add_probe(
            Output.get(), GST_PAD_PROBE_TYPE_BUFFER,
            +[](GstPad*, GstPadProbeInfo*, gpointer Data) -> GstPadProbeReturn
            {
                static_cast<EndpointState*>(Data)->AudioBuffers.fetch_add(1, std::memory_order_relaxed);
                return GST_PAD_PROBE_OK;
            },
            this, nullptr);
    }
#endif

    auto Endpoint::EndpointState::SetBitrate(unsigned NextKbps)
        -> void
    {
        std::scoped_lock Lock(BitrateMutex);
        const unsigned Current = TargetKbps.load(std::memory_order_relaxed);
        if (detail::ApplyEncoderBitrate(MediaElement, NextKbps, Current, BitrateInBps))
        {
            TargetKbps.store(NextKbps, std::memory_order_release);
        }
    }

    Endpoint::Endpoint(Options Config)
        : State(std::make_unique<EndpointState>(std::move(Config)))
    {
    }

    Endpoint::~Endpoint() = default;

    void Endpoint::Start()
    {
        Initialize({});
        auto& S = *State;
        detail::ValidateEndpointCapabilities(S.Options);
        S.Pipeline = gst_pipeline_new(nullptr);
        if (!S.Pipeline)
        {
            throw std::runtime_error("cannot create media pipeline");
        }
        S.Rtc = gst_element_factory_make("webrtcbin", "rtc");
        if (!S.Rtc)
        {
            throw std::runtime_error("cannot create webrtcbin");
        }
        gst_bin_add(GST_BIN(S.Pipeline), S.Rtc);
        S.ConfigureWebRtcTuning();
        S.ConfigureIce();
        if (S.Options.Sending)
        {
            S.ConfigureSender();
        }
        else
        {
            S.ConfigureReceiver();
        }
#ifdef _WIN32
        if (S.Options.Audio)
        {
            S.ConfigureAudio();
        }
#endif
        S.AttachDataChannelSignals();
        if (gst_element_set_state(S.Pipeline, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE)
        {
            Poll();
            throw std::runtime_error("media pipeline could not enter READY");
        }
#ifndef _WIN32
        if (!S.Options.Sending)
        {
            S.Sink = detail::AttachLinuxBaseSink(S.Options.VideoWindow);
        }
#endif
        if (S.Options.Sending)
        {
            S.CreateDataChannels();
        }
        if (gst_element_set_state(S.Pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            Poll();
            throw std::runtime_error("media pipeline could not enter PLAYING");
        }
#ifdef _WIN32
        if (S.NativeCapture)
        {
            S.NativeCapture->Start();
        }
        S.StartDirectBridge();
#endif
    }

    void Endpoint::Poll()
    {
        auto& S = *State;
#ifdef _WIN32
        S.SyncCursorCapture();
#endif
        if (S.LinkError)
        {
            throw std::runtime_error("a WebRTC media track could not be linked");
        }
        detail::DrainPipelineBus(S.Pipeline, S.Options, S.Sink, S.Device);
        if (Connected())
        {
            if (S.Options.Sending && !S.RequestedKeyframe && DataReady()
#ifdef _WIN32
                && !S.DirectTransport
#endif
            )
            {
                (void)detail::SendUpstreamForceKeyUnit(S.MediaElement, 0);
#ifdef _WIN32
                // A static WGC source may have delivered its only frame before WebRTC was ready.
                if (S.NativeCapture)
                {
                    S.NativeCapture->ReplayLastFrame();
                }
#endif
                S.RequestedKeyframe = true;
            }
            S.SampleNetwork();
        }
        S.PollSignaling();
    }

#ifdef _WIN32
    bool Endpoint::SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height)
    {
        auto& S = *State;
        if (!S.Options.Sending || !Monitor || !S.Video || !S.MediaElement || S.Options.CaptureHdr)
        {
            return false;
        }
        const unsigned CleanW = Width >= 64u ? (Width & ~1u) : S.Options.Video.MaxWidth;
        const unsigned CleanH = Height >= 64u ? (Height & ~1u) : S.Options.Video.MaxHeight;
        const bool SizeChanged = CleanW != S.Options.Video.MaxWidth || CleanH != S.Options.Video.MaxHeight;
        bool Switched = false;
        if (S.NativeCapture)
        {
            const auto PrevVideo = S.Options.Video;
            if (SizeChanged)
            {
                auto Next = S.Options.Video;
                Next.MaxWidth = CleanW;
                Next.MaxHeight = CleanH;
                (void)detail::ApplyCapsFilter(S.Video, "video_format", detail::RawD3d11VideoCaps(Next));
                S.Options.Video.MaxWidth = CleanW;
                S.Options.Video.MaxHeight = CleanH;
            }
            Switched = S.NativeCapture->SwitchMonitor(Monitor, CleanW, CleanH);
            if (!Switched && SizeChanged)
            {
                // 切屏失败时立即回滚 video_format 与 Options.Video，防止活流分辨率失配。
                S.Options.Video = PrevVideo;
                (void)detail::ApplyCapsFilter(
                    S.Video, "video_format", detail::RawD3d11VideoCaps(PrevVideo));
            }
        }
        if (!Switched)
        {
            return false;
        }
        S.Options.Monitor = Monitor;
        // 立即向编码器注入单帧 IDR 关键帧，使主控端 <20ms 无感出画。
        (void)detail::SendDownstreamForceKeyUnit(S.MediaElement, 0);
        return true;
    }
#endif

    void Endpoint::BeginClose()
    {
        auto& MediaState = *State;
        if (MediaState.Stopping.exchange(true) || !MediaState.Rtc)
        {
            return;
        }
        if (g_signal_lookup("close", G_OBJECT_TYPE(MediaState.Rtc)))
        {
            MediaState.CloseReply = detail::EmitWebRtcAction(MediaState.Rtc, "close", nullptr);
        }
    }

    bool Endpoint::CloseComplete() const
    {
        const auto& Reply = State->CloseReply;
        if (!Reply)
        {
            return true;
        }
        std::scoped_lock Lock(Reply->Mutex);
        return Reply->Done;
    }

    bool Endpoint::CanChangeVideoFormat() const
    {
#ifdef _WIN32
        return State->CanChangeVideoFormat();
#else
        return false;
#endif
    }

    bool Endpoint::ChangeVideoFormat(const VideoFormat& Format)
    {
#ifdef _WIN32
        auto& MediaState = *State;
        if (!MediaState.CanChangeVideoFormat())
        {
            return false;
        }
        auto Next = MediaState.Options.Video;
        const bool SizeChanged = Next.MaxWidth != Format.Width || Next.MaxHeight != Format.Height;
        const bool FormatChanged = SizeChanged || Next.Fps != Format.Fps;
        Next.MaxWidth = Format.Width;
        Next.MaxHeight = Format.Height;
        Next.Fps = Format.Fps;
        if (FormatChanged)
        {
            // The software path downloads and converts the texture before the encoder.
            if (!detail::ApplyCapsFilter(
                    MediaState.Video, "video_format", detail::RawD3d11VideoCaps(Next), true))
            {
                return false;
            }
            if (MediaState.NativeCapture)
            {
                MediaState.NativeCapture->UpdateFormat(Next.Fps, SizeChanged);
            }
            MediaState.RequestedKeyframe = false;
        }
        MediaState.Options.Video.MaxWidth = Next.MaxWidth;
        MediaState.Options.Video.MaxHeight = Next.MaxHeight;
        MediaState.Options.Video.Fps = Next.Fps;
        MediaState.Options.Video.Kbps = Format.Kbps;
        MediaState.DesiredKbps.store(Format.Kbps, std::memory_order_release);
        if (Format.Kbps >= 50000u && MediaState.Options.Ice.Route == MediaRoute::Lan)
        {
            MediaState.Options.Video.NetworkKbps = 0;
        }
        MediaState.SetBitrate(Format.Kbps);
        return true;
#else
        (void)Format;
        return false;
#endif
    }

    void Endpoint::AllowVideoFormat(const VideoFormat& Format)
    {
#ifdef _WIN32
        auto& MediaState = *State;
        if (MediaState.Options.Sending || !detail::BinElement(MediaState.Video, "receive_format"))
        {
            return;
        }
        MediaState.ReceiveWidthLimit = std::max(MediaState.ReceiveWidthLimit, Format.Width);
        MediaState.ReceiveHeightLimit = std::max(MediaState.ReceiveHeightLimit, Format.Height);
        // Accept the old format while the sender fits the new size to the physical display.
        const auto Limits = std::string(detail::CodecMediaMime(MediaState.Options.Video.Codec)) +
            ",width=(int)[16," + std::to_string(MediaState.ReceiveWidthLimit) +
            "],height=(int)[16," + std::to_string(MediaState.ReceiveHeightLimit) + "]";
        (void)detail::ApplyCapsFilter(MediaState.Video, "receive_format", Limits);
#else
        (void)Format;
#endif
    }

    bool Endpoint::HasVideoFrame() const
    {
        return State->Frames.Any();
    }

#ifdef _WIN32
    auto Endpoint::ReceivedFrame() const noexcept -> FrameSample
    {
        return State->Frames.Read();
    }

    bool Endpoint::UsesDesktopDuplication() const
    {
        const auto& S = *State;
        if (!S.DesktopSource)
        {
            return false;
        }
        // GstD3D11ScreenCaptureAPI uses 0 for Desktop Duplication. The source
        // can update this property at startup when it falls back to WGC.
        gint Api = 0;
        if (S.HasCaptureApi)
        {
            g_object_get(S.DesktopSource, "capture-api", &Api, nullptr);
        }
        return Api == 0;
    }

    void Endpoint::SetThrottleFps(unsigned Fps)
    {
        if (!State)
        {
            return;
        }
        if (State->NativeCapture)
        {
            State->NativeCapture->SetThrottleFps(Fps);
        }
        if ((Fps == 0 || Fps >= 60) && State->Options.Sending && State->MediaElement)
        {
            (void)detail::SendDownstreamForceKeyUnit(State->MediaElement, 0);
        }
    }

    void Endpoint::SetStreamPerformance(bool FullFps, bool)
    {
        if (!State)
        {
            return;
        }
        State->FullFps.store(FullFps, std::memory_order_release);
        State->FullBitrate.store(false, std::memory_order_release);
        if (State->NativeCapture)
        {
            State->NativeCapture->SetConstantFps(FullFps);
        }
    }

    void Endpoint::Expose()
    {
        if (!State)
        {
            return;
        }
        if (State->NativePresenter)
        {
            State->NativePresenter->Expose();
            return;
        }
        if (State->Sink && GST_IS_VIDEO_OVERLAY(State->Sink))
        {
            gst_video_overlay_expose(GST_VIDEO_OVERLAY(State->Sink));
        }
    }
#endif

    void Endpoint::MuteAudio(bool Muted)
    {
        if (State->AudioOutput)
        {
            g_object_set(State->AudioOutput, "mute", Muted, nullptr);
        }
    }

    Stats Endpoint::ReadStats() const
    {
        auto& S = *State;
        Stats Result;
#ifdef _WIN32
        if (S.NativeCapture || S.DesktopSource)
        {
            Result.CaptureCursor = S.CursorCaptured;
        }
#endif
        const auto Video = S.Frames.Read();
        Result.Frames = Video.Frames;
        Result.RtpBytes = S.RtpBytes;
        Result.AudioBuffers = S.AudioBuffers;
        Result.FirstFrame = detail::TickToTimePoint<Clock>(S.FirstFrameTick);
        Result.FirstCapture = detail::TickToTimePoint<Clock>(S.CaptureTick);
        Result.FirstKeyframe = detail::TickToTimePoint<Clock>(S.KeyframeTick);
        Result.FirstRtp = detail::TickToTimePoint<Clock>(S.RtpTick);
        Result.FirstDecode = detail::TickToTimePoint<Clock>(S.DecodeTick);
        const auto Capture = S.CaptureFrames.Read();
        Result.CaptureFrames = Capture.Frames;
        Result.CodecFrames = S.CodecFrames.load(std::memory_order_relaxed);
        Result.CaptureWidth = Capture.Width;
        Result.CaptureHeight = Capture.Height;
#ifndef _WIN32
        if (Result.FirstDecode && S.Backend.empty())
        {
            S.Backend = detail::ResolveLinuxDecoderName(S.Video);
        }
#endif
        Result.Backend = S.Backend;
#ifdef _WIN32
        if (S.DesktopSource)
        {
            Result.Backend.insert(0, UsesDesktopDuplication() ? "DXGI / " : "WGC / ");
        }
#endif
        Result.Device = S.Device;
        Result.TargetKbps = S.TargetKbps.load(std::memory_order_relaxed);
        Result.AvailableKbps = S.AvailableBps / 1000u;
        Result.FastPointer = S.MotionIsOpen.load(std::memory_order_acquire);
        Result.MediaRttMs = S.NetworkStats->Rtt;
        Result.JitterMs = S.NetworkStats->Jitter;
        Result.PacketsLost = S.NetworkStats->Lost;
        Result.PacketsReceived = S.NetworkStats->Received;
        detail::RefreshPadCapsCache(S.MediaElement, S.Options.Sending ? "sink" : "src",
            S.LastCaps, S.CapsText, S.CapsWidth, S.CapsHeight);
        Result.Caps = S.CapsText;
        Result.Width = S.CapsWidth;
        Result.Height = S.CapsHeight;
#ifdef _WIN32
        if (!S.Options.Sending)
        {
            Result.Width = Video.Width;
            Result.Height = Video.Height;
        }
#endif
        Result.Dropped = detail::QuerySinkDroppedCount(S.Sink);
#ifdef _WIN32
        Result.Dropped += S.DirectDropped.load(std::memory_order_relaxed);
#endif
        Result.ActiveFps = S.Activity.Rate(S.FrameTime());
        return Result;
    }
} // namespace lr::media
