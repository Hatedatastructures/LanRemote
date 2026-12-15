/** @file
 * @brief 验证镜像尺寸、跨时钟积压估计和显示阻塞时的单帧覆盖策略。
 */
#include "PhoneMirror.hpp"
#include "PhoneVideoQueue.hpp"

#include <gst/app/gstappsrc.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace
{
    using lr::phone::detail::MirrorLimit;
    using lr::phone::detail::MirrorQuality;
    static_assert(MirrorLimit(MirrorQuality::Native, 950, 2880, 2160) == 0);
    static_assert(MirrorLimit(MirrorQuality::Automatic, 1260, 2768, 0) == 1920);
    static_assert(MirrorLimit(MirrorQuality::Automatic, 1584, 2880, 0) == 2160);
    static_assert(MirrorLimit(MirrorQuality::Automatic, 1450, 2880, 2160) == 2160);
    static_assert(MirrorLimit(MirrorQuality::Automatic, 1450, 2880, 1920) == 1920);
    static_assert(MirrorLimit(MirrorQuality::Automatic, 1584, 2048, 0) == 0);
    static_assert(MirrorLimit(MirrorQuality::HighFps, 950, 2880, 0) == 2160);

    using lr::phone::detail::NeedPhoneResync;
    using lr::phone::detail::StalePhoneSample;
    static_assert(!NeedPhoneResync(false, 7, 8192));
    static_assert(NeedPhoneResync(false, 8, 8192));
    static_assert(NeedPhoneResync(false, 1, 2097152));
    static_assert(!NeedPhoneResync(true, 9, 2097152));
    static_assert(StalePhoneSample(10000, 45000, 50000, 40000));
    static_assert(!StalePhoneSample(10000, 10000, 50000, 40000));
    static_assert(!StalePhoneSample(10000, 45000, 90000, 40000));

    struct Display
    {
        std::atomic<unsigned> Count{0};
        std::atomic<unsigned> Last{0};
    };

    // 用慢速接收模拟显示线程阻塞，输入是已经解码的原始帧。
    auto Consume(GstElement*, GstBuffer* Buffer, GstPad*, gpointer Context)
        -> void
    {
        auto& State = *static_cast<Display*>(Context);
        ++State.Count;
        State.Last = static_cast<unsigned>(GST_BUFFER_OFFSET(Buffer));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    auto RunBurst(bool Latest)
        -> bool
    {
        Display State;
        auto* Pipeline = gst_pipeline_new(nullptr);
        auto* Source = gst_element_factory_make("appsrc", nullptr);
        auto* Sink = gst_element_factory_make("fakesink", nullptr);
        auto* Queue = Latest ? lr::phone::detail::CreatePhoneVideoQueue() : nullptr;
        if (!Pipeline || !Source || !Sink || (Latest && !Queue))
        {
            std::fputs("Missing GStreamer elements\n", stderr);
            return false;
        }
        g_object_set(Sink, "sync", FALSE, "async", FALSE, "signal-handoffs", TRUE, nullptr);
        g_signal_connect(Sink, "handoff", G_CALLBACK(Consume), &State);
        gst_bin_add_many(GST_BIN(Pipeline), Source, Sink, nullptr);
        if (Queue)
        {
            gst_bin_add(GST_BIN(Pipeline), Queue);
        }
        const bool Linked = Queue ? gst_element_link_many(Source, Queue, Sink, nullptr)
                                  : gst_element_link(Source, Sink);
        bool Ok = Linked && gst_element_set_state(Pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
        const auto Start = std::chrono::steady_clock::now();
        constexpr unsigned Frames = 40;
        for (unsigned Index = 1; Ok && Index <= Frames; ++Index)
        {
            auto* Buffer = gst_buffer_new_allocate(nullptr, 16, nullptr);
            GST_BUFFER_OFFSET(Buffer) = Index;
            Ok = gst_app_src_push_buffer(GST_APP_SRC(Source), Buffer) == GST_FLOW_OK;
        }
        gst_app_src_end_of_stream(GST_APP_SRC(Source));
        auto* Bus = gst_element_get_bus(Pipeline);
        auto* Message = gst_bus_timed_pop_filtered(Bus, 4 * GST_SECOND,
            static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        Ok = Ok && Message && GST_MESSAGE_TYPE(Message) == GST_MESSAGE_EOS;
        if (Message)
        {
            gst_message_unref(Message);
        }
        gst_object_unref(Bus);
        gst_element_set_state(Pipeline, GST_STATE_NULL);
        gst_object_unref(Pipeline);
        const auto Elapsed = std::chrono::steady_clock::now() - Start;
        std::printf("%s submitted=%u displayed=%u last=%u elapsed=%.1fms\n", Latest ? "latest" : "fifo",
            Frames, State.Count.load(), State.Last.load(), std::chrono::duration<double, std::milli>(Elapsed).count());
        return Ok && State.Last == Frames && (Latest ? State.Count < Frames : State.Count == Frames);
    }
}

auto main()
    -> int
{
    lr::phone::detail::PhoneFrameLag Lag;
    if (Lag.Observe(5000000, 1000) != 0 || Lag.Observe(5010000, 41000) != 30000 ||
        Lag.Observe(5050000, 44000) != 0 || Lag.Observe(900, 50000) != 0 ||
        Lag.Observe(9900, 2000000) != 0)
    {
        return 1;
    }
    lr::phone::detail::PhonePacer Pacer;
    if (Pacer.Deadline(10000, 1000000, 12000) != 1000000 ||
        Pacer.Deadline(18000, 1001000, 12000) != 1008000 ||
        Pacer.Deadline(26000, 1002000, 12000) != 1014000 ||
        Pacer.Deadline(34000, 1030000, 12000) != 1030000 ||
        Pacer.Deadline(5000, 1031000, 12000) != 1031000 ||
        Pacer.Deadline(12000, 1031100, 0) != 1031100 ||
        Pacer.Deadline(20000, 1032100, 11000) != 1039100 ||
        Pacer.Deadline(28000, 1033100, 0) != 1033100 ||
        Pacer.Deadline(36000, 1034100, 4000) != 1038100)
    {
        return 2;
    }
    gst_init(nullptr, nullptr);
    return RunBurst(false) && RunBurst(true) ? 0 : 1;
}
