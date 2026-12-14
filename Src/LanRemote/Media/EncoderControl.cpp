#include <LanRemote/Media/Detail/EncoderControl.hpp>
#include <LanRemote/Media/Detail/EndpointState.hpp>

#include <gst/video/video-event.h>

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace lr::media::detail
{
    namespace
    {
        constexpr char PlayoutDelayUri[] =
            "http://www.webrtc.org/experiments/rtp-hdrext/playout-delay";
        constexpr char H264RtpOutput[] =
            " ! h264parse name=encoded ! "
            "video/x-h264,alignment=au,profile=constrained-baseline "
            "! rtph264pay name=pay config-interval=-1 pt=96 aggregate-mode=zero-latency "
            "! capsfilter "
            "caps=\"application/x-rtp,media=video,encoding-name=H264,payload=96,clock-rate=90000\"";

        // 标准 WebRTC playout-delay RTP 头扩展（min=0, max=0），触发 Chromium/Android MediaCodec 低延迟模式并压低抖动缓冲。
        struct LrPlayoutDelayExt
        {
            GstRTPHeaderExtension Parent;
        };

        struct LrPlayoutDelayExtClass
        {
            GstRTPHeaderExtensionClass ParentClass;
        };

        G_DEFINE_TYPE(LrPlayoutDelayExt, lr_playout_delay_ext, GST_TYPE_RTP_HEADER_EXTENSION)

        auto LrPlayoutDelaySupportedFlags(GstRTPHeaderExtension*) -> GstRTPHeaderExtensionFlags
        {
            return static_cast<GstRTPHeaderExtensionFlags>(
                GST_RTP_HEADER_EXTENSION_ONE_BYTE | GST_RTP_HEADER_EXTENSION_TWO_BYTE);
        }

        auto LrPlayoutDelayMaxSize(GstRTPHeaderExtension*, const GstBuffer*) -> gsize
        {
            return 3;
        }

        auto LrPlayoutDelayWrite(GstRTPHeaderExtension*, const GstBuffer*, GstRTPHeaderExtensionFlags,
            GstBuffer*, guint8* Data, gsize Size) -> gssize
        {
            if (!Data || Size < 3)
            {
                return -1;
            }
            Data[0] = 0;
            Data[1] = 0;
            Data[2] = 0;
            return 3;
        }

        auto LrPlayoutDelayRead(GstRTPHeaderExtension*, GstRTPHeaderExtensionFlags, const guint8*,
            gsize, GstBuffer*) -> gboolean
        {
            return TRUE;
        }

        auto LrPlayoutDelaySetCapsFromAttributes(GstRTPHeaderExtension* Ext, GstCaps* Caps)
            -> gboolean
        {
            return gst_rtp_header_extension_set_caps_from_attributes_helper(Ext, Caps, "");
        }

        auto lr_playout_delay_ext_class_init(LrPlayoutDelayExtClass* Klass) -> void
        {
            auto* ExtClass = GST_RTP_HEADER_EXTENSION_CLASS(Klass);
            ExtClass->get_supported_flags = LrPlayoutDelaySupportedFlags;
            ExtClass->get_max_size = LrPlayoutDelayMaxSize;
            ExtClass->write = LrPlayoutDelayWrite;
            ExtClass->read = LrPlayoutDelayRead;
            ExtClass->set_caps_from_attributes = LrPlayoutDelaySetCapsFromAttributes;
            gst_rtp_header_extension_class_set_uri(ExtClass, PlayoutDelayUri);
        }

        auto lr_playout_delay_ext_init(LrPlayoutDelayExt*) -> void
        {
        }
    } // namespace

    auto ApplyEncoderBitrate(GstElement* Encoder, unsigned NextKbps, unsigned CurrentKbps,
        bool BitrateInBps) noexcept
        -> bool
    {
        if (!NextKbps || NextKbps == CurrentKbps || !Encoder)
        {
            return false;
        }
        const guint Scaled = static_cast<guint>(NextKbps * (BitrateInBps ? 1000u : 1u));
        // 升码率时先升 max-bitrate 再升 bitrate，降码率时先降 bitrate 再降 max-bitrate，
        // 且不再动态改写 vbv-buffer-size，彻底杜绝 NvEncReconfigureEncoder 参数错序触发 40~150ms 会话重建！
        if (HasProperty(Encoder, "max-bitrate"))
        {
            if (NextKbps >= CurrentKbps)
            {
                g_object_set(Encoder, "max-bitrate", Scaled, "bitrate", Scaled, nullptr);
            }
            else
            {
                g_object_set(Encoder, "bitrate", Scaled, "max-bitrate", Scaled, nullptr);
            }
        }
        else
        {
            g_object_set(Encoder, "bitrate", Scaled, nullptr);
        }
        return true;
    }

    auto ComputeNvencVbvKbits(unsigned BitrateKbps, unsigned Fps, bool MobileLowLatency) noexcept
        -> unsigned
    {
        // 高动态高码率弹性 VBV，完整支撑 4K/2.5K 150~500 Mbps 高熵画面零限速，同时保持 ultra-low-latency 零前瞻队列。
        if (MobileLowLatency)
        {
            return std::clamp((BitrateKbps * 3u) / std::max(1u, std::min(Fps, 60u)), 1024u, 24000u);
        }
        return std::clamp((BitrateKbps * 3u) / std::max(1u, Fps), 2500u, 24000u);
    }

    auto QueryEncoderAdapterLuid(GstElement* Encoder) noexcept
        -> std::optional<std::int64_t>
    {
        if (!Encoder || !HasProperty(Encoder, "adapter-luid"))
        {
            return std::nullopt;
        }
        gint64 Luid = 0;
        g_object_get(Encoder, "adapter-luid", &Luid, nullptr);
        return Luid ? std::optional<std::int64_t>(Luid) : std::nullopt;
    }

    auto PushUpstreamForceKeyUnit(GstElement* Decoder, unsigned Count) noexcept
        -> bool
    {
        const auto SinkPad = StaticPad(Decoder, "sink");
        if (!SinkPad)
        {
            return false;
        }
        return gst_pad_push_event(SinkPad.get(),
            gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, Count)) != FALSE;
    }

    auto SendUpstreamForceKeyUnit(GstElement* Encoder, unsigned Count) noexcept
        -> bool
    {
        const auto SrcPad = StaticPad(Encoder, "src");
        if (!SrcPad)
        {
            return false;
        }
        return gst_pad_send_event(SrcPad.get(),
            gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, Count)) != FALSE;
    }

    auto SendDownstreamForceKeyUnit(GstElement* Encoder, unsigned Count) noexcept
        -> bool
    {
        const auto SinkPad = StaticPad(Encoder, "sink");
        if (!SinkPad)
        {
            return false;
        }
        return gst_pad_send_event(SinkPad.get(),
            gst_video_event_new_downstream_force_key_unit(GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE,
                GST_CLOCK_TIME_NONE, TRUE, Count)) != FALSE;
    }

    auto SizeCaps(const VideoConfig& Config)
        -> std::string
    {
        return ",width=" + std::to_string(Config.MaxWidth) +
            ",height=" + std::to_string(Config.MaxHeight) + ",framerate=" + std::to_string(Config.Fps) +
            "/1,pixel-aspect-ratio=1/1";
    }

    auto RawD3d11VideoCaps(const VideoConfig& Config)
        -> std::string
    {
        const bool TrueColor = Config.Chroma == VideoChroma::Yuv444;
        const auto* Format = TrueColor
            ? (Config.Codec == VideoCodec::Hevc && Config.Color == VideoColor::Hdr10 ? "Y444_16LE" : "Y444")
            : (Config.Codec == VideoCodec::Av1 ||
                  (Config.Codec == VideoCodec::Hevc && Config.Color == VideoColor::Hdr10))
            ? "P010_10LE"
            : "NV12";
        const auto* Color = Config.Color == VideoColor::Hdr10 ? "bt2100-pq" : "bt709";
        return std::string("video/x-raw(memory:D3D11Memory),format=") + Format + ",colorimetry=" +
            Color + SizeCaps(Config);
    }

    auto CodecMediaMime(VideoCodec Codec) noexcept
        -> const char*
    {
        return Codec == VideoCodec::Av1 ? "video/x-av1"
            : Codec == VideoCodec::Hevc ? "video/x-h265"
                                        : "video/x-h264";
    }

    auto CodecParserName(VideoCodec Codec) noexcept
        -> const char*
    {
        return Codec == VideoCodec::Av1 ? "av1parse"
            : Codec == VideoCodec::Hevc ? "h265parse"
                                        : "h264parse";
    }

    auto CodecTagName(VideoCodec Codec) noexcept
        -> const char*
    {
        return Codec == VideoCodec::Av1 ? "AV1"
            : Codec == VideoCodec::Hevc ? "H.265"
                                        : "H.264";
    }

    auto HevcProfileName(const VideoConfig& Config) noexcept
        -> const char*
    {
        const bool Hdr = Config.Color == VideoColor::Hdr10;
        if (Config.Chroma == VideoChroma::Yuv444)
        {
            return Hdr ? "main-444-10" : "main-444";
        }
        return Hdr ? "main-10" : "main";
    }

    auto DirectStreamCaps(VideoCodec Codec) noexcept
        -> const char*
    {
        return Codec == VideoCodec::Av1  ? "video/x-av1,stream-format=obu-stream,alignment=tu"
            : Codec == VideoCodec::Hevc  ? "video/x-h265,stream-format=byte-stream,alignment=au"
                                         : "video/x-h264,stream-format=byte-stream,alignment=au";
    }

    auto RecordingOutputCaps(VideoCodec Codec) noexcept
        -> const char*
    {
        return Codec == VideoCodec::Av1 ? "video/x-av1"
            : Codec == VideoCodec::Hevc ? "video/x-h265,stream-format=hvc1"
                                        : "video/x-h264,stream-format=avc";
    }

    auto ConfigureLowLatencyEncoderProperties(GstElement* Encoder, const VideoConfig& Video,
        bool Hardware, bool Nvenc) noexcept
        -> void
    {
        if (!Encoder)
        {
            return;
        }
        if (HasProperty(Encoder, "low-latency"))
        {
            g_object_set(Encoder, "low-latency", TRUE, nullptr);
        }
        if (HasProperty(Encoder, "bframes"))
        {
            g_object_set(Encoder, "bframes", 0u, nullptr);
        }
        if (HasProperty(Encoder, "repeat-sequence-header"))
        {
            g_object_set(Encoder, "repeat-sequence-header",
                Video.Codec == VideoCodec::H264 ? FALSE : TRUE, nullptr);
        }
#ifdef _WIN32
        if (Nvenc && HasProperty(Encoder, "gop-size"))
        {
            // 无线与局域网远控统一采用无限 GOP（依赖 RTCP PLI 按需恢复关键帧），避免周期性 IDR 突发尖峰拉低 1% Low 帧。
            g_object_set(Encoder, "gop-size", -1, nullptr);
        }
        else if (Hardware && HasProperty(Encoder, "gop-size"))
        {
            g_object_set(Encoder, "gop-size", static_cast<gint>(Video.Fps), nullptr);
        }
#else
        (void)Nvenc;
        if (Hardware && HasProperty(Encoder, "gop-size"))
        {
            g_object_set(Encoder, "gop-size", static_cast<gint>(Video.Fps), nullptr);
        }
#endif
        if (!Hardware)
        {
            g_object_set(Encoder, "gop-size", Video.Fps, nullptr);
        }
    }

    auto BuildSenderChainPlan(const Options& Config, bool CanChangeFormat)
        -> SenderChainPlan
    {
        SenderChainPlan Plan{};
#ifdef _WIN32
        const bool Av1 = Config.Video.Codec == VideoCodec::Av1;
        const bool Hevc = Config.Video.Codec == VideoCodec::Hevc;
        const bool TrueColor = Config.Video.Chroma == VideoChroma::Yuv444;
        const bool Hdr = Config.Video.Color == VideoColor::Hdr10;
        Plan.Nvenc = Av1 || Hevc || Config.NvencH264 || TrueColor;
        Plan.Hardware = Plan.Nvenc || (!Config.Video.Software && HasFactory("mfh264enc"));
        Plan.NativeSource = !Config.TestPattern && (Config.CaptureHdr || Config.NativeWgc);
        Plan.BitrateInBps = !Plan.Hardware;

        std::string Source;
        if (Config.TestPattern)
        {
            Source = "d3d11testsrc name=capture is-live=true pattern=ball ! "
                     "video/x-raw(memory:D3D11Memory),width=" +
                std::to_string(Config.Video.MaxWidth) +
                ",height=" + std::to_string(Config.Video.MaxHeight);
            if (Config.TestPatternFps)
            {
                // Keep the synthetic source clock fixed when testing repeated frame-rate changes.
                Source += ",framerate=" + std::to_string(Config.TestPatternFps) +
                    "/1 ! videorate drop-only=true";
            }
            else if (!CanChangeFormat)
            {
                Source += ",framerate=" + std::to_string(Config.Video.Fps) + "/1";
            }
            Plan.Backend = "Test pattern";
        }
        else if (Plan.NativeSource)
        {
            // 2 帧浅缓冲（1 帧编码中 + 1 帧最新待编），既防止 165Hz 相邻帧被 leaky 误杀，又杜绝多帧排队延迟。
            Source = "appsrc name=capture is-live=true do-timestamp=true format=time max-buffers=2 "
                     "max-bytes=0 leaky-type=downstream";
            Plan.Backend = Config.CaptureHdr
                ? (Hdr ? "WGC scRGB / HDR10" : "WGC scRGB / SDR tone mapping")
                : "WGC native";
        }
        else
        {
            // PC 主控端自带零延迟本机硬件指针，默认隐藏被控端画面中的重影光标；
            // 移动端触控板模式（SystemAssigned）或锁定游戏相对鼠标时按需开启被控光标。
            const bool ShowInitialCursor = Config.PeerPorts == LanPorts::SystemAssigned;
            Source = std::string("d3d11screencapturesrc name=capture show-cursor=") +
                (ShowInitialCursor ? "true" : "false");
            if (Config.Monitor != 0)
            {
                Source += " monitor-handle=" + std::to_string(Config.Monitor);
            }
            Source += " ! video/x-raw(memory:D3D11Memory),format=BGRA";
            if (!CanChangeFormat)
            {
                Source += ",framerate=" + std::to_string(Config.Video.Fps) + "/1";
            }
        }

        Plan.Chain =
            Source + " ! d3d11convert gamma-mode=none primaries-mode=none ! capsfilter name=video_format";
        if (Config.NativeWgc)
        {
            Plan.Chain += " caps-change-mode=delayed";
        }
        Plan.Chain += " caps=\"" + RawD3d11VideoCaps(Config.Video) +
            "\" ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 leaky=downstream ! ";

        Plan.Factory = SelectSenderVideoFactory(Config.Video, Config.NvencH264, Plan.Hardware);
        const bool DirectVideo = Config.DirectLanKey.has_value();
        if (Plan.Nvenc)
        {
            const unsigned VbvKbits = ComputeNvencVbvKbits(
                Config.Video.Kbps, Config.Video.Fps, Config.PeerPorts == LanPorts::SystemAssigned);
            const bool LanDesktop = Config.PeerPorts != LanPorts::SystemAssigned;
            // 极限低开销零延迟硬编：gop-size=600（后由属性覆盖为 -1 无限 GOP），按需 force_key_unit 瞬时补帧；
            // 局域网桌面限制 qp-max-i=28 qp-max-p=30，杜绝点击开始拖拽窗口瞬间的 QP 骤升模糊/糊块。
            Plan.Chain += std::string(Plan.Factory) +
                " name=encoder preset=p1 tune=ultra-low-latency rc-mode=vbr multi-pass=disabled "
                "spatial-aq=false temporal-aq=false strict-gop=true zerolatency=true gop-size=600" +
                (Av1 ? "" : " repeat-sequence-header=true aud=false") +
                (!Av1 && LanDesktop ? " qp-max-i=28 qp-max-p=30" : "") +
                " bitrate=" + std::to_string(Config.Video.Kbps) +
                " max-bitrate=" + std::to_string(Config.Video.Kbps) +
                " vbv-buffer-size=" + std::to_string(VbvKbits);
            if (!DirectVideo)
            {
                Plan.Chain += " ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0";
            }
            if (DirectVideo)
            {
                if (Av1)
                {
                    Plan.Chain +=
                        " ! av1parse name=encoded ! video/x-av1,stream-format=obu-stream,alignment=tu";
                }
                else if (Hevc)
                {
                    // nvd3d11h265enc 已开启 repeat-sequence-header=true aud=false 并直接输出完整 byte-stream AU；
                    // 省去发送端 h265parse 解析前瞻，削减 1 帧编码出帧延迟。
                    Plan.Chain += std::string(" ! capsfilter name=encoded caps=\""
                                              "video/x-h265,alignment=au,stream-format=byte-stream,profile=") +
                        HevcProfileName(Config.Video) + "\"";
                }
                else
                {
                    Plan.Chain += std::string(" ! capsfilter name=encoded caps=\""
                                              "video/x-h264,alignment=au,stream-format=byte-stream") +
                        (TrueColor ? ",profile=high-4:4:4" : "") + "\"";
                }
                // drop=false 防止在 GOP 中间丢弃已编码 P 帧引发关键帧风暴；过载反压由上游 appsrc leaky 消化。
                Plan.Chain += " ! appsink name=direct_sink sync=false async=false max-buffers=2 drop=false";
            }
            else if (Av1)
            {
                Plan.Chain += " ! av1parse name=encoded ! video/x-av1,stream-format=obu-stream,alignment=tu ! "
                              "rtpav1pay name=pay pt=96 ! capsfilter "
                              "caps=\"application/x-rtp,media=video,encoding-name=AV1,payload=96,clock-rate=90000\"";
            }
            else if (Hevc)
            {
                Plan.Chain += std::string(" ! h265parse name=encoded config-interval=-1 ! "
                                          "video/x-h265,alignment=au,stream-format=byte-stream,profile=") +
                    HevcProfileName(Config.Video) +
                    " ! rtph265pay name=pay config-interval=-1 pt=96 mtu=1400 aggregate-mode=zero-latency "
                    "! capsfilter "
                    "caps=\"application/x-rtp,media=video,encoding-name=H265,payload=96,clock-rate=90000\"";
            }
            else if (TrueColor)
            {
                Plan.Chain += " ! h264parse name=encoded config-interval=-1 ! "
                              "video/x-h264,alignment=au,profile=high-4:4:4 "
                              "! rtph264pay name=pay config-interval=-1 pt=96 mtu=1400 aggregate-mode=zero-latency "
                              "! capsfilter "
                              "caps=\"application/x-rtp,media=video,encoding-name=H264,payload=96,clock-rate=90000\"";
            }
            else
            {
                Plan.Chain += H264RtpOutput;
            }
        }
        else
        {
            if (Plan.Hardware)
            {
                Plan.Chain += "mfh264enc name=encoder bitrate=" + std::to_string(Config.Video.Kbps);
            }
            else
            {
                Plan.Chain += "d3d11download ! videoconvert ! video/x-raw,format=I420 ! openh264enc "
                              "name=encoder complexity=low "
                              "rate-control=bitrate enable-frame-skip=true bitrate=" +
                    std::to_string(Config.Video.Kbps * 1000u);
            }
            if (DirectVideo)
            {
                Plan.Chain += " ! h264parse name=encoded config-interval=-1 ! "
                              "video/x-h264,alignment=au,stream-format=byte-stream ! "
                              "appsink name=direct_sink sync=false async=false max-buffers=2 drop=false";
            }
            else
            {
                Plan.Chain += H264RtpOutput;
            }
        }
#else
        (void)CanChangeFormat;
        Plan.Hardware = false;
        Plan.Nvenc = false;
        Plan.NativeSource = false;
        Plan.Factory = "openh264enc";
        Plan.BitrateInBps = true;
        Plan.Backend = "Test pattern";
        Plan.Chain = "videotestsrc name=capture is-live=true pattern=ball ! video/x-raw,format=I420" +
            SizeCaps(Config.Video) +
            " ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 leaky=downstream "
            "! openh264enc name=encoder complexity=low rate-control=bitrate enable-frame-skip=true "
            "bitrate=" +
            std::to_string(Config.Video.Kbps * 1000u) + H264RtpOutput;
#endif
        return Plan;
    }

#ifdef _WIN32
    auto BuildAudioSenderChain()
        -> std::string
    {
        return "wasapi2src loopback=true low-latency=true continue-on-error=true ! "
               "queue max-size-buffers=0 max-size-bytes=0 max-size-time=120000000 leaky=downstream "
               "! audioconvert ! audioresample ! audio/x-raw,format=S16LE,rate=48000,channels=2 "
               "! opusenc bitrate=96000 ! rtpopuspay pt=111 ! capsfilter "
               "caps=\"application/x-rtp,media=audio,encoding-name=OPUS,clock-rate=48000,"
               "encoding-params=(string)2,payload=111\"";
    }

    auto BuildAudioReceiverChain()
        -> std::string
    {
        return "rtpopusdepay ! opusdec name=audio_decoder ! "
               "queue max-size-buffers=0 max-size-bytes=0 max-size-time=120000000 leaky=downstream "
               "! audioconvert ! audioresample ! wasapi2sink name=audio_output low-latency=true "
               "continue-on-error=true async=false";
    }
#endif

    auto CreatePlayoutDelayExtension() noexcept
        -> GstRTPHeaderExtension*
    {
        return GST_RTP_HEADER_EXTENSION(g_object_new(lr_playout_delay_ext_get_type(), nullptr));
    }

    auto AttachPlayoutDelayExtension(GstElement* VideoBin) noexcept
        -> void
    {
        if (const auto Pay = BinElement(VideoBin, "pay"))
        {
            if (const auto PlayoutDelay = Object(CreatePlayoutDelayExtension()))
            {
                gst_rtp_header_extension_set_id(PlayoutDelay.get(), 5);
                g_signal_emit_by_name(Pay.get(), "add-extension", PlayoutDelay.get());
            }
        }
    }

    auto ParsePipelineErrorMessage(GstMessage* Message, const Options& Config, GstElement* Sink)
        -> PipelineErrorInfo
    {
        PipelineErrorInfo Result{};
        GError* Parsed = nullptr;
        gchar* Debug = nullptr;
        gst_message_parse_error(Message, &Parsed, &Debug);
        const GStringPtr DebugOwner(Debug);

        Result.Av1OpenFailure = Config.Sending && Config.Video.Codec == VideoCodec::Av1 && Debug &&
            std::string_view(Debug).find("Failed to open session") != std::string_view::npos;
#ifdef _WIN32
        Result.PresentationFailure = !Config.Sending && Config.VideoWindow && Sink &&
            GST_MESSAGE_SRC(Message) == GST_OBJECT(Sink);
#else
        (void)Sink;
#endif
        if (Result.PresentationFailure)
        {
            Result.Message = "local video presentation failed [";
            Result.Message += G_OBJECT_TYPE_NAME(GST_MESSAGE_SRC(Message));
            if (Parsed)
            {
                Result.Message += ":";
                const auto* Domain = g_quark_to_string(Parsed->domain);
                Result.Message += Domain ? Domain : "unknown";
                Result.Message += ":" + std::to_string(Parsed->code);
            }
            Result.Message += "]";
        }
        else if (Config.Ice.TurnUri.empty())
        {
            Result.Message = std::string(GST_OBJECT_NAME(GST_MESSAGE_SRC(Message))) + ": " +
                (Parsed ? Parsed->message : "media pipeline error");
        }
        else
        {
            // Element type and numeric code identify the failing stage without logging relay URLs or credentials.
            const std::string_view ElementName = G_OBJECT_TYPE_NAME(GST_MESSAGE_SRC(Message));
            Result.Message = "TURN media pipeline error [" + std::string(ElementName) + ":" +
                std::to_string(Parsed ? Parsed->code : 0);
            if (ElementName.starts_with("GstNv") && Debug)
            {
                const std::string_view Details = Debug;
                constexpr std::array<std::pair<const char*, const char*>, 8> Stages{{
                    {"Failed to init encoder", "init"},
                    {"Failed to open session", "open"},
                    {"Failed to create internal pool", "pool"},
                    {"Failed to set output state", "output"},
                    {"Failed to lock bitstream", "bitstream"},
                    {"Failed to set format", "format"},
                    {"Failed to encode", "encode"},
                    {"Failed to find associated codec frame", "frame"},
                }};
                for (const auto& [Text, Stage] : Stages)
                {
                    if (Details.find(Text) != std::string_view::npos)
                    {
                        Result.Message += ":" + std::string(Stage);
                        break;
                    }
                }
                if (const auto Start = Details.find("NV_ENC_ERR_"); Start != std::string_view::npos)
                {
                    const auto Code = Details.substr(Start);
                    const auto End = Code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789");
                    Result.Message += ":" + std::string(Code.substr(0, std::min(End, std::size_t{64})));
                }
            }
            Result.Message += "]";
        }
        g_clear_error(&Parsed);
        return Result;
    }

    auto DrainPipelineBus(GstElement* Pipeline, const Options& Config, GstElement* Sink,
        std::string& Device)
        -> void
    {
        const auto Bus = Object(gst_element_get_bus(Pipeline));
        while (auto* Message = gst_bus_pop(Bus.get()))
        {
            const MessagePtr MsgOwner(Message);
            const auto Type = GST_MESSAGE_TYPE(Message);
            if (Type == GST_MESSAGE_ERROR)
            {
                const auto Parsed = ParsePipelineErrorMessage(Message, Config, Sink);
                if (Parsed.Av1OpenFailure)
                {
                    throw Av1EncoderOpenError(Parsed.Message);
                }
                if (Parsed.PresentationFailure)
                {
                    throw VideoPresentationError(Parsed.Message);
                }
                throw std::runtime_error(Parsed.Message);
            }
            if (Type == GST_MESSAGE_EOS)
            {
                throw std::runtime_error("video source ended");
            }
            if (Type == GST_MESSAGE_LATENCY)
            {
                gst_bin_recalculate_latency(GST_BIN(Pipeline));
            }
            else if (Type == GST_MESSAGE_HAVE_CONTEXT)
            {
                GstContext* Context = nullptr;
                gst_message_parse_have_context(Message, &Context);
                if (Context)
                {
                    const auto* Props = gst_context_get_structure(Context);
                    if (const auto* Desc = gst_structure_get_string(Props, "description"))
                    {
                        Device = Desc;
                    }
                    gst_context_unref(Context);
                }
            }
        }
    }
} // namespace lr::media::detail

namespace lr::media
{
    auto Endpoint::EndpointState::ConfigureWebRtcTuning()
        -> void
    {
        const guint EffectiveLatencyMs = Options.Ice.Route == MediaRoute::Lan
            ? 8u
            : static_cast<guint>(std::clamp(Options.Video.JitterMs, 10u, 200u));
        g_object_set(Rtc, "bundle-policy", GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE, "latency",
            EffectiveLatencyMs, nullptr);
        // 深度调优 webrtcbin 内部 rtpjitterbuffer 与 nicesink：
        // 局域网采用 mode=0 (none) + faststart=1 + latency=8ms 且关闭 drop-on-latency，公网启用快速 RTX 重传。
        g_signal_connect(Rtc, "deep-element-added",
            G_CALLBACK(+[](GstBin*, GstBin*, GstElement* Child, gpointer Data)
                {
                    auto& Self = *static_cast<EndpointState*>(Data);
                    auto* Factory = gst_element_get_factory(Child);
                    const char* Name = Factory
                        ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(Factory))
                        : nullptr;
                    if (!Name)
                    {
                        return;
                    }
                    if (g_str_equal(Name, "rtpjitterbuffer"))
                    {
                        if (Self.Options.Ice.Route == MediaRoute::Lan)
                        {
                            g_object_set(Child, "latency", 6u, "mode", 0, "drop-on-latency", FALSE,
                                "faststart-min-packets", 1u, "do-retransmission", TRUE,
                                "rtx-delay", 3, "rtx-min-delay", 1, "rtx-retry-timeout", 8,
                                "max-misorder-time", 40u, nullptr);
                        }
                        else
                        {
                            g_object_set(Child, "drop-on-latency", FALSE, "faststart-min-packets", 1u,
                                "do-retransmission", TRUE, "rtx-delay", 10, "rtx-retry-timeout", 25,
                                nullptr);
                        }
                    }
                    else if (g_str_equal(Name, "nicesink"))
                    {
                        g_object_set(Child, "sync", FALSE, "async", FALSE, "qos", FALSE,
                            "processing-deadline", static_cast<guint64>(0), nullptr);
                    }
                }),
            this);
    }

    auto Endpoint::EndpointState::ConfigureCongestionControl()
        -> void
    {
        if (!detail::HasFactory("rtpgccbwe"))
        {
            throw std::runtime_error("WebRTC congestion control plugin is unavailable");
        }
        const auto Header = detail::Object(gst_rtp_header_extension_create_from_uri(detail::TwccUri));
        if (!Header)
        {
            throw std::runtime_error("WebRTC transport feedback is unavailable");
        }
        gst_rtp_header_extension_set_id(Header.get(), 3);
        const auto Pay = detail::BinElement(Video, "pay");
        g_signal_emit_by_name(Pay.get(), "add-extension", Header.get());
        g_signal_connect(Rtc, "request-aux-sender",
            G_CALLBACK(+[](GstElement*, GstWebRTCDTLSTransport*, gpointer Data) -> GstElement*
                {
                    auto& Self = *static_cast<EndpointState*>(Data);
                    auto* Estimator = gst_element_factory_make("rtpgccbwe", nullptr);
                    if (!Estimator)
                    {
                        return nullptr;
                    }
                    g_object_set(Estimator, "min-bitrate", 500000u, "max-bitrate",
                        Self.Options.Video.NetworkKbps * 1000u, "estimated-bitrate",
                        Self.Options.Video.Kbps * 1250u, nullptr);
                    g_signal_connect(Estimator, "notify::estimated-bitrate",
                        G_CALLBACK(+[](GObject* Target, GParamSpec*, gpointer UserData)
                            {
                                guint Estimate = 0;
                                g_object_get(Target, "estimated-bitrate", &Estimate, nullptr);
                                static_cast<EndpointState*>(UserData)->AvailableBps = Estimate;
                            }),
                        &Self);
                    return Estimator;
                }),
            this);
    }
} // namespace lr::media
