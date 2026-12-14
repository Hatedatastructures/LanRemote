#include "PhoneWire.hpp"

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>

#include <windows.h>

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

        auto SinkLatencyProbe(GstPad* /*Pad*/, GstPadProbeInfo* Info, gpointer /*UserData*/)
            -> GstPadProbeReturn
        {
            if ((GST_PAD_PROBE_INFO_TYPE(Info) & GST_PAD_PROBE_TYPE_BUFFER) != 0)
            {
                if (GstBuffer* Buf = GST_PAD_PROBE_INFO_BUFFER(Info))
                {
                    static std::atomic<int> Count{0};
                    const int Idx = ++Count;
                    double Ms = -1.0;
                    if (GST_BUFFER_PTS_IS_VALID(Buf))
                    {
                        const std::uint64_t NowUs = NowMicros();
                        const std::uint64_t PushUs = GST_BUFFER_PTS(Buf) / 1000ull;
                        if (NowUs >= PushUs)
                        {
                            Ms = static_cast<double>(NowUs - PushUs) / 1000.0;
                        }
                    }
                    if (Idx <= 15 || (Idx % 30) == 0)
                    {
                        std::printf("[PHONE-DEC-LAT] frame=%d parse+dec=%.2f ms\n", Idx, Ms);
                        std::fflush(stdout);
                    }
                }
            }
            return GST_PAD_PROBE_OK;
        }
    } // namespace

    /**
     * @brief 极速零重排硬件解码器：
     *        - 每帧附加 GST_BUFFER_FLAG_MARKER 消除 h265parse/h264parse 等下一帧起码的 1 帧延迟；
     *        - 优先 NVDEC (max-display-delay=0) 实现 0 帧 DPB 重排直出，回退 D3D11VA；
     *        - 关闭 sink processing-deadline / throttle-time / qos 实现解码完 0ms 直呈。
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
                // 标记本缓冲为完整 Access Unit，避免 h265parse/h264parse 苦等下一帧起始码造成整帧卡顿延迟！
                GST_BUFFER_FLAG_SET(Buf, GST_BUFFER_FLAG_MARKER);
            }
            (void)gst_app_src_push_buffer(GST_APP_SRC(AppSrc_), Buf);
        }

        auto StopLocked()
            -> void
        {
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

            const auto TryBuild = [&](const char* DecName, const char* SinkName) -> bool
            {
                GstElement* Pipe = gst_pipeline_new("lr-phone-dec");
                GstElement* Src = gst_element_factory_make("appsrc", "src");
                GstElement* Parse = gst_element_factory_make(ParserName, "parse");
                GstElement* Dec = gst_element_factory_make(DecName, "dec");
                GstElement* Sink = gst_element_factory_make(SinkName, "sink");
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
                auto* DecClass = G_OBJECT_GET_CLASS(Dec);
                if (g_object_class_find_property(DecClass, "max-display-delay"))
                {
                    // NVDEC 零帧 DPB 重排输出：即便手机编码器 SPS 写了 reorder>0 也立刻出帧！
                    g_object_set(Dec, "max-display-delay", 0, nullptr);
                }
                if (g_object_class_find_property(DecClass, "compliance"))
                {
                    g_object_set(Dec, "compliance", 3 /* flexible */, nullptr);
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
                    // 杜绝花屏：任何异常残帧直接丢弃等待同步点，绝不呈现绿块/拖影
                    g_object_set(Dec, "discard-corrupted-frames", TRUE, nullptr);
                }

                // 消除 GstBaseSink 默认 20ms processing-deadline 与导航事件开销，零排队直呈
                g_object_set(Sink,
                    "sync", FALSE,
                    "async", FALSE,
                    "qos", FALSE,
                    "processing-deadline", static_cast<guint64>(0),
                    "throttle-time", static_cast<guint64>(0),
                    "max-lateness", static_cast<gint64>(-1),
                    "enable-last-sample", FALSE,
                    "enable-navigation-events", FALSE,
                    nullptr);
                if (g_object_class_find_property(G_OBJECT_GET_CLASS(Sink), "force-aspect-ratio"))
                {
                    g_object_set(Sink, "force-aspect-ratio", TRUE, nullptr);
                }

                gst_bin_add_many(GST_BIN(Pipe), Src, Parse, Dec, Sink, nullptr);
                if (gst_element_link_many(Src, Parse, Dec, Sink, nullptr) == FALSE)
                {
                    gst_object_unref(Pipe);
                    return false;
                }
                if (LatencyLogEnabled())
                {
                    if (GstPad* SinkPad = gst_element_get_static_pad(Sink, "sink"))
                    {
                        gst_pad_add_probe(SinkPad, GST_PAD_PROBE_TYPE_BUFFER, &SinkLatencyProbe, nullptr, nullptr);
                        gst_object_unref(SinkPad);
                    }
                    std::printf("[PHONE-DEC] built pipeline: %s -> %s -> %s (%ux%u)\n",
                        ParserName, DecName, SinkName, Width, Height);
                    std::fflush(stdout);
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

            // 优先 NVDEC (0 帧 DPB 延迟) -> 次选 D3D11VA (Intel/AMD/通用) -> 兜底软件解码
            if (!TryBuild(NvDec, "d3d11videosink") && !TryBuild(D3dDec, "d3d11videosink"))
            {
                (void)TryBuild(SwDec, "d3d11videosink");
            }
        }

        std::mutex Mutex_;
        GstElement* Pipeline_ = nullptr;
        GstElement* AppSrc_ = nullptr;
        GstElement* Sink_ = nullptr;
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
