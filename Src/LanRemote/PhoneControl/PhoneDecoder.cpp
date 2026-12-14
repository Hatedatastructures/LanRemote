#include "PhoneWire.hpp"

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace lr::phone::detail
{
    /**
     * @brief 极速零丢帧 GStreamer D3D11 硬件解码器，直接将手机推来的 HEVC/H.264 Annex-B 帧渲染到 Win32 HWND。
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
                    PushRawLocked(CachedConfig_);
                }
            }
            if (!AppSrc_)
            {
                return;
            }
            PushRawLocked(AnnexB);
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
        auto PushRawLocked(std::span<const std::uint8_t> Data)
            -> void
        {
            GstBuffer* Buf = gst_buffer_new_allocate(nullptr, Data.size(), nullptr);
            if (!Buf)
            {
                return;
            }
            gst_buffer_fill(Buf, 0, Data.data(), Data.size());
            // sync=FALSE + 无时钟排队，确保 D3D11 解码完成瞬间零延迟上屏
            GST_BUFFER_PTS(Buf) = GST_CLOCK_TIME_NONE;
            GST_BUFFER_DTS(Buf) = GST_CLOCK_TIME_NONE;
            GST_BUFFER_DURATION(Buf) = GST_CLOCK_TIME_NONE;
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
            const char* HwDec = IsHevc ? "d3d11h265dec" : "d3d11h264dec";
            const char* SwDec = IsHevc ? "avdec_h265" : "openh264dec";

            const auto TryBuild = [&](const char* DecName, const char* SinkName) -> bool
            {
                GstElement* Pipe = gst_pipeline_new("lr-phone-dec");
                GstElement* Src = gst_element_factory_make("appsrc", "src");
                GstElement* Parse = gst_element_factory_make(ParserName, "parse");
                GstElement* Dec = gst_element_factory_make(DecName, "dec");
                GstElement* Conv = std::strcmp(SinkName, "d3d11videosink") == 0
                    ? nullptr
                    : gst_element_factory_make("videoconvert", "conv");
                GstElement* Sink = gst_element_factory_make(SinkName, "sink");
                if (!Pipe || !Src || !Parse || !Dec || !Sink)
                {
                    if (Pipe) gst_object_unref(Pipe);
                    if (Src) gst_object_unref(Src);
                    if (Parse) gst_object_unref(Parse);
                    if (Dec) gst_object_unref(Dec);
                    if (Conv) gst_object_unref(Conv);
                    if (Sink) gst_object_unref(Sink);
                    return false;
                }
                GstCaps* Caps = gst_caps_new_simple(MediaType,
                    "stream-format", G_TYPE_STRING, "byte-stream",
                    "alignment", G_TYPE_STRING, "au", nullptr);
                // 禁止 appsrc 随意丢弃中间 P 帧导致花屏/卡顿，保持 4MB 非阻塞缓冲
                g_object_set(Src,
                    "caps", Caps,
                    "is-live", TRUE,
                    "format", GST_FORMAT_TIME,
                    "stream-type", GST_APP_STREAM_TYPE_STREAM,
                    "do-timestamp", FALSE,
                    "block", FALSE,
                    "max-bytes", static_cast<guint64>(4u * 1024u * 1024u),
                    nullptr);
                gst_caps_unref(Caps);
                g_object_set(Parse, "config-interval", -1, nullptr);
                if (g_object_class_find_property(G_OBJECT_GET_CLASS(Dec), "discard-corrupted-frames"))
                {
                    g_object_set(Dec, "discard-corrupted-frames", FALSE, nullptr);
                }
                g_object_set(Sink,
                    "sync", FALSE,
                    "async", FALSE,
                    "qos", FALSE,
                    "max-lateness", static_cast<gint64>(-1),
                    "enable-last-sample", FALSE,
                    nullptr);
                if (g_object_class_find_property(G_OBJECT_GET_CLASS(Sink), "force-aspect-ratio"))
                {
                    g_object_set(Sink, "force-aspect-ratio", TRUE, nullptr);
                }

                if (Conv)
                {
                    gst_bin_add_many(GST_BIN(Pipe), Src, Parse, Dec, Conv, Sink, nullptr);
                }
                else
                {
                    gst_bin_add_many(GST_BIN(Pipe), Src, Parse, Dec, Sink, nullptr);
                }
                const bool Linked = Conv
                    ? gst_element_link_many(Src, Parse, Dec, Conv, Sink, nullptr) != FALSE
                    : gst_element_link_many(Src, Parse, Dec, Sink, nullptr) != FALSE;
                if (!Linked)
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

            if (!TryBuild(HwDec, "d3d11videosink"))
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
