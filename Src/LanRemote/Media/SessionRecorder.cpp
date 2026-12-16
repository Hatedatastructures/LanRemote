#include <LanRemote/Media/Detail/EndpointState.hpp>

#ifdef _WIN32
#include <LanRemote/Media/Detail/EncoderControl.hpp>
#include <LanRemote/Media/Detail/GstHelpers.hpp>

#include <gst/app/gstappsrc.h>
#include <gst/base/gstbasesink.h>
#include <gst/video/video-converter.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace lr::media
{
    auto Endpoint::EndpointState::AttachRecorderProbe()
        -> void
    {
        if (const auto DecSink = detail::StaticPad(MediaElement, "sink"))
        {
            gst_pad_add_probe(
                DecSink.get(), GST_PAD_PROBE_TYPE_BUFFER,
                +[](GstPad*, GstPadProbeInfo* Info, gpointer Data) -> GstPadProbeReturn
                {
                    static_cast<EndpointState*>(Data)->ObserveEncodedBuffer(
                        GST_PAD_PROBE_INFO_BUFFER(Info));
                    return GST_PAD_PROBE_OK;
                },
                this, nullptr);
        }
    }

    auto Endpoint::EndpointState::StopRecordingInternal()
        -> void
    {
        GstElement* Pipe = nullptr;
        GstElement* Src = nullptr;
        {
            std::scoped_lock Lock(RecordMutex);
            RecordingActive.store(false, std::memory_order_release);
            Pipe = std::exchange(RecordPipeline, nullptr);
            Src = std::exchange(RecordSrc, nullptr);
            RecordWaitKeyframe = true;
            RecordBasePts = GST_CLOCK_TIME_NONE;
        }
        if (Src)
        {
            gst_app_src_end_of_stream(GST_APP_SRC(Src));
            gst_object_unref(Src);
        }
        if (Pipe)
        {
            if (const auto Bus = detail::Object(gst_element_get_bus(Pipe)))
            {
                if (auto* Msg = gst_bus_timed_pop_filtered(Bus.get(), 1500 * GST_MSECOND,
                        static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR)))
                {
                    gst_message_unref(Msg);
                }
            }
            gst_element_set_state(Pipe, GST_STATE_NULL);
            gst_object_unref(Pipe);
        }
    }

    auto Endpoint::EndpointState::FeedRecorder(GstBuffer* EncodedBuffer)
        -> void
    {
        if (!EncodedBuffer || !RecordingActive.load(std::memory_order_acquire))
        {
            return;
        }
        bool NeedPli = false;
        {
            std::scoped_lock Lock(RecordMutex);
            if (!RecordSrc)
            {
                return;
            }
            const bool IsDelta = GST_BUFFER_FLAG_IS_SET(EncodedBuffer, GST_BUFFER_FLAG_DELTA_UNIT);
            if (RecordWaitKeyframe)
            {
                if (IsDelta)
                {
                    const auto Now = Clock::now();
                    if (RecordLastPli == Clock::time_point{} ||
                        Now - RecordLastPli >= std::chrono::milliseconds(250))
                    {
                        RecordLastPli = Now;
                        NeedPli = true;
                    }
                }
                else
                {
                    RecordWaitKeyframe = false;
                    RecordStartedAt = Clock::now();
                }
            }
            if (!RecordWaitKeyframe)
            {
                if (auto* Copy = gst_buffer_copy(EncodedBuffer))
                {
                    const auto ElapsedNs = static_cast<GstClockTime>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            Clock::now() - RecordStartedAt).count());
                    const GstClockTime Pts =
                        (RecordBasePts == GST_CLOCK_TIME_NONE || ElapsedNs > RecordBasePts)
                        ? ElapsedNs
                        : RecordBasePts + GST_MSECOND;
                    RecordBasePts = Pts;
                    GST_BUFFER_PTS(Copy) = Pts;
                    GST_BUFFER_DTS(Copy) = Pts;
                    GST_BUFFER_DURATION(Copy) =
                        GST_SECOND / std::max(1u, Options.Video.Fps ? Options.Video.Fps : 60u);
                    gst_app_src_push_buffer(GST_APP_SRC(RecordSrc), Copy);
                }
            }
        }
        if (NeedPli && MediaElement)
        {
            const auto PliSeq = RecordPliCount.fetch_add(1, std::memory_order_relaxed);
            (void)detail::PushUpstreamForceKeyUnit(MediaElement, PliSeq);
        }
    }

    std::shared_ptr<const VideoStill> Endpoint::CopyVideoStill(bool FullResolution) const
    {
        const auto& S = *State;
        if (S.Options.Sending || S.Options.Video.Color == VideoColor::Hdr10 || !S.Sink ||
            !GST_IS_BASE_SINK(S.Sink))
        {
            return {};
        }
        const auto Sample = detail::SamplePtr(gst_base_sink_get_last_sample(GST_BASE_SINK(S.Sink)));
        GstVideoInfo Input{};
        GstVideoInfo Output{};
        if (!Sample || !gst_sample_get_caps(Sample.get()) ||
            !gst_video_info_from_caps(&Input, gst_sample_get_caps(Sample.get())))
        {
            return {};
        }
        const auto Size = FullResolution
            ? Rect{0, 0, Input.width, Input.height}
            : FitVideo({0, 0, std::min(Input.width, 1920), std::min(Input.height, 1080)},
                  static_cast<unsigned>(Input.width), static_cast<unsigned>(Input.height));
        if (Size.Width < 2 || Size.Height < 2 ||
            !gst_video_info_set_format(&Output, GST_VIDEO_FORMAT_BGRA, Size.Width, Size.Height))
        {
            return {};
        }
        Output.fps_n = Input.fps_n;
        Output.fps_d = Input.fps_d;
        Output.par_n = Input.par_n;
        Output.par_d = Input.par_d;
        const std::unique_ptr<GstVideoConverter, decltype(&gst_video_converter_free)> Converter(
            gst_video_converter_new(&Input, &Output, nullptr), gst_video_converter_free);
        if (!Converter)
        {
            return {};
        }

        struct FrameMapping
        {
            GstVideoFrame Frame{};
            bool Mapped = false;

            ~FrameMapping()
            {
                if (Mapped)
                {
                    gst_video_frame_unmap(&Frame);
                }
            }
        };

        auto* RawBuffer = gst_sample_get_buffer(Sample.get());
        if (!RawBuffer)
        {
            return {};
        }
        FrameMapping Source;
        Source.Mapped = gst_video_frame_map(&Source.Frame, &Input, RawBuffer, GST_MAP_READ) != FALSE;
        if (!Source.Mapped)
        {
            return {};
        }
        auto Still = std::make_shared<VideoStill>();
        Still->Width = static_cast<unsigned>(Size.Width);
        Still->Height = static_cast<unsigned>(Size.Height);
        Still->Pixels.resize(Output.size);
        const auto OutputBuffer = detail::BufferPtr(gst_buffer_new_wrapped_full(
            static_cast<GstMemoryFlags>(0), Still->Pixels.data(), Output.size, 0, Output.size,
            nullptr, nullptr));
        if (!OutputBuffer || Output.stride[0] != Size.Width * 4 || Output.offset[0] != 0)
        {
            return {};
        }
        FrameMapping Target;
        Target.Mapped =
            gst_video_frame_map(&Target.Frame, &Output, OutputBuffer.get(), GST_MAP_WRITE) != FALSE;
        if (!Target.Mapped)
        {
            return {};
        }
        gst_video_converter_frame(Converter.get(), &Source.Frame, &Target.Frame);
        return Still;
    }

    bool Endpoint::StartRecording(const std::filesystem::path& OutputPath)
    {
        auto& S = *State;
        if (S.Options.Sending || !S.MediaElement || !detail::HasFactory("mp4mux"))
        {
            return false;
        }
        S.StopRecordingInternal();
        std::error_code FsErr;
        if (!OutputPath.parent_path().empty())
        {
            std::filesystem::create_directories(OutputPath.parent_path(), FsErr);
        }
        const auto Codec = S.Options.Video.Codec;
        detail::CapsPtr LiveCaps;
        if (const auto DecSink = detail::StaticPad(S.MediaElement, "sink"))
        {
            LiveCaps = detail::CapsPtr(gst_pad_get_current_caps(DecSink.get()));
        }
        if (!LiveCaps)
        {
            return false;
        }

        auto Pipe = detail::ElementPtr(gst_pipeline_new("lanremote-record"));
        auto Src = detail::ElementPtr(gst_element_factory_make("appsrc", "recsrc"));
        auto Parse = detail::ElementPtr(gst_element_factory_make(detail::CodecParserName(Codec), "recparse"));
        auto CapsFilter = detail::ElementPtr(gst_element_factory_make("capsfilter", "reccaps"));
        auto Mux = detail::ElementPtr(gst_element_factory_make("mp4mux", "recmux"));
        auto FileSink = detail::ElementPtr(gst_element_factory_make("filesink", "recsink"));
        if (!Pipe || !Src || !Parse || !CapsFilter || !Mux || !FileSink)
        {
            return false;
        }
        const auto PathUtf8 = OutputPath.u8string();
        const std::string Location(reinterpret_cast<const char*>(PathUtf8.data()), PathUtf8.size());
        g_object_set(Src.get(), "is-live", FALSE, "format", GST_FORMAT_TIME, "do-timestamp", FALSE,
            "caps", LiveCaps.get(), nullptr);
        if (const auto OutCaps = detail::CapsFromString(detail::RecordingOutputCaps(Codec)))
        {
            g_object_set(CapsFilter.get(), "caps", OutCaps.get(), nullptr);
        }
        g_object_set(Mux.get(), "fragment-duration", 1000u, nullptr);
        g_object_set(FileSink.get(), "location", Location.c_str(), nullptr);

        auto* RawSrc = Src.release();
        auto* RawParse = Parse.release();
        auto* RawCaps = CapsFilter.release();
        auto* RawMux = Mux.release();
        auto* RawSink = FileSink.release();
        gst_bin_add_many(GST_BIN(Pipe.get()), RawSrc, RawParse, RawCaps, RawMux, RawSink, nullptr);
        if (!gst_element_link_many(RawSrc, RawParse, RawCaps, RawMux, RawSink, nullptr))
        {
            return false;
        }
        if (gst_element_set_state(Pipe.get(), GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            gst_element_set_state(Pipe.get(), GST_STATE_NULL);
            return false;
        }
        {
            std::scoped_lock Lock(S.RecordMutex);
            S.RecordPipeline = Pipe.release();
            S.RecordSrc = static_cast<GstElement*>(g_object_ref(RawSrc));
            S.RecordStartedAt = Clock::now();
            S.RecordLastPli = S.RecordStartedAt;
            S.RecordBasePts = GST_CLOCK_TIME_NONE;
            S.RecordWaitKeyframe = true;
            S.RecordingActive.store(true, std::memory_order_release);
        }
        // 通过 decoder sink pad 的 push_event 向上游推送 Force-Key-Unit（触发 RTCP PLI），使录制 MP4 首帧即清晰可播。
        const auto PliSeq = S.RecordPliCount.fetch_add(1, std::memory_order_relaxed);
        (void)detail::PushUpstreamForceKeyUnit(S.MediaElement, PliSeq);
        return true;
    }

    void Endpoint::StopRecording()
    {
        State->StopRecordingInternal();
    }

    bool Endpoint::IsRecording() const
    {
        return State->RecordingActive.load(std::memory_order_acquire);
    }
} // namespace lr::media
#endif
